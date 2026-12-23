#pragma once
void camera_test_log(const char *tag, const char *format, ...);
#define ESP_LOGI(tag, ...) camera_test_log(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) camera_test_log(tag, __VA_ARGS__)
#define ESP_LOGE(tag, ...) camera_test_log(tag, __VA_ARGS__)
