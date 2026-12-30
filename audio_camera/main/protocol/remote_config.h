/* 接口约定：远程配置持久化。
 * 设备号、地址、命令令牌与回执地址保存在同一个 NVS 记录中。
 * 提交成功后更新运行状态，普通唤醒沿用已保存值。 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "cJSON.h"
#define CAMERA_REMOTE_ID_SIZE 65
#define CAMERA_REMOTE_URL_SIZE 181
#define CAMERA_REMOTE_COMMAND_SIZE 65
esp_err_t camera_remote_config_init(const char *fallback_id, const char *fallback_url);
const char *camera_remote_client_id(void);
const char *camera_remote_server_url(void);
esp_err_t camera_remote_probe_host(const char *fallback_url, char *host, size_t capacity);
bool camera_remote_pending_ack(void);
const char *camera_remote_command_id(void);
const char *camera_remote_ack_url(void);
esp_err_t camera_remote_apply(cJSON *command, const char *request_id, const char *request_url);
bool camera_remote_accept_ack(const char *json, int status);
