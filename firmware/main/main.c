#include <string.h>
#include "nvs_flash.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "esp32_mux_proto.h"
#include "mux_transport.h"
#include "wifi_bridge.h"
#include "bt_vhci_bridge.h"

#define FW_VERSION_STR "1.0.0"

static uint8_t s_wifi_mac[ESP32_ETH_ALEN];
static uint8_t s_bt_mac[ESP32_ETH_ALEN];
static uint32_t s_caps = 0;

static void handle_ctrl_frame(uint16_t seq, const uint8_t *payload, uint16_t len)
{
	const struct esp32_ctrl_hdr *hdr;
	const uint8_t *body;
	uint16_t body_len;

	if (len < sizeof(*hdr))
		return;

	hdr = (const struct esp32_ctrl_hdr *)payload;
	body = payload + sizeof(*hdr);
	body_len = (uint16_t)(len - sizeof(*hdr));

	switch (hdr->op) {
	case ESP32_CTRL_CMD_HELLO: {
		struct esp32_hello_resp resp;

		memset(&resp, 0, sizeof(resp));
		esp32_put_le32((emux_u8 *)&resp.magic, ESP32_MUX_MAGIC);
		resp.proto_ver = ESP32_MUX_PROTO_VERSION;
		resp.chip_id = 1; /* Classic ESP32 */
		esp32_put_le32((emux_u8 *)&resp.caps, s_caps);
		esp32_put_le32((emux_u8 *)&resp.max_baud, ESP32_MUX_DEFAULT_BAUD);
		memcpy(resp.wifi_mac, s_wifi_mac, ESP32_ETH_ALEN);
		memcpy(resp.bt_mac, s_bt_mac, ESP32_ETH_ALEN);
		strncpy(resp.fw_ver, FW_VERSION_STR, sizeof(resp.fw_ver) - 1);
		(void)mux_send_ctrl_resp(hdr->op, ESP32_STATUS_OK, seq,
					 &resp, sizeof(resp));
		break;
	}

	case ESP32_CTRL_CMD_PING: {
		struct esp32_ping_resp resp;

		esp32_put_le32((emux_u8 *)&resp.uptime_ms,
			       (uint32_t)(esp_timer_get_time() / 1000ULL));
		esp32_put_le32((emux_u8 *)&resp.free_heap,
			       (uint32_t)esp_get_free_heap_size());
		(void)mux_send_ctrl_resp(hdr->op, ESP32_STATUS_OK, seq,
					 &resp, sizeof(resp));
		break;
	}

	case ESP32_CTRL_CMD_WIFI_POWER: {
		uint8_t st = ESP32_STATUS_EINVAL;

		if (body_len >= sizeof(struct esp32_wifi_power_req)) {
			const struct esp32_wifi_power_req *r =
				(const struct esp32_wifi_power_req *)body;
			st = wifi_bridge_set_power(r->enable);
		}
		(void)mux_send_ctrl_resp(hdr->op, st, seq, NULL, 0);
		break;
	}

	case ESP32_CTRL_CMD_WIFI_SCAN: {
		const struct esp32_wifi_scan_req *r =
			(body_len >= sizeof(struct esp32_wifi_scan_req)) ?
			(const struct esp32_wifi_scan_req *)body : NULL;
		uint8_t st = wifi_bridge_scan(r);

		(void)mux_send_ctrl_resp(hdr->op, st, seq, NULL, 0);
		break;
	}

	case ESP32_CTRL_CMD_WIFI_CONNECT: {
		uint8_t st = ESP32_STATUS_EINVAL;

		if (body_len >= sizeof(struct esp32_wifi_connect_req)) {
			const struct esp32_wifi_connect_req *r =
				(const struct esp32_wifi_connect_req *)body;
			st = wifi_bridge_connect(r);
		}
		(void)mux_send_ctrl_resp(hdr->op, st, seq, NULL, 0);
		break;
	}

	case ESP32_CTRL_CMD_WIFI_DISCONNECT: {
		uint8_t st = wifi_bridge_disconnect();

		if (seq != 0)
			(void)mux_send_ctrl_resp(hdr->op, st, seq, NULL, 0);
		break;
	}

	case ESP32_CTRL_CMD_WIFI_STATUS: {
		struct esp32_wifi_status_resp resp;
		uint8_t st = wifi_bridge_get_status(&resp);

		(void)mux_send_ctrl_resp(hdr->op, st, seq, &resp, sizeof(resp));
		break;
	}

	case ESP32_CTRL_CMD_WIFI_TX_POWER: {
		uint8_t st = ESP32_STATUS_EINVAL;

		if (body_len >= sizeof(struct esp32_wifi_tx_power_req)) {
			const struct esp32_wifi_tx_power_req *r =
				(const struct esp32_wifi_tx_power_req *)body;
			st = wifi_bridge_set_tx_power(r->power_qdbm);
		}
		(void)mux_send_ctrl_resp(hdr->op, st, seq, NULL, 0);
		break;
	}

	case ESP32_CTRL_CMD_BT_RESET:
		bt_vhci_bridge_reset();
		if (seq != 0)
			(void)mux_send_ctrl_resp(hdr->op, ESP32_STATUS_OK, seq,
						 NULL, 0);
		break;

	default:
		if (seq != 0)
			(void)mux_send_ctrl_resp(hdr->op, ESP32_STATUS_ENOTSUP,
						 seq, NULL, 0);
		break;
	}
}

static void on_mux_frame(uint8_t channel, uint8_t flags, uint16_t seq,
			 const uint8_t *payload, uint16_t len)
{
	(void)flags;
	switch (channel) {
	case ESP32_CH_CTRL:
		handle_ctrl_frame(seq, payload, len);
		break;
	case ESP32_CH_WIFI_DATA:
		wifi_bridge_handle_tx(payload, len);
		break;
	case ESP32_CH_BT_HCI:
		bt_vhci_bridge_handle_tx(payload, len);
		break;
	default:
		break;
	}
}

void app_main(void)
{
	esp_err_t err;

	/* Suppress logs immediately so UART0 only carries SLIP mux frames */
	esp_log_level_set("*", ESP_LOG_NONE);

	err = nvs_flash_init();
	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		(void)nvs_flash_erase();
		(void)nvs_flash_init();
	}

	/* Bring up Wi-Fi and BT bridges BEFORE starting UART mux so the very
	 * first HELLO reply always reports final MACs and capabilities.
	 */
	if (wifi_bridge_init(s_wifi_mac) == ESP_OK) {
		s_caps |= ESP32_CAP_WIFI;
#if defined(CONFIG_ESP_WIFI_WPA3_SAE) || defined(CONFIG_ESP_WIFI_ENABLE_WPA3_SAE)
		s_caps |= ESP32_CAP_WPA3_SAE;
#endif
	}

	if (bt_vhci_bridge_init(s_bt_mac) == ESP_OK)
		s_caps |= (ESP32_CAP_BT_CLASSIC | ESP32_CAP_BT_BLE);

	if (mux_transport_init(ESP32_MUX_DEFAULT_BAUD, on_mux_frame) != ESP_OK)
		return;
}
