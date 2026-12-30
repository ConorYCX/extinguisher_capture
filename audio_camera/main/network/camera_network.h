/* 接口约定：网络选择与传输分发。
 * WiFi 开关来自 wifi.h，关闭时直接选择蜂窝网络。
 * 原生模组通过 UART 发送 HTTP，PPP 和 WiFi 使用系统网络栈。 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_event.h"
#include "esp_http_client.h"
#include "upload_response.h"

/* Settings are declared in wifi.h and passed by demo.c. */
typedef struct {
    bool wifi_enabled;
    const char *wifi_ssid;
    const char *wifi_password;
    unsigned wifi_timeout_ms;
} camera_network_config_t;
esp_err_t camera_network_start(esp_event_handler_t modem_handler,
                               const camera_network_config_t *config);
esp_err_t camera_network_upload_time(char *buffer, size_t capacity, unsigned timeout_ms);
esp_err_t camera_network_perform(esp_http_client_handle_t client, const char *url,
                                camera_upload_response_t *response, int *status, unsigned *image_stage);
/* One-way Wi-Fi -> 4G fallback per wake cycle. Call after HTTP client cleanup. */
esp_err_t camera_network_fallback(void);
bool camera_network_is_wifi(void);
void camera_network_stop(void);

const char *camera_network_last_error(void);
