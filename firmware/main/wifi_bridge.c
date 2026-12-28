#include "wifi_bridge.h"
#include "mux_transport.h"

#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_private/wifi.h"

static bool     s_wifi_started = false;
static bool     s_connected = false;
static bool     s_suppress_disconn = false;
static uint8_t  s_bssid[ESP32_ETH_ALEN];
static uint8_t  s_ssid[ESP32_MAX_SSID_LEN];
static uint8_t  s_ssid_len = 0;
static uint8_t  s_channel = 0;
static uint8_t  s_auth_mode = ESP32_AUTH_OPEN;
static int8_t   s_rssi = 0;
static uint32_t s_tx_pkts = 0;
static uint32_t s_rx_pkts = 0;

static uint8_t map_esp_auth(wifi_auth_mode_t m)
{
	switch (m) {
	case WIFI_AUTH_OPEN:            return ESP32_AUTH_OPEN;
	case WIFI_AUTH_WEP:             return ESP32_AUTH_WEP;
	case WIFI_AUTH_WPA_PSK:         return ESP32_AUTH_WPA_PSK;
	case WIFI_AUTH_WPA2_PSK:        return ESP32_AUTH_WPA2_PSK;
	case WIFI_AUTH_WPA_WPA2_PSK:    return ESP32_AUTH_WPA_WPA2_PSK;
	case WIFI_AUTH_WPA3_PSK:        return ESP32_AUTH_WPA3_SAE;
	case WIFI_AUTH_WPA2_WPA3_PSK:   return ESP32_AUTH_WPA2_WPA3_PSK;
	default:                        return ESP32_AUTH_WPA2_PSK;
	}
}

static esp_err_t wifi_rxcb(void *buffer, uint16_t len, void *eb)
{
	if (buffer && len >= 14 && len <= ESP32_MUX_MAX_PAYLOAD) {
		s_rx_pkts++;
		(void)mux_send_frame(ESP32_CH_WIFI_DATA, 0, 0,
				     (const uint8_t *)buffer, len);
	}
	if (eb)
		esp_wifi_internal_free_rx_buffer(eb);
	return ESP_OK;
}

static void wifi_emit_scan_results(void)
{
	uint16_t ap_count = 0;
	struct esp32_scan_done_evt done;

	memset(&done, 0, sizeof(done));
	if (esp_wifi_scan_get_ap_num(&ap_count) == ESP_OK && ap_count > 0) {
		if (ap_count > 32)
			ap_count = 32;
		wifi_ap_record_t *recs = calloc(ap_count, sizeof(*recs));

		if (recs && esp_wifi_scan_get_ap_records(&ap_count, recs) == ESP_OK) {
			for (uint16_t i = 0; i < ap_count; i++) {
				struct esp32_scan_result_evt ev;
				size_t slen = strnlen((const char *)recs[i].ssid,
						      ESP32_MAX_SSID_LEN);

				memset(&ev, 0, sizeof(ev));
				memcpy(ev.bssid, recs[i].bssid, ESP32_ETH_ALEN);
				ev.channel = recs[i].primary;
				ev.rssi = recs[i].rssi;
				ev.auth_mode = map_esp_auth(recs[i].authmode);
				ev.ssid_len = (uint8_t)slen;
				memcpy(ev.ssid, recs[i].ssid, slen);
				(void)mux_send_ctrl_evt(ESP32_CTRL_EVT_SCAN_RESULT,
							&ev, sizeof(ev));
			}
			esp32_put_le16((emux_u8 *)&done.count, ap_count);
		} else {
			esp_wifi_clear_ap_list();
			done.aborted = 1;
		}
		free(recs);
	} else {
		esp_wifi_clear_ap_list();
	}

	(void)mux_send_ctrl_evt(ESP32_CTRL_EVT_SCAN_DONE, &done, sizeof(done));
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
			       int32_t id, void *data)
{
	(void)arg;
	if (base != WIFI_EVENT)
		return;

	switch (id) {
	case WIFI_EVENT_SCAN_DONE:
		wifi_emit_scan_results();
		break;

	case WIFI_EVENT_STA_CONNECTED: {
		wifi_event_sta_connected_t *e = (wifi_event_sta_connected_t *)data;
		struct esp32_wifi_connected_evt ev;

		memset(&ev, 0, sizeof(ev));
		memcpy(s_bssid, e->bssid, ESP32_ETH_ALEN);
		s_channel = e->channel;
		s_auth_mode = map_esp_auth(e->authmode);
		s_ssid_len = e->ssid_len;
		if (s_ssid_len > ESP32_MAX_SSID_LEN)
			s_ssid_len = ESP32_MAX_SSID_LEN;
		memcpy(s_ssid, e->ssid, s_ssid_len);
		s_connected = true;

		wifi_ap_record_t ap;
		if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
			s_rssi = ap.rssi;

		memcpy(ev.bssid, s_bssid, ESP32_ETH_ALEN);
		ev.channel = s_channel;
		ev.rssi = s_rssi;
		ev.auth_mode = s_auth_mode;
		ev.ssid_len = s_ssid_len;
		memcpy(ev.ssid, s_ssid, s_ssid_len);

		(void)esp_wifi_internal_reg_rxcb(WIFI_IF_STA, wifi_rxcb);
		(void)mux_send_ctrl_evt(ESP32_CTRL_EVT_WIFI_CONNECTED,
					&ev, sizeof(ev));
		break;
	}

	case WIFI_EVENT_STA_DISCONNECTED: {
		wifi_event_sta_disconnected_t *e = (wifi_event_sta_disconnected_t *)data;
		struct esp32_wifi_disconn_evt ev;

		s_connected = false;
		memset(s_bssid, 0, sizeof(s_bssid));
		(void)esp_wifi_internal_reg_rxcb(WIFI_IF_STA, NULL);

		/* Ignore self-triggered disconnect emitted while switching APs */
		if (s_suppress_disconn) {
			s_suppress_disconn = false;
			break;
		}

		memset(&ev, 0, sizeof(ev));
		memcpy(ev.bssid, e->bssid, ESP32_ETH_ALEN);
		esp32_put_le16((emux_u8 *)&ev.reason, (uint16_t)e->reason);
		(void)mux_send_ctrl_evt(ESP32_CTRL_EVT_WIFI_DISCONN,
					&ev, sizeof(ev));
		break;
	}

	default:
		break;
	}
}

