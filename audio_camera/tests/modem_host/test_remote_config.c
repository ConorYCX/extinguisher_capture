#include "remote_config.h"
#include "esp_partition.h"
#include "upload_response.h"
#include "nvs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

static unsigned char disk[1024], staged[1024];
static size_t disk_size, staged_size;
static bool fail_commit, fail_clear;
static esp_partition_t install = {1};
static unsigned interval_writes;
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *name) {
    assert(type==1 && subtype==0x40 && !strcmp(name,"install"));
    return &install;
}
esp_err_t esp_partition_read(const esp_partition_t *p,size_t off,void *data,size_t bytes) {
    assert(!off && bytes==4); memcpy(data,&p->marker,bytes); return ESP_OK;
}
esp_err_t esp_partition_write(const esp_partition_t *p,size_t off,const void *data,size_t bytes) {
    assert(p==&install && !off && bytes==4 && install.marker);
    if (fail_clear) return ESP_FAIL;
    memcpy(&install.marker,data,bytes);
    return ESP_OK;
}
esp_err_t nvs_set_i32(nvs_handle_t h,const char *key,int32_t value) {
    assert(h==2 && value==720 && !strcmp(key,"sleep_time_ok"));
    interval_writes++; return ESP_OK;
}
void camera_test_log(const char *tag,const char *format,...) {
    va_list args;va_start(args,format);vprintf(format,args);va_end(args);puts("");
}
const char *esp_err_to_name(esp_err_t err) { return err ? "error" : "ESP_OK"; }
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) {
    if (!strcmp(name,"storage")) { *handle=2; return ESP_OK; }
    assert(!strcmp(name,"camera_remote"));
    if (mode==NVS_READONLY&&!disk_size)return ESP_ERR_NVS_NOT_FOUND;
    *handle=1; return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h,const char *key,void *value,size_t *size) {
    if(!disk_size)return ESP_ERR_NVS_NOT_FOUND;
    assert(!strcmp(key,"state")&&*size>=disk_size);
    memcpy(value,disk,disk_size);*size=disk_size;return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h,const char *key,const void *value,size_t size) {
    assert(size<=sizeof(staged));memcpy(staged,value,size);staged_size=size;return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) {
    if (h==2) return ESP_OK;
    if(fail_commit)return ESP_FAIL;
    memcpy(disk,staged,staged_size);disk_size=staged_size;return ESP_OK;
}
void nvs_close(nvs_handle_t h) {}

