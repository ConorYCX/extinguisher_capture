/* 每次唤醒只执行一轮业务。
 * 先建立网络、同步时钟，再给相机供电。
 * 图片和配置回执共用表单发送代码，但只有图片请求参与分级重传。 */
#include "clock_host.h"
#include "wake_budget.h"
#include "demo.h"
#include "modem_start.h"
#include "modem_http.h"
#include "remote_config.h"
#include "wifi.h"
#include "reply_auth.h"
#include "nvs.h"
#include "esp_rom_uart.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "mbedtls/base64.h"
#include <string.h>

#define TAG "demo"

static const camera_network_config_t camera_network_config = {
    .wifi_enabled = CAMERA_WIFI_ENABLE,
#if CAMERA_WIFI_ENABLE
    .wifi_ssid = CAMERA_WIFI_SSID,
    .wifi_password = CAMERA_WIFI_PASSWORD,
#else
    // 仅用 4G 时，固件镜像里也不保留本机无线凭据。
    .wifi_ssid = "",
    .wifi_password = "",
#endif
    .wifi_timeout_ms = CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS * 1000U,
};


// 留空时使用 IMEI 或 MAC。重新烧录同时恢复设备号和服务器地址。
_Static_assert(sizeof(CAMERA_UPLOAD_CLIENT_ID) <= 65, "Default client ID must not exceed 64 characters");

float modem_vbat_value;
static uint64_t sleep_time_ok = 60, sleep_time_err = 30;
static RTC_DATA_ATTR unsigned network_failures;

// 仅接受 1 至 10080 分钟的已保存值，缺失或越界时沿用默认值。
static void load_intervals(void)
{
    nvs_handle_t handle;
    if (nvs_open("storage", NVS_READONLY, &handle) != ESP_OK) return;
    int32_t value;
    if (nvs_get_i32(handle, "sleep_time_ok", &value) == ESP_OK && value > 0 && value <= 10080)
        sleep_time_ok = value;
    if (nvs_get_i32(handle, "sleep_time_err", &value) == ESP_OK && value > 0 && value <= 10080)
        sleep_time_err = value;
    nvs_close(handle);
}

// 源码设备号为空时使用模组 IMEI，无法读取再用芯片 MAC。远程改名不会改写硬件标识。
static esp_err_t load_identity(void)
{
    const char *id = CAMERA_UPLOAD_CLIENT_ID;
    char mac[13];
    if (!*id) {
        id = modem_imei;
        if (!*id) {
            uint8_t m[6];
            if (esp_efuse_mac_get_default(m) != ESP_OK) return ESP_FAIL;
            snprintf(mac, sizeof(mac), "%02X%02X%02X%02X%02X%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
            id = mac;
        }
    }
    return camera_remote_config_init(id, CAMERA_DEFAULT_SERVER);
}

// 最多初始化三次。选图完成后释放驱动并切断相机电源，重试上传时无需重新采集。
static camera_fb_t *capture(void)
{
    camera_config_t config = {
        .xclk_freq_hz = 8000000, .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_QXGA, .jpeg_quality = 5,
        .fb_count = 2, .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };
    camera_fb_t *fb = NULL;
    gpio_set_level(GPIO_NUM_0, 0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt) vTaskDelay(pdMS_TO_TICKS(500));
        err = gy_camera_init(&config);
        if (err == ESP_OK) break;
    }
    if (err == ESP_OK) {
        sensor_t *sensor = esp_camera_sensor_get();
        if (sensor && sensor->id.PID == 0x3660) {
            sensor->set_vflip(sensor, 0);
            sensor->set_hmirror(sensor, 1);
        }
        err = camera_image_capture(&fb);
        // camera_image_capture owns a PSRAM copy, independent of driver buffers.
        esp_camera_deinit();
    }
    gpio_set_level(GPIO_NUM_0, 1);
    if (err != ESP_OK || !fb || fb->format != PIXFORMAT_JPEG || !fb->len) {
        ESP_LOGE(TAG, "Capture failed: %s", esp_err_to_name(err));
        camera_image_release(fb);
        return NULL;
    }
    ESP_LOGI(TAG, "image size: %zu bytes;width:%d;height:%d", fb->len, fb->width, fb->height);
    return fb;
}

typedef struct { const char *key, *value; } field_t;

