#ifndef _MUX_TRANSPORT_H_
#define _MUX_TRANSPORT_H_

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp32_mux_proto.h"

typedef void (*mux_rx_cb_t)(uint8_t channel, uint8_t flags, uint16_t seq,
			    const uint8_t *payload, uint16_t len);

esp_err_t mux_transport_init(int baudrate, mux_rx_cb_t rx_cb);
esp_err_t mux_send_frame(uint8_t channel, uint8_t flags, uint16_t seq,
			 const uint8_t *payload, uint16_t len);
esp_err_t mux_send_ctrl_resp(uint8_t op, uint8_t status, uint16_t seq,
			     const void *body, uint16_t body_len);
esp_err_t mux_send_ctrl_evt(uint8_t op, const void *body, uint16_t body_len);

#endif /* _MUX_TRANSPORT_H_ */
