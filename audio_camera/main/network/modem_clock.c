/* 统一将模组时钟和 HTTP 日期转成 UTC。
 * 各固件可能以本地时间或 UTC 返回相同的时区标记，须按型号和可信参考时间选择解释方式。 */
#include "modem_clock.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static bool leap(int year)
{
    return year%4 == 0 && (year%100 != 0 || year%400 == 0);
}

bool camera_clock_valid(time_t utc)
{
    /* Ignore an uninitialized/default clock and dates outside supported range. */
    /* ESP-IDF 4.4 uses signed 32-bit time_t; cap before its 2038 rollover. */
    return utc >= (time_t)1704067200 && utc <= (time_t)2145916799;
}

// 解析日期和时区并检查日历边界，按固件约定决定是否扣除时区偏移。
bool camera_modem_clock_parse(const char *reply, bool fields_are_utc, time_t *utc)
{
    if (!reply || !utc) return false;
    const char *clock = strstr(reply, "+CCLK:");
    if (!clock) return false;
    int year, month, day, hour, minute, second, consumed = 0;
    if (sscanf(clock, "+CCLK: \"%4d/%2d/%2d,%2d:%2d:%2d%n", &year, &month,
               &day, &hour, &minute, &second, &consumed) != 6 || consumed == 0) return false;
    const char *suffix = clock+consumed;
    int quarter_hours = 0;
    if (*suffix == '+' || *suffix == '-') {
        int zone_length = 0;
        if (sscanf(suffix, "%3d%n", &quarter_hours, &zone_length) != 1 || zone_length < 2)
            return false;
        suffix += zone_length;
    }
    if (*suffix != '"' || quarter_hours < -48 || quarter_hours > 56) return false;
    /* The modem's unset clock is 70/01/01 (1970), never a valid 2070 date. */
    if (year >= 70 && year <= 99) year += 1900;
    else if (year >= 0 && year <= 69) year += 2000;
    if (year < 2024 || year > 2099 || month < 1 || month > 12 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
        return false;
    static const int month_days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int days_in_month = month_days[month-1] + (month == 2 && leap(year));
    if (day < 1 || day > days_in_month) return false;
    int64_t days = 0;
    for (int y = 1970; y < year; ++y) days += leap(y) ? 366 : 365;
    for (int m = 1; m < month; ++m) days += month_days[m-1] + (m == 2 && leap(year));
    days += day-1;
    int64_t seconds = days*86400 + hour*3600 + minute*60 + second;
    if (!fields_are_utc) seconds -= quarter_hours*15*60;
    time_t parsed = (time_t)seconds;
    if ((int64_t)parsed != seconds || !camera_clock_valid(parsed)) return false;
    *utc = parsed;
    return true;
}

// 只接受完整、可验证的新鲜响应头，避免缓存时间污染设备时钟。
bool camera_http_date_parse(const char *response, time_t *utc)
{
    if (!response || !utc) return false;
    const char *http = strstr(response, "HTTP/1.");
    const char *end = http ? strstr(http, "\r\n\r\n") : NULL;
    int status;
    if (!end || sscanf(http, "HTTP/%*s %d", &status) != 1 || status < 200 || status >= 500)
        return false;
    const char *line = strstr(http, "\r\n");
    time_t date = 0;
    bool found = false;
    while (line && line < end) {
        line += 2;
        const char *next = strstr(line, "\r\n");
        if (!next || next > end) return false;
        if (strncasecmp(line, "Age:", 4) == 0) {
            int age = -1, consumed = 0;
            if (sscanf(line+4, " %d%n", &age, &consumed) != 1 || age != 0 ||
                line+4+consumed != next) return false;
        }
        if (strncasecmp(line, "Date:", 5) == 0) {
            if (found) return false;
            char weekday[4], month[4], zone[4];
            int day, year, hour, minute, second, consumed = 0;
            if (sscanf(line+5, " %3[A-Za-z], %2d %3[A-Za-z] %4d %2d:%2d:%2d %3[A-Za-z]%n",
                       weekday, &day, month, &year, &hour, &minute, &second, zone, &consumed) != 8 ||
                line+5+consumed != next || strcmp(zone, "GMT") != 0) return false;
            static const char *months[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                           "Jul","Aug","Sep","Oct","Nov","Dec"};
            static const char *weekdays[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
            int month_number = 0, weekday_number = -1;
            for (int i = 0; i < 12; ++i) if (!strcmp(month, months[i])) month_number = i+1;
            for (int i = 0; i < 7; ++i) if (!strcmp(weekday, weekdays[i])) weekday_number = i;
            if (!month_number || weekday_number < 0) return false;
            char modem_date[80];
            snprintf(modem_date, sizeof(modem_date), "+CCLK: \"%04d/%02d/%02d,%02d:%02d:%02d+00\"",
                     year, month_number, day, hour, minute, second);
            if (!camera_modem_clock_parse(modem_date, true, &date)) return false;
            struct tm calendar;
            if (!gmtime_r(&date, &calendar) || calendar.tm_wday != weekday_number) return false;
            found = true;
        }
        line = next;
    }
    if (!found) return false;
    *utc = date;
    return true;
}


camera_clock_mode_t camera_modem_clock_mode(const char *firmware)
{
    if (!firmware) return CAMERA_CLOCK_UNVERIFIED;
    /* Do not extend a firmware-specific UTC quirk to the whole ML307 family. */
    const char *verified[] = {"ML307R-DC-MBRH0S01", "ML307C-DC-CN-MBRH0S00"};
    for (unsigned i = 0; i < sizeof(verified)/sizeof(verified[0]); ++i) {
        const char *p = strstr(firmware, verified[i]);
        if (p && (p == firmware || p[-1] == ' ' || p[-1] == '"') &&
            (!p[strlen(verified[i])] || p[strlen(verified[i])] == ' ' || p[strlen(verified[i])] == '"'))
            return CAMERA_CLOCK_UTC_FIELDS;
    }
    /* Quectel implements the standard local fields + quarter-hour offset form. */
    if (strstr(firmware, "EC800E") || strstr(firmware, "EG800")) return CAMERA_CLOCK_LOCAL_FIELDS;
    return CAMERA_CLOCK_UNVERIFIED;
}

// 分别计算两种时钟解释与参考值的偏差，无法可靠判断时禁用模组时钟兜底。
bool camera_modem_clock_resolve(const char *reply, time_t reference, camera_clock_mode_t *mode)
{
    if (!mode || !camera_clock_valid(reference)) return false;
    time_t as_utc, as_local;
    bool utc_ok = camera_modem_clock_parse(reply, true, &as_utc);
    bool local_ok = camera_modem_clock_parse(reply, false, &as_local);
    int64_t utc_delta = utc_ok ? (int64_t)as_utc-reference : INT64_MAX;
    int64_t local_delta = local_ok ? (int64_t)as_local-reference : INT64_MAX;
    if (utc_delta < 0) utc_delta = -utc_delta;
    if (local_delta < 0) local_delta = -local_delta;
    if (utc_delta > 120 && local_delta > 120) return false;
    if (utc_delta == local_delta && *mode != CAMERA_CLOCK_UNVERIFIED) return true;
    *mode = utc_delta < local_delta ? CAMERA_CLOCK_UTC_FIELDS : CAMERA_CLOCK_LOCAL_FIELDS;
    return true;
}

time_t camera_clock_build_floor(void)
{
    char month[4]; int day, year;
    if (sscanf(__DATE__, "%3s %d %d", month, &day, &year) != 3) return (time_t)1704067200;
    const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *p = strstr(months, month);
    if (!p) return (time_t)1704067200;
    char reply[80]; time_t floor;
    snprintf(reply, sizeof(reply), "+CCLK: \"%04d/%02d/%02d,00:00:00+00\"", year, (int)(p-months)/3+1, day);
    if (!camera_modem_clock_parse(reply, true, &floor)) return (time_t)1704067200;
    /* Builds can run in a time zone up to UTC+14. */
    return floor-14*3600;
}
