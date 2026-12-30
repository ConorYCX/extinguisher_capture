/* 网络选择与传输分发。
 * WiFi 开关来自 wifi.h，关闭时直接选择蜂窝网络。
 * 原生模组通过 UART 发送 HTTP，PPP 和 WiFi 使用系统网络栈。 */
#include "clock_host.h"
#include "camera_network.h"
#include "wifi.h"
#include "wake_budget.h"
#include "modem_start.h"
#include "modem_clock.h"
#include "modem_http.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>

static const char *TAG = "camera_network";
typedef enum { NETWORK_NONE, NETWORK_WIFI, NETWORK_4G } network_t;
static network_t selected;
static esp_event_handler_t saved_modem_handler;
static bool modem_started, sntp_running;
static volatile bool sntp_received;
static const char *last_error = "not_started";

const char *camera_network_last_error(void)
{
    return selected == NETWORK_4G && camera_modem_native_http() ? camera_modem_last_error() : last_error;
}

static void received_sntp(struct timeval *tv)
{
    if (camera_clock_valid(tv->tv_sec)) sntp_received = true;
}

static void stop_sntp(void)
{
    if (sntp_running) { sntp_stop(); sntp_running = false; }
}

static esp_err_t set_network_clock(time_t utc, const char *source)
{
    esp_err_t err = camera_clock_set_network_time(utc, source, true);
    if (err != ESP_OK) { last_error = camera_modem_last_error(); return err; }
    last_error = "none";
    char display[32];
    struct tm local;
    localtime_r(&utc, &local);
    strftime(display, sizeof(display), "%Y-%m-%d %H:%M:%S", &local);
    ESP_LOGI(TAG, "TIME_SYNC_OK network=%s source=%s time=%s CST",
             selected == NETWORK_WIFI ? "Wi-Fi" : "4G-PPP", source, display);
    return ESP_OK;
}

typedef struct {
    char date[64];
    char age[24];
    bool duplicate, bad;
    unsigned date_count, age_count;
} time_headers_t;

static esp_err_t time_event(esp_http_client_event_t *event)
{
    time_headers_t *headers = event->user_data;
    if (event->event_id != HTTP_EVENT_ON_HEADER) return ESP_OK;
    if (!strcasecmp(event->header_key, "Date")) {
        if (++headers->date_count > 1) headers->duplicate = true;
        if (strlen(event->header_value) >= sizeof(headers->date)) headers->bad = true;
        else strcpy(headers->date, event->header_value);
    } else if (!strcasecmp(event->header_key, "Age")) {
        if (++headers->age_count > 1) headers->duplicate = true;
        if (strlen(event->header_value) >= sizeof(headers->age)) headers->bad = true;
        else strcpy(headers->age, event->header_value);
    }
    return ESP_OK;
}

static esp_err_t ip_http_time(const char *host, unsigned timeout_ms)
{
    if (!host[0]) return ESP_ERR_NOT_SUPPORTED;
    char url[160];
    int count = snprintf(url, sizeof(url), "http://%s/", host);
    if (count < 0 || count >= sizeof(url)) return ESP_ERR_INVALID_SIZE;
    time_headers_t headers = {0};
    esp_http_client_config_t config = {
        .url = url, .method = HTTP_METHOD_HEAD, .timeout_ms = timeout_ms,
        .event_handler = time_event, .user_data = &headers, .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_http_client_set_header(client, "Cache-Control", "no-cache, no-store");
    esp_http_client_set_header(client, "Pragma", "no-cache");
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) return err;
    if (!headers.date_count || headers.duplicate || headers.bad) return ESP_FAIL;
    char response[192];
    count = snprintf(response, sizeof(response), "HTTP/1.1 %d Result\r\nDate: %s\r\n%s%s%s\r\n",
                     status, headers.date, headers.age_count ? "Age: " : "",
                     headers.age, headers.age_count ? "\r\n" : "");
    time_t utc;
    if (count < 0 || count >= sizeof(response) || !camera_http_date_parse(response, &utc))
        return ESP_FAIL;
    return set_network_clock(utc, host);
}

// 系统网络栈优先使用 SNTP，失败后在剩余时间内尝试 HTTP 授时。
static esp_err_t ip_sync_time(unsigned timeout_ms)
{
    last_error = "ip_time_sources_failed";
    stop_sntp();
    sntp_received = false;
    int64_t deadline = esp_timer_get_time()+(int64_t)timeout_ms*1000;
#ifndef CAMERA_NETWORK_TEST_SKIP_SNTP
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, "ntp.aliyun.com");
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 1
    sntp_setservername(1, "time.tencent.com");
