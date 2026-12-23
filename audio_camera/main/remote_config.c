#include "remote_config.h"
#include "nvs.h"
#include "esp_log.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REMOTE_MAGIC_V1 0x52434631u
#define REMOTE_MAGIC 0x52434632u
static const char *TAG="remote_config";
typedef struct {
    uint32_t magic;
    char client_id[CAMERA_REMOTE_ID_SIZE];
    char server_url[CAMERA_REMOTE_URL_SIZE];
    char pending_command[CAMERA_REMOTE_COMMAND_SIZE];
    char ack_url[CAMERA_REMOTE_URL_SIZE];
} remote_state_v1_t;
typedef struct {
    uint32_t magic;
    char client_id[CAMERA_REMOTE_ID_SIZE];
    char server_url[CAMERA_REMOTE_URL_SIZE];
    char pending_command[CAMERA_REMOTE_COMMAND_SIZE];
    char ack_url[CAMERA_REMOTE_URL_SIZE];
    /* Keep the firmware baseline and effective ID in one NVS blob. A server
       command changes client_id only; a changed baseline wins on next boot. */
    char firmware_id[CAMERA_REMOTE_ID_SIZE];
} remote_state_t;
static remote_state_t state;

static bool valid_id(const char *value) {
    if (!value || !*value || strlen(value)>=CAMERA_REMOTE_ID_SIZE) return false;
    for (const char *p=value;*p;p++) if (!(isalnum((unsigned char)*p) || *p=='_' || *p=='-')) return false;
    return true;
}
static bool valid_token(const char *value) {
    if (!value || strlen(value)!=64) return false;
    for (const char *p=value;*p;p++) if (!(*p>='0' && *p<='9') && !(*p>='a' && *p<='f')) return false;
    return true;
}
static bool valid_url(const char *url) {
    if (!url || strncmp(url,"http://",7) || strlen(url)>=CAMERA_REMOTE_URL_SIZE) return false;
    const char *host=url+7,*slash=strchr(host,'/');
    if (!slash || slash==host || slash-host>95 || strlen(slash)>191) return false;
    for (const char *p=host;p<slash;p++) if (!(isalnum((unsigned char)*p)||*p=='.'||*p=='-')) return false;
    if (strstr(slash,"..")) return false;
    for (const char *p=slash;*p;p++) if (!(isalnum((unsigned char)*p)||*p=='/'||*p=='_'||*p=='.'||*p=='-')) return false;
    size_t len=strlen(slash);
    return len>=4 && !strcmp(slash+len-4,".php");
}
static esp_err_t save_state(const remote_state_t *next) {
    nvs_handle_t handle;
    esp_err_t err=nvs_open("camera_remote",NVS_READWRITE,&handle);
    if (err!=ESP_OK) return err;
    err=nvs_set_blob(handle,"state",next,sizeof(*next));
    if (err==ESP_OK)err=nvs_commit(handle);
    nvs_close(handle);
    if(err==ESP_OK)state=*next;
    return err;
}
esp_err_t camera_remote_config_init(const char *fallback_id,const char *fallback_url,const char *firmware_id) {
    if(!valid_id(fallback_id)||!valid_url(fallback_url)||!firmware_id||
       (firmware_id[0]&&!valid_id(firmware_id)))return ESP_ERR_INVALID_ARG;
    memset(&state,0,sizeof(state));state.magic=REMOTE_MAGIC;
    snprintf(state.client_id,sizeof(state.client_id),"%s",fallback_id);
    snprintf(state.server_url,sizeof(state.server_url),"%s",fallback_url);
    snprintf(state.firmware_id,sizeof(state.firmware_id),"%s",firmware_id);
    nvs_handle_t handle;esp_err_t err=nvs_open("camera_remote",NVS_READONLY,&handle);
    if(err==ESP_ERR_NVS_NOT_FOUND)return save_state(&state);
    if(err!=ESP_OK)return err;
    remote_state_t stored={0};size_t size=sizeof(stored);
    err=nvs_get_blob(handle,"state",&stored,&size);nvs_close(handle);
    if(err==ESP_ERR_NVS_NOT_FOUND)return save_state(&state);
    if(err!=ESP_OK)return err;
    bool legacy=size==sizeof(remote_state_v1_t)&&stored.magic==REMOTE_MAGIC_V1;
    if((!legacy&&(size!=sizeof(stored)||stored.magic!=REMOTE_MAGIC)) ||
       !memchr(stored.client_id,0,sizeof(stored.client_id)) || !memchr(stored.server_url,0,sizeof(stored.server_url)) ||
       !memchr(stored.pending_command,0,sizeof(stored.pending_command)) || !memchr(stored.ack_url,0,sizeof(stored.ack_url)) ||
       !valid_id(stored.client_id)||!valid_url(stored.server_url)||
       (stored.pending_command[0]&&(!valid_token(stored.pending_command)||!valid_url(stored.ack_url))) ||
       (!legacy&&(!memchr(stored.firmware_id,0,sizeof(stored.firmware_id))||
                  (stored.firmware_id[0]&&!valid_id(stored.firmware_id)))))return ESP_ERR_INVALID_STATE;
    if(legacy||strcmp(stored.firmware_id,firmware_id)) {
        remote_state_t next=stored;
        next.magic=REMOTE_MAGIC;
        snprintf(next.firmware_id,sizeof(next.firmware_id),"%s",firmware_id);
        if((!legacy||firmware_id[0])&&strcmp(stored.client_id,fallback_id)) {
            snprintf(next.client_id,sizeof(next.client_id),"%s",fallback_id);
            next.pending_command[0]=0;
            next.ack_url[0]=0;
        }
        /* Even if the active ID happens to match, a changed firmware default
           starts a new local identity operation and invalidates the old ACK. */
        if(!legacy) { next.pending_command[0]=0;next.ack_url[0]=0; }
        err=save_state(&next);
        if(err!=ESP_OK)return err;
        ESP_LOGI(TAG,"FIRMWARE_ID_APPLIED: previous_default=%s previous_active=%s new_active=%s url=%s migration=%d",
                 legacy?"untracked":stored.firmware_id,stored.client_id,state.client_id,state.server_url,legacy);
        return ESP_OK;
    }
    state=stored;ESP_LOGI(TAG,"Loaded saved client_id=%s url=%s receipt_pending=%d",state.client_id,state.server_url,camera_remote_pending_ack());return ESP_OK;
}
const char *camera_remote_client_id(void){return state.client_id;}
const char *camera_remote_server_url(void){return state.server_url;}
bool camera_remote_pending_ack(void){return state.pending_command[0]!=0;}
const char *camera_remote_command_id(void){return state.pending_command;}
const char *camera_remote_ack_url(void){return state.ack_url;}

