/* 接口约定：管理 GPIO45 供电和 UART1 的独占访问。
 * 依次确认模组、SIM、注册和数据附着。
 * 阶段超时不延长总预算，恢复仅重启模组以保留内存中的照片。 */
#pragma once
#include "esp_event.h"
#include "esp_err.h"
#include <stdbool.h>
#include <time.h>

esp_err_t camera_modem_start(esp_event_handler_t handler);
esp_err_t camera_modem_start_check(esp_event_handler_t handler);
/* Call only before HTTP on the native modem path; shares the modem UART. */
esp_err_t camera_modem_sync_time(unsigned timeout_ms);
void camera_modem_log_network_state(void);
esp_err_t camera_modem_check_http(void);
bool camera_modem_check_link(void);
/* One counter per captured image, shared across all transport retries. */
esp_err_t camera_modem_recover_upload(unsigned *stage);

/* Diagnostic reasons are stable stage labels; optional metadata never blocks upload. */
const char *camera_modem_last_error(void);
const char *camera_modem_firmware(void);

esp_err_t camera_clock_set_network_time(time_t utc, const char *source, bool independent);
void camera_modem_refresh_ppp_signal(void);