#endif
    sntp_set_time_sync_notification_cb(received_sntp);
    sntp_init();
    sntp_running = true;
    int64_t ntp_deadline = esp_timer_get_time()+8000000;
    if (ntp_deadline > deadline) ntp_deadline = deadline;
    while (esp_timer_get_time() < ntp_deadline) {
        if (selected == NETWORK_WIFI && !camera_wifi_connected()) break;
        if (sntp_received) {
            time_t now = time(NULL);
            stop_sntp();
            esp_err_t err = set_network_clock(now, "SNTP");
            if (err == ESP_OK) return ESP_OK;
            ESP_LOGW(TAG, "SNTP date rejected: %s; trying HTTP time", esp_err_to_name(err));
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    stop_sntp();
#else
    ESP_LOGW(TAG, "NETWORK_TEST: skip SNTP; require a real HTTP time response");
#endif
    if (selected == NETWORK_WIFI && !camera_wifi_connected()) return ESP_ERR_INVALID_STATE;
    const char *hosts[] = {PRIMARY_TIME_HOST, CONFIG_CAMERA_TIME_HTTP_BACKUP_HOST};
    for (unsigned i = 0; i < sizeof(hosts)/sizeof(hosts[0]); ++i) {
        int64_t remaining = (deadline-esp_timer_get_time())/1000;
        if (remaining <= 0) break;
        unsigned budget = remaining > 8000 ? 8000 : remaining;
        ESP_LOGI(TAG, "IP_TIME_FALLBACK host=%s budget=%u ms", hosts[i], budget);
        esp_err_t err = ip_http_time(hosts[i], budget);
        if (err == ESP_OK) return ESP_OK;
        ESP_LOGW(TAG, "IP time failed: %s", esp_err_to_name(err));
        if (selected == NETWORK_WIFI && !camera_wifi_connected()) break;
    }
    return ESP_ERR_TIMEOUT;
}

bool camera_network_is_wifi(void) { return selected == NETWORK_WIFI; }

esp_err_t camera_network_fallback(void)
{
    stop_sntp();
    camera_wifi_stop();
    selected = NETWORK_NONE;
    ESP_LOGW(TAG, "NETWORK_SELECT: 4G (Wi-Fi stopped before modem initialization)");
    if (!modem_started) {
        esp_err_t err = camera_modem_start(saved_modem_handler);
        if (err != ESP_OK) { last_error = camera_modem_last_error(); return err; }
        modem_started = true;
    }
    selected = NETWORK_4G;
    return ESP_OK;
}

// 先关闭模组供电。WiFi 禁用时直接进入 4G，失败后不会反向启动 WiFi。
esp_err_t camera_network_start(esp_event_handler_t modem_handler,
                               const camera_network_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    saved_modem_handler = modem_handler;
    /* Keep cellular supply off during Wi-Fi connection/verification. */
    gpio_config_t power = {.pin_bit_mask = 1ULL << 45, .mode = GPIO_MODE_OUTPUT};
    esp_err_t err = gpio_config(&power);
    if (err != ESP_OK) return err;
    gpio_set_level(45, 0);
    if (!config->wifi_enabled) {
        ESP_LOGI(TAG, "Wi-Fi disabled in wifi.h; selecting 4G directly");
        return camera_network_fallback();
    }
    err = camera_wifi_connect(config->wifi_ssid, config->wifi_password, config->wifi_timeout_ms);
    if (err == ESP_OK) {
        selected = NETWORK_WIFI;
        err = ip_sync_time(25000);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "NETWORK_SELECT: Wi-Fi verified; cellular supply remains off");
            return ESP_OK;
        }
        ESP_LOGW(TAG, "Wi-Fi has no usable time/internet path: %s; fallback to 4G", esp_err_to_name(err));
    }
    return camera_network_fallback();
}

esp_err_t camera_network_upload_time(char *buffer, size_t capacity, unsigned timeout_ms)
{
    esp_err_t err;
    if (selected == NETWORK_WIFI) {
        err = camera_wifi_connected() ? ip_sync_time(25000) : ESP_ERR_INVALID_STATE;
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi lost or time unavailable before upload; switching to 4G");
            err = camera_network_fallback();
            if (err != ESP_OK) return err;
        } else goto format;
    }
    if (selected != NETWORK_4G) { last_error = "network_not_selected"; return ESP_ERR_INVALID_STATE; }
    err = camera_modem_native_http() ? camera_modem_sync_time(timeout_ms) : ip_sync_time(timeout_ms < 30000 ? timeout_ms : 30000);
    if (err != ESP_OK) return err;
    if (!camera_modem_native_http()) camera_modem_refresh_ppp_signal();
format:;
    time_t now = time(NULL);
    struct tm local;
    if (!camera_clock_valid(now) || !localtime_r(&now, &local) ||
        !strftime(buffer, capacity, "%Y-%m-%d %H:%M:%S", &local)) return ESP_FAIL;
    return ESP_OK;
}

// 根据已选通道发送。图片携带恢复阶段指针，配置回执只尝试一次。
esp_err_t camera_network_perform(esp_http_client_handle_t client, const char *url,
                                camera_upload_response_t *response, int *status, unsigned *image_stage)
{
    *status = 0;
#ifdef CAMERA_NETWORK_TEST_FAIL_WIFI_UPLOAD
    static bool injected;
    if (selected == NETWORK_WIFI && !injected) {
        injected = true;
        ESP_LOGW(TAG, "NETWORK_TEST: simulating Wi-Fi transport failure after client creation");
        return ESP_FAIL;
    }
#endif
    if (selected == NETWORK_4G && camera_modem_native_http()) {
        if (image_stage && !camera_modem_is_quectel())
            return camera_modem_upload_image(client, url, response, status, image_stage);
        return camera_modem_http_perform(client, url, response, status, wake_remaining_ms(image_stage ? 240000 : 30000));
    }
    if (selected == NETWORK_WIFI && !camera_wifi_connected()) return ESP_ERR_INVALID_STATE;
    if (selected == NETWORK_NONE) return ESP_ERR_INVALID_STATE;
    ESP_LOGI(TAG, "IMAGE_TRANSPORT: %s", selected == NETWORK_WIFI ? "Wi-Fi HTTP" : "4G PPP HTTP");
    esp_err_t err = esp_http_client_perform(client);
    *status = esp_http_client_get_status_code(client);
    return err;
}

// 停止时间同步和可选无线连接，实际模组供电由休眠入口统一关闭。
void camera_network_stop(void)
{
    stop_sntp();
    camera_wifi_stop();
    selected = NETWORK_NONE;
}