// 先构造完整的 multipart 请求，再交给网络层。fb 为空表示配置确认，此时不附加图片或启动图片重试。
static esp_err_t post(char *body, size_t capacity, const field_t *fields, size_t count,
                      const camera_fb_t *fb, const char *url, camera_upload_response_t *response,
                      int *status, unsigned *stage)
{
    *status = 0;
    memset(response, 0, sizeof(*response));
    if (wake_remaining_ms(6000) < 6000) return ESP_ERR_TIMEOUT;
    esp_http_client_config_t config = {
        .url = url, .method = HTTP_METHOD_POST, .event_handler = camera_upload_http_event,
        .user_data = response, .timeout_ms = wake_remaining_ms(fb ? 60000 : 30000), .buffer_size_tx = 1460*4,
    };
#ifdef ESP_PLATFORM
    config.disable_auto_redirect = true;
    char nonce[33];
    const char *key = CAMERA_REPLY_KEY;
    if (*key && (strlen(key)!=64 || strspn(key,"0123456789abcdef")!=64)) return ESP_ERR_INVALID_ARG;
#endif
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t err = gy_http_post_form_data_start(client, body, capacity, 0);
    for (size_t i = 0; i < count && err == ESP_OK; ++i) {
        err = gy_http_post_form_data_body(client, (char *)fields[i].key, NULL, NULL,
                    (char *)fields[i].value, strlen(fields[i].value), 0);
    }
#ifdef ESP_PLATFORM
    if (err == ESP_OK && *key) {
        reply_nonce(nonce);
        err = gy_http_post_form_data_body(client, "reply_nonce", NULL, NULL, nonce, 32, 0);
    }
#endif
    if (fb && err == ESP_OK)
        err = gy_http_post_form_data_body(client, "files", "files", "image/jpg", (char *)fb->buf, fb->len, 0);
    if (err == ESP_OK) err = gy_http_post_form_data_stop(client, 0);
    if (err == ESP_OK) err = camera_network_perform(client, url, response, status, stage);
#ifdef ESP_PLATFORM
    if (err == ESP_OK && *key && !verify_reply(response, key, nonce, *status, fb != NULL)) {
        ESP_LOGE(TAG, "REPLY_AUTH_FAILED HTTP=%d", *status);
        err = ESP_ERR_INVALID_STATE;
    }
#endif
    esp_http_client_cleanup(client);
    return err;
}

// 回执发往原上传目录，携带新设备号和新地址。未收到匹配令牌时保留待确认记录。
static void send_receipt(char *body, size_t capacity, camera_upload_response_t *response)
{
    const field_t fields[] = {
        {"command_id", camera_remote_command_id()}, {"client_id", camera_remote_client_id()},
        {"server_url", camera_remote_server_url()},
    };
    int status;
    esp_err_t err = post(body, capacity, fields, sizeof(fields)/sizeof(*fields), NULL,
                         camera_remote_ack_url(), response, &status, NULL);
    bool accepted = err == ESP_OK && !response->overflow && camera_remote_accept_ack(response->data, status);
    ESP_LOGI(TAG, "REMOTE_CONFIG_RECEIPT: HTTP=%d %s", status,
             accepted ? "confirmed" : camera_remote_pending_ack() ? "pending" : "obsolete");
}

