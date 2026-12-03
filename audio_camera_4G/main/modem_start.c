#include "modem_start.h"
#include "modem_http.h"
#include "modem_clock.h"
#include <sys/time.h>
#include "audio_camera.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include <string.h>

static const char *TAG = "modem_start";
#ifdef CAMERA_TIME_DIAGNOSTIC
#include "../tests/time_sync_diagnostics.h"
#endif

static esp_err_t apply_network_time(time_t utc, const char *source)
{
    if (!camera_clock_valid(utc)) return ESP_ERR_INVALID_ARG;
    struct timeval tv = {.tv_sec = utc};
    if (settimeofday(&tv, NULL) != 0) return ESP_FAIL;
    setenv("TZ", "CST-8", 1);
    tzset();
    struct tm local;
    localtime_r(&utc, &local);
    ESP_LOGI(TAG, "TIME_SYNC_OK source=%s time=%04d-%02d-%02d %02d:%02d:%02d CST",
             source, local.tm_year+1900, local.tm_mon+1, local.tm_mday,
             local.tm_hour, local.tm_min, local.tm_sec);
    return ESP_OK;
}

static esp_err_t query_at(const char *command, char *response, size_t capacity, int64_t deadline)
{
#ifdef CAMERA_TIME_FORCE_HTTP
    if (strcmp(command, "AT+CCLK?\r") == 0) {
        snprintf(response, capacity, "+CCLK: \"70/01/01,00:00:00+32\"\r\nOK\r\n");
        return ESP_OK;
    }
#endif
#ifdef CAMERA_TIME_DIAGNOSTIC
    static unsigned simulated_failures;
    if (strcmp(command, "AT+CCLK?\r") == 0 && ++simulated_failures <= 2) {
        snprintf(response, capacity, "+CCLK: \"00/01/01,00:00:00+00\"\r\nOK\r\n");
        return ESP_OK;
    }
#endif
    uart_flush_input(UART_NUM_1);
    response[0] = 0;
    size_t command_size = strlen(command);
    if (uart_write_bytes(UART_NUM_1, command, command_size) != command_size)
        return ESP_FAIL;
    size_t used = 0;
    while (esp_timer_get_time() < deadline && used < capacity-1) {
        int count = uart_read_bytes(UART_NUM_1, response+used, capacity-1-used, pdMS_TO_TICKS(20));
        if (count <= 0) continue;
        used += count;
        response[used] = 0;
        if (strstr(response, "\r\nERROR\r\n") || strstr(response, "+CME ERROR:")) return ESP_FAIL;
        /* An AT response can arrive in several UART reads. Require its terminator. */
        if (strstr(response, "\r\nOK\r\n")) return ESP_OK;
    }
    return ESP_ERR_TIMEOUT;
}

