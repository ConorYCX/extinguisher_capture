#pragma once
#include "esp_err.h"
typedef void *esp_http_client_handle_t;
typedef struct { int event_id; void *user_data; } esp_http_client_event_t;
int esp_http_client_get_post_field(esp_http_client_handle_t client, char **body);
