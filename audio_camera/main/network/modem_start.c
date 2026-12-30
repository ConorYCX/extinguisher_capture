/* 管理 GPIO45 供电和 UART1 的独占访问。
 * 依次确认模组、SIM、注册和数据附着。
 * 阶段超时不延长总预算，恢复仅重启模组以保留内存中的照片。 */
#include "clock_host.h"
#include "modem_start.h"
#include "modem_http.h"
#include "modem_clock.h"
#include "modem_at.h"
#include "audio_camera.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

static const char *TAG = "modem_start";
static char firmware[96];
static camera_clock_mode_t clock_mode;
static const char *last_error = "not_started";
static int registration_status = -1;
static bool registration_denied;
static int registration_cause_type=-1,registration_cause=-1;
static void log_network_state_until(int64_t deadline);
static bool floor_loaded;
static time_t verified_floor;
/* RTC validity survives deep sleep, but not a cold power-on. Never use it to
   fabricate a timestamp: it only checks a newly received source for drift. */
#define CLOCK_RTC_MAGIC 0x434c4b32u
static RTC_DATA_ATTR uint32_t rtc_clock_magic;
static RTC_DATA_ATTR time_t rtc_last_set;
extern float modem_vbat_value;
#ifdef CAMERA_TIME_DIAGNOSTIC
#include "../../tests/time_sync_diagnostics.h"
#endif

const char *camera_modem_last_error(void) { return last_error; }
const char *camera_modem_firmware(void) { return firmware; }

static int64_t stage_deadline(int64_t deadline, unsigned milliseconds)
{
    int64_t stage = esp_timer_get_time()+(int64_t)milliseconds*1000;
    return stage < deadline ? stage : deadline;
}

static unsigned remaining_ms(int64_t deadline)
{
    int64_t remaining = (deadline-esp_timer_get_time())/1000;
    return remaining > 0 ? (unsigned)remaining : 0;
}

static void bounded_delay(int64_t deadline, unsigned milliseconds)
{
    unsigned remaining = remaining_ms(deadline);
    if (milliseconds > remaining) milliseconds = remaining;
    if (milliseconds) vTaskDelay(pdMS_TO_TICKS(milliseconds));
}

/* Capture complete registration lines, including URCs between AT commands. */
// 逐字节拼接注册通知，保留拒绝原因，以便区分临时无合适小区和明确拒绝。
static void observe_registration(const char *data, size_t size)
{
    static char line[192];
    static size_t used;
    for (size_t i = 0; i < size; ++i) {
        if (data[i] != '\r' && data[i] != '\n') {
            if (used < sizeof(line)) line[used++] = data[i];
            continue;
        }
        if (used >= 7 && used+2 <= sizeof(line) && !memcmp(line, "+CEREG:", 7)) {
            line[used] = '\n';
            line[used+1] = 0;
            int status, type, cause;
            if (camera_at_registration(line, &status, &type, &cause)) {
                if (status != registration_status || status == 3)
                    ESP_LOGI(TAG, "REGISTRATION state=%d type=%d cause=%d", status, type, cause);
                registration_status = status;
                if (status == 3) {
                    registration_denied = true;
                    if (type >= 0 && cause >= 0) {
                        registration_cause_type = type;
                        registration_cause = cause;
                    }
                }
            }
        }
        used = 0;
    }
}

// 发送前先处理积压的异步通知，再在截止时间内等待完整的终止行。
static esp_err_t query_at(const char *command, char *response, size_t capacity, int64_t deadline)
{
    if (!command || !response || capacity < 2) return ESP_ERR_INVALID_ARG;
    response[0] = 0;
    if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
#ifdef CAMERA_TIME_FORCE_HTTP
    if (!strcmp(command, "AT+CCLK?\r")) {
        snprintf(response, capacity, "+CCLK: \"70/01/01,00:00:00+32\"\r\nOK\r\n");
        return ESP_OK;
    }
#endif
#ifdef CAMERA_TIME_DIAGNOSTIC
    static unsigned simulated_failures;
    if (!strcmp(command, "AT+CCLK?\r") && ++simulated_failures <= 2) {
        snprintf(response, capacity, "+CCLK: \"00/01/01,00:00:00+00\"\r\nOK\r\n");
        return ESP_OK;
    }
#endif
    char pending[256];
    for (unsigned drained = 0; drained < 4096 && remaining_ms(deadline); ) {
        int n = uart_read_bytes(UART_NUM_1, pending, sizeof(pending), 0);
        if (n <= 0) break;
        observe_registration(pending, n);
        drained += n;
    }
    if (!remaining_ms(deadline)) return ESP_ERR_TIMEOUT;
    size_t length = strlen(command);
    if (uart_write_bytes(UART_NUM_1, command, length) != length) return ESP_FAIL;
    size_t used = 0;
    while (remaining_ms(deadline) && used < capacity-1) {
        unsigned wait = remaining_ms(deadline);
        if (wait > 20) wait = 20;
        int count = uart_read_bytes(UART_NUM_1, response+used, (unsigned)(capacity-1-used), pdMS_TO_TICKS(wait));
        if (count <= 0) continue;
        observe_registration(response+used, count);
        used += count; response[used] = 0;
        camera_at_result_t result = camera_at_result(response);
        if (result == CAMERA_AT_ERROR) return ESP_FAIL;
        if (result == CAMERA_AT_OK) return ESP_OK;
    }
    return used >= capacity-1 ? ESP_ERR_INVALID_SIZE : ESP_ERR_TIMEOUT;
}