static void wifi_rssi_task(void *arg)
{
	(void)arg;
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(5000));
		if (s_connected) {
			wifi_ap_record_t ap;

			if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
				struct esp32_wifi_rssi_evt ev = {
					.rssi = ap.rssi,
					.channel = ap.primary,
				};
				s_rssi = ap.rssi;
				s_channel = ap.primary;
				(void)mux_send_ctrl_evt(ESP32_CTRL_EVT_WIFI_RSSI,
							&ev, sizeof(ev));
			}
		}
	}
}

esp_err_t wifi_bridge_init(uint8_t out_mac[ESP32_ETH_ALEN])
{
	wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
	esp_err_t err;

	err = esp_event_loop_create_default();
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
		return err;

	/* No lwIP STA netif attached — Linux owns the entire TCP/IP stack */
	err = esp_wifi_init(&cfg);
	if (err != ESP_OK)
		return err;

	err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
					 &wifi_event_handler, NULL);
	if (err != ESP_OK)
		return err;

	err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
	if (err != ESP_OK)
		return err;

	err = esp_wifi_set_mode(WIFI_MODE_STA);
	if (err != ESP_OK)
		return err;

	err = esp_wifi_get_mac(WIFI_IF_STA, out_mac);
	if (err != ESP_OK)
		return err;

	err = esp_wifi_start();
	if (err != ESP_OK)
		return err;

	s_wifi_started = true;
	(void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
	(void)xTaskCreate(wifi_rssi_task, "wifi_rssi", 2048, NULL, 3, NULL);
	return ESP_OK;
}

void wifi_bridge_handle_tx(const uint8_t *eth_frame, uint16_t len)
{
	if (!s_connected || !eth_frame || len < 14 || len > ESP32_MUX_MAX_PAYLOAD)
		return;
	if (esp_wifi_internal_tx(WIFI_IF_STA, (void *)eth_frame, len) == ESP_OK)
		s_tx_pkts++;
}

uint8_t wifi_bridge_set_power(uint8_t enable)
{
	esp_err_t err;

	if (enable && !s_wifi_started) {
		err = esp_wifi_start();
		if (err == ESP_OK)
			s_wifi_started = true;
		return (err == ESP_OK) ? ESP32_STATUS_OK : ESP32_STATUS_ERR;
	}
	if (!enable && s_wifi_started) {
		(void)esp_wifi_disconnect();
		err = esp_wifi_stop();
		if (err == ESP_OK)
			s_wifi_started = false;
		return (err == ESP_OK) ? ESP32_STATUS_OK : ESP32_STATUS_ERR;
	}
	return ESP32_STATUS_OK;
}

