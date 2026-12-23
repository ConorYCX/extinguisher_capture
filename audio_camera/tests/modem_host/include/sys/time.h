#pragma once
#include <time.h>
struct timeval { time_t tv_sec; long tv_usec; };
int camera_test_settimeofday(const struct timeval *, const void *);
#define settimeofday camera_test_settimeofday