static void load_clock_floor(void)
{
    if (floor_loaded) return;
    floor_loaded = true;
    nvs_handle_t handle;
    if (nvs_open("camera_clock", NVS_READONLY, &handle) != ESP_OK) return;
    uint64_t value = 0;
    esp_err_t err = nvs_get_u64(handle, "verified", &value);
    nvs_close(handle);
    if (err == ESP_OK && value <= INT32_MAX && camera_clock_valid((time_t)value)) verified_floor = value;
}

static bool source_date_valid(time_t utc, bool independent)
{
    load_clock_floor();
    if (!camera_clock_valid(utc) || utc < camera_clock_build_floor() ||
        (verified_floor && (int64_t)utc < (int64_t)verified_floor-120)) return false;
    time_t expected = time(NULL);
    if (!independent && rtc_clock_magic == CLOCK_RTC_MAGIC && camera_clock_valid(expected) && expected >= rtc_last_set) {
        int64_t delta = (int64_t)utc-expected;
        if (delta < -300 || delta > 300) return false;
    }
    return true;
}

static void remember_independent_time(time_t utc)
{
    /* Bound flash writes to once per six hours, and only after real HTTP time. */
    if (verified_floor && utc-verified_floor < 6*3600) return;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("camera_clock", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u64(handle, "verified", (uint64_t)utc);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) verified_floor = utc;
    else ESP_LOGW(TAG, "TIME_ANCHOR_NOT_SAVED: %s; current synchronization remains valid", esp_err_to_name(err));
}

esp_err_t camera_clock_set_network_time(time_t utc, const char *source, bool independent)
{
    if (!source_date_valid(utc, independent)) { last_error = "clock_stale_or_inconsistent"; return ESP_ERR_INVALID_ARG; }
    struct timeval tv = {.tv_sec = utc};
    if (settimeofday(&tv, NULL) != 0) { last_error = "set_clock_failed"; return ESP_FAIL; }
    rtc_clock_magic = CLOCK_RTC_MAGIC; rtc_last_set = utc;
    if (independent) remember_independent_time(utc);
    setenv("TZ", "CST-8", 1); tzset();
    struct tm local;
    localtime_r(&utc, &local);
    ESP_LOGI(TAG, "TIME_SYNC_OK source=%s time=%04d-%02d-%02d %02d:%02d:%02d CST",
             source, local.tm_year+1900, local.tm_mon+1, local.tm_mday,
             local.tm_hour, local.tm_min, local.tm_sec);
    last_error = "none";
    return ESP_OK;
}

// 卡初始化可能晚于 AT 就绪。区分锁卡、连续缺卡和查询超时，不自动尝试 PIN。
static bool wait_sim_ready(int64_t deadline)
{
    char reply[256];
    unsigned missing = 0;
    while (remaining_ms(deadline)) {
        esp_err_t err = query_at("AT+CPIN?\r", reply, sizeof(reply), stage_deadline(deadline, 1000));
        camera_sim_state_t state = camera_at_sim_state(reply);
        if (err == ESP_OK && state == CAMERA_SIM_READY) return true;
        /* SIM initialization can lag AT readiness after power or CFUN changes. */
        if (state != CAMERA_SIM_MISSING) missing = 0;
        if (state == CAMERA_SIM_MISSING && ++missing < 3 && remaining_ms(deadline) > 600) {
            bounded_delay(deadline, 500);
            continue;
        }
        if (state == CAMERA_SIM_PIN || state == CAMERA_SIM_PUK || state == CAMERA_SIM_MISSING) {
            last_error = state == CAMERA_SIM_PIN ? "sim_pin_required" :
                         state == CAMERA_SIM_PUK ? "sim_puk_required" : "sim_missing";
            ESP_LOGE(TAG, "SIM_NOT_READY reason=%s; no PIN will be attempted", last_error);
            return false;
        }
        bounded_delay(deadline, 500);
    }
    last_error = "sim_not_ready_or_at_timeout";
    return false;
}

static void read_identifier(const char *command, const char *prefix, unsigned minimum,
                            unsigned maximum, bool digits, char *out, size_t capacity, int64_t deadline)
{
    if (out[0]) return;
    char reply[384];
    for (unsigned attempt = 0; attempt < 2 && remaining_ms(deadline); ++attempt) {
        if (query_at(command, reply, sizeof(reply), stage_deadline(deadline, 700)) == ESP_OK &&
            camera_at_identifier(reply, prefix, minimum, maximum, digits, out, capacity)) return;
        bounded_delay(deadline, 50);
    }
}

