/* 图片业务确认。
 * 仅当 HTTP 成功、JSON 成功且回包中旧字段 imei 等于本次 client_id 时才接受。
 * 真实硬件 IMEI 只在请求中作为独立信息发送。 */
#include "upload_response.h"
#include "cJSON.h"
#include "esp_log.h"
#include "nvs.h"
#include "remote_config.h"
#include <string.h>

static const char *TAG = "upload";

// 分段累计响应，预留字符串结束符。超出容量后整个响应不可用于配置更新。
esp_err_t camera_upload_http_event(esp_http_client_event_t *event)
{
    camera_upload_response_t *response = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && response && event->data_len > 0) {
        size_t room = sizeof(response->data) - 1 - response->length;
        if ((size_t)event->data_len > room) {
            response->overflow = true;
            return ESP_FAIL;
        }
        memcpy(response->data + response->length, event->data, event->data_len);
        response->length += event->data_len;
        response->data[response->length] = 0;
    }
    return ESP_OK;
}

// 服务器下发单位为分钟，拒绝小数与越界值，仅在变化时写入闪存。
static void read_sleep(cJSON *json, const char *key, uint64_t *minutes)
{
    cJSON *value = cJSON_GetObjectItemCaseSensitive(json, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < 1 || value->valuedouble > 10080 ||
        value->valuedouble != value->valueint) return;
    if (*minutes == (uint64_t)value->valueint) return;
    *minutes = value->valueint;
    nvs_handle_t handle;
    if (nvs_open("storage", NVS_READWRITE, &handle) == ESP_OK) {
        esp_err_t err = nvs_set_i32(handle, key, value->valueint);
        if (err == ESP_OK) err = nvs_commit(handle);
        if (err != ESP_OK) ESP_LOGW(TAG, "Cannot save %s: %s", key, esp_err_to_name(err));
        nvs_close(handle);
    }
}

// 收图确认和配置保存分别判断，配置失败不能导致重复提交已确认的图片。
bool camera_upload_accept(camera_upload_response_t *response, int status, const char *client_id, const char *request_url,
                          uint64_t *sleep_ok, uint64_t *sleep_err)
{
    ESP_LOGI(TAG, "HTTP status=%d response_bytes=%u", status,
             (unsigned)response->length);
    if (status < 200 || status >= 300 || response->overflow) return false;
    cJSON *json = cJSON_Parse(response->data);
    if (!json) return false;
    cJSON *code = cJSON_GetObjectItemCaseSensitive(json, "code");
    /* The receiving PHP returns the uploaded client_id under its legacy "imei" key. */
    cJSON *identity = cJSON_GetObjectItemCaseSensitive(json, "imei");
    bool accepted = cJSON_IsString(code) && strcmp(code->valuestring, "OK") == 0 &&
                    cJSON_IsString(identity) && strcmp(identity->valuestring, client_id) == 0;
    if (accepted) {
        read_sleep(json, "sleep_time_ok", sleep_ok);
        read_sleep(json, "sleep_time_err", sleep_err);
        cJSON *command=cJSON_GetObjectItemCaseSensitive(json,"device_config");
        if(command){esp_err_t result=camera_remote_apply(command,client_id,request_url);
            if(result!=ESP_OK)ESP_LOGE(TAG,"Remote config rejected/not saved: %s",esp_err_to_name(result));}
        ESP_LOGI(TAG, "UPLOAD_CONFIRMED: server accepted the image");
    }
    cJSON_Delete(json);
    return accepted;
}
