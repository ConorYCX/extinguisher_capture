#pragma once
#include "esp_err.h"
#include "esp_event.h"
extern char modem_imei[66], modem_sn[66], modem_iccid[66], modem_imsi[66];
extern int modem_rssi;
typedef struct { esp_event_handler_t handler; int bulk_in_ep_addr, bulk_out_ep_addr, modem_model_code; } modem_config_t;
#define MODEM_DEFAULT_CONFIG() {0}
#define CONFIG_MODEM_USB_IN_EP_ADDR 1
#define CONFIG_MODEM_USB_OUT_EP_ADDR 2
#define CONFIG_CAMERA_TIME_HTTP_HOST "primary.test"
#define CONFIG_CAMERA_TIME_HTTP_BACKUP_HOST "backup.test"
esp_err_t modem_board_init(modem_config_t *config);
esp_err_t modem_board_get_signal_quality(int *rssi, int *ber);