// 只补读尚未获得的硬件信息，保留真实模组号和卡号。可选字段缺失不阻塞图片业务。
static void refresh_metadata(int64_t deadline)
{
    bool quectel = camera_modem_is_quectel();
    bool ml307 = strstr(firmware, "ML307") != NULL;
    read_identifier(ml307 ? "AT+GSN=1\r" : "AT+CGSN\r", "+GSN:", 15, 15, true,
                    modem_imei, sizeof(modem_imei), deadline);
    read_identifier(quectel ? "AT+QCCID\r" : "AT+ICCID\r", quectel ? "+QCCID:" : "+ICCID:",
                    18, 22, true, modem_iccid, sizeof(modem_iccid), deadline);
    read_identifier("AT+CIMI\r", "+CIMI:", 14, 15, true, modem_imsi, sizeof(modem_imsi), deadline);
    read_identifier(ml307 ? "AT+GSN=0\r" : "AT+CGSN=0\r", "+GSN:", 5, 65, false,
                    modem_sn, sizeof(modem_sn), deadline);
    /* Read-only compatibility alternatives; unsupported optional commands remain non-fatal. */
    if (!modem_iccid[0]) read_identifier("AT+CCID\r", "+CCID:", 18, 22, true,
                                         modem_iccid, sizeof(modem_iccid), deadline);
    if (!modem_imsi[0]) read_identifier("AT+CIMI?\r", "+CIMI:", 14, 15, true,
                                        modem_imsi, sizeof(modem_imsi), deadline);
    if (!modem_sn[0] && ml307) read_identifier("AT+CGSN=0\r", "+GSN:", 5, 65, false,
                                               modem_sn, sizeof(modem_sn), deadline);
    ESP_LOGI(TAG, "MODEM_INFO model=%s IMEI=%s SN=%s ICCID=%s IMSI=%s",
             firmware, modem_imei[0]?"read":"unavailable", modem_sn[0]?"read":"unavailable",
             modem_iccid[0]?"read":"unavailable", modem_imsi[0]?"read":"unavailable");
}

// 按模组型号选择电压读取方法。信号 99 或电压 0 表示当前没有可靠测量。
static void refresh_telemetry(int64_t deadline)
{
    char reply[256], value[80], tail;
    modem_rssi = 99; modem_vbat_value = 0;
    if (query_at("AT+CSQ\r", reply, sizeof(reply), stage_deadline(deadline, 800)) == ESP_OK)
        camera_at_signal(reply, &modem_rssi);
    bool ml307 = strstr(firmware, "ML307") != NULL;
    const char *command = ml307 ? "AT+MADC=0\r" : "AT+CBC\r";
    if (query_at(command, reply, sizeof(reply), stage_deadline(deadline, 800)) == ESP_OK) {
        int millivolts, charging, percent;
        if (camera_modem_is_quectel()) {
            if (camera_at_field(reply, "+CBC:", value, sizeof(value)) &&
                sscanf(value, " %d , %d , %d %c", &charging, &percent, &millivolts, &tail) == 3 &&
                millivolts >= 2000 && millivolts <= 6000) modem_vbat_value = millivolts/1000.0f;
        } else if (!ml307 && camera_at_field(reply, "+CBC:", value, sizeof(value)) &&
                   sscanf(value, " %d %c", &millivolts, &tail) == 1 && millivolts >= 2000 && millivolts <= 6000) {
            modem_vbat_value = millivolts/1000.0f;
        } else if (ml307 && camera_at_field(reply, "+MADC:", value, sizeof(value)) &&
                   sscanf(value, " %d %c", &millivolts, &tail) == 1 && millivolts > 0 && millivolts <= 2000) {
            /* Existing board divider, not a generic modem supply conversion. */
            float volts = millivolts/1000.0f*14700.0f/4700.0f;
            if (volts >= 2.0f && volts <= 6.0f) modem_vbat_value = volts;
        }
    }
    ESP_LOGI(TAG, "MODEM_TELEMETRY CSQ=%d (99=unknown) battery=%.2f V (0=unavailable)", modem_rssi, modem_vbat_value);
}

// 以 CGATT 查询结果确认数据附着，低频复查注册和卡状态。
static bool wait_data_attachment(int64_t deadline)
{
    char reply[256], value[80]; unsigned polls = 0;
    while (remaining_ms(deadline)) {
        int attached = 0;
        if (query_at("AT+CGATT?\r", reply, sizeof(reply), stage_deadline(deadline, 800)) == ESP_OK &&
            camera_at_field(reply, "+CGATT:", value, sizeof(value)) &&
            sscanf(value, "%d", &attached) == 1 && attached == 1) {
            ESP_LOGI(TAG, "DATA_ATTACHED: CGATT=1; TCP not yet verified");
            return true;
        }
        if (polls++ % 4 == 0) {
            /* A module can still report signal after losing the SIM. Confirm
               an explicit error before interrupting registration. */
            if (polls > 1 && remaining_ms(deadline) > 3000) {
                query_at("AT+CPIN?\r", reply, sizeof(reply), stage_deadline(deadline, 800));
                camera_sim_state_t sim = camera_at_sim_state(reply);
                if (sim == CAMERA_SIM_MISSING || sim == CAMERA_SIM_PIN || sim == CAMERA_SIM_PUK) {
                    if (!wait_sim_ready(stage_deadline(deadline, 2200))) return false;
                }
            }
            query_at("AT+CEREG?\r", reply, sizeof(reply), stage_deadline(deadline, 800));
            if (camera_at_field(reply, "+CEREG:", value, sizeof(value))) {
                ESP_LOGW(TAG,"WAIT_REGISTRATION CEREG=%s state=%s",value,
                    registration_status==3?"registration_denied":
                    registration_status==2?"searching":
                    registration_status==1||registration_status==5?"registered_waiting_attachment":
                    registration_status==0?"not_registered_not_searching":"unknown");
            }
        }
        bounded_delay(deadline, polls < 4 ? 500 : 1000);
    }
    return false;
}

