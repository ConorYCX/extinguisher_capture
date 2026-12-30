/* Real native HTTP time transport with fragmented modem responses. */
#include "compat.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../main/network/modem_http.c"
static int64_t ticks_us;
static char pending[18000]; static size_t cursor;
static unsigned awaiting_payload;
static int fragment, http_mode;
static bool ok_first, fail_open, fail_send, silent, zero_accept;
static time_t expected;
static int cases;
static const char *expected_payload;
static unsigned send_calls;
/* Exercise the actual multipart path with a binary body and no camera. */
static char image_body[70000] = "--test\r\nContent-Type: image/jpeg\r\n\r\n";
static size_t body_offset;
static bool uploading, header_sent, reject_open, reject_send, closed_upload;
static unsigned fail_until, opens, recoveries;
static bool server_error, early_reject;
static const char *custom_reply;
esp_err_t camera_modem_recover_upload(unsigned *stage) {
    assert(closed_upload && *stage == recoveries && *stage < 3);
    ++*stage;
    ++recoveries;
    reject_send=false;
    reject_open=false;
    header_sent=false; body_offset=0;
    return ESP_OK;
}
void camera_test_log(const char *tag,const char *fmt,...) { (void)tag;(void)fmt; }
const char *esp_err_to_name(esp_err_t err) { return err ? "TEST_ERROR":"ESP_OK"; }
int64_t esp_timer_get_time(void) { ticks_us+=100; return ticks_us; }
void vTaskDelay(unsigned ticks) { ticks_us+=(int64_t)ticks*10000; }
time_t camera_test_time(time_t *out) { if(out)*out=0; return 0; }
int esp_http_client_get_post_field(esp_http_client_handle_t client,char **body) {
    assert(client==image_body);
    *body=image_body;
    return (int)sizeof(image_body);
}

