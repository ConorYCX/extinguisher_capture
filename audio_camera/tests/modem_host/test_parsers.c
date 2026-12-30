#include "compat.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "modem_clock.h"
#include "modem_at.h"
#define ESP_LOGI(tag, ...) do { printf(__VA_ARGS__); puts(""); } while(0)
#include "../time_sync_diagnostics.h"
/* The parser does not use wall time, but compat shares the workflow harness ABI. */
time_t camera_test_time(time_t *out) { if(out)*out=0; return 0; }
int main(void) {
    camera_clock_regression_checks();
    int stat, type, cause;
    assert(camera_at_registration("+CEREG: 3,0\r\n",&stat,&type,&cause) && stat==0);
    assert(camera_at_registration("+CEREG: 3\r\n",&stat,&type,&cause) && stat==3);
    assert(camera_at_registration("+CEREG: 3,\"1234\",\"12345678\",7,0,15\r\n",&stat,&type,&cause));
    assert(stat==3 && type==0 && cause==15);
    assert(camera_at_result("\r\nO")==CAMERA_AT_PENDING);
    assert(camera_at_result("\r\nOK")==CAMERA_AT_PENDING);
    assert(camera_at_result("\r\nOK\r\n")==CAMERA_AT_OK);
    assert(camera_at_result("\r\n+CME ERROR: 10\r\n")==CAMERA_AT_ERROR);
    assert(camera_at_result("\r\nNOT_OK\r\n")==CAMERA_AT_PENDING);
    assert(camera_at_result("\r\nOK\r\nERROR\r\n")==CAMERA_AT_ERROR);
    const char *complete="AT+GSN=1\r\n+GSN: \"123456789012345\"\r\nOK\r\n";
    for(size_t i=0;i<strlen(complete)-2;++i) {
        char split[128];memcpy(split,complete,i);split[i]=0;
        assert(camera_at_result(split)==CAMERA_AT_PENDING);
    }
    char out[96]="unchanged";
    assert(camera_at_identifier(complete,"+GSN:",15,15,true,out,sizeof(out)));
    assert(!strcmp(out,"123456789012345"));
    assert(!camera_at_identifier("AT+CGSN\r\n1234567890123456\r\nOK\r\n",NULL,15,15,true,out,sizeof(out)));
    assert(!camera_at_identifier("\r\nERROR\r\n",NULL,5,65,false,out,sizeof(out)));
    assert(!camera_at_identifier("\r\n+UNRELATED: 123456789012345\r\nOK\r\n","+GSN:",15,15,true,out,sizeof(out)));
    assert(camera_at_identifier("\r\n+ICCID:\"8986001234567890123F\"\r\nOK\r\n","+ICCID:",18,22,true,out,sizeof(out)));
    assert(camera_at_identifier("+ICCID: 898604D7152680000001\r\n","+ICCID:",18,22,true,out,sizeof(out)));
    assert(!strcmp(out,"898604D7152680000001"));
    assert(!camera_at_identifier("+ICCID: 898604Z7152680000001\r\n","+ICCID:",18,22,true,out,sizeof(out)));
    assert(!camera_at_identifier("+GSN: 12345678901234D\r\n","+GSN:",15,15,true,out,sizeof(out)));
    assert(!camera_at_identifier(complete,"+GSN:",15,15,true,out,5));
    assert(camera_at_model("AT+CGMR\r\n+CGMR: \"ML307C-DC-CN-MBRH0S00\"\r\nOK\r\n",out,sizeof(out)));
    assert(!strcmp(out,"ML307C-DC-CN-MBRH0S00"));
    assert(!camera_at_model("AT+CGMR=ML307C\r\nOK\r\n",out,sizeof(out)));
    int rssi=99;
    assert(camera_at_signal("\r\n+CSQ: 10,99\r\nOK\r\n",&rssi)&&rssi==10);
    assert(!camera_at_signal("\r\n+CSQ: 45,99\r\nOK\r\n",&rssi));
    assert(!camera_at_signal("\r\n+CSQ: 10,99junk\r\nOK\r\n",&rssi));
    assert(camera_at_sim_state("\r\n+CPIN: READY\r\nOK\r\n")==CAMERA_SIM_READY);
    assert(camera_at_sim_state("\r\n+CPIN: SIM PIN\r\nOK\r\n")==CAMERA_SIM_PIN);
    assert(camera_at_sim_state("\r\n+CME ERROR: SIM PUK required\r\n")==CAMERA_SIM_PUK);
    assert(camera_at_sim_state("\r\n+CME ERROR: 10\r\n")==CAMERA_SIM_MISSING);
    assert(camera_at_sim_state("\r\n+CPIN: NOT READY\r\nOK\r\n")==CAMERA_SIM_WAIT);
    assert(camera_modem_clock_mode("ML307C-DC-CN-MBRH0S00")==CAMERA_CLOCK_UTC_FIELDS);
    assert(camera_modem_clock_mode("ML307R-DC-MBRH0S01")==CAMERA_CLOCK_UTC_FIELDS);
    assert(camera_modem_clock_mode("ML307C-DC-CN-MBRH0S001")==CAMERA_CLOCK_UNVERIFIED);
    assert(camera_modem_clock_mode("ML307C-other")==CAMERA_CLOCK_UNVERIFIED);
    assert(camera_modem_clock_mode("EC800E-test")==CAMERA_CLOCK_LOCAL_FIELDS);
    time_t utc; assert(camera_modem_clock_parse("+CCLK: \"26/12/08,13:32:45+32\"",true,&utc));
    camera_clock_mode_t mode=CAMERA_CLOCK_UNVERIFIED;
    assert(camera_modem_clock_resolve("+CCLK: \"26/12/08,13:32:45+32\"",utc,&mode)&&mode==CAMERA_CLOCK_UTC_FIELDS);
    mode=CAMERA_CLOCK_UNVERIFIED;
    assert(camera_modem_clock_resolve("+CCLK: \"26/12/08,21:32:45+32\"",utc,&mode)&&mode==CAMERA_CLOCK_LOCAL_FIELDS);
    assert(!camera_modem_clock_resolve("+CCLK: \"26/12/08,01:00:00+32\"",utc,&mode));
    assert(camera_clock_valid((time_t)2145916799)); assert(!camera_clock_valid((time_t)2145916800));
    assert(camera_clock_valid(camera_clock_build_floor()));
    puts("AT_AND_CLOCK_PARSERS_PASS"); return 0;
}
