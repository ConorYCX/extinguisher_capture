#pragma once
// 非空的 menuconfig 设置优先，否则使用未跟踪的本机授时地址。
#ifdef ESP_PLATFORM
#include "device_local.h"
#define PRIMARY_TIME_HOST (CONFIG_CAMERA_TIME_HTTP_HOST[0] ? CONFIG_CAMERA_TIME_HTTP_HOST : CAMERA_TIME_HOST)
#else
#define PRIMARY_TIME_HOST CONFIG_CAMERA_TIME_HTTP_HOST
#endif
