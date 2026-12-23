#pragma once
#include "esp_event.h"
#include "esp_err.h"
#include <stdbool.h>
#include <time.h>

esp_err_t camera_modem_start(esp_event_handler_t handler);
/* Call only before HTTP on the native modem path; shares the modem UART. */
esp_err_t camera_modem_sync_time(unsigned timeout_ms);
void camera_modem_log_network_state(void);

/* Diagnostic reasons are stable stage labels; optional metadata never blocks upload. */
const char *camera_modem_last_error(void);
const char *camera_modem_firmware(void);

esp_err_t camera_clock_set_network_time(time_t utc, const char *source, bool independent);
void camera_modem_refresh_ppp_signal(void);
