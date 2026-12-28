#ifndef _WIFI_BRIDGE_H_
#define _WIFI_BRIDGE_H_

#include <stdint.h>
#include "esp_err.h"
#include "esp32_mux_proto.h"

esp_err_t wifi_bridge_init(uint8_t out_mac[ESP32_ETH_ALEN]);
void wifi_bridge_handle_tx(const uint8_t *eth_frame, uint16_t len);
uint8_t wifi_bridge_set_power(uint8_t enable);
uint8_t wifi_bridge_scan(const struct esp32_wifi_scan_req *req);
uint8_t wifi_bridge_connect(const struct esp32_wifi_connect_req *req);
uint8_t wifi_bridge_disconnect(void);
uint8_t wifi_bridge_get_status(struct esp32_wifi_status_resp *resp);
uint8_t wifi_bridge_set_tx_power(int8_t power_qdbm);

#endif /* _WIFI_BRIDGE_H_ */