static bool wait_data_attachment(int64_t deadline)
{
    unsigned polls = 0;
    while (esp_timer_get_time() < deadline) {
        char reply[512];
        int64_t query_deadline = esp_timer_get_time()+1000000;
        if (query_deadline > deadline) query_deadline = deadline;
        int state = 0;
        esp_err_t err = query_at("AT+CGATT?\r", reply, sizeof(reply), query_deadline);
        const char *value = strstr(reply, "+CGATT:");
        if (err == ESP_OK && value && sscanf(value, "+CGATT: %d", &state) == 1 && state == 1) {
            ESP_LOGI(TAG, "DATA_READY: modem attached to mobile network");
            return true;
        }
        if (++polls % 10 == 1) ESP_LOGW(TAG, "Waiting for mobile data attachment (CGATT=%d, %s)",
                                     state, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return false;
}

static bool recover_registration(int64_t deadline)
{
    /* One bounded RF restart, before any TCP session. Keep SIM/APN settings. */
    char response[512];
    int64_t command_deadline = esp_timer_get_time()+3000000;
    if (command_deadline > deadline) command_deadline = deadline;
    if (query_at("AT+CPIN?\r", response, sizeof(response), command_deadline) != ESP_OK ||
        !strstr(response, "+CPIN: READY")) {
        ESP_LOGE(TAG, "NETWORK_RECOVERY_SKIPPED: SIM not ready");
        return false;
    }
    ESP_LOGW(TAG, "NETWORK_RECOVERY: restarting RF once to retry network registration");
    esp_err_t off = query_at("AT+CFUN=0\r", response, sizeof(response), esp_timer_get_time()+3000000);
    ESP_LOGI(TAG, "RF disable: %s", esp_err_to_name(off));
    /* Always turn RF back on, even if the disable response was lost. */
    esp_err_t on = query_at("AT+CFUN=1\r", response, sizeof(response), esp_timer_get_time()+5000000);
    ESP_LOGI(TAG, "RF enable: %s", esp_err_to_name(on));
    if (on != ESP_OK) return false;
    int mode = -1;
    command_deadline = esp_timer_get_time()+2000000;
    if (command_deadline > deadline) command_deadline = deadline;
    if (query_at("AT+COPS?\r", response, sizeof(response), command_deadline) == ESP_OK) {
        const char *cops = strstr(response, "+COPS:");
        if (cops) sscanf(cops, "+COPS: %d", &mode);
    }
    if (mode == 2) {
        /* Explicitly deregistered: resume automatic operator selection. */
        command_deadline = esp_timer_get_time()+5000000;
        if (command_deadline > deadline) command_deadline = deadline;
        ESP_LOGW(TAG, "Operator selection was disabled; requesting automatic selection");
        query_at("AT+COPS=0\r", response, sizeof(response), command_deadline);
    }
    return wait_data_attachment(deadline);
}

esp_err_t camera_modem_sync_time(unsigned timeout_ms)
{
    if (!camera_modem_native_http()) return ESP_ERR_NOT_SUPPORTED;
    int64_t deadline = esp_timer_get_time()+(int64_t)timeout_ms*1000;
    /* Startup keeps a short CCLK-only probe. The pre-upload call reserves most
       of its time for network registration and independent Internet time. */
    int64_t operator_deadline = esp_timer_get_time()+3000000;
    if (operator_deadline > deadline) operator_deadline = deadline;
    unsigned attempt = 0;
    while (esp_timer_get_time() < operator_deadline) {
        int64_t query_deadline = esp_timer_get_time()+2000000;
        if (query_deadline > operator_deadline) query_deadline = operator_deadline;
        char response[512];
        esp_err_t err = query_at("AT+CCLK?\r", response, sizeof(response), query_deadline);
        time_t utc;
        /* This detected modem firmware returns UTC fields even with suffix +32.
           Keep the established interpretation; do not apply the offset twice. */
        if (err == ESP_OK && camera_modem_clock_parse(response, true, &utc))
            return apply_network_time(utc, "operator-CCLK");
        ESP_LOGW(TAG, "Network clock unavailable (attempt %u, %s): %.180s",
                 ++attempt, err == ESP_OK ? "invalid date" : esp_err_to_name(err), response);
        int64_t remaining_ms = (operator_deadline-esp_timer_get_time())/1000;
        if (remaining_ms <= 0) break;
        unsigned delay_ms = remaining_ms > 1000 ? 1000 : remaining_ms;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    if (timeout_ms < 10000) return ESP_ERR_TIMEOUT;
    ESP_LOGW(TAG, "Operator clock unavailable; trying Internet HTTP Date fallback");
    /* Poll data attachment rather than inferring connectivity from CCLK. */
    int64_t attach_deadline = esp_timer_get_time()+20000000;
    if (attach_deadline > deadline) attach_deadline = deadline;
    bool attached = wait_data_attachment(attach_deadline);
    if (!attached && deadline-esp_timer_get_time() >= 45000000) {
        camera_modem_log_network_state();
        int64_t recovery_deadline = esp_timer_get_time()+35000000;
        /* Preserve time for the independent HTTP sources after recovery. */
        if (recovery_deadline > deadline-30000000) recovery_deadline = deadline-30000000;
        if (recovery_deadline > esp_timer_get_time()+8000000)
            attached = recover_registration(recovery_deadline);
    }
    if (!attached) {
        ESP_LOGE(TAG, "TIME_SYNC_BLOCKED_NO_DATA: network not attached after waiting/recovery; no server request sent");
        return ESP_ERR_TIMEOUT;
    }
    const char *hosts[] = {CONFIG_CAMERA_TIME_HTTP_HOST, CONFIG_CAMERA_TIME_HTTP_BACKUP_HOST};
    for (unsigned i = 0; i < sizeof(hosts)/sizeof(hosts[0]); ++i) {
        if (!hosts[i][0]) continue;
        int64_t remaining = (deadline-esp_timer_get_time())/1000;
        if (remaining <= 0) break;
        unsigned budget = remaining > 15000 ? 15000 : remaining;
        time_t utc;
        ESP_LOGI(TAG, "TIME_FALLBACK_REQUEST host=%s budget_ms=%u", hosts[i], budget);
        esp_err_t err;
#ifdef CAMERA_TIME_FAIL_PRIMARY
        if (i == 0) {
            ESP_LOGW(TAG, "TIME_TEST: simulated primary source failure; require real secondary response");
            err = ESP_FAIL;
        } else
#endif
        err = camera_modem_http_time(hosts[i], "/", budget, &utc);
        if (err == ESP_OK) return apply_network_time(utc, hosts[i]);
        ESP_LOGW(TAG, "HTTP time source %s failed: %s", hosts[i], esp_err_to_name(err));
    }
    return ESP_ERR_TIMEOUT;
}

void camera_modem_log_network_state(void)
{
    if (!camera_modem_native_http()) return;
    const char *commands[] = {"AT+CPIN?\r", "AT+CFUN?\r", "AT+CSQ\r", "AT+COPS?\r",
                              "AT+CEREG?\r", "AT+CGATT?\r", "AT+CEER\r"};
    char response[512];
    for (unsigned i = 0; i < sizeof(commands)/sizeof(commands[0]); ++i) {
        esp_err_t err = query_at(commands[i], response, sizeof(response), esp_timer_get_time()+1000000);
        ESP_LOGW(TAG, "Network diagnostic %s (%s): %.250s", commands[i], esp_err_to_name(err), response);
    }
}

esp_err_t camera_modem_start(esp_event_handler_t handler)
{
    /* Same board supply control as the vendor wrapper, before waiting for AT. */
    gpio_config_t power = {
        .pin_bit_mask = 1ULL << 45,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&power));
    gpio_set_level(45, 0);
    vTaskDelay(pdMS_TO_TICKS(500));
    gpio_set_level(45, 1);

    uart_config_t uart = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB,
    };
    /* Buffered TX prevents blocking on payloads larger than the UART FIFO. */
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_1, 4096, 2048, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_1, &uart));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_1, 48, 47, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    char response[1024] = {0};
    bool ready = false;
    bool ml307 = false;
    bool ml307r = false;
    for (int attempt = 0; attempt < 30; ++attempt) {
        uart_write_bytes(UART_NUM_1, "AT+CGMR\r\n", 9);
        int len = uart_read_bytes(UART_NUM_1, response, sizeof(response) - 1, pdMS_TO_TICKS(1000));
        if (len > 0) {
            response[len] = 0;
            ESP_LOGI(TAG, "AT response: %s", response);
            if (strstr(response, "ML307")) ml307 = true;
            if (strstr(response, "ML307R")) ml307r = true;
            if (strstr(response, "780E") || ml307) {
                ready = true;
                break;
            }
        }
        ESP_LOGI(TAG, "Waiting for modem AT (%d/30)", attempt + 1);
    }
    if (!ready) {
        uart_driver_delete(UART_NUM_1);
        ESP_LOGE(TAG, "Modem did not become ready; check supply and UART wiring");
        return ESP_ERR_TIMEOUT;
    }
    if (ml307r) {
        const char *commands[] = {"ATE0\r", "AT+CMEE=2\r", "AT+CSQ\r", "AT+MADC=0\r"};
        for (size_t i=0; i<sizeof(commands)/sizeof(commands[0]); ++i) {
            uart_write_bytes(UART_NUM_1, commands[i], strlen(commands[i]));
            int n = uart_read_bytes(UART_NUM_1, response, sizeof(response)-1, pdMS_TO_TICKS(1000));
            response[n>0?n:0] = 0;
            char *value = strstr(response, "+CSQ:");
            if (value) sscanf(value, "+CSQ: %d", &modem_rssi);
            value = strstr(response, "+MADC:");
            int mv;
            extern float modem_vbat_value;
            if (value && sscanf(value, "+MADC: %d", &mv)==1) modem_vbat_value = mv/1000.0f*14700.0f/4700.0f;
        }
        uart_flush_input(UART_NUM_1);
        uart_write_bytes(UART_NUM_1, "AT+GSN=1\r", 9);
        int len = uart_read_bytes(UART_NUM_1, response, sizeof(response)-1, pdMS_TO_TICKS(1000));
        if (len > 0) {
            response[len] = 0;
            char *gsn = strstr(response, "+GSN:");
            if (gsn) sscanf(gsn, "+GSN: %65s", modem_imei);
        }
        camera_modem_native_enable();
#ifdef CAMERA_TIME_DIAGNOSTIC
        camera_clock_regression_checks();
        struct timeval unset_clock = {0};
        assert(settimeofday(&unset_clock, NULL) == 0);
        assert(camera_modem_sync_time(100) == ESP_ERR_TIMEOUT);
        assert(!camera_clock_valid(time(NULL)));
        ESP_LOGI(TAG, "CLOCK_TIMEOUT_PASS: missed startup time; upload must re-query real modem clock");
#else
        if (camera_modem_sync_time(2000) != ESP_OK) {
            ESP_LOGW(TAG, "Startup clock not ready; will retry before uploading");
            camera_modem_log_network_state();
        }
#endif
        ESP_LOGI(TAG, "ML307R native TCP ready; IMEI=%s", modem_imei);
        return ESP_OK;
    }
    uart_driver_delete(UART_NUM_1);

    /* The vendor wrapper leaves both endpoints zero when UART probing fails.
       Keep the configured USB endpoints usable even without the auxiliary UART. */
    modem_config_t config = MODEM_DEFAULT_CONFIG();
    config.handler = handler;
    config.bulk_in_ep_addr = CONFIG_MODEM_USB_IN_EP_ADDR;
    config.bulk_out_ep_addr = CONFIG_MODEM_USB_OUT_EP_ADDR;
    config.modem_model_code = 1; /* AIR780E, the configured board */
    if (ml307) {
        config.modem_model_code = 17; /* ML307 command set in the vendor library */
        config.bulk_in_ep_addr = 0x81;
        config.bulk_out_ep_addr = 0x0a;
        ESP_LOGI(TAG, "Detected ML307 series modem");
    }
    ESP_LOGI(TAG, "Starting USB modem IN=0x%02x OUT=0x%02x",
             config.bulk_in_ep_addr, config.bulk_out_ep_addr);
    return modem_board_init(&config);
}