// 保留请求发出时的设备号和地址快照，避免回包应用新配置后改变本次校验依据。
static bool upload(const camera_fb_t *fb, char *stamp, unsigned stage, const char *old_command)
{
    if (fb->len > INT32_MAX - 4096) return false;
    size_t capacity = fb->len + 4096;
    char *body = heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    camera_upload_response_t *response = malloc(sizeof(*response));
    bool accepted = false;
    if (!body || !response) {
        ESP_LOGE(TAG, "Insufficient upload memory");
        goto done;
    }
    // Copy the request identity: accepting a command changes the active NVS state.
    char id[CAMERA_REMOTE_ID_SIZE], url[CAMERA_REMOTE_URL_SIZE];
    strcpy(id, camera_remote_client_id());
    strcpy(url, camera_remote_server_url());
    char ok[24], fail[24], battery[20], signal[16];
    snprintf(ok, sizeof(ok), "%llu", sleep_time_ok);
    snprintf(fail, sizeof(fail), "%llu", sleep_time_err);
    snprintf(battery, sizeof(battery), "%.2f", modem_vbat_value);
    snprintf(signal, sizeof(signal), "%d", modem_rssi);
    const field_t fields[] = {
        {"firmware_version", esp_ota_get_app_description()->version},
        {"client_id", id}, {"config_protocol", "1"}, {"sleep_time_ok", ok}, {"sleep_time_err", fail},
        // POST 的 imei 是模组硬件号。旧 PHP 回包里的 imei 仍然是 client_id。
        {"imei", modem_imei}, {"iccid", modem_iccid}, {"sn", modem_sn}, {"imsi", modem_imsi},
        {"time", stamp}, {"vbat", battery}, {"rssi", signal},
    };
    ESP_LOGI(TAG, "IMAGE_FIELDS client_id=%s imei_len=%u iccid_len=%u", id,
             (unsigned)strlen(modem_imei), (unsigned)strlen(modem_iccid));
    int status;
    esp_err_t err = post(body, capacity, fields, sizeof(fields)/sizeof(*fields), fb, url, response, &status, &stage);
    if (!status && err != ESP_OK && camera_network_is_wifi() && camera_network_fallback() == ESP_OK &&
        wake_remaining_ms(6000) >= 6000 && camera_network_upload_time(stamp, 32, wake_remaining_ms(90000)) == ESP_OK)
        err = post(body, capacity, fields, sizeof(fields)/sizeof(*fields), fb, url, response, &status, &stage);
    accepted = err == ESP_OK && camera_upload_accept(response, status, id, url, &sleep_time_ok, &sleep_time_err);
    if (accepted) {
        ESP_LOGI(TAG, "Image upload accepted, HTTP %d", status);
        if (wake_remaining_ms(30000) >= 30000 && camera_remote_pending_ack() && strcmp(old_command, camera_remote_command_id()))
            send_receipt(body, capacity, response);
    } else ESP_LOGE(TAG, "Upload attempt failed: %s, HTTP %d", esp_err_to_name(err), status);
done:
    free(response);
    free(body);
    return accepted;
}

// 上轮配置回执优先补发。授时和拍摄后的链路检查共用恢复次数，失败后释放照片。
static bool run_cycle(void)
{
    esp_err_t err = load_identity();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot load configuration: %s", esp_err_to_name(err));
        return false;
    }
    // Retry a saved ACK even if this wake later fails to sync time or capture.
    char old_command[CAMERA_REMOTE_COMMAND_SIZE] = "";
    if (camera_remote_pending_ack()) {
        camera_upload_response_t *response = malloc(sizeof(*response));
        char *body = malloc(2048);
        if (response && body) {
            strcpy(old_command, camera_remote_command_id());
            send_receipt(body, 2048, response);
        }
        free(body);
        free(response);
    }
    char stamp[32];
    unsigned stage = 0;
    err = camera_network_upload_time(stamp, sizeof(stamp), wake_remaining_ms(120000));
    while (err != ESP_OK && wake_remaining_ms(60000) >= 60000 && camera_modem_native_http() && !camera_modem_is_quectel() && stage < 3 &&
           !strncmp(camera_modem_last_error(), "network_", 8) &&
           strcmp(camera_modem_last_error(), "network_registration_denied") &&
           strcmp(camera_modem_last_error(), "network_no_suitable_cells")) {
        if (camera_modem_recover_upload(&stage) != ESP_OK) break;
        err = camera_network_upload_time(stamp, sizeof(stamp), wake_remaining_ms(45000));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Real time unavailable: %s reason=%s", esp_err_to_name(err), camera_network_last_error());
        return false;
    }
    if (wake_remaining_ms(30000) < 30000) return false;
    ESP_LOGI(TAG, "Upload time verified: %s", stamp);
    camera_fb_t *fb = capture();
    if (!fb) return false;
    bool ready = !camera_modem_native_http() || camera_modem_is_quectel() ||
                 camera_modem_check_link() || camera_modem_recover_upload(&stage) == ESP_OK;
    if (!ready) ESP_LOGE(TAG, "UPLOAD_PREFLIGHT_FAILED stage=%u", stage);
    bool success = ready && upload(fb, stamp, stage, old_command);
    camera_image_release(fb);
    return success;
}

static void esp_event_handler_4g(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == MODEM_BOARD_EVENT) ESP_LOGI(TAG, "Modem event %ld", (long)id);
}

/* UART0 is the PC console. Only accept this fixed request at a fresh
   boot. Sleep wakeups never incur a wait or enter maintenance mode. */
typedef enum { NORMAL_BOOT, CHECK_4G, CHECK_PHOTO } boot_mode_t;