static const char *url="http://upload.test//audio_camera2.php";
static const char *token_a="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char *token_b="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static esp_err_t boot_with_defaults(const char *id,const char *server_url) {
    return camera_remote_config_init(id,server_url);
}
static esp_err_t command(const char *token,const char *old,const char *next) {
    cJSON *json=cJSON_CreateObject();
    cJSON_AddStringToObject(json,"command_id",token);
    cJSON_AddStringToObject(json,"old_client_id",old);
    cJSON_AddStringToObject(json,"new_client_id",next);
    cJSON_AddStringToObject(json,"server_url",url);
    char request_id[65];snprintf(request_id,sizeof(request_id),"%s",camera_remote_client_id());
    esp_err_t err=camera_remote_apply(json,request_id,camera_remote_server_url());
    cJSON_Delete(json);return err;
}
static void reboot(void) {
    assert(boot_with_defaults("firmware_default","http://example.com/audio_camera2.php")==ESP_OK);
}
int main(void) {
    reboot();assert(!strcmp(camera_remote_client_id(),"firmware_default"));
    assert(command(token_a,"wrong","441-B")==ESP_ERR_INVALID_ARG);
    assert(command(token_a,"firmware_default","441-B")==ESP_OK);
    assert(!strcmp(camera_remote_ack_url(),"http://example.com/device_config_ack.php"));
    reboot();assert(!strcmp(camera_remote_client_id(),"441-B")&&camera_remote_pending_ack());
    assert(!camera_remote_accept_ack("{\"code\":\"OK\"}",200));
    assert(!camera_remote_accept_ack("{\"code\":\"ERROR\"}",500));
    assert(!camera_remote_accept_ack("{\"code\":\"ERROR\",\"message\":\"other conflict\"}",409));
    assert(camera_remote_pending_ack());
    fail_commit=true;
    assert(command(token_b,"441-B","442-B")==ESP_FAIL);
    assert(!strcmp(camera_remote_client_id(),"441-B"));
    assert(!strcmp(camera_remote_command_id(),token_a));
    fail_commit=false;
    assert(command(token_b,"441-B","442-B")==ESP_OK);
    reboot();assert(!strcmp(camera_remote_client_id(),"442-B"));
    assert(command(token_b,"442-B","442-B")==ESP_OK);
    assert(command(token_b,"442-B","wrong")==ESP_ERR_INVALID_STATE);
    assert(!strcmp(camera_remote_command_id(),token_b));
    assert(!strcmp(camera_remote_ack_url(),"http://upload.test//device_config_ack.php"));
    assert(!camera_remote_accept_ack("{\"code\":\"OK\",\"command_id\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",200));
    assert(camera_remote_accept_ack("{\"code\":\"OK\",\"command_id\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",200));
    reboot();assert(!camera_remote_pending_ack());
    assert(command(token_a,"442-B","443-B")==ESP_OK);
    const char *obsolete="{\"code\":\"ERROR\",\"message\":\"\\u6307\\u4ee4\\u6216\\u8bbe\\u5907\\u56de\\u6267\\u4e0d\\u5339\\u914d\"}";
    fail_commit=true;assert(!camera_remote_accept_ack(obsolete,409));assert(camera_remote_pending_ack());
    fail_commit=false;assert(!camera_remote_accept_ack(obsolete,409));assert(!camera_remote_pending_ack());
    reboot();assert(!camera_remote_pending_ack());assert(!strcmp(camera_remote_client_id(),"443-B"));
    assert(!strcmp(camera_remote_server_url(),url));
    puts("remote config: persistence, supersession, ACK matching, obsolete 409 and commit failures passed");

    /* A -> server B -> server C; plain reboots keep the effective server ID. */
    disk_size=staged_size=0;
    assert(boot_with_defaults("A","http://example.com/audio_camera2.php")==ESP_OK);
    assert(command(token_a,"A","B")==ESP_OK);
    assert(boot_with_defaults("A","http://example.com/audio_camera2.php")==ESP_OK);
    assert(!strcmp(camera_remote_client_id(),"B"));
    assert(command(token_b,"A","C")==ESP_ERR_INVALID_ARG);
    assert(command(token_b,"B","C")==ESP_OK);
    assert(boot_with_defaults("A","http://example.com/audio_camera2.php")==ESP_OK);
    assert(!strcmp(camera_remote_client_id(),"C"));
    puts("PASS server changes persist on normal boot");
    const char *base="http://example.com/audio_camera2.php";
    char host[96];
    assert(camera_remote_probe_host(base,host,sizeof(host))==ESP_OK && !strcmp(host,"upload.test"));
    install.marker=1;
    assert(camera_remote_probe_host(base,host,sizeof(host))==ESP_OK && !strcmp(host,"example.com"));
    assert(install.marker);
    fail_commit=true;
    assert(boot_with_defaults("A",base)==ESP_FAIL && install.marker);
    fail_commit=false; fail_clear=true;
    assert(boot_with_defaults("A",base)==ESP_FAIL && install.marker);
    fail_clear=false;
    assert(boot_with_defaults("A",base)==ESP_OK && !install.marker);
    assert(!strcmp(camera_remote_client_id(),"A") && !strcmp(camera_remote_server_url(),base));
    assert(!camera_remote_pending_ack() && !*camera_remote_ack_url());
    puts("PASS identical reflash restores both defaults, handles interrupted writes and clears old ACK");

    camera_upload_response_t reply={0};
    uint64_t ok=60,fail=1;
    reply.length=snprintf(reply.data,sizeof(reply.data),
        "{\"imei\":\"A\",\"code\":\"OK\",\"sleep_time_ok\":720,\"sleep_time_err\":1,"
        "\"device_config\":{\"command_id\":\"%s\",\"old_client_id\":\"A\","
        "\"new_client_id\":\"B\",\"server_url\":\"%s\"}}",token_a,url);
    assert(!camera_upload_accept(&reply,503,"A",base,&ok,&fail));
    assert(!camera_upload_accept(&reply,200,"other",base,&ok,&fail));
    assert(ok==60 && !camera_remote_pending_ack());
    assert(camera_upload_accept(&reply,200,"A",base,&ok,&fail));
    assert(ok==720 && fail==1 && interval_writes==1);
    assert(boot_with_defaults("A",base)==ESP_OK && !install.marker);
    assert(!strcmp(camera_remote_client_id(),"B") && !strcmp(camera_remote_server_url(),url));
    assert(camera_remote_pending_ack() && !strcmp(camera_remote_ack_url(),"http://example.com/device_config_ack.php"));
    assert(command(token_b,"B","")==ESP_ERR_INVALID_ARG);
    assert(command(token_b,"B","invalid name")==ESP_ERR_INVALID_ARG);
    assert(!strcmp(camera_remote_client_id(),"B"));
    puts("PASS real upload receipt changes both defaults, skips unchanged interval, and survives restart");

    install.marker=1;
    assert(boot_with_defaults("C","http://new.test/camera.php")==ESP_OK && !install.marker);
    assert(!strcmp(camera_remote_client_id(),"C") && !strcmp(camera_remote_server_url(),"http://new.test/camera.php"));
    assert(!camera_remote_pending_ack());
    assert(command(token_b,"C","D")==ESP_OK);
    assert(boot_with_defaults("C",base)==ESP_OK && !strcmp(camera_remote_client_id(),"D"));
    puts("PASS changed reflash, followed by new remote override");

    install.marker=1;
    assert(camera_remote_config_init("auto_mac",base)==ESP_OK);
    assert(command(token_a,"auto_mac","B")==ESP_OK);
    assert(camera_remote_config_init("auto_imei",base)==ESP_OK);
    assert(!strcmp(camera_remote_client_id(),"B")&&camera_remote_pending_ack());
    puts("PASS automatic fallback changes do not masquerade as a reflash");
    return 0;
}
