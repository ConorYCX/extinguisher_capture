/* 接口约定：统一将模组时钟和 HTTP 日期转成 UTC。
 * 各固件可能以本地时间或 UTC 返回相同的时区标记，须按型号和可信参考时间选择解释方式。 */
#pragma once
#include <stdbool.h>
#include <time.h>

typedef enum {
    CAMERA_CLOCK_UNVERIFIED, CAMERA_CLOCK_UTC_FIELDS, CAMERA_CLOCK_LOCAL_FIELDS
} camera_clock_mode_t;
/* UTC-field quirks are scoped to the exact firmware signatures observed on hardware. */
camera_clock_mode_t camera_modem_clock_mode(const char *firmware);
/* Infer the interpretation only when it agrees with an independent time source. */
bool camera_modem_clock_resolve(const char *reply, time_t reference, camera_clock_mode_t *mode);
/* Build date is only a lower sanity bound; it is never used as upload time. */
time_t camera_clock_build_floor(void);
bool camera_modem_clock_parse(const char *reply, bool fields_are_utc, time_t *utc);
bool camera_clock_valid(time_t utc);
/* Parse only a complete HTTP response header, never a Date string in its body. */
bool camera_http_date_parse(const char *response, time_t *utc);
