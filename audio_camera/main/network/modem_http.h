/* 接口约定：模组原生 HTTP 传输。
 * ML307 授时使用连接 0，上传使用连接 1。
 * AT 命令成功只表示受理，建连、数据接收和服务器回执分别判定。 */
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
esp_err_t camera_modem_probe_upload(const char *host);
esp_err_t camera_modem_http_time(const char *host, const char *path, unsigned timeout_ms, time_t *utc);
esp_err_t camera_modem_http_perform(esp_http_client_handle_t client, const char *url,
                                   camera_upload_response_t *response, int *status, unsigned timeout_ms);
esp_err_t camera_modem_upload_image(esp_http_client_handle_t client, const char *url,
                                    camera_upload_response_t *response, int *status, unsigned *stage);
