/* 可选的无线局域网客户端。
 * 仅在显式开启时连接，获得 IP 后才视为就绪。
 * 退出时先禁止重连，避免切换蜂窝网络后后台继续扫描。 */
#include "wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi_default.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "sdkconfig.h"
#include <string.h>

static const char *TAG = "camera_wifi";
static EventGroupHandle_t events;
static esp_netif_t *station;
static esp_event_handler_instance_t wifi_handler, ip_handler;
static bool initialized, running, wifi_handler_registered, ip_handler_registered;
#define WIFI_HAS_IP BIT0

// 回调只更新连接状态。退出连接过程后忽略迟到事件，防止意外重连。
static void handle_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (!running) return;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(events, WIFI_HAS_IP);
        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected: reason=%u; reconnect within current network budget", event->reason);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        /* Read event data inside the callback; never retain its temporary pointer. */
        ESP_LOGI(TAG, "WIFI_IP_READY: " IPSTR, IP2STR(&event->ip_info.ip));
        /* IDF's default STA handlers select the route; cellular is still off. */
        xEventGroupSetBits(events, WIFI_HAS_IP);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        xEventGroupClearBits(events, WIFI_HAS_IP);
    }
}

bool camera_wifi_connected(void)
{
    return running && events && (xEventGroupGetBits(events) & WIFI_HAS_IP);
}

// 先关闭自动重连，再释放已初始化的网络资源。
void camera_wifi_stop(void)
{
    /* Disable reconnection before stopping so 4G never races a late reconnect. */
    running = false;
    if (events) xEventGroupClearBits(events, WIFI_HAS_IP);
    if (initialized) {
        esp_wifi_disconnect();
        esp_wifi_stop();
    }
    if (wifi_handler_registered) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler);
        wifi_handler_registered = false;
    }
    if (ip_handler_registered) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_handler);
        ip_handler_registered = false;
    }
    if (initialized) { esp_wifi_deinit(); initialized = false; }
    if (station) { esp_netif_destroy_default_wifi(station); station = NULL; }
    /* The small event group survives until deep sleep, avoiding a queued callback
       ever observing a deleted synchronization object during fallback. */
}

// 校验凭据长度，在规定时间内等待获取 IP，失败后统一清理。
esp_err_t camera_wifi_connect(const char *ssid, const char *password, unsigned timeout_ms)
{
    if (!ssid || !password || !timeout_ms) return ESP_ERR_INVALID_ARG;
#ifdef CAMERA_NETWORK_TEST_NO_AP
    ssid = "camera_network_test_absent_AP";
#endif
    if (!ssid[0]) { ESP_LOGW(TAG, "Wi-Fi SSID empty; use 4G"); return ESP_ERR_INVALID_ARG; }
    size_t ssid_len = strlen(ssid), password_len = strlen(password);
    if (ssid_len > 32 || password_len > 63 || (password_len && password_len < 8))
        return ESP_ERR_INVALID_ARG;
    if (!events) events = xEventGroupCreate();
    if (!events) return ESP_ERR_NO_MEM;
    xEventGroupClearBits(events, WIFI_HAS_IP);
    station = esp_netif_create_default_wifi_sta();
    if (!station) return ESP_ERR_NO_MEM;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) goto failed;
    initialized = true;
    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, handle_event, NULL, &wifi_handler);
    if (err != ESP_OK) goto failed;
    wifi_handler_registered = true;
    err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, handle_event, NULL, &ip_handler);
    if (err != ESP_OK) goto failed;
    ip_handler_registered = true;
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, ssid, ssid_len);
    memcpy(config.sta.password, password, password_len);
    config.sta.threshold.authmode = password_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;
    config.sta.pmf_cfg.required = false;
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (err != ESP_OK) goto failed;
    running = true;
    ESP_LOGI(TAG, "Connecting to Wi-Fi (2.4 GHz required), budget=%u ms", timeout_ms);
    err = esp_wifi_start();
    if (err != ESP_OK) goto failed;
    esp_wifi_set_ps(WIFI_PS_NONE);
    EventBits_t bits = xEventGroupWaitBits(events, WIFI_HAS_IP, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if (bits & WIFI_HAS_IP) return ESP_OK;
    err = ESP_ERR_TIMEOUT;
failed:
    ESP_LOGW(TAG, "Wi-Fi unavailable: %s", esp_err_to_name(err));
    camera_wifi_stop();
    return err;
}
