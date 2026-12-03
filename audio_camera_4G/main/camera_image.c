#include "camera_image.h"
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

static esp_err_t light_set(unsigned percent)
{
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
    unsigned width, height;
    uint32_t histogram[256];
    uint32_t count, total, dark, clipped, glare, center_count, center_clipped, center_glare;
    uint8_t *gray;
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
    uint8_t *preview;
#endif
} meter_t;

typedef struct {
    float mean, median, dark, clipped, center_clipped, glare, center_glare, edges, score;
    int exposure_lines, gain_raw;
} image_quality_t;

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
            meter->width = w; meter->height = h;
            meter->gray = heap_caps_calloc(w*h, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
            meter->preview = heap_caps_calloc(w*h, 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
        }
        return true;
    }
    for (unsigned row = 0; row < h; ++row) {
        for (unsigned col = 0; col < w; ++col, rgb += 3) {
            unsigned px = x+col, py = y+row;
            unsigned luma = (77*rgb[0]+150*rgb[1]+29*rgb[2]) >> 8;
            if (meter->gray) meter->gray[py*meter->width+px] = luma;
#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
            if (meter->preview) {
                uint8_t *pixel = meter->preview + (py*meter->width+px)*3;
                pixel[0] = rgb[2]; pixel[1] = rgb[1]; pixel[2] = rgb[0];
            }
#endif
            /* Central 70%: reduce influence from the ceiling/background. */
            if (px*100 < meter->width*15 || px*100 >= meter->width*85 ||
                py*100 < meter->height*15 || py*100 >= meter->height*85) continue;
            /* This sensor can render overdriven highlights pink below Y=245.
               Count bright neutral areas and the observed magenta artifact too. */
            unsigned rb_min = rgb[0] < rgb[2] ? rgb[0] : rgb[2];
            bool glare = luma >= 225 || (rb_min >= 180 && rgb[1]*100 < rb_min*85);
            ++meter->count;
            ++meter->histogram[luma];
            meter->total += luma;
            if (luma < 24) ++meter->dark;
            if (luma >= 245) ++meter->clipped;
            if (glare) ++meter->glare;
            if (px*100 >= meter->width*30 && px*100 < meter->width*70 &&
                py*100 >= meter->height*30 && py*100 < meter->height*70) {
                ++meter->center_count;
                if (luma >= 245) ++meter->center_clipped;
                if (glare) ++meter->center_glare;
            }
        }
    }
    return true;
}

