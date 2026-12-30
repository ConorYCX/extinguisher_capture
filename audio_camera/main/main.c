/* 上电与休眠入口。
 * 先设置外设关闭电平，再解除上轮保持，防止唤醒时误点亮补光灯。
 * 所有正常和异常退出都应保留 GPIO18 外部唤醒和定时器。 */
/*
 * SPDX-FileCopyrightText: 2023 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "demo.h"
#include "driver/rtc_io.h"
#include "driver/uart.h"
#include "esp_sleep.h"
#include "nvs_flash.h"
#include "esp_netif.h"

#define TAG "main"
#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "esp_system.h"
// 独立于业务任务，覆盖 UART 或驱动阻塞但空闲任务仍在运行的情况。
static RTC_NOINIT_ATTR uint32_t timeout_marker;
static void wake_timeout(void *arg)
{
    timeout_marker = 0x57414B45;
    esp_restart();
}
#endif

// 相机电源低有效，模组和补光高有效，三路关闭电平不能统一写零。
static void power_off(void)
{
    // GPIO0 controls the camera and SD rail, GPIO45 the modem, GPIO46 the light.
    gpio_set_level(GPIO_NUM_0, 1);
    gpio_set_level(GPIO_NUM_45, 0);
    gpio_set_level(GPIO_NUM_46, 0);
    gpio_config_t outputs = {
        .pin_bit_mask = BIT64(0) | BIT64(45) | BIT64(46),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&outputs));
}

// 先释放网络、串口和补光资源，避免通过信号线反向供电。分钟转换为微秒时使用 64 位运算。
void camera_sleep(uint64_t minutes)
{
    camera_network_stop();
    camera_image_light_off();
    if (uart_is_driver_installed(UART_NUM_1)) uart_driver_delete(UART_NUM_1);
    // Do not drive the unpowered modem through the UART pins.
    gpio_config_t uart = {.pin_bit_mask = BIT64(47) | BIT64(48), .mode = GPIO_MODE_DISABLE};
    ESP_ERROR_CHECK(gpio_config(&uart));
    power_off();
    ESP_ERROR_CHECK(gpio_hold_en(GPIO_NUM_0));
    ESP_ERROR_CHECK(gpio_hold_en(GPIO_NUM_45));
    ESP_ERROR_CHECK(gpio_hold_en(GPIO_NUM_46));
    gpio_deep_sleep_hold_en();

    // EXT0 is level-sensitive. Keep the RTC pull-up and timer on every exit.
    ESP_ERROR_CHECK(rtc_gpio_init(GPIO_NUM_18));
    ESP_ERROR_CHECK(rtc_gpio_set_direction(GPIO_NUM_18, RTC_GPIO_MODE_INPUT_ONLY));
    ESP_ERROR_CHECK(rtc_gpio_pullup_en(GPIO_NUM_18));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(GPIO_NUM_18));
    ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(GPIO_NUM_18, 0));
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(minutes * 60000000ULL));
    ESP_LOGI(TAG, "Deep sleep for %llu seconds", minutes * 60ULL);
    esp_deep_sleep_start();
}

static void application_task(void *arg)
{
    demo_test();
    vTaskDelete(NULL);
}

// 从深睡返回会重新进入此函数。解除 GPIO18 的 RTC 复用后才进入本轮业务。
void app_main(void)
{
    power_off();
    gpio_hold_dis(GPIO_NUM_0);
    gpio_hold_dis(GPIO_NUM_45);
    gpio_hold_dis(GPIO_NUM_46);
    gpio_deep_sleep_hold_dis();
    rtc_gpio_deinit(GPIO_NUM_18);
    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    ESP_LOGI(TAG, "Wake: %s", cause == ESP_SLEEP_WAKEUP_EXT0 ? "ESP_SLEEP_WAKEUP_EXT0" :
             cause == ESP_SLEEP_WAKEUP_TIMER ? "ESP_SLEEP_WAKEUP_TIMER" : "reset");
#ifdef ESP_PLATFORM
    esp_reset_reason_t reason = esp_reset_reason();
    bool timed_out = reason == ESP_RST_SW && timeout_marker == 0x57414B45;
    timeout_marker = 0;
    if (timed_out || reason == ESP_RST_TASK_WDT || reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT) {
        ESP_LOGE(TAG, "WAKE_BACKOFF reset=%d deadline=%d", reason, timed_out);
        camera_sleep(30);
        return;
    }
    const esp_timer_create_args_t guard = {.callback=wake_timeout, .name="wake_guard"};
    esp_timer_handle_t guard_timer;
    if (esp_timer_create(&guard, &guard_timer) != ESP_OK ||
        esp_timer_start_once(guard_timer, 420000000ULL) != ESP_OK) {
        camera_sleep(30);
        return;
    }
#endif
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS unavailable: %s; preserving configuration", esp_err_to_name(err));
        camera_sleep(30);
        return;
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    gy_set_device_model(CAM_A1);
    if (xTaskCreate(application_task, "camera_cycle", 16*1024, NULL, 5, NULL) != pdPASS)
        camera_sleep(30);
}
