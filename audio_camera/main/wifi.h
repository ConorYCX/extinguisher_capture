#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* 用户网络设置：修改后重新编译并烧录。wifi.h是Wi-Fi唯一配置入口。 */
#define CAMERA_WIFI_ENABLE 0  // 1：Wi-Fi优先，失败转4G；0：跳过Wi-Fi，直接4G
#define CAMERA_WIFI_SSID ""
#define CAMERA_WIFI_PASSWORD ""
#define CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS 20

#if CAMERA_WIFI_ENABLE != 0 && CAMERA_WIFI_ENABLE != 1
#error "CAMERA_WIFI_ENABLE must be 0 or 1"
#endif
#if CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS < 5 || CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS > 60
#error "CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS must be between 5 and 60"
#endif


esp_err_t camera_wifi_connect(const char *ssid, const char *password, unsigned timeout_ms);
bool camera_wifi_connected(void);
void camera_wifi_stop(void);
