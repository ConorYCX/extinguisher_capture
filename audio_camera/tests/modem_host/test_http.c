/* Real native HTTP time transport with fragmented modem responses. */
#include "compat.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../main/modem_http.c"
static int64_t ticks_us;
static char pending[2048]; static size_t cursor;
static unsigned awaiting_payload;
static int fragment, http_mode;
static bool ok_first, fail_open, fail_send, silent, zero_accept;
static time_t expected;
static int cases;
void camera_test_log(const char *tag,const char *fmt,...) { (void)tag;(void)fmt; }
const char *esp_err_to_name(esp_err_t err) { return err ? "TEST_ERROR":"ESP_OK"; }
int64_t esp_timer_get_time(void) { ticks_us+=100; return ticks_us; }
void vTaskDelay(unsigned ticks) { ticks_us+=(int64_t)ticks*10000; }
time_t camera_test_time(time_t *out) { if(out)*out=0; return 0; }
int esp_http_client_get_post_field(esp_http_client_handle_t client,char **body) { (void)client;*body=NULL;return 0; }
esp_err_t uart_flush_input(int port) { (void)port; pending[0]=0;cursor=0; return ESP_OK; }
int uart_read_bytes(int port,void *out,unsigned length,unsigned ticks) {
    (void)port; ticks_us+=1000;
    size_t available=strlen(pending+cursor);
    if(!available) { ticks_us+=(int64_t)ticks*10000;return 0; }
    if(length>available) length=(unsigned)available;
    if(length>(unsigned)fragment) length=(unsigned)fragment;
    memcpy(out,pending+cursor,length);cursor+=length;return (int)length;
}
int uart_write_bytes(int port,const void *data,size_t length) {
    (void)port;cursor=0;pending[0]=0;
    if(silent) return (int)length;
    if(awaiting_payload) {
        assert(length==awaiting_payload);
        char ack[128],date[128],headers[512];
        if(fail_send) strcpy(ack,"\r\nERROR\r\nOK\r\n");
        else if(quectel) strcpy(ack,"\r\nSEND OK\r\n");
        else if(zero_accept) strcpy(ack,"\r\n+MIPSEND: 0,0\r\nOK\r\n");
        else if(ok_first) snprintf(ack,sizeof(ack),"\r\nOK\r\n+MIPSEND: 0,%u\r\n",awaiting_payload);
        else snprintf(ack,sizeof(ack),"\r\n+MIPSEND: 0,%u\r\nOK\r\n",awaiting_payload);
        struct tm calendar;gmtime_r(&expected,&calendar);
        strftime(date,sizeof(date),"%a, %d %b %Y %H:%M:%S GMT",&calendar);
        snprintf(headers,sizeof(headers),"HTTP/1.1 200 OK\r\nDate: %s\r\n%sConnection: close\r\n\r\n",date,http_mode==1?"Age: 20\r\n":"");
        if(http_mode==2) headers[strlen(headers)-2]=0;
        snprintf(pending,sizeof(pending),"%s%s%s",ack,quectel?"+QIURC: \"recv\",0,123\r\n":"+MIPURC: recv\r\n",headers);
        awaiting_payload=0;return (int)length;
    }
    char command[256];assert(length<sizeof(command));memcpy(command,data,length);command[length]=0;
    if(strstr(command,"CLOSE")) strcpy(pending,"\r\nERROR\r\n");
    else if(strstr(command,"QIACT?")) strcpy(pending,"\r\n+QIACT: 1,1,1,\"10.0.0.1\"\r\nOK\r\n");
    else if(strstr(command,"OPEN")) {
        if(fail_open) strcpy(pending,quectel?"\r\nOK\r\n+QIOPEN: 0,563\r\n":"\r\n+MIPOPEN: 0,3\r\n");
        else strcpy(pending,quectel?"\r\nOK\r\n+QIOPEN: 0,0\r\n":"\r\nOK\r\n+MIPOPEN: 0,0\r\n");
    } else if(sscanf(command,quectel?"AT+QISEND=0,%u":"AT+MIPSEND=0,%u",&awaiting_payload)==1) strcpy(pending,"\r\n> ");
    else strcpy(pending,"\r\nERROR\r\n");
    return (int)length;
}
static void reset(void) {
    ticks_us=0;cursor=0;pending[0]=0;awaiting_payload=0;
    fragment=2;http_mode=0;ok_first=fail_open=fail_send=silent=zero_accept=false;
    expected=camera_clock_build_floor()+3*86400;
    camera_modem_native_enable();
}
static void pass(const char *name) { ++cases;printf("PASS %s\n",name); }
int main(void) {
    time_t result;
    reset();assert(camera_modem_http_time("example.test","/",8000,&result)==ESP_OK&&result==expected);
    pass("ML307 time response split across two-byte UART reads");
    reset();ok_first=true;assert(camera_modem_http_time("example.test","/",8000,&result)==ESP_OK&&result==expected);
    pass("send ACK field arriving after OK is fully accumulated");
    reset();camera_modem_quectel_enable();assert(camera_modem_http_time("example.test","/",8000,&result)==ESP_OK&&result==expected);
    pass("Quectel SEND OK and direct-push HTTP headers");
    reset();http_mode=1;assert(camera_modem_http_time("example.test","/",8000,&result)!=ESP_OK);
    pass("cached HTTP time is rejected");
    reset();http_mode=2;assert(camera_modem_http_time("example.test","/",1000,&result)!=ESP_OK&&ticks_us<=1010000);
    pass("truncated HTTP header respects shared TCP/send/read budget");
    reset();fail_open=true;assert(camera_modem_http_time("example.test","/",8000,&result)!=ESP_OK);
    pass("TCP rejection is not confused with a successful AT OK");
    reset();fail_send=true;assert(camera_modem_http_time("example.test","/",8000,&result)!=ESP_OK);
    pass("send ERROR takes precedence over OK");
    reset();silent=true;assert(camera_modem_http_time("example.test","/",1000,&result)!=ESP_OK&&ticks_us<=1010000);
    pass("unresponsive modem cannot exceed the supplied time budget");
    reset(); silent=true; char receive[2048];
    assert(send_data("abc",3,receive,sizeof(receive),1000000)!=ESP_OK && ticks_us<=1010000);
    pass("upload prompt wait shares the overall upload deadline");
    reset(); zero_accept=true;
    assert(send_data("abc",3,receive,sizeof(receive),500000)!=ESP_OK && ticks_us<=510000);
    pass("zero-byte send retries cannot extend the upload deadline");
    printf("HTTP_TRANSPORT_PASS %d scenarios\n",cases);return 0;
}