// 限时关闭并重新启用射频，预留恢复时间，不写入频段或 APN。
static bool recover_registration(int64_t deadline)
{
    char reply[256];
    /* Leave enough room to turn RF back on. No APN, band or SIM PIN changes. */
    if (remaining_ms(deadline) < 10000 || !wait_sim_ready(stage_deadline(deadline, 1000))) return false;
    ESP_LOGW(TAG, "NETWORK_RECOVERY: one RF restart; retaining SIM/APN/band settings");
    esp_err_t off = query_at("AT+CFUN=0\r", reply, sizeof(reply), stage_deadline(deadline, 2000));
    /* Give RF shutdown time to settle; immediately enabling it can race the
       modem's asynchronous transition. Keep the complete recovery bounded. */
    bounded_delay(deadline,1000);
    esp_err_t on = query_at("AT+CFUN=1\r", reply, sizeof(reply), stage_deadline(deadline, 5000));
    ESP_LOGI(TAG, "RF_RESTART off=%s on=%s", esp_err_to_name(off), esp_err_to_name(on));
    if (on != ESP_OK) { last_error = "rf_enable_failed"; return false; }
    int mode = -1;
    if (query_at("AT+COPS?\r", reply, sizeof(reply), stage_deadline(deadline, 1000)) == ESP_OK) {
        char value[128];
        if (camera_at_field(reply, "+COPS:", value, sizeof(value))) sscanf(value, "%d", &mode);
    }
    if (mode == 2) query_at("AT+COPS=0\r", reply, sizeof(reply), stage_deadline(deadline, 3000));
    if(!wait_sim_ready(stage_deadline(deadline,3000)))return false;
    if (mode == 0 && registration_status == 0 && !registration_denied) {
        /* Give RF time to resume registration before checking for a fresh idle state. */
        registration_status = -1;
        if (wait_data_attachment(stage_deadline(deadline, 6000))) return true;
        if (strncmp(last_error, "sim_", 4) == 0) return false;
        if (registration_status == 0 && !registration_denied && remaining_ms(deadline) > 10000) {
            ESP_LOGW(TAG, "NETWORK_RECOVERY: requesting automatic operator selection after idle registration");
            esp_err_t selection = query_at("AT+COPS=0\r", reply, sizeof(reply),
                                          stage_deadline(deadline-5000000, 15000));
            ESP_LOGI(TAG, "AUTO_SELECTION result=%s", esp_err_to_name(selection));
        }
    }
    return wait_data_attachment(deadline);
}

static bool read_operator_clock(char *reply, size_t capacity, time_t *utc, int64_t deadline)
{
    if (query_at("AT+CCLK?\r", reply, capacity, stage_deadline(deadline, 1000)) != ESP_OK) return false;
    if (clock_mode == CAMERA_CLOCK_UNVERIFIED) return false;
    return camera_modem_clock_parse(reply, clock_mode == CAMERA_CLOCK_UTC_FIELDS, utc) && source_date_valid(*utc, false);
}

/* Never interrupt a search, change a manual selection, or print SIM numbers. */
// 仅在自动选网且空闲时查询可见运营商，不强制锁定网络。
static void survey_operators(int64_t deadline)
{
    char reply[1536], value[128];
    int mode = -1;
    esp_err_t status = query_at("AT+COPS?\r", reply, sizeof(reply), stage_deadline(deadline, 1200));
    if (registration_status != 0 || registration_denied) return;
    /* ML307R can return a CME instead of mode 0 while out of service.
       Query visible operators in that case, without forcing a selection. */
    if (status == ESP_OK) {
        if (!camera_at_field(reply, "+COPS:", value, sizeof(value)) ||
            sscanf(value, "%d", &mode) != 1 || mode != 0) return;
    } else if (!strstr(reply, "+CME ERROR: no network service")) return;
    ESP_LOGI(TAG, "OPERATOR_SCAN_BEGIN");
    esp_err_t err = query_at("AT+COPS=?\r", reply, sizeof(reply), stage_deadline(deadline, 25000));
    ESP_LOGI(TAG, "OPERATOR_SCAN result=%s reply=%.650s", esp_err_to_name(err), reply);
}

static void reset_registration(void)
{
    registration_status=-1;
    registration_denied=false;
    registration_cause_type=registration_cause=-1;
}

typedef enum { LINK_RECHECK, ML_START, ML_COLD_RETRY } attachment_mode_t;

