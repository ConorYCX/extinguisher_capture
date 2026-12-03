#pragma once
#include "esp_event.h"
#include "esp_err.h"

esp_err_t camera_modem_start(esp_event_handler_t handler);
/* Call only before HTTP on the native modem path; shares the modem UART. */
esp_err_t camera_modem_sync_time(unsigned timeout_ms);
void camera_modem_log_network_state(void);
