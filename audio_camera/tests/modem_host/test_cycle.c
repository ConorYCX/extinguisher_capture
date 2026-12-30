/* Run the real boot, capture, upload and sleep orchestration without I/O. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "esp_err.h"
#include "esp_http_client.h"
#include "esp_attr.h"
#include "nvs.h"
#include "driver/gpio.h"

#define GPIO_NUM_0 0
#define GPIO_NUM_18 18
#define GPIO_NUM_45 45
#define GPIO_NUM_46 46
#define GPIO_MODE_DISABLE 0
#define BIT64(n) (1ULL<<(n))
#define ESP_SLEEP_WAKEUP_EXT0 2
#define ESP_SLEEP_WAKEUP_TIMER 4
#define ESP_RST_DEEPSLEEP 8
#define HTTP_METHOD_POST 1
#define MODEM_BOARD_EVENT NULL
#define pdPASS 1
#define heap_caps_malloc(n,caps) malloc(n)
typedef int esp_sleep_wakeup_cause_t;
typedef const char *esp_event_base_t;
typedef struct { int xclk_freq_hz,pixel_format,frame_size,jpeg_quality,fb_count,grab_mode; } camera_config_t;
typedef struct { unsigned char *buf; size_t len; int format,width,height; } camera_fb_t;
typedef struct sensor { struct { int PID; } id;
    int (*set_vflip)(struct sensor *,int),(*set_hmirror)(struct sensor *,int);
} sensor_t;
typedef struct { const char *url; int method,timeout_ms,buffer_size_tx;
    void *user_data; esp_err_t (*event_handler)(esp_http_client_event_t *);
} esp_http_client_config_t;
enum { PIXFORMAT_JPEG=1, FRAMESIZE_QXGA, CAMERA_GRAB_WHEN_EMPTY };
static int wake, level[49], captures, releases, uploads, checks, startup, sync_err, link_err, failed;
static bool pending_ack, new_config, uart_up, powered, ext, stopped, deep_hold;
static uint64_t held, timer;
static char events[128];
static void event(char c) { size_t i=strlen(events); events[i]=c; events[i+1]=0; }
#define esp_sleep_get_wakeup_cause() wake
#define esp_reset_reason() ESP_RST_DEEPSLEEP
#define rtc_gpio_init(p) ((p)==18 ? ESP_OK : ESP_FAIL)
#define rtc_gpio_set_direction(p,m) rtc_gpio_init(p)
#define rtc_gpio_pullup_en(p) rtc_gpio_init(p)
#define rtc_gpio_pulldown_dis(p) rtc_gpio_init(p)
#define rtc_gpio_deinit(p) (ext=false)
#define esp_sleep_enable_ext0_wakeup(p,v) (ext=((p)==18 && !(v)),ESP_OK)
#define esp_sleep_enable_timer_wakeup(t) (timer=(t),ESP_OK)
#define gpio_hold_en(p) (held|=BIT64(p),ESP_OK)
#define gpio_hold_dis(p) (held&=~BIT64(p))
#define gpio_deep_sleep_hold_en() (deep_hold=true)
#define gpio_deep_sleep_hold_dis() (deep_hold=false)
#define uart_is_driver_installed(p) uart_up
int uart_driver_delete(int p) { uart_up=false; return ESP_OK; }
#define nvs_flash_init() ESP_OK
#define esp_netif_init() ESP_OK
#define esp_event_loop_create_default() ESP_OK
#define gy_set_device_model(x) ((void)0)
#define xTaskCreate(fn,name,sz,arg,prio,h) (fn(arg),pdPASS)
#define vTaskDelete(t) ((void)0)
#define esp_efuse_mac_get_default(m) ESP_FAIL
#define esp_rom_uart_rx_one_char(c) 1
static int64_t simulated_us;
int64_t esp_timer_get_time(void) { return simulated_us; }
#define mbedtls_base64_encode(a,b,c,d,e) 1
#define gy_camera_init(c) (powered=true,ESP_OK)
#define esp_camera_sensor_get() NULL
#define esp_camera_deinit() (powered=false)
#define esp_http_client_init(c) ((void *)(c))
#define esp_http_client_cleanup(c) ((void)0)
static unsigned fields_seen;
static int inspect_field(const char *key, const char *value) {
    if (!strcmp(key,"client_id")) { assert(!strcmp(value,"test")); fields_seen |= 1; }
    if (!strcmp(key,"imei")) { assert(!strcmp(value,"123456789012345")); fields_seen |= 2; }
    if (!strcmp(key,"iccid")) { assert(!strcmp(value,"898604D7152680000001")); fields_seen |= 4; }
    if (!strcmp(key,"firmware_version")) { assert(!strcmp(value,"v5.0-test")); fields_seen |= 16; }
    if (!strcmp(key,"config_protocol")) { assert(!strcmp(value,"1")); fields_seen |= 8; }
    return ESP_OK;
}
#define gy_http_post_form_data_start(...) (fields_seen=0,ESP_OK)
#define gy_http_post_form_data_body(c,key,f,t,value,n,e) inspect_field(key,value)
#define gy_http_post_form_data_stop(...) ESP_OK
#define nvs_get_i32(h,k,v) ESP_FAIL
static void esp_deep_sleep_start(void) {
    assert(!uart_up && stopped && ext && timer && deep_hold);
    assert(held==(BIT64(0)|BIT64(45)|BIT64(46)));
    assert(level[0]==1 && !level[45] && !level[46]);
    event('S');
}
#include "../../main/main.c"
#undef TAG
#include "../../main/demo.c"

char modem_imei[66],modem_sn[66],modem_iccid[66],modem_imsi[66];
int modem_rssi;
void camera_test_log(const char *tag,const char *fmt,...) {}
const char *esp_err_to_name(esp_err_t e) { return "test"; }
void vTaskDelay(unsigned ticks) {}
int gpio_config(const gpio_config_t *c) { return ESP_OK; }
int gpio_set_level(int pin,int value) { level[pin]=value; return ESP_OK; }
int nvs_open(const char *n,int m,int *h) { return ESP_FAIL; }
void nvs_close(int h) {}
void camera_image_light_off(void) { level[46]=0; }
static camera_fb_t image = {(unsigned char *)"jpeg",4,PIXFORMAT_JPEG};
int camera_image_capture(camera_fb_t **out) {
    assert(!level[0] && powered); ++captures; event('C');
    *out=&image; return ESP_OK;
}
void camera_image_release(camera_fb_t *fb) { assert(fb==&image); releases++; event('F'); }
int camera_network_start(esp_event_handler_t h,const camera_network_config_t *c) {
    assert(!c->wifi_enabled && !held && !deep_hold && !ext && level[0] && !level[45]);
    stopped=false; level[45]=1; uart_up=true; event('N'); return startup;
}
void camera_network_stop(void) { stopped=true; }
int camera_network_upload_time(char *buf,size_t n,unsigned ms) { event('T'); strcpy(buf,"ok"); return sync_err; }
bool camera_modem_check_link(void) { assert(!powered && level[0]); checks++; event('L'); return !link_err; }
int camera_modem_recover_upload(unsigned *stage) { event('R'); ++*stage; return failed; }
int camera_network_perform(void *c,const char *url,camera_upload_response_t *r,int *status,unsigned *stage) {
    if (!stage) {
        assert(pending_ack && !powered && level[0]);
        event('K'); *status=200; return ESP_OK;
    }
    assert(!powered && level[0] && !level[46] && *stage==(unsigned)link_err);
    assert(fields_seen==31);
    assert(captures==releases+1); uploads++; event('U'); *status=200; return ESP_OK;
}
bool camera_upload_accept(camera_upload_response_t *r,int status,const char *id,const char *url,uint64_t *ok,uint64_t *fail) {
    assert(status==200); event('A'); pending_ack=new_config; *ok=720; return true;
}
bool camera_modem_native_http(void) { return true; }
bool camera_modem_is_quectel(void) { return false; }
bool camera_network_is_wifi(void) { return false; }
const char *camera_modem_last_error(void) { return "test"; }
const char *camera_network_last_error(void) { return "test"; }
int camera_remote_config_init(const char *id,const char *url) { return ESP_OK; }
const char *camera_remote_client_id(void) { return "test"; }
const char *camera_remote_server_url(void) { return "http://example.test/test.php"; }
bool camera_remote_pending_ack(void) { return pending_ack; }
const char *camera_remote_command_id(void) { return "test-command"; }
const char *camera_remote_ack_url(void) { return ""; }
bool camera_remote_accept_ack(const char *body,int status) { pending_ack=false; return true; }
int camera_upload_http_event(esp_http_client_event_t *event) { return ESP_OK; }
int camera_network_fallback(void) { abort(); }
int camera_modem_start_check(esp_event_handler_t h) { abort(); }
void camera_modem_log_network_state(void) { abort(); }
int camera_modem_check_http(void) { abort(); }
int camera_modem_probe_upload(const char *host) { abort(); }
int camera_remote_probe_host(const char *url,char *host,size_t n) { abort(); }
static void cycle(int cause,const char *order,unsigned minutes) {
    wake=cause; events[0]=0; timer=0;
    app_main();
    assert(!strcmp(events,order) && timer==minutes*60000000ULL && captures==releases);
}
int main(void) {
    strcpy(modem_imei,"123456789012345");
    strcpy(modem_iccid,"898604D7152680000001");
    sleep_time_err=1;
    startup=ESP_FAIL;
    for (int i=0;i<5;i++) cycle(ESP_SLEEP_WAKEUP_TIMER,"NS",i<3 ? 1u<<i : 8);
    startup=ESP_OK; sync_err=ESP_FAIL;
    cycle(ESP_SLEEP_WAKEUP_EXT0,"NTS",1);
    sync_err=ESP_OK;
    cycle(ESP_SLEEP_WAKEUP_TIMER,"NTCLUAFS",720);
    link_err=1;
    cycle(ESP_SLEEP_WAKEUP_EXT0,"NTCLRUAFS",720);
    failed=ESP_FAIL;
    cycle(ESP_SLEEP_WAKEUP_TIMER,"NTCLRFS",1);
    assert(captures==3 && uploads==2 && checks==3);
    failed=link_err=0; new_config=true;
    cycle(ESP_SLEEP_WAKEUP_EXT0,"NTCLUAKFS",720);
    assert(!pending_ack);
    new_config=false; pending_ack=true; sync_err=ESP_FAIL;
    cycle(ESP_SLEEP_WAKEUP_TIMER,"NKTS",1);
    assert(!pending_ack && captures==4 && uploads==3);
    // A slow attachment must not start another capture as the wake budget runs out.
    sync_err=ESP_OK;
    simulated_us=330001000;
    assert(wake_remaining_ms(120000)==29999);
    cycle(ESP_SLEEP_WAKEUP_TIMER,"NTS",1);
    assert(captures==4 && uploads==3);
    simulated_us=360000000;
    assert(wake_remaining_ms(120000)==0);
    puts("WAKE_BUDGET_PASS");
    puts("CYCLE_PASS timer and EXT0, rails, backoff, preflight, same JPEG and cleanup");
    return 0;
}