// 首次启动、上传前复查和模组冷重试采用不同等待策略，避免嵌套重启。
static esp_err_t ensure_attachment(int64_t deadline, attachment_mode_t mode)
{
    bool survey = mode == ML_START;
    last_error = "time_budget_exhausted";
    if (!wait_sim_ready(stage_deadline(deadline, 8000))) return ESP_ERR_INVALID_STATE;
    bool attached = wait_data_attachment(mode == ML_COLD_RETRY ? deadline :
                                         stage_deadline(deadline, survey ? 15000 : 20000));
    if (survey && !attached && registration_status == 0 && !registration_denied &&
        !strcmp(last_error, "time_budget_exhausted")) {
        survey_operators(deadline);
        attached = wait_data_attachment(stage_deadline(deadline, 10000));
    }
    if (survey && !registration_denied) deadline = stage_deadline(deadline, 80000);
    /* Some ML307 starts stay detached with RF on. Request packet service
       once before interrupting the radio, then verify with CGATT?. */
    if (!attached && !strncmp(last_error, "sim_", 4)) return ESP_ERR_INVALID_STATE;
    if (!attached && !registration_denied && strstr(firmware, "ML307") &&
        (registration_status == 0 || registration_status == 1 || registration_status == 5) &&
        remaining_ms(deadline) > 55000) {
        char reply[256];
        esp_err_t request = query_at("AT+CGATT=1\r", reply, sizeof(reply),
                                     stage_deadline(deadline, 15000));
        ESP_LOGI(TAG, "ATTACH_REQUEST result=%s", esp_err_to_name(request));
        attached = wait_data_attachment(stage_deadline(deadline, 5000));
        if (!attached && !strncmp(last_error, "sim_", 4)) return ESP_ERR_INVALID_STATE;
    }
    /* Avoid interrupting an active search or retrying a permanent denial. */
    bool temporary_reject = registration_cause_type == 0 && registration_cause == 15;
    if (!attached && remaining_ms(deadline) > 35000 &&
        (!survey || (registration_status != 2 && (!registration_denied || temporary_reject)))) {
        if (!survey) log_network_state_until(stage_deadline(deadline, 1800));
        int64_t recovery = stage_deadline(deadline-20000000, 35000);
        attached = recover_registration(recovery);
        if (!attached && !strncmp(last_error, "sim_", 4)) return ESP_ERR_INVALID_STATE;
    }
    /* A temporary cell/area rejection can leave automatic mode idle. Request
       one fresh automatic selection after RF recovery; never force an operator,
       alter APN/bands or retry permanent SIM/subscription rejects in a loop. */
    if(!attached&&registration_cause_type==0&&registration_cause==15&&remaining_ms(deadline)>45000) {
        char reply[384];
        ESP_LOGW(TAG,"NETWORK_RECOVERY: retry automatic selection once after reject cause 15");
        esp_err_t selection=query_at("AT+COPS=0\r",reply,sizeof(reply),stage_deadline(deadline-20000000,30000));
        ESP_LOGI(TAG,"AUTO_SELECTION result=%s reply=%.250s",esp_err_to_name(selection),reply);
        /* Some firmware returns OK before registration, others finish late.
           Do not send another selection command when its response times out. */
        attached=wait_data_attachment(stage_deadline(deadline-18000000,25000));
    }
    /* A final passive retry gives slow registration a chance before long sleep. */
    if (!attached && remaining_ms(deadline) > 22000 &&
        !strcmp(last_error, "time_budget_exhausted") && !registration_denied)
        attached = wait_data_attachment(deadline-18000000);
    if (!attached) {
        if (!strcmp(last_error, "time_budget_exhausted")) last_error = registration_cause_type==0&&registration_cause==15?"network_no_suitable_cells":registration_denied?"network_registration_denied":
            registration_status==1||registration_status==5?"network_registered_not_attached":"network_not_attached";
        log_network_state_until(stage_deadline(deadline,3000));
        ESP_LOGE(TAG, "NETWORK_FAILED reason=%s", last_error);
        return ESP_ERR_TIMEOUT;
    }
    last_error = "none";
    return ESP_OK;
}

/* Maintenance check: require a live reply from the primary host. Neither
   an advancing modem clock nor a backup server can satisfy this check. */
esp_err_t camera_modem_check_http(void)
{
    if (!camera_modem_native_http()) {
        last_error = "probe_unsupported";
        return ESP_ERR_NOT_SUPPORTED;
    }
    time_t utc = 0;
    esp_err_t err = camera_modem_http_time(PRIMARY_TIME_HOST, "/", 20000, &utc);
    if (err != ESP_OK) {
        last_error = "probe_http_failed";
        return err;
    }
    return camera_clock_set_network_time(utc, PRIMARY_TIME_HOST, true);
}

