#ifndef _BT_VHCI_BRIDGE_H_
#define _BT_VHCI_BRIDGE_H_

#include <stdint.h>
#include "esp_err.h"
#include "esp32_mux_proto.h"

esp_err_t bt_vhci_bridge_init(uint8_t out_bd_addr[ESP32_ETH_ALEN]);
void bt_vhci_bridge_handle_tx(const uint8_t *h4_pkt, uint16_t len);
void bt_vhci_bridge_reset(void);

#endif /* _BT_VHCI_BRIDGE_H_ */