esp_err_t camera_remote_apply(cJSON *command,const char *request_id,const char *request_url) {
    if(!cJSON_IsObject(command)||!valid_id(request_id)||!valid_url(request_url)||
       strcmp(request_id,state.client_id)||strcmp(request_url,state.server_url))return ESP_ERR_INVALID_ARG;
    cJSON *id=cJSON_GetObjectItemCaseSensitive(command,"command_id");
    cJSON *old=cJSON_GetObjectItemCaseSensitive(command,"old_client_id");
    cJSON *next_id=cJSON_GetObjectItemCaseSensitive(command,"new_client_id");
    cJSON *url=cJSON_GetObjectItemCaseSensitive(command,"server_url");
    if(!cJSON_IsString(id)||!cJSON_IsString(old)||!cJSON_IsString(next_id)||!cJSON_IsString(url)||
       !valid_token(id->valuestring)||!valid_id(next_id->valuestring)||!valid_url(url->valuestring)||strcmp(old->valuestring,request_id))return ESP_ERR_INVALID_ARG;
    if(camera_remote_pending_ack()) {
        if(!strcmp(state.pending_command,id->valuestring)) {
            return !strcmp(state.client_id,next_id->valuestring)&&!strcmp(state.server_url,url->valuestring)?ESP_OK:ESP_ERR_INVALID_STATE;
        }
        /* A new command addressed to the ID used for this successful upload
           must not be blocked by an obsolete receipt. Persist the replacement
           atomically, retaining the old state if NVS commit fails. */
        ESP_LOGW(TAG,"Replacing an older pending receipt with a command for current client_id=%s",request_id);
    }
    remote_state_t next=state;
    snprintf(next.client_id,sizeof(next.client_id),"%s",next_id->valuestring);
    snprintf(next.server_url,sizeof(next.server_url),"%s",url->valuestring);
    snprintf(next.pending_command,sizeof(next.pending_command),"%s",id->valuestring);
    const char *last=strrchr(request_url,'/');
    int count=snprintf(next.ack_url,sizeof(next.ack_url),"%.*s/device_config_ack.php",(int)(last-request_url),request_url);
    if(count<0||count>=sizeof(next.ack_url)||!valid_url(next.ack_url))return ESP_ERR_INVALID_SIZE;
    esp_err_t err=save_state(&next);
    if(err==ESP_OK)ESP_LOGI(TAG,"REMOTE_CONFIG_SAVED: new client_id=%s url=%s; receipt pending",state.client_id,state.server_url);
    return err;
}
bool camera_remote_accept_ack(const char *body,int status) {
    if(!body||!camera_remote_pending_ack())return false;
    cJSON *json=cJSON_Parse(body);if(!json)return false;
    cJSON *code=cJSON_GetObjectItemCaseSensitive(json,"code"),*id=cJSON_GetObjectItemCaseSensitive(json,"command_id");
    bool accepted=status>=200&&status<300&&cJSON_IsString(code)&&!strcmp(code->valuestring,"OK")&&cJSON_IsString(id)&&!strcmp(id->valuestring,state.pending_command);
    cJSON *message=cJSON_GetObjectItemCaseSensitive(json,"message");
    /* This endpoint's exact 409 means the command no longer matches its
       database (e.g. cancelled). Retrying it cannot succeed. Keep the applied
       ID/URL: cancellation cannot undo settings already saved on the device. */
    bool obsolete=status==409&&cJSON_IsString(code)&&!strcmp(code->valuestring,"ERROR")&&
        cJSON_IsString(message)&&!strcmp(message->valuestring,"指令或设备回执不匹配");
    cJSON_Delete(json);
    if(accepted||obsolete){remote_state_t next=state;next.pending_command[0]=0;next.ack_url[0]=0;
        esp_err_t err=save_state(&next);
        if(err!=ESP_OK){ESP_LOGE(TAG,"Cannot clear receipt: %s",esp_err_to_name(err));return false;}
        if(obsolete)ESP_LOGW(TAG,"REMOTE_CONFIG_RECEIPT_OBSOLETE: server rejected old command; kept client_id=%s url=%s; ready for a new command",state.client_id,state.server_url);
    }
    return accepted;
}
