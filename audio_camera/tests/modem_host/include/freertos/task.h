#pragma once
#include <stdint.h>
/* Match the production 100 Hz tick, including sub-tick timeout behavior. */
#define pdMS_TO_TICKS(ms) ((ms)/10)
void vTaskDelay(unsigned ticks);
