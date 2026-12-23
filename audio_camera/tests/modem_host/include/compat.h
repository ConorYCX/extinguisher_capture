#pragma once
#include <time.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
static inline struct tm *camera_host_gmtime_r(const time_t *t, struct tm *out) { return gmtime_s(out,t)==0 ? out : NULL; }
static inline struct tm *camera_host_localtime_r(const time_t *t, struct tm *out) { return localtime_s(out,t)==0 ? out : NULL; }
#define gmtime_r camera_host_gmtime_r
#define localtime_r camera_host_localtime_r
#define tzset _tzset
static inline int camera_host_setenv(const char *key, const char *value, int overwrite) { (void)overwrite; return _putenv_s(key,value); }
#define setenv camera_host_setenv
#endif
/* Only tests override time(), never the production firmware build. */
time_t camera_test_time(time_t *out);
#define time camera_test_time
