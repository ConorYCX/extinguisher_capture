#pragma once
#include "esp_err.h"
#include "freertos/task.h"
#include <stddef.h>
#define UART_NUM_1 1
#define UART_DATA_8_BITS 8
#define UART_PARITY_DISABLE 0
#define UART_STOP_BITS_1 1
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_APB 0
#define UART_PIN_NO_CHANGE -1
typedef struct { int baud_rate, data_bits, parity, stop_bits, flow_ctrl, source_clk; } uart_config_t;
int uart_read_bytes(int port, void *out, unsigned length, unsigned ticks);
int uart_write_bytes(int port, const void *data, size_t length);
esp_err_t uart_flush_input(int port);
esp_err_t uart_driver_install(int port, int rx, int tx, int queue, void *handle, int flags);
esp_err_t uart_param_config(int port, const uart_config_t *config);
esp_err_t uart_set_pin(int port, int tx, int rx, int rts, int cts);
esp_err_t uart_driver_delete(int port);