#if CONFIG_CAMERA_IMAGE_DEBUG_SAMPLES
static void dump_sample(meter_t *meter, unsigned light, int ae)
{
    uint8_t *jpg = NULL;
    size_t length = 0;
    if (meter->preview && fmt2jpg(meter->preview, meter->width*meter->height*3,
        meter->width, meter->height, PIXFORMAT_RGB888, 80, &jpg, &length)) {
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
    if (err != ESP_OK) { free(meter.gray); return err; }
    if (!meter.count || !meter.center_count || !meter.gray) {
        free(meter.gray);
        return ESP_FAIL;
    }
    unsigned edge_count = 0, edge_total = 0;
    for (unsigned y = 1; y+1 < meter.height; ++y) {
        for (unsigned x = 1; x+1 < meter.width; ++x) {
            if (x*100 < meter.width*15 || x*100 >= meter.width*85 ||
                y*100 < meter.height*15 || y*100 >= meter.height*85) continue;
            unsigned index = y*meter.width+x;
            int gradient = abs((int)meter.gray[index-1]-meter.gray[index+1])
                +abs((int)meter.gray[index-meter.width]-meter.gray[index+meter.width]);
            if (gradient >= 24) ++edge_count;
            ++edge_total;
        }
    }
    quality->edges = edge_total ? 100.0f*edge_count/edge_total : 0;
    free(meter.gray);
    quality->mean = (float)meter.total/meter.count;
    quality->dark = 100.0f*meter.dark/meter.count;
    quality->clipped = 100.0f*meter.clipped/meter.count;
    quality->center_clipped = 100.0f*meter.center_clipped/meter.center_count;
    quality->glare = 100.0f*meter.glare/meter.count;
    quality->center_glare = 100.0f*meter.center_glare/meter.center_count;
    uint32_t cumulative = 0;
    for (unsigned i = 0; i < 256; ++i) {
        cumulative += meter.histogram[i];
        if (cumulative*2 >= meter.count) { quality->median = i; break; }
    }
    /* A capture heuristic, not proof of dial readability. */
    quality->score = 120.0f-fabsf(quality->median-110.0f)*0.6f
        -quality->dark*1.8f-quality->clipped*8.0f-quality->center_clipped*6.0f
        -quality->glare*10.0f-quality->center_glare*6.0f-light*0.02f
        +fminf(quality->edges, 30.0f);
    if (quality->edges < 8) quality->score -= 100.0f;
    return ESP_OK;
}

static esp_err_t warmup(unsigned frames)
{
    unsigned good = 0;
    for (unsigned attempt = 0; attempt < frames+3 && good < frames; ++attempt) {
        camera_fb_t *frame = esp_camera_fb_get();
        if (frame) { esp_camera_fb_return(frame); ++good; }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return good == frames ? ESP_OK : ESP_FAIL;
}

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
static esp_err_t candidate(sensor_t *sensor, unsigned light, int ae,
                            camera_fb_t **best, image_quality_t *best_quality,
                            image_quality_t *quality, unsigned *best_light, int *best_ae)
{
    esp_err_t err = light_set(light);
    if (err != ESP_OK) return err;
    if (sensor->set_ae_level(sensor, ae)) return ESP_FAIL;
    err = warmup(CONFIG_CAMERA_IMAGE_WARMUP_FRAMES);
    if (err != ESP_OK) return err;
    image_quality_t setting_quality = {.score = -1000000};
    /* A short burst avoids selecting a single frame affected by movement. */
    for (unsigned sample = 0; sample < 2; ++sample) {
        camera_fb_t *frame = esp_camera_fb_get();
        if (!frame) return ESP_FAIL;
        image_quality_t measured = {0};
        err = measure(frame, &measured, light, ae);
        if (err == ESP_OK) {
            int raw_exposure = sensor->get_reg(sensor, 0x3500, 0xffffff);
            measured.exposure_lines = raw_exposure < 0 ? -1 : raw_exposure >> 4;
            measured.gain_raw = sensor->get_reg(sensor, 0x350a, 0x3ff);
            if (measured.score > setting_quality.score) setting_quality = measured;
            *quality = measured;
            ESP_LOGI(TAG, "Candidate light=%u%% AE=%d mean=%.1f median=%.0f dark=%.2f%% "
                     "clip=%.2f%% center_clip=%.2f%% glare=%.2f%% center_glare=%.2f%% "
                     "edges=%.1f%% score=%.1f bytes=%u sample=%u exposure_lines=%d gain_raw=%d",
                     light, ae, quality->mean, quality->median, quality->dark,
                     quality->clipped, quality->center_clipped, quality->glare, quality->center_glare,
                     quality->edges, quality->score, (unsigned)frame->len, sample+1,
                     quality->exposure_lines, quality->gain_raw);
            if (!*best || quality->score > best_quality->score) {
                err = save_frame(best, frame);
                if (err == ESP_OK) {
                    *best_quality = *quality; *best_light = light; *best_ae = ae;
                }
            }
        }
        esp_camera_fb_return(frame);
        if (err != ESP_OK) return err;
    }
    *quality = setting_quality;
    return err;
}
#endif

esp_err_t camera_image_capture(camera_fb_t **output)
{
    if (!output) return ESP_ERR_INVALID_ARG;
    *output = NULL;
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
        const unsigned levels[] = {0, 1, 3, 10, 25, 60, 100};
        int64_t deadline = esp_timer_get_time()+90000000;
        ESP_LOGI(TAG, "Adaptive capture: sensor=%04x brightness=%d base_AE=%d PWM=20000Hz",
                 sensor->id.PID, CONFIG_CAMERA_IMAGE_BRIGHTNESS, CONFIG_CAMERA_IMAGE_AE_LEVEL);
        for (unsigned i = 0; i < sizeof(levels)/sizeof(levels[0]); ++i) {
            if (esp_timer_get_time() >= deadline) break;
            err = candidate(sensor, levels[i], CONFIG_CAMERA_IMAGE_AE_LEVEL,
                            &best, &best_quality, &quality, &best_light, &best_ae);
            if (err != ESP_OK) break;
            if (i == 0 && quality.median >= 65 && quality.median <= 165 &&
                quality.dark < 15 && quality.glare < 0.3f && quality.center_glare < 0.3f &&
                quality.edges >= 8) {
                ESP_LOGI(TAG, "Ambient light sufficient; leave fill light off");
                break;
            }
            int alternate = CONFIG_CAMERA_IMAGE_AE_LEVEL;
            if (quality.glare > 0.5f || quality.center_glare > 1.0f) {
                alternate -= 2;
                if (alternate < -5) alternate = -5;
            } else if (quality.mean < 65 && quality.dark > 20 &&
                       !(quality.exposure_lines >= MAX_EXPOSURE_LINES && quality.gain_raw >= MAX_GAIN_RAW)) {
                /* When both controls are at their limit, try more light instead
                   of repeating an exposure target that cannot brighten the frame. */
                alternate += 2;
                if (alternate > 2) alternate = 2;
            }
            if (alternate != CONFIG_CAMERA_IMAGE_AE_LEVEL && esp_timer_get_time() < deadline) {
                err = candidate(sensor, levels[i], alternate, &best, &best_quality,
                                &quality, &best_light, &best_ae);
                if (err != ESP_OK) break;
                if (alternate < CONFIG_CAMERA_IMAGE_AE_LEVEL && alternate > -5 &&
                    quality.center_glare > 2 && quality.median > 70 &&
                    esp_timer_get_time() < deadline) {
                    err = candidate(sensor, levels[i], alternate-1, &best, &best_quality,
                                    &quality, &best_light, &best_ae);
                    if (err != ESP_OK) break;
                }
            }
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
    if (err == ESP_OK) err = warmup(8);
    if (err == ESP_OK) {
        camera_fb_t *frame = esp_camera_fb_get();
        if (!frame) err = ESP_FAIL;
        else { err = save_frame(output, frame); esp_camera_fb_return(frame); }
    }
finish:
    camera_image_light_off();
    if (err != ESP_OK) { camera_image_release(*output); *output = NULL; }
    return err;
}
