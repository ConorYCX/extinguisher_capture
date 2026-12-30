/* 接口约定：压力表选图。
 * 驱动帧只在采集阶段有效，最佳候选另存到 PSRAM。
 * 调用者取得的是独立副本，传输结束后必须调用 camera_image_release。 */
#pragma once
#include "esp_err.h"
#include "esp_camera.h"

/* Owned snapshot; release with camera_image_release, not esp_camera_fb_return. */
esp_err_t camera_image_capture(camera_fb_t **output);
void camera_image_release(camera_fb_t *frame);
void camera_image_light_off(void);
