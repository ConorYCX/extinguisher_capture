/* 接口约定：每次唤醒只执行一轮业务。
 * 先建立网络、同步时钟，再给相机供电。
 * 图片和配置回执共用表单发送代码，但只有图片请求参与分级重传。 */
#pragma once
#include "audio_camera.h"
#include "camera_network.h"
#include "camera_image.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void demo_test(void);
void camera_sleep(uint64_t minutes);
