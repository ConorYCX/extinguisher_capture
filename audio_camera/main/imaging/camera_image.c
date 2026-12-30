/* 压力表选图。
 * 驱动帧只在采集阶段有效，最佳候选另存到 PSRAM。
 * 调用者取得的是独立副本，传输结束后必须调用 camera_image_release。 */
#include "camera_image.h"
#include "dial_score.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "esp_jpg_decode.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
#include "img_converters.h"
#include "mbedtls/base64.h"
#include <stdio.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <math.h>

static const char *TAG = "camera_image";
static bool light_initialized;
/* Sensor line units, not milliseconds; tied to the configured camera timing. */
#define MAX_EXPOSURE_LINES 320
#define MAX_GAIN_RAW 256

// 按需启用独立 PWM 通道，避免影响相机时钟。环境光足够时不启动补光定时器。
static esp_err_t light_set(unsigned percent)
{
    if (!light_initialized && !percent) return ESP_OK;
    if (!light_initialized) {
        /* Separate timer/channel from camera XCLK; fast PWM reduces banding. */
        ledc_timer_config_t timer = {
            .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
            .timer_num = LEDC_TIMER_3, .freq_hz = 20000, .clk_cfg = LEDC_AUTO_CLK,
        };
        esp_err_t err = ledc_timer_config(&timer);
        if (err != ESP_OK) return err;
        ledc_channel_config_t channel = {
            .gpio_num = 46, .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = LEDC_CHANNEL_7, .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = LEDC_TIMER_3, .duty = 0, .hpoint = 0,
        };
        err = ledc_channel_config(&channel);
        if (err != ESP_OK) return err;
        light_initialized = true;
    }
    esp_err_t err = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7, percent*1024/100);
    if (err == ESP_OK) err = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7);
    return err;
}

void camera_image_light_off(void)
{
    if (light_initialized) ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7, 0);
}

typedef struct {
    const camera_fb_t *frame;
    dial_meter_t dial;
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
    uint8_t *preview;
#endif
} meter_t;

static size_t jpeg_read(void *arg, size_t index, uint8_t *buf, size_t length)
{
    meter_t *meter = arg;
    if (index >= meter->frame->len) return 0;
    if (length > meter->frame->len-index) length = meter->frame->len-index;
    if (buf) memcpy(buf, meter->frame->buf+index, length);
    return length;
}

