#pragma once
#include <stdbool.h>
#include <time.h>

/* UTC-field mode is a verified ML307R-DC-MBRH0S01 firmware quirk. */
bool camera_modem_clock_parse(const char *reply, bool fields_are_utc, time_t *utc);
bool camera_clock_valid(time_t utc);
/* Parse only a complete HTTP response header, never a Date string in its body. */
bool camera_http_date_parse(const char *response, time_t *utc);
