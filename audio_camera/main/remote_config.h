#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "cJSON.h"
#define CAMERA_REMOTE_ID_SIZE 65
#define CAMERA_REMOTE_URL_SIZE 181
#define CAMERA_REMOTE_COMMAND_SIZE 65
/* firmware_id is the literal compiled setting (may be empty for automatic
   IMEI/MAC identity), not the network-dependent resolved fallback_id. */
esp_err_t camera_remote_config_init(const char *fallback_id, const char *fallback_url, const char *firmware_id);
const char *camera_remote_client_id(void);
const char *camera_remote_server_url(void);
bool camera_remote_pending_ack(void);
const char *camera_remote_command_id(void);
const char *camera_remote_ack_url(void);
esp_err_t camera_remote_apply(cJSON *command, const char *request_id, const char *request_url);
bool camera_remote_accept_ack(const char *json, int status);