static bool jpeg_meter(void *arg, uint16_t x, uint16_t y, uint16_t w,
                       uint16_t h, uint8_t *rgb)
{
    meter_t *meter = arg;
    if (!rgb) {
        if (x == 0 && y == 0) {
            meter->dial.width = w; meter->dial.height = h;
            meter->dial.gray = heap_caps_calloc(w*h, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
            meter->preview = heap_caps_calloc(w*h, 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
        }
        return true;
    }
    for (unsigned row = 0; row < h; ++row) {
        for (unsigned col = 0; col < w; ++col, rgb += 3) {
            unsigned px = x+col, py = y+row;
            if (meter->dial.gray) dial_pixel(&meter->dial, px, py, rgb);
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
            if (meter->preview) {
                uint8_t *pixel = meter->preview + (py*meter->dial.width+px)*3;
                pixel[0] = rgb[2]; pixel[1] = rgb[1]; pixel[2] = rgb[0];
            }
#endif
        }
    }
    return true;
}

#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
static void dump_sample(meter_t *meter, unsigned light, int ae)
{
    uint8_t *jpg = NULL;
    size_t length = 0;
    if (meter->preview && fmt2jpg(meter->preview, meter->dial.width*meter->dial.height*3,
        meter->dial.width, meter->dial.height, PIXFORMAT_RGB888, 80, &jpg, &length)) {
        char *encoded = malloc(4*((length+2)/3)+1);
        size_t used = 0;
        if (encoded && !mbedtls_base64_encode((unsigned char *)encoded,
            4*((length+2)/3)+1, &used, jpg, length)) {
            printf("\nSAMPLE_BEGIN light=%u AE=%d bytes=%u\n", light, ae, (unsigned)length);
            for (size_t i = 0; i < used; i += 512) {
                unsigned chunk = used-i > 512 ? 512 : used-i;
                printf("SAMPLE_DATA:%.*s\n", (int)chunk, encoded+i);
            }
            printf("SAMPLE_END\n");
        }
        free(encoded);
    }
    free(jpg);
    free(meter->preview);
}
#endif

// 缩小解码 JPEG 并累积亮度、反光和细节统计，评分后释放临时灰度图。
static esp_err_t measure(const camera_fb_t *frame, image_quality_t *quality, unsigned light, int ae)
{
    if (frame->format != PIXFORMAT_JPEG) return ESP_ERR_NOT_SUPPORTED;
    meter_t meter = {.frame = frame};
    /* Stream 1/8-scale RGB blocks into statistics; never allocate full RGB. */
    esp_err_t err = esp_jpg_decode(frame->len, JPG_SCALE_8X, jpeg_read, jpeg_meter, &meter);
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
    if (err == ESP_OK) dump_sample(&meter, light, ae);
    else free(meter.preview);
#endif
    if (err == ESP_OK && !dial_score(&meter.dial, quality, light)) err = ESP_FAIL;
    free(meter.dial.gray);
    return err;
}

// 丢弃曝光尚未稳定的帧，限制坏帧重试次数并及时归还驱动缓冲区。
static camera_fb_t *next_frame(int64_t deadline)
{
    int64_t ms = (deadline - esp_timer_get_time()) / 1000;
    if (ms < portTICK_PERIOD_MS) return NULL;
    return esp_camera_fb_get_timeout(ms > 10000 ? 10000 : (unsigned)ms);
}

static esp_err_t warmup(unsigned frames, int64_t deadline)
{
    unsigned good = 0;
    for (unsigned attempt = 0; attempt < frames+3 && good < frames; ++attempt) {
        camera_fb_t *frame = next_frame(deadline);
        if (esp_timer_get_time() >= deadline) {
            if (frame) esp_camera_fb_return(frame);
            return ESP_ERR_TIMEOUT;
        }
        if (frame) { esp_camera_fb_return(frame); ++good; }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return good == frames ? ESP_OK : ESP_FAIL;
}

// 扩容成功后复制 JPEG，覆盖旧候选。扩容失败时保留原有可用副本。
static esp_err_t save_frame(camera_fb_t **saved, const camera_fb_t *frame)
{
    if (!*saved) {
        *saved = calloc(1, sizeof(camera_fb_t));
        if (!*saved) return ESP_ERR_NO_MEM;
    }
    uint8_t *copy = heap_caps_realloc((*saved)->buf, frame->len,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return ESP_ERR_NO_MEM;
    memcpy(copy, frame->buf, frame->len);
    **saved = *frame;
    (*saved)->buf = copy;
    return ESP_OK;
}

void camera_image_release(camera_fb_t *frame)
{
    if (frame) { free(frame->buf); free(frame); }
}

#if CONFIG_CAMERA_IMAGE_ENHANCE
// 每次只评估一种补光与曝光组合，分数提高才替换最佳帧。
static esp_err_t candidate(sensor_t *sensor, unsigned light, int ae,
                            camera_fb_t **best, image_quality_t *best_quality,
                            image_quality_t *quality, unsigned *best_light, int *best_ae, int64_t deadline)
{
    esp_err_t err = light_set(light);
    if (err != ESP_OK) return err;
    if (sensor->set_ae_level(sensor, ae)) return ESP_FAIL;
    err = warmup(CONFIG_CAMERA_IMAGE_WARMUP_FRAMES, deadline);
    if (err != ESP_OK) return err;
    camera_fb_t *frame = next_frame(deadline);
    if (!frame) return ESP_FAIL;
    if (light) light_set(0); // No illumination needed for JPEG scoring or copying.
    err = measure(frame, quality, light, ae);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Candidate light=%u%% AE=%d median=%.0f dark=%.1f%% glare=%.1f%% edges=%.1f%% color=%.1f%% score=%.1f",
                 light, ae, quality->median, quality->dark, quality->glare, quality->edges, quality->color, quality->score);
        if (!*best || quality->score > best_quality->score) {
            err = save_frame(best, frame);
            if (err == ESP_OK) {
                *best_quality = *quality; *best_light = light; *best_ae = ae;
            }
        }
    }
    esp_camera_fb_return(frame);
    return err;
}
#endif

// 先试环境光，按评分决定是否追加候选。即使后续尝试失败，也可返回已有合格副本。
esp_err_t camera_image_capture(camera_fb_t **output)
{
    if (!output) return ESP_ERR_INVALID_ARG;
    *output = NULL;
    int64_t deadline = esp_timer_get_time()+20000000;
    sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
#if CONFIG_CAMERA_IMAGE_ENHANCE
    if (sensor->id.PID == 0x3660 || sensor->id.PID == 0x5640) {
        int failed = 0;
        failed |= sensor->set_exposure_ctrl(sensor, 1);
        failed |= sensor->set_gain_ctrl(sensor, 1);
        failed |= sensor->set_whitebal(sensor, 1);
        /* Avoid the very long exposures of night mode. With a fixed near lamp,
           search illumination instead, while keeping automatic exposure/gain. */
        failed |= sensor->set_aec2(sensor, 0);
        failed |= sensor->set_reg(sensor, 0x3a02, 0xffff, MAX_EXPOSURE_LINES);
        failed |= sensor->set_reg(sensor, 0x3a14, 0xffff, MAX_EXPOSURE_LINES);
        failed |= sensor->set_brightness(sensor, CONFIG_CAMERA_IMAGE_BRIGHTNESS);
        failed |= sensor->set_raw_gma(sensor, 1);
        failed |= sensor->set_bpc(sensor, 1);
        failed |= sensor->set_wpc(sensor, 1);
        failed |= sensor->set_lenc(sensor, 1);
        /* OV3660/OV5640 use raw 1/16x gain limits, not OV2640's enum. */
        failed |= sensor->set_gainceiling(sensor, (gainceiling_t)MAX_GAIN_RAW);
        if (failed) { err = ESP_FAIL; goto finish; }
        camera_fb_t *best = NULL;
        image_quality_t best_quality = {0}, quality = {0};
        unsigned best_light = 0;
        int best_ae = CONFIG_CAMERA_IMAGE_AE_LEVEL;
        unsigned light = 0;
        int ae = best_ae;
        ESP_LOGI(TAG, "Adaptive capture: sensor=%04x max_candidates=3", sensor->id.PID);
        for (unsigned i=0; i<3 && esp_timer_get_time()<deadline; ++i) {
            err = candidate(sensor, light, ae, &best, &best_quality, &quality, &best_light, &best_ae, deadline);
            if (err != ESP_OK || !dial_next(&quality, &light, &ae)) break;
        }
        if (best && best->buf) {
            ESP_LOGI(TAG, "Selected light=%u%% AE=%d mean=%.1f median=%.0f dark=%.2f%% "
                     "clip=%.2f%% center_clip=%.2f%% glare=%.2f%% center_glare=%.2f%% edges=%.1f%% score=%.1f bytes=%u",
                     best_light, best_ae, best_quality.mean, best_quality.median,
                     best_quality.dark, best_quality.clipped, best_quality.center_clipped,
                     best_quality.glare, best_quality.center_glare,
                     best_quality.edges, best_quality.score, (unsigned)best->len);
            if (err != ESP_OK) ESP_LOGW(TAG, "Search stopped: %s; using saved candidate", esp_err_to_name(err));
            if (best_quality.glare > 2 || best_quality.center_glare > 2)
                ESP_LOGW(TAG, "Reflections remain; lost highlights cannot be reconstructed");
            if (best_quality.median < 32) ESP_LOGW(TAG, "Selected image remains dark");
            if (best_quality.edges < 8) ESP_LOGW(TAG, "Selected image may be blurred; check stability/focus");
            *output = best; err = ESP_OK;
        } else {
            camera_image_release(best);
            if (err == ESP_OK) err = ESP_FAIL;
        }
        goto finish;
    }
    ESP_LOGW(TAG, "Sensor %04x: adaptive settings unavailable; using defaults", sensor->id.PID);
#endif
    err = light_set(100);
    if (err == ESP_OK) err = warmup(8, deadline);
    if (err == ESP_OK) {
        camera_fb_t *frame = next_frame(deadline);
        if (!frame) err = ESP_FAIL;
        else { err = save_frame(output, frame); esp_camera_fb_return(frame); }
    }
finish:
    camera_image_light_off();
    if (err != ESP_OK) { camera_image_release(*output); *output = NULL; }
    return err;
}