static void upload_reply(const void *data, size_t length) {
    unsigned accepted = (unsigned)length;
    const char *response = "";
    if (!header_sent) {
        assert(strstr(data,"POST /upload HTTP/1.1\r\n"));
        assert(strstr(data,"Content-Length: 70000\r\n"));
        assert(strstr(data,"boundary=test\r\n"));
        header_sent=true;
        if (early_reject) response="HTTP/1.1 413 Too Large\r\n\r\n";
    } else {
        assert(body_offset+length<=sizeof(image_body));
        assert(data==image_body+body_offset);
        if (body_offset==65536) {
            if (reject_send) {
                strcpy(pending,"\r\n+CME ERROR: 550\r\n");
                return;
            }
            accepted=168;
        }
        body_offset+=accepted;
        if (body_offset==sizeof(image_body))
            response=custom_reply ? custom_reply : server_error ? "HTTP/1.1 503 Unavailable\r\n\r\nbusy" :
                     "HTTP/1.1 200 OK\r\n\r\n{\"code\":\"OK\",\"imei\":\"test\"}";
    }
    snprintf(pending,sizeof(pending),"\r\n+MIPSEND: 1,%u\r\nOK\r\n%s",accepted,response);
}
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
        if (uploading) {
            awaiting_payload=0;
            upload_reply(data,length);
            return (int)length;
        }
        char ack[128],date[128],headers[512];
        if (expected_payload) {
            assert(data == expected_payload);
            unsigned accepted = send_calls++ < 12 ? 0 : (length > 248 ? 248 : (unsigned)length);
            expected_payload += accepted;
            snprintf(ack,sizeof(ack),"\r\n+MIPSEND: 1,%u\r\nOK\r\n",accepted);
        }
        else if(fail_send) strcpy(ack,"\r\nERROR\r\nOK\r\n");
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
    if (uploading) {
        if (!strcmp(command,"AT+MIPCLOSE=1\r")) {
            closed_upload=true;
            strcpy(pending,"\r\nOK\r\n");
        } else if (!strcmp(command,"AT+MIPOPEN=1,\"TCP\",\"example.test\",80,15\r")) {
            closed_upload=false;
            if (++opens <= fail_until) {
                if (opens > 1) strcpy(pending,"\r\nOK\r\n+MIPOPEN: 0,3\r\n+MIPOPEN: 1,559\r\n");
                return (int)length;
            }
            strcpy(pending,reject_open ? "\r\n+CME ERROR: 552\r\n" :
                   "\r\n+MIPURC: \"disconn\",0,0\r\n+MIPOPEN: 0,3\r\nOK\r\n+MIPOPEN: 1,0\r\n");
        } else {
            assert(sscanf(command,"AT+MIPSEND=1,%u",&awaiting_payload)==1);
            strcpy(pending,"\r\n> ");
        }
        return (int)length;
    }
    if(strstr(command,"CLOSE")) strcpy(pending,"\r\nERROR\r\n");
    else if(strstr(command,"QIACT?")) strcpy(pending,"\r\n+QIACT: 1,1,1,\"10.0.0.1\"\r\nOK\r\n");
    else if(strstr(command,"OPEN")) {
        if(strstr(command,"AT+MIPOPEN=1,")) strcpy(pending,"\r\n+MIPURC: \"disconn\",0,0\r\n+MIPOPEN: 0,3\r\nOK\r\n+MIPOPEN: 1,0\r\n");
        else if(fail_open) strcpy(pending,quectel?"\r\nOK\r\n+QIOPEN: 0,563\r\n":"\r\n+MIPOPEN: 0,3\r\n");
        else strcpy(pending,quectel?"\r\nOK\r\n+QIOPEN: 0,0\r\n":"\r\nOK\r\n+MIPOPEN: 0,0\r\n");
    } else if(sscanf(command,quectel?"AT+QISEND=0,%u":expected_payload?"AT+MIPSEND=1,%u":"AT+MIPSEND=0,%u",&awaiting_payload)==1) strcpy(pending,"\r\n> ");
    else strcpy(pending,"\r\nERROR\r\n");
    return (int)length;
}
static void reset(void) {
    opens=fail_until=recoveries=0; server_error=false; custom_reply=NULL;
    ticks_us=0;cursor=0;pending[0]=0;awaiting_payload=0;
    uploading=header_sent=reject_open=reject_send=closed_upload=false;
    body_offset=0; expected_payload=NULL; send_calls=0;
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
    assert(send_data(true,0,"abc",3,receive,sizeof(receive),1000000)!=ESP_OK && ticks_us<=1010000);
    pass("upload prompt wait shares the overall upload deadline");
    reset();
    assert(open_socket("example.test",1,receive,sizeof(receive),1000000)==ESP_OK);
    pass("late time socket failure does not cancel the upload socket");
    reset(); zero_accept=true;
    assert(send_data(true,0,"abc",3,receive,sizeof(receive),500000)!=ESP_OK && ticks_us<=510000);
    pass("zero-byte send retries cannot extend the upload deadline");
    reset(); zero_accept=true;
    assert(send_data(true,0,"abc",3,receive,sizeof(receive),240000000)==ESP_ERR_TIMEOUT);
    assert(ticks_us>=30000000 && ticks_us<31000000);
    pass("persistent backpressure ends after 30 seconds without progress");
    reset(); static char jpeg[26000];
    expected_payload=jpeg;
    assert(send_data(true,1,jpeg,sizeof(jpeg),receive,sizeof(receive),240000000)==ESP_OK);
    assert(expected_payload==jpeg+sizeof(jpeg) && send_calls>112);
    pass("buffer recovers after 12 zero ACKs and 100 partial ACKs without skipping bytes");
    const char *url="http://example.test/upload";
    reset(); uploading=true;
    assert(camera_modem_probe_upload("example.test")==ESP_OK && closed_upload && !header_sent);
    reject_open=true;
    assert(camera_modem_probe_upload("example.test")!=ESP_OK && !header_sent && !body_offset);
    pass("maintenance probes actual upload socket without POST or image bytes");
    camera_upload_response_t reply={0};
    int status=0;
    reset(); uploading=true; fail_until=1;
    assert(camera_modem_http_perform(image_body,url,&reply,&status,3000)==ESP_ERR_TIMEOUT);
    assert(ticks_us<=3010000 && opens==1 && closed_upload);
    pass("short config receipt budget also bounds asynchronous open");
    reset(); uploading=true; reject_open=true;
    assert(camera_modem_http_perform(image_body,url,&reply,&status,240000)==ESP_FAIL);
    assert(closed_upload && !header_sent && status==0 && reply.length==0);
    pass("CME 552 on image socket open closes the socket without sending a body");
    reset(); uploading=true; reject_send=true;
    assert(camera_modem_http_perform(image_body,url,&reply,&status,240000)==ESP_FAIL);
    assert(closed_upload && body_offset==65536 && status==0 && reply.length==0);
    pass("CME 550 after 64 KiB cannot produce a false upload receipt");
    reset(); silent=true;
    assert(camera_modem_http_time("example.test","/",8000,&result)==ESP_ERR_TIMEOUT);
    silent=false; uploading=true;
    assert(camera_modem_http_perform(image_body,url,&reply,&status,240000)==ESP_OK);
    assert(closed_upload && body_offset==sizeof(image_body) && status==200);
    assert(!strcmp(reply.data,"{\"code\":\"OK\",\"imei\":\"test\"}"));
    pass("time socket timeout then image socket 1 resumes at 168/256 and receives HTTP 200");
    unsigned stage=0;
    reset(); uploading=true; fragment=1;
    custom_reply="HTTP/1.1 200 OK\r\nX-Note: {ignored}\r\n\r\n{\"device_config\":{\"id\":\"a}b\"},\"code\":\"OK\"}";
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_OK);
    assert(status==200 && stage==0 && !strcmp(reply.data,"{\"device_config\":{\"id\":\"a}b\"},\"code\":\"OK\"}"));
    pass("late socket 0 disconnect and fragmented nested JSON with quoted brace");
    reset(); uploading=true;
    custom_reply="HTTP/1.1 200 OK\r\n\r\n{\"code\":\"OK\",\"device_config\":{}";
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)!=ESP_OK);
    assert(status==200 && !reply.length && opens==1 && !stage);
    pass("truncated receipt never confirms upload or resends a POST after HTTP status");
    reset(); uploading=true; fail_until=3;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_OK);
    assert(stage==3 && opens==4 && status==200 && body_offset==sizeof(image_body));
    assert(ticks_us<22000000 && strstr(reply.data,"\"code\":\"OK\""));
    pass("timeout then two fragmented 559 replies, fourth attempt sends original binary image");
    reset(); uploading=true; fail_until=10; stage=0;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)!=ESP_OK);
    assert(opens==4 && stage==3 && !header_sent && !status && !reply.length);
    pass("persistent outage stops at four opens with no stale receipt");
    reset(); uploading=true; server_error=true; stage=0;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)!=ESP_OK);
    assert(status==503 && stage==0 && opens==1);
    pass("HTTP rejection without JSON does not trigger modem recovery");
    reset(); uploading=true; reject_send=true; stage=0;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_OK);
    assert(status==200 && stage==1 && opens==2 && body_offset==sizeof(image_body));
    pass("550 after 64 KiB restarts the same binary image from byte zero on a new connection");
    reset(); uploading=true; reject_open=true; stage=0;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_OK);
    assert(status==200 && stage==1 && opens==2 && body_offset==sizeof(image_body));
    pass("552 followed by a fresh open preserves the complete original image");
    reset(); uploading=true; stage=0; fragment=1024; early_reject=true;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)!=ESP_OK);
    assert(status==413 && !body_offset && opens==1 && !stage);
    reset(); uploading=true; stage=0; fragment=24;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)!=ESP_OK);
    assert(status==413 && !body_offset && opens==1 && !stage);
    early_reject=false; pass("server rejection during header send stops body");
    reset(); uploading=true; stage=0; custom_reply="HTTP/1.1 bad\r\n\r\n{}";
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_ERR_INVALID_STATE);
    assert(opens==1 && !stage); pass("malformed status is not a timeout");
    static char huge[9000]; memset(huge,'x',sizeof(huge));
    const char *start="HTTP/1.1 200 OK\r\n\r\n{\"data\":\"";
    memcpy(huge,start,strlen(start)); strcpy(huge+8900,"\"}");
    reset(); uploading=true; stage=0; custom_reply=huge;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_ERR_INVALID_SIZE);
    assert(reply.overflow && opens==1 && !stage); pass("oversized JSON keeps its error");
    reset(); uploading=true; stage=0; ticks_us=360000000;
    assert(camera_modem_upload_image(image_body,url,&reply,&status,&stage)==ESP_ERR_TIMEOUT);
    assert(!opens && !stage); pass("wake budget exhausted before TCP open");
    printf("HTTP_TRANSPORT_PASS %d scenarios\n",cases);return 0;
}
