#pragma once
#include <stdbool.h>
#include <time.h>
#include "esp_http_client.h"
#include "upload_response.h"
bool camera_modem_native_http(void);
void camera_modem_native_enable(void);
void camera_modem_native_disable(void);
void camera_modem_quectel_enable(void);
bool camera_modem_is_quectel(void);
esp_err_t camera_modem_http_time(const char *host, const char *path, unsigned timeout_ms, time_t *utc);
esp_err_t camera_modem_http_perform(esp_http_client_handle_t client, const char *url,
                                   camera_upload_response_t *response, int *status);
