/* 接口约定：可选的无线局域网客户端。
 * 仅在显式开启时连接，获得 IP 后才视为就绪。
 * 退出时先禁止重连，避免切换蜂窝网络后后台继续扫描。 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

// 离线测试不读取真实网络配置。
#ifdef ESP_PLATFORM
#include "device_local.h"
#else
#include "device_local.example.h"
#endif

#if CAMERA_WIFI_ENABLE != 0 && CAMERA_WIFI_ENABLE != 1
#error "CAMERA_WIFI_ENABLE must be 0 or 1"
#endif
#if CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS < 5 || CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS > 60
#error "CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS must be between 5 and 60"
#endif


esp_err_t camera_wifi_connect(const char *ssid, const char *password, unsigned timeout_ms);
bool camera_wifi_connected(void);
void camera_wifi_stop(void);