// 先检查附着，再用 HTTP 校验模组时钟。备用时钟必须日期合理且持续前进。
esp_err_t camera_modem_sync_time(unsigned timeout_ms)
{
    if (!camera_modem_native_http()) return ESP_ERR_NOT_SUPPORTED;
    int64_t deadline = esp_timer_get_time()+(int64_t)timeout_ms*1000;
    if (timeout_ms < 10000) {
        char reply[256]; time_t ignored;
        last_error = "time_budget_exhausted";
        read_operator_clock(reply, sizeof(reply), &ignored, deadline);
        return ESP_ERR_TIMEOUT;
    }
    reset_registration();
    esp_err_t attachment = ensure_attachment(deadline, LINK_RECHECK);
    if (attachment != ESP_OK) return attachment;
    /* Re-query AFTER registration/recovery, not only during modem startup. */
    char clock_reply[256]; time_t operator_utc = 0;
    bool operator_valid = read_operator_clock(clock_reply, sizeof(clock_reply), &operator_utc, deadline);
    int64_t operator_tick = esp_timer_get_time();
    refresh_telemetry(stage_deadline(deadline, 1700));
    refresh_metadata(stage_deadline(deadline, 5000));
    const char *hosts[] = {PRIMARY_TIME_HOST, CONFIG_CAMERA_TIME_HTTP_BACKUP_HOST};
    for (unsigned i = 0; i < sizeof(hosts)/sizeof(hosts[0]); ++i) {
        if (!hosts[i][0] || remaining_ms(deadline) <= 2500) continue;
        /* Reserve the last seconds for a final real CCLK read and progression check. */
        unsigned budget = remaining_ms(deadline)-2500;
        if (budget > 8000) budget = 8000;
        time_t utc;
        ESP_LOGI(TAG, "TIME_CROSSCHECK host=%s budget_ms=%u", hosts[i], budget);
        esp_err_t err;
#ifdef CAMERA_TIME_FAIL_PRIMARY
        if (i == 0) err = ESP_FAIL; else
#endif
        err = camera_modem_http_time(hosts[i], "/", budget, &utc);
        if (err == ESP_OK && source_date_valid(utc, true)) {
            /* Adjust reference to when CCLK was sampled; do not mistake network
               request latency for a modem time-zone discrepancy. */
            time_t reference = utc-(esp_timer_get_time()-operator_tick)/1000000;
            camera_clock_mode_t resolved = clock_mode;
            if (camera_modem_clock_resolve(clock_reply, reference, &resolved)) {
                clock_mode = resolved;
                ESP_LOGI(TAG, "MODEM_CLOCK_VERIFIED model=%s fields=%s", firmware,
                         clock_mode == CAMERA_CLOCK_UTC_FIELDS ? "UTC" : "local+offset");
            } else {
                clock_mode = CAMERA_CLOCK_UNVERIFIED;
                ESP_LOGW(TAG, "MODEM_CLOCK_MISMATCH: using independent HTTP time; CCLK fallback disabled until verified");
            }
            return camera_clock_set_network_time(utc, hosts[i], true);
        }
        ESP_LOGW(TAG, "TIME_SOURCE_FAILED host=%s transport=%s date=%s", hosts[i], esp_err_to_name(err),
                 err == ESP_OK ? "stale_or_invalid" : "unavailable");
    }
    /* HTTP is preferred for freshness. If unavailable, require a known/verified
       interpretation, attached SIM, sane date and a clock that actually advances. */
    time_t current;
    bool current_valid = read_operator_clock(clock_reply, sizeof(clock_reply), &current, deadline);
    if (current_valid && remaining_ms(deadline) > 1200 &&
        (!operator_valid || esp_timer_get_time()-operator_tick < 1100000)) {
        operator_utc = current; operator_tick = esp_timer_get_time(); operator_valid = true;
        bounded_delay(deadline, 1100);
        current_valid = read_operator_clock(clock_reply, sizeof(clock_reply), &current, deadline);
    }
    int64_t elapsed = (esp_timer_get_time()-operator_tick)/1000000;
    int64_t advance = operator_valid && current_valid ? (int64_t)current-operator_utc : -1;
    if (operator_valid && current_valid && advance > 0 && advance >= elapsed-2 && advance <= elapsed+2) {
        return camera_clock_set_network_time(current, "operator-CCLK-advancing", false);
    }
    last_error = clock_mode == CAMERA_CLOCK_UNVERIFIED ? "clock_firmware_unverified_and_http_failed" :
                 current_valid ? "clock_not_advancing_or_inconsistent" : "clock_invalid_or_stale_and_http_failed";
    ESP_LOGE(TAG, "TIME_SYNC_FAILED reason=%s", last_error);
    return ESP_ERR_TIMEOUT;
}

static void log_network_state_until(int64_t deadline)
{
    if (!camera_modem_native_http()) return;
    const char *commands[] = {"AT+CEREG?\r", "AT+COPS?\r", "AT+CFUN?\r", "AT+CPIN?\r", "AT+CSQ\r", "AT+CGATT?\r", "AT+CESQ\r", "AT+CEER\r"};
    char reply[384];
    for (unsigned i = 0; i < sizeof(commands)/sizeof(commands[0]) && remaining_ms(deadline); ++i) {
        esp_err_t err = query_at(commands[i], reply, sizeof(reply), stage_deadline(deadline, 600));
        if (err == ESP_OK) camera_at_signal(reply, &modem_rssi);
        ESP_LOGW(TAG, "NETWORK_DIAGNOSTIC command=%s result=%s reply=%.250s", commands[i], esp_err_to_name(err), reply);
    }
}

void camera_modem_log_network_state(void)
{
    log_network_state_until(esp_timer_get_time()+3000000);
}

