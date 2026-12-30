/* Run the actual production coordinator with a deterministic UART/network. */
#include "compat.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "../../main/network/modem_start.c"

char modem_imei[66], modem_sn[66], modem_iccid[66], modem_imsi[66];
int modem_rssi;
float modem_vbat_value;
static int64_t ticks_us, set_tick;
static time_t base_utc, applied_utc;
static bool native, is_quectel;
static char incoming[2048];
static size_t incoming_at;
static int fragment, sim_mode, rf_off, rf_on, http_calls, cclk_calls, signal;
static bool never_attach, late_attach, http_fail, frozen_clock, stale_clock, local_fields, wrong_clock;
static bool fast_http_fail;
static bool optional_fail, silent_at, missing_imei, cf_on_fail, nvs_fail;
static int test_reg_status, auto_selections;
static bool attach_after_selection;
static int attach_requests;
static bool needs_attach_request;
static uint64_t stored_floor;
static const char *test_firmware;
static int passed;
static int power_ons;
static bool no_ip;
static int detached_polls;
static bool allow_survey, no_service, survey_empty;
static int surveys;
static bool stall_after_request, slow_registration;
static int64_t rf_started;
static bool sim_lost_during_search;
static int64_t power_off_at;

void camera_test_log(const char *tag, const char *format, ...) { (void)tag; (void)format; }
const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? "ESP_OK" : "TEST_ERROR"; }
int64_t esp_timer_get_time(void) { ticks_us += 100; return ticks_us; }
void vTaskDelay(unsigned ticks) { ticks_us += ticks ? (int64_t)ticks*10000 : 100; }
time_t camera_test_time(time_t *out) {
    time_t result = applied_utc ? applied_utc+(ticks_us-set_tick)/1000000 : 0;
    if(out) *out=result; return result;
}
int camera_test_settimeofday(const struct timeval *tv, const void *zone) {
    (void)zone; applied_utc=tv->tv_sec; set_tick=ticks_us; return 0;
}
esp_err_t gpio_config(const gpio_config_t *config) { (void)config; return ESP_OK; }
esp_err_t gpio_set_level(int pin, int level) {
    if (pin == 45 && !level) power_off_at = ticks_us;
    if (pin == 45 && level) {
        ++power_ons;
        if (sim_lost_during_search && power_ons == 2) {
            assert(ticks_us-power_off_at >= 5000000);
            never_attach=false;
        }
    }
    return ESP_OK;
}
esp_err_t uart_driver_install(int p,int rx,int tx,int q,void *h,int f) { return ESP_OK; }
esp_err_t uart_driver_delete(int p) { return ESP_OK; }
esp_err_t uart_set_pin(int p,int tx,int rx,int rts,int cts) { return ESP_OK; }
esp_err_t uart_param_config(int p,const uart_config_t *c) { return ESP_OK; }
esp_err_t modem_board_init(modem_config_t *config) { (void)config; return ESP_OK; }
esp_err_t modem_board_get_signal_quality(int *rssi,int *ber) { *rssi=signal; *ber=99; return ESP_OK; }
bool camera_modem_native_http(void) { return native; }
bool camera_modem_is_quectel(void) { return is_quectel; }
void camera_modem_native_disable(void) { native=false; is_quectel=false; }
void camera_modem_native_enable(void) { native=true; is_quectel=false; }
void camera_modem_quectel_enable(void) { native=true; is_quectel=true; }
esp_err_t nvs_open(const char *name,int mode,nvs_handle_t *handle) { *handle=1; return nvs_fail ? ESP_FAIL : ESP_OK; }
esp_err_t nvs_get_u64(nvs_handle_t h,const char *key,uint64_t *value) { *value=stored_floor; return ESP_OK; }
esp_err_t nvs_set_u64(nvs_handle_t h,const char *key,uint64_t value) { stored_floor=value; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { return ESP_OK; }
void nvs_close(nvs_handle_t h) { }
esp_err_t uart_flush_input(int port) { incoming[0]=0; incoming_at=0; return ESP_OK; }
int uart_read_bytes(int port,void *out,unsigned size,unsigned ticks) {
    ticks_us += 1000;
    size_t left = strlen(incoming+incoming_at);
    if (!left) { ticks_us += (int64_t)ticks*10000; return 0; }
    if (size>left) size=(unsigned)left;
    if (size>(unsigned)fragment) size=(unsigned)fragment;
    memcpy(out,incoming+incoming_at,size); incoming_at+=size;
    return (int)size;
}
int uart_write_bytes(int port,const void *data,size_t length) {
    char command[256]; assert(length<sizeof(command)); memcpy(command,data,length); command[length]=0;
    incoming_at=0; incoming[0]=0;
    if(silent_at || (stall_after_request && attach_requests && power_ons==1)) return (int)length;
    assert(!strstr(command,"CPIN=") && !strstr(command,"CGDCONT="));
    if(!strcmp(command,"AT+CGMR\r")) snprintf(incoming,sizeof(incoming),"\r\n%s\r\nOK\r\n",test_firmware);
    else if(!strcmp(command,"AT+CGPADDR=1\r"))
        snprintf(incoming,sizeof(incoming),"\r\n+CGPADDR: 1,\"%s\"\r\nOK\r\n",no_ip?"0.0.0.0":"10.1.2.3");
    else if(!strcmp(command,"AT+CPIN?\r")) {
        if (sim_lost_during_search && power_ons==1 && ticks_us>3500000) {
            strcpy(incoming,"\r\n+CME ERROR: SIM not inserted\r\n");
            return (int)length;
        }
        const char *sim = sim_mode==1 ? "+CPIN: SIM PIN" : sim_mode==2 ? "+CPIN: SIM PUK" :
                          sim_mode==3 ? "+CME ERROR: 10" : sim_mode==4 ? "+CME ERROR: 14" : "+CPIN: READY";
        snprintf(incoming,sizeof(incoming),"\r\n%s\r\n%s\r\n",sim,sim_mode>=3 ? "" : "OK");
    } else if(!strcmp(command,"AT+CGATT?\r"))
        snprintf(incoming,sizeof(incoming),"\r\n+CGATT: %d\r\nOK\r\n",
                 (!slow_registration || (rf_on && ticks_us-rf_started>=28000000)) &&
                 !never_attach && (detached_polls == 0 || --detached_polls == 0) && (!late_attach || rf_on) && (!attach_after_selection || auto_selections)
                 && (!needs_attach_request || attach_requests));
    else if(!strcmp(command,"AT+CGATT=1\r")) { ++attach_requests; strcpy(incoming,"\r\nOK\r\n"); }
    else if(!strcmp(command,"AT+CEREG?\r")) {
        if (test_reg_status == 0) strcpy(incoming,"\r\n+CEREG: 3,0\r\nOK\r\n");
        else snprintf(incoming,sizeof(incoming),"\r\n+CEREG: 3,%d,\"1234\",\"12345678\",7,0,7\r\nOK\r\n",test_reg_status);
    }
    else if(!strcmp(command,"AT+CFUN=0\r")) { ++rf_off; strcpy(incoming,"\r\nOK\r\n"); }
    else if(!strcmp(command,"AT+CFUN=1\r")) { ++rf_on; rf_started=ticks_us; no_ip=false; if(!cf_on_fail) strcpy(incoming,"\r\nOK\r\n"); }
    else if(!strcmp(command,"AT+COPS?\r")) strcpy(incoming,no_service ?
        "\r\n+CME ERROR: no network service\r\n" : "\r\n+COPS: 0\r\nOK\r\n");
    else if(!strcmp(command,"AT+COPS=?\r")) {
        assert(allow_survey && ++surveys==1);
        if (survey_empty) { strcpy(incoming,"\r\nERROR\r\n"); return (int)length; }
        never_attach=false;
        strcpy(incoming,"\r\n+COPS: (1,\"Example\",\"EX\",\"00101\",7)\r\nOK\r\n");
    }
    else if(!strcmp(command,"AT+COPS=0\r")) { ++auto_selections; strcpy(incoming,slow_registration ? "\r\nERROR\r\n" : "\r\nOK\r\n"); }
    else if(!strcmp(command,"AT+CCLK?\r")) {
        ++cclk_calls;
        time_t epoch = base_utc + (frozen_clock ? 0 : ticks_us/1000000) + (local_fields?28800:0) + (wrong_clock?7200:0);
        if(stale_clock) epoch=1704067200;
        struct tm calendar; gmtime_r(&epoch,&calendar);
        snprintf(incoming,sizeof(incoming),"\r\n+CCLK: \"%02d/%02d/%02d,%02d:%02d:%02d+32\"\r\nOK\r\n",
                 calendar.tm_year%100,calendar.tm_mon+1,calendar.tm_mday,calendar.tm_hour,calendar.tm_min,calendar.tm_sec);
    } else if(!strcmp(command,"AT+CSQ\r")) snprintf(incoming,sizeof(incoming),"\r\n+CSQ: %d,99\r\nOK\r\n",signal);
    else if(!strcmp(command,"AT+MADC=0\r")) strcpy(incoming,"\r\n+MADC: 1300\r\nOK\r\n");
    else if(!strcmp(command,"AT+CBC\r")) strcpy(incoming,is_quectel?"\r\n+CBC: 0,75,4100\r\nOK\r\n":"\r\n+CBC: 4100\r\nOK\r\n");
    else if(!strcmp(command,"ATE0\r")||!strcmp(command,"AT+CMEE=2\r")) strcpy(incoming,"\r\nOK\r\n");
    else if(optional_fail || (missing_imei && (!strcmp(command,"AT+GSN=1\r")||!strcmp(command,"AT+CGSN\r")))) strcpy(incoming,"\r\nERROR\r\n");
    else if(!strcmp(command,"AT+GSN=1\r")) strcpy(incoming,"\r\n+GSN: 123456789012345\r\nOK\r\n");
    else if(!strcmp(command,"AT+CGSN\r")) strcpy(incoming,"\r\n123456789012345\r\nOK\r\n");
    else if(!strcmp(command,"AT+GSN=0\r")||!strcmp(command,"AT+CGSN=0\r")) strcpy(incoming,"\r\n+GSN: \"TEST-SERIAL-001\"\r\nOK\r\n");
    else if(!strcmp(command,"AT+QCCID\r")) strcpy(incoming,"\r\n+QCCID: 89860012345678901234\r\nOK\r\n");
    else if(!strcmp(command,"AT+ICCID\r")) strcpy(incoming,"\r\n+ICCID:89860012345678901234\r\nOK\r\n");
    else if(!strcmp(command,"AT+CIMI\r")) strcpy(incoming,"\r\n460001234567890\r\nOK\r\n");
    else strcpy(incoming,"\r\nERROR\r\n");
    return (int)length;
}
esp_err_t camera_modem_http_time(const char *host,const char *path,unsigned budget,time_t *out) {
    ++http_calls;
    if(http_fail) { ticks_us+=fast_http_fail ? 1000 : (int64_t)budget*1000; return ESP_ERR_TIMEOUT; }
    ticks_us+=800000;
    *out=base_utc+ticks_us/1000000; return ESP_OK;
}
static void reset(void) {
    slow_registration=stall_after_request=false; rf_started=0;
    no_ip=false; detached_polls=0;
    allow_survey=no_service=survey_empty=false; surveys=0;
    sim_lost_during_search=false; power_ons=0; power_off_at=0;
    ticks_us=0; applied_utc=0; set_tick=0;
    base_utc=camera_clock_build_floor()+3*86400;
    native=true; is_quectel=false; fragment=3; sim_mode=0; rf_off=rf_on=http_calls=cclk_calls=0; signal=18;
    never_attach=late_attach=http_fail=frozen_clock=stale_clock=local_fields=wrong_clock=false;
    optional_fail=silent_at=missing_imei=cf_on_fail=nvs_fail=fast_http_fail=false;
    test_reg_status=2;
    auto_selections=0; attach_after_selection=false;
    attach_requests=0; needs_attach_request=false;
    test_firmware="ML307C-DC-CN-MBRH0S00";
    strcpy(firmware,test_firmware); clock_mode=camera_modem_clock_mode(firmware);
    last_error="not_started"; floor_loaded=false; verified_floor=0; stored_floor=0; rtc_clock_magic=0; rtc_last_set=0;
    incoming[0]=0; incoming_at=0; modem_imei[0]=modem_sn[0]=modem_iccid[0]=modem_imsi[0]=0;
    modem_rssi=99; modem_vbat_value=0;
}
static void pass(const char *name) { ++passed; printf("PASS %s\n",name); }
int main(void) {
    reset(); native=false;
    assert(camera_modem_start(NULL)==ESP_OK); assert(native);
    assert(!strcmp(camera_modem_firmware(),test_firmware)); assert(strlen(modem_imei)==15);
    assert(camera_modem_sync_time(90000)==ESP_OK);
    assert(modem_rssi==18 && modem_vbat_value>4.0f); assert(strlen(modem_iccid)==20 && strlen(modem_imsi)==15 && modem_sn[0]);
    assert(http_calls==1 && cclk_calls==1); pass("fragmented startup, SIM identity, refreshed telemetry and HTTP cross-check");

    reset(); test_reg_status=0; needs_attach_request=true; allow_survey=survey_empty=true;
    assert(camera_modem_start(NULL)==ESP_OK);
    assert(attach_requests==1 && rf_off==0 && http_calls==0);
    assert(camera_modem_sync_time(120000)==ESP_OK && attach_requests==1);
    pass("detached ML307 joins before capture and is rechecked before upload");

    reset(); test_reg_status=0; never_attach=true;
    allow_survey=survey_empty=true;
    assert(camera_modem_start(NULL)==ESP_ERR_TIMEOUT);
    assert(surveys==1 && power_ons==2);
    assert(!native && !strcmp(camera_modem_last_error(),"network_not_attached"));
    assert(attach_requests==1 && rf_on==1 && auto_selections==1 && http_calls==0);
    never_attach=false;
    assert(camera_modem_start(NULL)==ESP_OK && native);
    assert(camera_modem_sync_time(120000)==ESP_OK && http_calls==1);
    pass("failed cold start stops before capture and a later boot can reconnect");

    reset(); test_reg_status=0; never_attach=allow_survey=no_service=true;
    assert(camera_modem_start(NULL)==ESP_OK && power_ons==1 && surveys==1 && !auto_selections);
    pass("unattended idle survey restores service without a power cycle");

    reset(); test_reg_status=0; needs_attach_request=stall_after_request=true;
    allow_survey=survey_empty=true;
    assert(camera_modem_start(NULL)==ESP_OK && power_ons==2 && !rf_on && attach_requests==1);
    pass("423 AT silence after attachment request recovers on one cold restart");

    reset(); test_reg_status=0; slow_registration=allow_survey=survey_empty=true;
    assert(camera_modem_start(NULL)==ESP_OK && power_ons==1 && rf_on==1 && auto_selections==1);
    assert(ticks_us-rf_started>=28000000 && ticks_us-rf_started<30000000);
    pass("423 automatic selection ERROR followed by attachment 28 seconds after RF restart");

    reset(); test_reg_status=2; never_attach=true;
    assert(camera_modem_start(NULL)==ESP_ERR_TIMEOUT && power_ons==2 && !rf_on && !surveys);
    assert(ticks_us<150000000);
    pass("active search avoids scan and RF toggle, cold retry stays bounded");

    reset(); never_attach=true; sim_lost_during_search=true;
    assert(camera_modem_start(NULL)==ESP_OK && native && power_ons==2);
    assert(!rf_on && !attach_requests && !auto_selections);
    assert(camera_modem_check_http()==ESP_OK && http_calls==1 && applied_utc);
    pass("SIM disappears during search, power cycle restores service and primary HTTP");

    reset(); sim_mode=3;
    assert(camera_modem_start(NULL)!=ESP_OK && power_ons==2 && !native);
    assert(!strcmp(last_error,"sim_missing") && !rf_on && !http_calls);
    pass("persistently missing SIM gets at most one power cycle");

    reset(); sim_mode=1;
    assert(camera_modem_start(NULL)!=ESP_OK && power_ons==1 && !rf_on);
    pass("locked SIM skips modem power retry");

    reset(); http_fail=true;
    assert(camera_modem_check_http()!=ESP_OK && !strcmp(last_error,"probe_http_failed"));
    assert(!applied_utc && http_calls==1 && !cclk_calls);
    pass("maintenance probe cannot pass on operator clock or backup host");

    reset(); never_attach=true; test_reg_status=0; allow_survey=true;
    assert(camera_modem_start_check(NULL)==ESP_OK && surveys==1 && power_ons==1);
    assert(!rf_on && !auto_selections && !attach_requests);
    pass("explicit maintenance check surveys idle modem, then verifies actual attachment");
    reset(); never_attach=true; test_reg_status=0; allow_survey=no_service=true;
    assert(camera_modem_start_check(NULL)==ESP_OK && surveys==1 && !auto_selections);
    pass("ML307R no network service permits a single read-only survey");

    reset(); never_attach=true; test_reg_status=3;
    assert(camera_modem_start_check(NULL)!=ESP_OK && power_ons==1 && !surveys);
    assert(!strcmp(last_error,"network_registration_denied"));
    pass("operator rejection skips survey and power retry");

    reset();
    assert(camera_modem_start(NULL)==ESP_OK && attach_requests==0);
    test_reg_status=1; needs_attach_request=true;
    assert(camera_modem_sync_time(120000)==ESP_OK);
    assert(attach_requests==1 && rf_on==0 && http_calls==1);
    pass("packet service lost during capture is requested again before time sync");

    reset();
    assert(camera_modem_start(NULL)==ESP_OK);
    test_reg_status=1; never_attach=true;
    assert(camera_modem_sync_time(120000)==ESP_ERR_TIMEOUT);
    assert(!strcmp(camera_modem_last_error(),"network_registered_not_attached"));
    assert(attach_requests==1 && http_calls==0 && applied_utc==0);
    pass("CGATT command OK alone does not authorize upload after loss of attachment");

    reset(); never_attach=true; test_reg_status=0;
    strcpy(incoming,"\r\n+CEREG: 3,\"1234\",\"12345678\",7,0,7\r\n");
    assert(camera_modem_sync_time(120000)==ESP_ERR_TIMEOUT);
    assert(registration_denied && registration_cause==7 && attach_requests==0 && auto_selections==0);
    pass("fragmented unsolicited denial survives the next UART query");

    reset(); modem_rssi=99; signal=10; http_fail=true;
    assert(camera_modem_sync_time(90000)==ESP_OK); assert(modem_rssi==10 && cclk_calls>=2);
    assert(http_calls==2 && !strcmp(last_error,"none")); pass("both HTTP sources fail, advancing verified CCLK remains usable");

    reset(); http_fail=true; fast_http_fail=true;
    strcpy(modem_imei,"123456789012345"); strcpy(modem_sn,"TESTSERIAL");
    strcpy(modem_iccid,"89860012345678901234"); strcpy(modem_imsi,"460001234567890");
    assert(camera_modem_sync_time(90000)==ESP_OK&&cclk_calls>=3);
    pass("immediate HTTP failures still allow a full clock progression observation");

    reset(); late_attach=true; http_fail=true;
    assert(camera_modem_sync_time(90000)==ESP_OK); assert(rf_off==1 && rf_on==1 && cclk_calls>=2);
    assert(ticks_us<=90010000); pass("one RF recovery followed by a fresh CCLK read");

    reset(); test_reg_status=0; attach_after_selection=true;
    assert(camera_modem_sync_time(90000)==ESP_OK);
    assert(rf_off==1&&rf_on==1&&auto_selections==1&&http_calls==1&&ticks_us<=90010000);
    pass("idle automatic registration resumes after one operator selection request");

    reset(); test_reg_status=0; never_attach=true;
    assert(camera_modem_sync_time(120000)==ESP_ERR_TIMEOUT);
    assert(rf_off==1 && rf_on==1 && auto_selections==1);
    assert(http_calls==0 && applied_utc==0 && ticks_us<=120010000);
    assert(!strcmp(last_error,"network_not_attached"));
    pass("persistent idle registration stops after one selection without uploading");

    reset(); never_attach=true;
    assert(camera_modem_sync_time(90000)!=ESP_OK); assert(rf_off==1&&rf_on==1&&http_calls==0&&applied_utc==0);
    assert(ticks_us<=90010000); assert(!strcmp(last_error,"network_not_attached")); pass("no registration: bounded recovery, no upload time");

    reset();never_attach=true;test_reg_status=3;
    assert(camera_modem_sync_time(90000)!=ESP_OK);
    assert(!strcmp(last_error,"network_registration_denied")&&http_calls==0&&applied_utc==0);
    assert(rf_off==1&&rf_on==1&&auto_selections==0&&ticks_us<=90010000);
    pass("network reject is distinct from missing SIM or clock failure; recovery stays bounded");

    reset();never_attach=true;test_reg_status=1;
    assert(camera_modem_sync_time(90000)!=ESP_OK);
    assert(!strcmp(last_error,"network_registered_not_attached")&&http_calls==0&&applied_utc==0);
    pass("registered but packet attachment failed is reported separately");

    for(int mode=1;mode<=3;++mode) {
        reset(); sim_mode=mode;
        assert(camera_modem_sync_time(90000)!=ESP_OK); assert(http_calls==0&&rf_off==0&&applied_utc==0);
    }
    pass("PIN, PUK and missing SIM fail with no PIN guessing or RF reset");

    reset(); sim_mode=4;
    assert(camera_modem_sync_time(90000)!=ESP_OK); assert(ticks_us<=8010000 && http_calls==0); pass("SIM busy uses bounded wait");

    reset(); http_fail=true; frozen_clock=true;
    assert(camera_modem_sync_time(90000)!=ESP_OK && applied_utc==0);
    assert(!strcmp(last_error,"clock_not_advancing_or_inconsistent")); pass("frozen but calendar-valid modem clock is rejected");

    reset(); http_fail=true; stale_clock=true;
    assert(camera_modem_sync_time(90000)!=ESP_OK&&applied_utc==0); pass("old calendar-valid CCLK is rejected");

    reset(); http_fail=true; clock_mode=CAMERA_CLOCK_UNVERIFIED;
    assert(camera_modem_sync_time(90000)!=ESP_OK&&applied_utc==0); pass("unknown firmware cannot guess UTC when Internet time is unavailable");

    reset(); clock_mode=CAMERA_CLOCK_UNVERIFIED; local_fields=true;
    assert(camera_modem_sync_time(90000)==ESP_OK&&clock_mode==CAMERA_CLOCK_LOCAL_FIELDS); pass("unknown firmware offset inferred against independent time");

    reset(); wrong_clock=true;
    assert(camera_modem_sync_time(90000)==ESP_OK&&clock_mode==CAMERA_CLOCK_UNVERIFIED);
    assert(applied_utc<base_utc+60); pass("wrong CCLK does not override real HTTP time");

    reset(); optional_fail=true;
    assert(camera_modem_sync_time(90000)==ESP_OK&&modem_iccid[0]==0&&modem_imsi[0]==0); pass("optional unsupported identity commands do not block images");

    reset(); silent_at=true; char reply[64];
    assert(query_at("AT+CSQ\r",reply,sizeof(reply),120000)==ESP_ERR_TIMEOUT);
    assert(reply[0]==0&&ticks_us<=130000); pass("silent UART query respects deadline");

    reset(); never_attach=true;
    assert(camera_modem_sync_time(10000)!=ESP_OK&&rf_off==0&&ticks_us<=10010000); pass("short total budget cannot trigger unsafe RF restart");

    reset(); never_attach=true; cf_on_fail=true;
    assert(camera_modem_sync_time(90000)!=ESP_OK&&rf_off==1&&rf_on==1);
    assert(!strcmp(last_error,"rf_enable_failed")&&ticks_us<=90010000); pass("RF enable failure is reported distinctly");

    reset(); stored_floor=(uint64_t)(base_utc+86400);
    assert(camera_modem_sync_time(90000)!=ESP_OK&&applied_utc==0); pass("persisted independently verified floor rejects backwards date");

    reset(); nvs_fail=true;
    assert(camera_modem_sync_time(90000)==ESP_OK&&applied_utc>0); pass("NVS write failure cannot invalidate a successful current synchronization");

    reset(); test_firmware="EC800E-CN-test"; local_fields=true; native=false;
    assert(camera_modem_start(NULL)==ESP_OK&&is_quectel);
    assert(camera_modem_sync_time(90000)==ESP_OK&&clock_mode==CAMERA_CLOCK_LOCAL_FIELDS);
    assert(modem_vbat_value>4.09f&&modem_vbat_value<4.11f); pass("Quectel local clock, QCCID and CBC parsing");

    reset(); test_firmware="Air780E-test"; native=false;
    assert(camera_modem_start(NULL)==ESP_OK&&!native&&modem_vbat_value>4.09f&&strlen(modem_imei)==15);
    signal=12; camera_modem_refresh_ppp_signal(); assert(modem_rssi==12); pass("PPP startup metadata and library-owned signal refresh");

    reset(); rtc_clock_magic=CLOCK_RTC_MAGIC; rtc_last_set=base_utc+3600; applied_utc=rtc_last_set; http_fail=true;
    assert(camera_modem_sync_time(90000)!=ESP_OK); pass("retained trusted RTC detects a stale running modem clock");

    reset(); test_reg_status=1;
    assert(camera_modem_start(NULL)==ESP_OK && camera_modem_check_link());
    no_ip=true;
    assert(!camera_modem_check_link() && !rf_on);
    pass("post-capture preflight detects lost IP before initial POST");
    reset(); test_reg_status=1; no_ip=true;
    unsigned cold=2;
    assert(camera_modem_recover_upload(&cold)!=ESP_OK && cold==3 && power_ons==1);
    pass("cold restart cannot authorize an image POST without an IP");

    unsigned stage=0;
    reset(); test_reg_status=1;
    assert(camera_modem_start(NULL)==ESP_OK);
    assert(camera_modem_recover_upload(&stage)==ESP_OK && stage==1 && !rf_on && power_ons==1);
    detached_polls=6;
    assert(camera_modem_recover_upload(&stage)==ESP_OK && stage==2 && !rf_on && !rf_off && !detached_polls);
    assert(camera_modem_recover_upload(&stage)==ESP_OK && stage==3 && power_ons==2 && native);
    assert(ticks_us-power_off_at>=5000000 && camera_modem_recover_upload(&stage)!=ESP_OK && power_ons==2);
    pass("brief detach recovers without CFUN, persistent transport failures allow one power cycle");
    reset(); stage=0; no_ip=true; test_reg_status=1;
    assert(camera_modem_recover_upload(&stage)==ESP_OK && stage==2 && rf_on==1);
    pass("missing IP escalates without attempting another POST on a broken link");
    reset(); stage=1; test_reg_status=3;
    assert(camera_modem_recover_upload(&stage)!=ESP_OK && !rf_off && !power_ons);
    pass("late registration rejection prevents a disruptive RF restart");
    reset(); stage=0; sim_mode=1;
    assert(camera_modem_recover_upload(&stage)!=ESP_OK && !power_ons && !rf_on);
    pass("locked SIM aborts upload recovery");
    reset(); stage=0; never_attach=true;
    assert(camera_modem_recover_upload(&stage)!=ESP_OK && stage==3 && power_ons==1 && !native);
    pass("no network after power cycle terminates recovery and releases UART");
    printf("MODEM_WORKFLOW_PASS %d scenarios\n",passed); return 0;
}
