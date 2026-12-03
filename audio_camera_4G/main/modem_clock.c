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