// 上电后探测型号，再选择原生 AT 或 USB 数据通道。失败路径释放串口并关闭电源。
static esp_err_t start_modem_once(esp_event_handler_t handler, bool retry, bool check)
{
    camera_modem_native_disable();
    reset_registration();
    firmware[0] = 0;
    last_error = "at_not_ready";
    /* Same board supply control as the vendor wrapper, before waiting for AT. */
    gpio_config_t power = {
        .pin_bit_mask = 1ULL << 45,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t init_err = gpio_config(&power);
    if (init_err != ESP_OK) { last_error = "modem_power_gpio_failed"; return init_err; }
    gpio_set_level(45, 0);
    unsigned off_ms = (retry || check) ? 5000 : 500;
    vTaskDelay(pdMS_TO_TICKS(off_ms));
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
    init_err = uart_driver_install(UART_NUM_1, 4096, 2048, 0, NULL, 0);
    if (init_err != ESP_OK) {
        last_error = "uart_install_failed"; gpio_set_level(45, 0); return init_err;
    }
    init_err = uart_param_config(UART_NUM_1, &uart);
    if (init_err == ESP_OK) init_err = uart_set_pin(UART_NUM_1, 48, 47, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (init_err != ESP_OK) {
        last_error = "uart_configuration_failed";
        uart_driver_delete(UART_NUM_1); gpio_set_level(45, 0); return init_err;
    }

    bool ready = false;
    int64_t deadline = esp_timer_get_time()+30000000;
    while (remaining_ms(deadline)) {
        char reply[384];
        if (query_at("AT+CGMR\r", reply, sizeof(reply), stage_deadline(deadline, 1000)) == ESP_OK &&
            camera_at_model(reply, firmware, sizeof(firmware))) { ready = true; break; }
        bounded_delay(deadline, 300);
    }
    if (!ready) {
        uart_driver_delete(UART_NUM_1); gpio_set_level(45, 0);
        ESP_LOGE(TAG, "MODEM_FAILED reason=%s; check supply and UART wiring", last_error);
        return ESP_ERR_TIMEOUT;
    }
    bool ml307 = strstr(firmware, "ML307") != NULL;
    bool native_ml = strstr(firmware, "ML307R") || strstr(firmware, "ML307C");
    bool ec800 = strstr(firmware, "EC800E") || strstr(firmware, "EG800");
    ESP_LOGI(TAG, "MODEM_DETECTED firmware=%s", firmware);
    if (retry && !native_ml) {
        last_error = "unexpected_modem_after_restart";
        uart_driver_delete(UART_NUM_1);
        gpio_set_level(45, 0);
        return ESP_ERR_INVALID_STATE;
    }
    if (native_ml || ec800) {
        if (ec800) camera_modem_quectel_enable(); else camera_modem_native_enable();
        clock_mode = camera_modem_clock_mode(firmware);
        char reply[256];
        query_at("ATE0\r", reply, sizeof(reply), esp_timer_get_time()+1000000);
        query_at("AT+CMEE=2\r", reply, sizeof(reply), esp_timer_get_time()+1000000);
        /* Ask for EPS reject causes where supported. Older firmware may only
           support mode 2; diagnostics are optional and never gate uploads. */
        esp_err_t reporting=query_at("AT+CEREG=3\r",reply,sizeof(reply),esp_timer_get_time()+1000000);
        if(reporting!=ESP_OK)
            reporting=query_at("AT+CEREG=2\r",reply,sizeof(reply),esp_timer_get_time()+1000000);
        ESP_LOGI(TAG,"REGISTRATION_REPORTING result=%s; CEREG query retains raw reject details",esp_err_to_name(reporting));
        if (!wait_sim_ready(esp_timer_get_time()+15000000)) {
            ESP_LOGE(TAG, "MODEM_FAILED reason=%s", last_error);
            uart_driver_delete(UART_NUM_1); gpio_set_level(45, 0);
            camera_modem_native_disable();
            return ESP_ERR_INVALID_STATE;
        }
        modem_rssi = 99;
        /* Essential identity before the upload task chooses its default ID.
           Optional SIM metadata is read after registration in the shared budget. */
        read_identifier(ec800 ? "AT+CGSN\r" : "AT+GSN=1\r", "+GSN:", 15, 15, true,
                        modem_imei, sizeof(modem_imei), esp_timer_get_time()+1600000);
#ifdef CAMERA_TIME_DIAGNOSTIC
        camera_clock_regression_checks();
        struct timeval unset_clock = {0};
        assert(settimeofday(&unset_clock, NULL) == 0);
        assert(camera_modem_sync_time(100) == ESP_ERR_TIMEOUT);
        assert(!camera_clock_valid(time(NULL)));
#endif
        ESP_LOGI(TAG, "MODEM_AT_READY firmware=%s clock_policy=%d; checking attachment before capture", firmware, clock_mode);
        if (check) {
            char imsi[20] = {0};
            read_identifier("AT+CIMI\r", "+CIMI:", 14, 15, true, imsi, sizeof(imsi),
                            esp_timer_get_time()+1600000);
            ESP_LOGI(TAG, "SIM_IDENTITY readable=%d", imsi[0] != 0);
        }
        /* Maintenance and unattended boots use the same ML307 recovery.
           After one power cycle allow a full passive registration window. */
        attachment_mode_t mode = retry ? ML_COLD_RETRY : native_ml ? ML_START : LINK_RECHECK;
        int64_t budget = retry ? 35000000 : 120000000;
        esp_err_t attachment = ensure_attachment(esp_timer_get_time()+budget, mode);
        if (attachment != ESP_OK) {
            uart_driver_delete(UART_NUM_1);
            gpio_set_level(45, 0);
            camera_modem_native_disable();
        }
        return attachment;
    }
    /* Read optional info before handing ownership to the USB-PPP library. */
    if (!wait_sim_ready(esp_timer_get_time()+15000000)) {
        uart_driver_delete(UART_NUM_1); gpio_set_level(45, 0);
        return ESP_ERR_INVALID_STATE;
    }
    refresh_metadata(esp_timer_get_time()+5000000);
    refresh_telemetry(esp_timer_get_time()+1700000);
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
    esp_err_t result = modem_board_init(&config);
    last_error = result == ESP_OK ? "none" : "ppp_initialization_failed";
    return result;
}

// 仅对允许恢复的 ML307 故障增加一次冷启动，锁卡或明确拒绝时停止。
static esp_err_t start_with_recovery(esp_event_handler_t handler, bool check)
{
    esp_err_t err = start_modem_once(handler, false, check);
    if (err == ESP_OK || (!strstr(firmware, "ML307C") && !strstr(firmware, "ML307R")))
        return err;
    if (strcmp(last_error, "sim_missing") && strcmp(last_error, "sim_not_ready_or_at_timeout") &&
        strcmp(last_error, "network_not_attached") &&
        strcmp(last_error, "network_registered_not_attached")) return err;

    /* The failed attempt released UART1 and switched GPIO45 low. */
    ESP_LOGW(TAG, "MODEM_POWER_CYCLE reason=%s off_ms=5000", last_error);
    return start_modem_once(handler, true, check);
}

esp_err_t camera_modem_start(esp_event_handler_t handler)
{
    return start_with_recovery(handler, false);
}

esp_err_t camera_modem_start_check(esp_event_handler_t handler)
{
    return start_with_recovery(handler, true);
}

/* A missing optional address query is inconclusive. A reported empty
   context, on the other hand, needs a radio restart before another POST. */
// 复查 SIM、附着、注册和地址，区分不支持查询与明确没有分配地址。
static bool upload_link_ready(int64_t deadline)
{
    char reply[384], value[160];
    if (!wait_sim_ready(stage_deadline(deadline, 2500)) ||
        !wait_data_attachment(deadline-3000000)) return false;
    query_at("AT+CEREG?\r", reply, sizeof(reply), stage_deadline(deadline, 800));
    if (registration_status != 1 && registration_status != 5) return false;
    if (query_at("AT+CSQ\r", reply, sizeof(reply), stage_deadline(deadline, 600)) == ESP_OK)
        camera_at_signal(reply, &modem_rssi);
    bool known = query_at("AT+CGPADDR=1\r", reply, sizeof(reply),
                          stage_deadline(deadline, 1500)) == ESP_OK &&
                 camera_at_field(reply, "+CGPADDR:", value, sizeof(value));
    bool assigned = false;
    if (known) {
        const char *ip = strchr(value, ',');
        if (ip) {
            ip++;
            ip += strspn(ip, " \"");
            assigned = *ip && *ip != ',' && strncmp(ip, "0.0.0.0", 7) && strncmp(ip, "::", 2);
        }
    }
    ESP_LOGI(TAG, "UPLOAD_LINK CSQ=%d registration=%d ip=%s", modem_rssi, registration_status,
             !known ? "unknown" : assigned ? "assigned" : "missing");
    return !known || assigned;
}

bool camera_modem_check_link(void)
{
    reset_registration();
    return upload_link_ready(esp_timer_get_time() + 6500000);
}

// 第一级短等复查，第二级按需恢复射频，第三级只重启模组。调用者持有同一个阶段计数。
esp_err_t camera_modem_recover_upload(unsigned *stage)
{
    if (!stage || !camera_modem_native_http() || camera_modem_is_quectel())
        return ESP_ERR_INVALID_STATE;
    /* The HTTP transport already issued CLOSE. Do not retry with an
       unattached modem or reset the ESP and lose the JPEG in PSRAM. */
    while (*stage < 3) {
        ++*stage;
        ESP_LOGW(TAG, "UPLOAD_RECOVERY stage=%u", *stage);
        last_error = "upload_link_unavailable";
        reset_registration();
        if (*stage <= 2) {
            /* The previous socket is closed by the transport. Let a short
               coverage loss clear before interrupting a healthy radio. */
            vTaskDelay(pdMS_TO_TICKS(2000));
            bool ready = upload_link_ready(esp_timer_get_time()+(*stage == 1 ? 7000000 : 12000000));
            if (!ready && *stage == 2 && registration_status != 2 && !registration_denied && strncmp(last_error, "sim_", 4))
                ready = recover_registration(esp_timer_get_time()+35000000) &&
                        upload_link_ready(esp_timer_get_time()+7000000);
            if (ready) {
                last_error = "none";
                return ESP_OK;
            }
        } else {
            ESP_LOGW(TAG, "MODEM_POWER_CYCLE reason=upload_transport off_ms=5000");
            if (uart_driver_delete(UART_NUM_1) != ESP_OK) return ESP_FAIL;
            /* Reinstall UART1 and re-probe once, without nested retries. */
            esp_err_t err = start_modem_once(NULL, true, false);
            if (err != ESP_OK) return err;
            return camera_modem_check_link() ? ESP_OK : ESP_ERR_INVALID_STATE;
        }
        if (registration_denied || !strcmp(last_error, "sim_pin_required") ||
            !strcmp(last_error, "sim_puk_required")) return ESP_ERR_INVALID_STATE;
    }
    return ESP_ERR_TIMEOUT;
}

void camera_modem_refresh_ppp_signal(void)
{
    /* The vendor library owns PPP/USB command transport. Never access its UART concurrently. */
    int signal = 99, ber = 99;
    modem_rssi = modem_board_get_signal_quality(&signal, &ber) == ESP_OK &&
                 (signal == 99 || (signal >= 0 && signal <= 31)) ? signal : 99;
}