// 仅在非深睡启动时短暂监听控制台。外部和定时唤醒直接执行业务，避免额外等待。
static boot_mode_t maintenance_request(void)
{
    char request[16];
    size_t matched = 0;
    if (esp_reset_reason() == ESP_RST_DEEPSLEEP) return NORMAL_BOOT;
    ESP_LOGI(TAG, "CELLULAR_CHECK_READY photo=1");
    int64_t deadline = esp_timer_get_time() + 3000000;
    while (esp_timer_get_time() < deadline) {
        uint8_t c;
        if (esp_rom_uart_rx_one_char(&c) != 0) {
            vTaskDelay(1);
            continue;
        }
        if (c == '\n') {
            if (matched == 8 && !memcmp(request, "4G-CHECK", 8)) return CHECK_4G;
            if (matched == 8 && !memcmp(request, "4G-PHOTO", 8)) return CHECK_PHOTO;
            matched = 0;
        } else if (matched < sizeof(request)) request[matched++] = c;
    }
    return NORMAL_BOOT;
}

/* Local-only preview of the actual selected JPEG. No network or SD access. */
// 通过 USB 串口分块传回选中的 JPEG，只供本机查看，不建立上传连接。
static void preview_photo(void)
{
    int64_t start = esp_timer_get_time();
    camera_fb_t *fb = capture();
    if (!fb) goto done;
    printf("PHOTO_BEGIN bytes=%u capture_ms=%u\n", (unsigned)fb->len,
           (unsigned)((esp_timer_get_time()-start)/1000));
    for (size_t i=0; i<fb->len; i+=384) {
        unsigned char line[513];
        size_t written, n = fb->len-i;
        if (mbedtls_base64_encode(line, sizeof(line), &written, fb->buf+i, n>384?384:n)) goto done;
        printf("JPEG:%.*s\n", (int)written, (char *)line);
        /* Give the idle task time during the long UART console transfer. */
        if ((i/384)%8 == 7) vTaskDelay(1);
    }
    printf("PHOTO_END\n");
done:
    camera_image_release(fb);
    camera_sleep(sleep_time_ok);
}

// 分派正常、联网检查和照片预览三种模式。连续入网失败时增加休眠下限，成功后清零。
void demo_test(void)
{
    load_intervals();
    boot_mode_t mode = maintenance_request();
    if (mode == CHECK_PHOTO) {
        preview_photo();
        return;
    }
    bool check = mode == CHECK_4G;
    esp_err_t network_err;
    if (check) {
        ESP_LOGI(TAG, "CELLULAR_CHECK_BEGIN");
        ESP_LOGI(TAG, "NETWORK_SELECT: 4G (maintenance)");
        network_err = camera_modem_start_check(esp_event_handler_4g);
    } else {
        network_err = camera_network_start(esp_event_handler_4g, &camera_network_config);
    }
    if (network_err != ESP_OK) {
        ESP_LOGE(TAG, "No network available: %s reason=%s", esp_err_to_name(network_err), camera_modem_last_error());
        if (check) ESP_LOGE(TAG, "CELLULAR_CHECK_FAILED reason=%s", camera_modem_last_error());
        uint64_t minutes = sleep_time_err;
        if (!check) {
            uint64_t minimum = 1ULL << network_failures;
            if (minutes < minimum) minutes = minimum;
            if (network_failures < 3) ++network_failures;
        }
        camera_sleep(minutes);
        return;
    }
    network_failures = 0;
    if (check) {
        camera_modem_log_network_state();
        esp_err_t probe = camera_modem_check_http();
        const char *reason = camera_modem_last_error();
        if (probe == ESP_OK && !camera_modem_is_quectel()) {
            char host[96];
            reason = "probe_config_failed";
            probe = camera_remote_probe_host(CAMERA_DEFAULT_SERVER, host, sizeof(host));
            if (probe == ESP_OK) {
                unsigned stage = 0;
                reason = "probe_upload_failed";
                do {
                    probe = camera_modem_probe_upload(host);
                } while (probe != ESP_OK && stage < 3 && camera_modem_recover_upload(&stage) == ESP_OK);
            }
        }
        if (probe == ESP_OK) {
            ESP_LOGI(TAG, "CELLULAR_CHECK_PASS host=%s", PRIMARY_TIME_HOST);
        } else {
            ESP_LOGE(TAG, "CELLULAR_CHECK_FAILED reason=%s", reason);
        }
        camera_sleep(probe == ESP_OK ? sleep_time_ok : sleep_time_err);
        return;
    }
    bool success = run_cycle();
    camera_sleep(success ? sleep_time_ok : sleep_time_err);
}
