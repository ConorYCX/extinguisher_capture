#pragma once
// 复制为 device_local.h 并填写本机参数。空设备号自动选择 IMEI 或 MAC。
#define CAMERA_WIFI_ENABLE 0  // 1：Wi-Fi优先，失败转4G；0：跳过Wi-Fi，直接4G
#define CAMERA_WIFI_SSID ""
#define CAMERA_WIFI_PASSWORD ""
#define CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS 20

#define CAMERA_UPLOAD_CLIENT_ID ""
#define CAMERA_DEFAULT_SERVER "http://example.invalid/audio_camera2.php"
#define CAMERA_TIME_HOST "example.invalid"
// 留空兼容旧服务器。开启前先在 PHP-FPM 设置相同的 64 位小写十六进制字符串。
#define CAMERA_REPLY_KEY ""
