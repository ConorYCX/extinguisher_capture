#pragma once
#include "esp_err.h"
#include "esp_camera.h"

/* Owned snapshot; release with camera_image_release, not esp_camera_fb_return. */
esp_err_t camera_image_capture(camera_fb_t **output);
void camera_image_release(camera_fb_t *frame);
void camera_image_light_off(void);