uint8_t wifi_bridge_scan(const struct esp32_wifi_scan_req *req)
{
	wifi_scan_config_t cfg;
	uint8_t ssid_buf[ESP32_MAX_SSID_LEN + 1];
	esp_err_t err;

	if (!s_wifi_started)
		return ESP32_STATUS_ENETDOWN;

	memset(&cfg, 0, sizeof(cfg));
	memset(ssid_buf, 0, sizeof(ssid_buf));

	if (req) {
		cfg.show_hidden = req->show_hidden ? true : false;
		cfg.channel = req->channel;
		cfg.scan_type = req->passive ? WIFI_SCAN_TYPE_PASSIVE :
					       WIFI_SCAN_TYPE_ACTIVE;
		if (req->ssid_len > 0 && req->ssid_len <= ESP32_MAX_SSID_LEN) {
			memcpy(ssid_buf, req->ssid, req->ssid_len);
			cfg.ssid = ssid_buf;
		}
	}

	err = esp_wifi_scan_start(&cfg, false);
	if (err == ESP_ERR_WIFI_STATE)
		return ESP32_STATUS_EBUSY;
	return (err == ESP_OK) ? ESP32_STATUS_OK : ESP32_STATUS_ERR;
}

uint8_t wifi_bridge_connect(const struct esp32_wifi_connect_req *req)
{
	static const char hex[] = "0123456789abcdef";
	wifi_config_t wcfg;
	esp_err_t err;

	if (!req || req->ssid_len == 0 || req->ssid_len > ESP32_MAX_SSID_LEN)
		return ESP32_STATUS_EINVAL;
	if (!s_wifi_started)
		return ESP32_STATUS_ENETDOWN;

	(void)esp_wifi_scan_stop();
	if (s_connected) {
		s_suppress_disconn = true;
		(void)esp_wifi_disconnect();
	}

	memset(&wcfg, 0, sizeof(wcfg));
	memcpy(wcfg.sta.ssid, req->ssid, req->ssid_len);
	wcfg.sta.channel = req->channel;
	wcfg.sta.pmf_cfg.capable = true;
	wcfg.sta.pmf_cfg.required = false;
#if defined(CONFIG_ESP_WIFI_WPA3_SAE) || defined(CONFIG_ESP_WIFI_ENABLE_WPA3_SAE)
	wcfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
#endif

	/* Apply BSSID lock if non-zero */
	for (int i = 0; i < ESP32_ETH_ALEN; i++) {
		if (req->bssid[i] != 0) {
			wcfg.sta.bssid_set = true;
			memcpy(wcfg.sta.bssid, req->bssid, ESP32_ETH_ALEN);
			break;
		}
	}

	if (req->psk_type == ESP32_PSK_RAW_PMK && req->psk_len == 32) {
		/* ESP-IDF treats a 64-hex-char password as a raw 32-byte PMK */
		for (int i = 0; i < 32; i++) {
			wcfg.sta.password[i * 2]     = (uint8_t)hex[(req->psk[i] >> 4) & 0x0F];
			wcfg.sta.password[i * 2 + 1] = (uint8_t)hex[req->psk[i] & 0x0F];
		}
	} else if (req->psk_type == ESP32_PSK_PASSPHRASE && req->psk_len > 0) {
		size_t plen = req->psk_len;

		if (plen >= sizeof(wcfg.sta.password))
			plen = sizeof(wcfg.sta.password) - 1;
		memcpy(wcfg.sta.password, req->psk, plen);
		wcfg.sta.password[plen] = '\0';
	}

	if (req->auth_mode == ESP32_AUTH_WPA3_SAE)
		wcfg.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
	else
		wcfg.sta.threshold.authmode = WIFI_AUTH_OPEN;

	err = esp_wifi_set_config(WIFI_IF_STA, &wcfg);
	if (err != ESP_OK)
		return ESP32_STATUS_EINVAL;

	err = esp_wifi_connect();
	return (err == ESP_OK) ? ESP32_STATUS_OK : ESP32_STATUS_ERR;
}

uint8_t wifi_bridge_disconnect(void)
{
	esp_err_t err = esp_wifi_disconnect();

	return (err == ESP_OK) ? ESP32_STATUS_OK : ESP32_STATUS_ERR;
}

uint8_t wifi_bridge_get_status(struct esp32_wifi_status_resp *resp)
{
	memset(resp, 0, sizeof(*resp));
	resp->connected = s_connected ? 1 : 0;
	resp->channel = s_channel;
	resp->rssi = s_rssi;
	resp->auth_mode = s_auth_mode;
	memcpy(resp->bssid, s_bssid, ESP32_ETH_ALEN);
	resp->ssid_len = s_ssid_len;
	memcpy(resp->ssid, s_ssid, s_ssid_len);
	esp32_put_le32((emux_u8 *)&resp->tx_pkts, s_tx_pkts);
	esp32_put_le32((emux_u8 *)&resp->rx_pkts, s_rx_pkts);
	return ESP32_STATUS_OK;
}

uint8_t wifi_bridge_set_tx_power(int8_t power_qdbm)
{
	esp_err_t err = esp_wifi_set_max_tx_power(power_qdbm);

	return (err == ESP_OK) ? ESP32_STATUS_OK : ESP32_STATUS_EINVAL;
}
