#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_http_client.h"

typedef struct {
    char data[8192];
    size_t length;
    bool overflow;
} camera_upload_response_t;

esp_err_t camera_upload_http_event(esp_http_client_event_t *event);
bool camera_upload_accept(camera_upload_response_t *response, int status, const char *client_id, const char *request_url,
                          uint64_t *sleep_ok, uint64_t *sleep_err);
