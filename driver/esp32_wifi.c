// SPDX-License-Identifier: GPL-2.0
/*
 * esp32_wifi.c - FullMAC cfg80211 WiFi driver (wlan%d) for ESP32 dongle
 *
 * Implements standard Linux nl80211/cfg80211 Station mode so netplan,
 * wpa_supplicant, NetworkManager, and `iw` all work natively on Ubuntu
 * 26.04.1 LTS Server and older distributions.
 */

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/ieee80211.h>
#include <linux/ktime.h>
#include <net/cfg80211.h>

#include "esp32_priv.h"

#define ESP32_CHAN2G(_chan, _freq) { \
	.band = NL80211_BAND_2GHZ, \
	.center_freq = (_freq), \
	.hw_value = (_chan), \
	.max_power = 20, \
}

static struct ieee80211_channel esp32_channels_2ghz[] = {
	ESP32_CHAN2G(1,  2412),
	ESP32_CHAN2G(2,  2417),
	ESP32_CHAN2G(3,  2422),
	ESP32_CHAN2G(4,  2427),
	ESP32_CHAN2G(5,  2432),
	ESP32_CHAN2G(6,  2437),
	ESP32_CHAN2G(7,  2442),
	ESP32_CHAN2G(8,  2447),
	ESP32_CHAN2G(9,  2452),
	ESP32_CHAN2G(10, 2457),
	ESP32_CHAN2G(11, 2462),
	ESP32_CHAN2G(12, 2467),
	ESP32_CHAN2G(13, 2472),
	ESP32_CHAN2G(14, 2484),
};

static struct ieee80211_rate esp32_rates_2ghz[] = {
	{ .bitrate = 10,  .hw_value = 0 },
	{ .bitrate = 20,  .hw_value = 1 },
	{ .bitrate = 55,  .hw_value = 2 },
	{ .bitrate = 110, .hw_value = 3 },
	{ .bitrate = 60,  .hw_value = 4 },
	{ .bitrate = 90,  .hw_value = 5 },
	{ .bitrate = 120, .hw_value = 6 },
	{ .bitrate = 180, .hw_value = 7 },
	{ .bitrate = 240, .hw_value = 8 },
	{ .bitrate = 360, .hw_value = 9 },
	{ .bitrate = 480, .hw_value = 10 },
	{ .bitrate = 540, .hw_value = 11 },
};

static struct ieee80211_supported_band esp32_band_2ghz = {
	.band       = NL80211_BAND_2GHZ,
	.channels   = esp32_channels_2ghz,
	.n_channels = ARRAY_SIZE(esp32_channels_2ghz),
	.bitrates   = esp32_rates_2ghz,
	.n_bitrates = ARRAY_SIZE(esp32_rates_2ghz),
	.ht_cap = {
		.ht_supported = true,
		.cap = IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_SUP_WIDTH_20_40,
		.ampdu_factor = IEEE80211_HT_MAX_AMPDU_16K,
		.ampdu_density = IEEE80211_HT_MPDU_DENSITY_8,
		.mcs = {
			.rx_mask = { 0xFF, 0x00 },
		},
	},
};

static const u32 esp32_cipher_suites[] = {
	WLAN_CIPHER_SUITE_WEP40,
	WLAN_CIPHER_SUITE_WEP104,
	WLAN_CIPHER_SUITE_TKIP,
	WLAN_CIPHER_SUITE_CCMP,
};

static const u32 esp32_akm_suites[] = {
	WLAN_AKM_SUITE_PSK,
	WLAN_AKM_SUITE_SAE,
};

static int esp32_chan_to_freq(u8 ch)
{
	if (ch >= 1 && ch <= 13)
		return 2407 + ch * 5;
	if (ch == 14)
		return 2484;
	return 2412;
}

static u8 esp32_freq_to_chan(u32 freq)
{
	if (freq == 2484)
		return 14;
	if (freq >= 2412 && freq <= 2472)
		return (u8)((freq - 2407) / 5);
	return 0;
}

/* Synthesize minimal Beacon/ProbeResp IEs so wpa_supplicant/iw parse security */
static size_t esp32_build_scan_ies(u8 *buf, size_t cap,
				   const u8 *ssid, u8 ssid_len,
				   u8 channel, u8 auth_mode)
{
	static const u8 rates[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
	/* RSN IE: WPA2-PSK (CCMP) */
	static const u8 rsn_wpa2[22] = {
		WLAN_EID_RSN, 20,
		0x01, 0x00,                         /* Version 1 */
		0x00, 0x0f, 0xac, 0x04,             /* Group cipher: CCMP */
		0x01, 0x00,                         /* Pairwise count: 1 */
		0x00, 0x0f, 0xac, 0x04,             /* Pairwise: CCMP */
		0x01, 0x00,                         /* AKM count: 1 */
		0x00, 0x0f, 0xac, 0x02,             /* AKM: PSK */
		0x00, 0x00,                         /* RSN caps */
	};
	/* RSN IE: WPA3-SAE (CCMP + MFPC/MFPR) */
	static const u8 rsn_wpa3[22] = {
		WLAN_EID_RSN, 20,
		0x01, 0x00,
		0x00, 0x0f, 0xac, 0x04,
		0x01, 0x00,
		0x00, 0x0f, 0xac, 0x04,
		0x01, 0x00,
		0x00, 0x0f, 0xac, 0x08,             /* AKM: SAE */
		0xc0, 0x00,                         /* MFPR | MFPC */
	};
	/* RSN IE: WPA2/WPA3 transition (CCMP, PSK + SAE, MFPC) */
	static const u8 rsn_wpa2_wpa3[26] = {
		WLAN_EID_RSN, 24,
		0x01, 0x00,
		0x00, 0x0f, 0xac, 0x04,
		0x01, 0x00,
		0x00, 0x0f, 0xac, 0x04,
		0x02, 0x00,
		0x00, 0x0f, 0xac, 0x02,             /* PSK */
		0x00, 0x0f, 0xac, 0x08,             /* SAE */
		0x80, 0x00,                         /* MFPC */
	};
	/* WPA1 Vendor IE */
	static const u8 wpa1_ie[24] = {
		WLAN_EID_VENDOR_SPECIFIC, 22,
		0x00, 0x50, 0xf2, 0x01,             /* Microsoft WPA OUI */
		0x01, 0x00,                         /* Version 1 */
		0x00, 0x50, 0xf2, 0x02,             /* Group: TKIP */
		0x01, 0x00,
		0x00, 0x50, 0xf2, 0x04,             /* Pairwise: CCMP */
		0x01, 0x00,
		0x00, 0x50, 0xf2, 0x02,             /* AKM: PSK */
	};
	size_t pos = 0;

	if (ssid_len > ESP32_MAX_SSID_LEN)
		ssid_len = ESP32_MAX_SSID_LEN;

	if (pos + 2 + ssid_len <= cap) {
		buf[pos++] = WLAN_EID_SSID;
		buf[pos++] = ssid_len;
		if (ssid_len > 0)
			memcpy(buf + pos, ssid, ssid_len);
		pos += ssid_len;
	}
	if (pos + 2 + sizeof(rates) <= cap) {
		buf[pos++] = WLAN_EID_SUPP_RATES;
		buf[pos++] = sizeof(rates);
		memcpy(buf + pos, rates, sizeof(rates));
		pos += sizeof(rates);
	}
	if (pos + 3 <= cap && channel >= 1 && channel <= 14) {
		buf[pos++] = WLAN_EID_DS_PARAMS;
		buf[pos++] = 1;
		buf[pos++] = channel;
	}

	switch (auth_mode) {
	case ESP32_AUTH_WPA_PSK:
		if (pos + sizeof(wpa1_ie) <= cap) {
			memcpy(buf + pos, wpa1_ie, sizeof(wpa1_ie));
			pos += sizeof(wpa1_ie);
		}
		break;
	case ESP32_AUTH_WPA_WPA2_PSK:
		if (pos + sizeof(wpa1_ie) + sizeof(rsn_wpa2) <= cap) {
			memcpy(buf + pos, wpa1_ie, sizeof(wpa1_ie));
			pos += sizeof(wpa1_ie);
			memcpy(buf + pos, rsn_wpa2, sizeof(rsn_wpa2));
			pos += sizeof(rsn_wpa2);
		}
		break;
	case ESP32_AUTH_WPA2_PSK:
		if (pos + sizeof(rsn_wpa2) <= cap) {
			memcpy(buf + pos, rsn_wpa2, sizeof(rsn_wpa2));
			pos += sizeof(rsn_wpa2);
		}
		break;
	case ESP32_AUTH_WPA3_SAE:
		if (pos + sizeof(rsn_wpa3) <= cap) {
			memcpy(buf + pos, rsn_wpa3, sizeof(rsn_wpa3));
			pos += sizeof(rsn_wpa3);
		}
		break;
	case ESP32_AUTH_WPA2_WPA3_PSK:
		if (pos + sizeof(rsn_wpa2_wpa3) <= cap) {
			memcpy(buf + pos, rsn_wpa2_wpa3, sizeof(rsn_wpa2_wpa3));
			pos += sizeof(rsn_wpa2_wpa3);
		}
		break;
	default:
		break;
	}

	return pos;
}

static void esp32_complete_scan(struct esp32_wifi *wifi, bool aborted)
{
	struct cfg80211_scan_request *req;
	struct cfg80211_scan_info info = { .aborted = aborted };
	unsigned long irqflags;

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	req = wifi->scan_req;
	wifi->scan_req = NULL;
	wifi->scanning = false;
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);

	if (req)
		cfg80211_scan_done(req, &info);
}

static void esp32_scan_done_work(struct work_struct *work)
{
	struct esp32_wifi *wifi =
		container_of(work, struct esp32_wifi, scan_done_work);
	esp32_complete_scan(wifi, false);
}

/* ---------------- net_device_ops ---------------- */

static int esp32_ndo_open(struct net_device *ndev)
{
	struct esp32_wifi *wifi = netdev_priv(ndev);
	struct esp32_wifi_power_req req = { .enable = 1 };

	if (!wifi->edev || atomic_read(&wifi->edev->closing))
		return -ENODEV;

	(void)esp32_ctrl_cmd(wifi->edev, ESP32_CTRL_CMD_WIFI_POWER,
			     &req, sizeof(req), NULL, 0, NULL, NULL);
	netif_start_queue(ndev);
	return 0;
}

static int esp32_ndo_stop(struct net_device *ndev)
{
	struct esp32_wifi *wifi = netdev_priv(ndev);
	unsigned long irqflags;
	bool was_connected, was_connecting;
	u8 prev_bssid[ETH_ALEN];

	netif_stop_queue(ndev);
	netif_carrier_off(ndev);
	esp32_complete_scan(wifi, true);

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	was_connected = wifi->connected;
	was_connecting = wifi->connecting;
	memcpy(prev_bssid, wifi->bssid, ETH_ALEN);
	wifi->connected = false;
	wifi->connecting = false;
	eth_zero_addr(wifi->bssid);
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);

	if (was_connected)
		cfg80211_disconnected(ndev, WLAN_REASON_DEAUTH_LEAVING,
				      NULL, 0, true, GFP_KERNEL);
	else if (was_connecting)
		cfg80211_connect_result(ndev, prev_bssid, NULL, 0, NULL, 0,
					WLAN_STATUS_UNSPECIFIED_FAILURE,
					GFP_KERNEL);

	if (wifi->edev && !atomic_read(&wifi->edev->closing))
		(void)esp32_ctrl_notify(wifi->edev, ESP32_CTRL_CMD_WIFI_DISCONNECT,
					NULL, 0);
	return 0;
}

static netdev_tx_t esp32_ndo_start_xmit(struct sk_buff *skb,
					struct net_device *ndev)
{
	struct esp32_wifi *wifi = netdev_priv(ndev);
	int ret;

	if (!wifi->edev || atomic_read(&wifi->edev->closing) ||
	    !wifi->connected) {
		wifi->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	if (skb->len > ESP32_MUX_MAX_PAYLOAD) {
		wifi->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	if (skb_linearize(skb) < 0) {
		wifi->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	ret = esp32_mux_tx(wifi->edev, ESP32_CH_WIFI_DATA, 0, 0,
			   skb->data, (u16)skb->len);
	if (ret < 0) {
		wifi->stats.tx_dropped++;
	} else {
		wifi->stats.tx_packets++;
		wifi->stats.tx_bytes += skb->len;
	}

	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static struct net_device_stats *esp32_ndo_get_stats(struct net_device *ndev)
{
	struct esp32_wifi *wifi = netdev_priv(ndev);

	return &wifi->stats;
}

static const struct net_device_ops esp32_netdev_ops = {
	.ndo_open       = esp32_ndo_open,
	.ndo_stop       = esp32_ndo_stop,
	.ndo_start_xmit = esp32_ndo_start_xmit,
	.ndo_get_stats  = esp32_ndo_get_stats,
};

/* ---------------- cfg80211_ops ---------------- */

static int esp32_cfg_change_virtual_intf(struct wiphy *wiphy,
					 struct net_device *dev,
					 enum nl80211_iftype type,
					 struct vif_params *params)
{
	if (type != NL80211_IFTYPE_STATION)
		return -EOPNOTSUPP;
	dev->ieee80211_ptr->iftype = type;
	return 0;
}

static int esp32_cfg_scan(struct wiphy *wiphy,
			  struct cfg80211_scan_request *request)
{
	struct esp32_wifi *wifi = *(struct esp32_wifi **)wiphy_priv(wiphy);
	struct esp32_wifi_scan_req req;
	unsigned long irqflags;
	int ret;

	if (!wifi->edev || atomic_read(&wifi->edev->closing))
		return -ENODEV;

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	if (wifi->scanning) {
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);
		return -EBUSY;
	}
	wifi->scanning = true;
	wifi->scan_req = request;
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);

	memset(&req, 0, sizeof(req));
	req.passive = (request->n_ssids == 0) ? 1 : 0;
	req.show_hidden = 1;
	if (request->n_channels == 1 && request->channels[0])
		req.channel = esp32_freq_to_chan(request->channels[0]->center_freq);
	if (request->n_ssids == 1 && request->ssids[0].ssid_len > 0) {
		req.ssid_len = min_t(u8, request->ssids[0].ssid_len,
				     ESP32_MAX_SSID_LEN);
		memcpy(req.ssid, request->ssids[0].ssid, req.ssid_len);
	}

	ret = esp32_ctrl_cmd(wifi->edev, ESP32_CTRL_CMD_WIFI_SCAN,
			     &req, sizeof(req), NULL, 0, NULL, NULL);
	if (ret < 0) {
		spin_lock_irqsave(&wifi->state_lock, irqflags);
		wifi->scanning = false;
		wifi->scan_req = NULL;
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);
		return ret;
	}
	return 0;
}

static int esp32_cfg_connect(struct wiphy *wiphy, struct net_device *dev,
			     struct cfg80211_connect_params *sme)
{
	struct esp32_wifi *wifi = netdev_priv(dev);
	struct esp32_wifi_connect_req req;
	unsigned long irqflags;
	int ret;

	if (!wifi->edev || atomic_read(&wifi->edev->closing))
		return -ENODEV;
	if (!sme->ssid || sme->ssid_len == 0 || sme->ssid_len > ESP32_MAX_SSID_LEN)
		return -EINVAL;

	/* Firmware stops any running scan before connecting; clear host flag so
	 * subsequent scans never get stuck returning -EBUSY.
	 */
	esp32_complete_scan(wifi, true);

	memset(&req, 0, sizeof(req));
	req.ssid_len = (u8)sme->ssid_len;
	memcpy(req.ssid, sme->ssid, req.ssid_len);

	if (sme->bssid)
		memcpy(req.bssid, sme->bssid, ETH_ALEN);
	if (sme->channel)
		req.channel = esp32_freq_to_chan(sme->channel->center_freq);

	/* Determine security mode and credential format */
	if (sme->crypto.sae_pwd && sme->crypto.sae_pwd_len > 0) {
		req.auth_mode = ESP32_AUTH_WPA3_SAE;
		req.psk_type = ESP32_PSK_PASSPHRASE;
		req.psk_len = min_t(u8, sme->crypto.sae_pwd_len, ESP32_MAX_PSK_LEN);
		memcpy(req.psk, sme->crypto.sae_pwd, req.psk_len);
	} else if (sme->crypto.psk) {
		req.auth_mode = (sme->crypto.wpa_versions & NL80211_WPA_VERSION_1) ?
				ESP32_AUTH_WPA_PSK : ESP32_AUTH_WPA2_PSK;
		req.psk_type = ESP32_PSK_RAW_PMK;
		req.psk_len = 32;
		memcpy(req.psk, sme->crypto.psk, 32);
	} else if (sme->key && sme->key_len > 0) {
		req.auth_mode = ESP32_AUTH_WPA2_PSK;
		req.psk_type = ESP32_PSK_PASSPHRASE;
		req.psk_len = min_t(u8, sme->key_len, ESP32_MAX_PSK_LEN);
		memcpy(req.psk, sme->key, req.psk_len);
	} else {
		req.auth_mode = ESP32_AUTH_OPEN;
		req.psk_type = ESP32_PSK_NONE;
	}

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	wifi->connecting = true;
	wifi->ssid_len = req.ssid_len;
	memcpy(wifi->ssid, req.ssid, req.ssid_len);
	wifi->auth_mode = req.auth_mode;
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);

	pr_info(ESP32_DRV_NAME ": wifi connect bssid=%pM ch=%u auth=%u psk_type=%u psk_len=%u ssid_len=%u\n",
		req.bssid, req.channel, req.auth_mode, req.psk_type,
		req.psk_len, req.ssid_len);

	ret = esp32_ctrl_cmd(wifi->edev, ESP32_CTRL_CMD_WIFI_CONNECT,
			     &req, sizeof(req), NULL, 0, NULL, NULL);
	if (ret < 0) {
		pr_warn(ESP32_DRV_NAME ": wifi connect cmd failed: %d\n", ret);
		spin_lock_irqsave(&wifi->state_lock, irqflags);
		wifi->connecting = false;
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);
		return ret;
	}

	return 0;
}

static int esp32_cfg_disconnect(struct wiphy *wiphy, struct net_device *dev,
				u16 reason_code)
{
	struct esp32_wifi *wifi = netdev_priv(dev);
	unsigned long irqflags;
	bool was_connected;

	if (!wifi->edev || atomic_read(&wifi->edev->closing))
		return -ENODEV;

	(void)esp32_ctrl_cmd(wifi->edev, ESP32_CTRL_CMD_WIFI_DISCONNECT,
			     NULL, 0, NULL, 0, NULL, NULL);

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	was_connected = wifi->connected;
	wifi->connected = false;
	wifi->connecting = false;
	eth_zero_addr(wifi->bssid);
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);

	netif_carrier_off(dev);
	if (was_connected)
		cfg80211_disconnected(dev, reason_code, NULL, 0, true, GFP_KERNEL);
	return 0;
}

static int esp32_cfg_get_station(struct wiphy *wiphy,
#if ESP32_CFG_STA_USES_WDEV
				 struct wireless_dev *wdev,
#else
				 struct net_device *dev,
#endif
				 const u8 *mac, struct station_info *sinfo)
{
#if ESP32_CFG_STA_USES_WDEV
	struct net_device *dev = wdev->netdev;
#endif
	struct esp32_wifi *wifi = netdev_priv(dev);
	unsigned long irqflags;

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	if (!wifi->connected || !ether_addr_equal(mac, wifi->bssid)) {
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);
		return -ENOENT;
	}
	sinfo->filled = BIT_ULL(NL80211_STA_INFO_SIGNAL) |
			BIT_ULL(NL80211_STA_INFO_TX_PACKETS) |
			BIT_ULL(NL80211_STA_INFO_RX_PACKETS) |
			BIT_ULL(NL80211_STA_INFO_TX_BYTES) |
			BIT_ULL(NL80211_STA_INFO_RX_BYTES);
	sinfo->signal = wifi->rssi;
	sinfo->tx_packets = (u32)wifi->stats.tx_packets;
	sinfo->rx_packets = (u32)wifi->stats.rx_packets;
	sinfo->tx_bytes = wifi->stats.tx_bytes;
	sinfo->rx_bytes = wifi->stats.rx_bytes;
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);
	return 0;
}

static int esp32_cfg_set_wiphy_params(struct wiphy *wiphy,
#if ESP32_CFG_HAS_RADIO_IDX
				      int radio_idx,
#endif
				      u32 changed)
{
	return 0;
}

static int esp32_cfg_set_tx_power(struct wiphy *wiphy,
				  struct wireless_dev *wdev,
#if ESP32_CFG_HAS_RADIO_IDX
				  int radio_idx,
#endif
				  enum nl80211_tx_power_setting type, int mbm)
{
	struct esp32_wifi *wifi = *(struct esp32_wifi **)wiphy_priv(wiphy);
	struct esp32_wifi_tx_power_req req;
	int dbm = (type == NL80211_TX_POWER_AUTOMATIC) ? 20 : (mbm / 100);

	if (dbm < 2)
		dbm = 2;
	if (dbm > 20)
		dbm = 20;

	wifi->tx_power_mbm = dbm * 100;
	req.power_qdbm = (emux_s8)(dbm * 4);
	if (wifi->edev && !atomic_read(&wifi->edev->closing))
		return esp32_ctrl_cmd(wifi->edev, ESP32_CTRL_CMD_WIFI_TX_POWER,
				      &req, sizeof(req), NULL, 0, NULL, NULL);
	return 0;
}

static int esp32_cfg_get_tx_power(struct wiphy *wiphy,
				  struct wireless_dev *wdev,
#if ESP32_CFG_HAS_RADIO_IDX
				  int radio_idx,
#endif
#if ESP32_CFG_TXPWR_HAS_LINK_ID
				  unsigned int link_id,
#endif
				  int *dbm)
{
	struct esp32_wifi *wifi = *(struct esp32_wifi **)wiphy_priv(wiphy);

	*dbm = wifi->tx_power_mbm / 100;
	return 0;
}

static int esp32_cfg_set_power_mgmt(struct wiphy *wiphy, struct net_device *dev,
				    bool enabled, int timeout)
{
	return 0;
}

static const struct cfg80211_ops esp32_cfg80211_ops = {
	.change_virtual_intf = esp32_cfg_change_virtual_intf,
	.scan                = esp32_cfg_scan,
	.connect             = esp32_cfg_connect,
	.disconnect          = esp32_cfg_disconnect,
	.get_station         = esp32_cfg_get_station,
	.set_wiphy_params    = esp32_cfg_set_wiphy_params,
	.set_tx_power        = esp32_cfg_set_tx_power,
	.get_tx_power        = esp32_cfg_get_tx_power,
	.set_power_mgmt      = esp32_cfg_set_power_mgmt,
};

/* ---------------- Incoming mux data / events ---------------- */

void esp32_wifi_rx_data(struct esp32_dev *edev, const u8 *data, u16 len)
{
	struct esp32_wifi *wifi = edev->wifi;
	struct sk_buff *skb;

	if (!wifi || !wifi->ndev || len < ETH_HLEN)
		return;

	skb = netdev_alloc_skb_ip_align(wifi->ndev, len);
	if (!skb) {
		wifi->stats.rx_dropped++;
		return;
	}

	skb_put_data(skb, data, len);
	skb->protocol = eth_type_trans(skb, wifi->ndev);
	wifi->stats.rx_packets++;
	wifi->stats.rx_bytes += len;
	esp32_netif_rx(skb);
}

void esp32_wifi_handle_event(struct esp32_dev *edev, u8 op,
			     const u8 *data, u16 len)
{
	struct esp32_wifi *wifi = edev->wifi;
	unsigned long irqflags;

	if (!wifi || !wifi->wiphy || !wifi->ndev)
		return;

	switch (op) {
	case ESP32_CTRL_EVT_SCAN_RESULT: {
		const struct esp32_scan_result_evt *ev;
		struct ieee80211_channel *chan;
		struct cfg80211_inform_bss bss_meta = { 0 };
		struct cfg80211_bss *bss;
		u8 ies[128];
		size_t ie_len;
		u16 cap_info;

		if (len < sizeof(*ev))
			break;
		ev = (const struct esp32_scan_result_evt *)data;
		chan = ieee80211_get_channel(wifi->wiphy,
					     esp32_chan_to_freq(ev->channel));
		if (!chan)
			break;

		ie_len = esp32_build_scan_ies(ies, sizeof(ies),
					      ev->ssid, ev->ssid_len,
					      ev->channel, ev->auth_mode);
		cap_info = WLAN_CAPABILITY_ESS;
		if (ev->auth_mode != ESP32_AUTH_OPEN)
			cap_info |= WLAN_CAPABILITY_PRIVACY;

		bss_meta.chan = chan;
		bss_meta.signal = (s32)ev->rssi * 100; /* mBm */
		bss_meta.boottime_ns = ktime_get_boottime_ns();

		bss = cfg80211_inform_bss_data(wifi->wiphy, &bss_meta,
					       CFG80211_BSS_FTYPE_BEACON,
					       ev->bssid, 0, cap_info, 100,
					       ies, ie_len, GFP_ATOMIC);
		if (bss)
			cfg80211_put_bss(wifi->wiphy, bss);
		break;
	}
	case ESP32_CTRL_EVT_SCAN_DONE:
		schedule_work(&wifi->scan_done_work);
		break;

	case ESP32_CTRL_EVT_WIFI_CONNECTED: {
		const struct esp32_wifi_connected_evt *ev;
		struct ieee80211_channel *chan;
		struct cfg80211_bss *bss = NULL;
		bool was_connecting;
		u8 ssid_copy[ESP32_MAX_SSID_LEN];
		u8 ssid_len;

		if (len < sizeof(*ev))
			break;
		ev = (const struct esp32_wifi_connected_evt *)data;

		ssid_len = min_t(u8, ev->ssid_len, ESP32_MAX_SSID_LEN);
		memcpy(ssid_copy, ev->ssid, ssid_len);

		spin_lock_irqsave(&wifi->state_lock, irqflags);
		was_connecting = wifi->connecting;
		wifi->connected = true;
		wifi->connecting = false;
		memcpy(wifi->bssid, ev->bssid, ETH_ALEN);
		wifi->channel = ev->channel;
		wifi->rssi = ev->rssi;
		wifi->auth_mode = ev->auth_mode;
		wifi->ssid_len = ssid_len;
		memcpy(wifi->ssid, ssid_copy, ssid_len);
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);

		/* Refresh BSS entry in cfg80211 cache to avoid WARN_ON(!bss) in sme.c */
		chan = ieee80211_get_channel(wifi->wiphy,
					     esp32_chan_to_freq(ev->channel));
		if (chan) {
			struct cfg80211_inform_bss bss_meta = { 0 };
			u8 ies[128];
			size_t ie_len;
			u16 cap_info = WLAN_CAPABILITY_ESS;

			if (ev->auth_mode != ESP32_AUTH_OPEN)
				cap_info |= WLAN_CAPABILITY_PRIVACY;
			ie_len = esp32_build_scan_ies(ies, sizeof(ies),
						      ssid_copy, ssid_len,
						      ev->channel, ev->auth_mode);
			bss_meta.chan = chan;
			bss_meta.signal = (s32)ev->rssi * 100;
			bss_meta.boottime_ns = ktime_get_boottime_ns();
			bss = cfg80211_inform_bss_data(wifi->wiphy, &bss_meta,
						       CFG80211_BSS_FTYPE_BEACON,
						       ev->bssid, 0, cap_info, 100,
						       ies, ie_len, GFP_ATOMIC);
		}

		netif_carrier_on(wifi->ndev);
		pr_info(ESP32_DRV_NAME ": wifi connected bssid=%pM ch=%u rssi=%d auth=%u was_connecting=%d\n",
			ev->bssid, ev->channel, ev->rssi, ev->auth_mode,
			was_connecting);
		if (was_connecting) {
			cfg80211_connect_bss(wifi->ndev, ev->bssid, bss,
					     NULL, 0, NULL, 0,
					     WLAN_STATUS_SUCCESS, GFP_ATOMIC,
					     NL80211_TIMEOUT_UNSPECIFIED);
		} else if (bss) {
			cfg80211_put_bss(wifi->wiphy, bss);
		}
		break;
	}
	case ESP32_CTRL_EVT_WIFI_DISCONN: {
		const struct esp32_wifi_disconn_evt *ev;
		u8 bssid_fallback[ETH_ALEN] = { 0 };
		u16 reason = WLAN_REASON_DEAUTH_LEAVING;
		bool was_connected, was_connecting;

		if (len >= sizeof(*ev)) {
			ev = (const struct esp32_wifi_disconn_evt *)data;
			reason = esp32_get_le16((const emux_u8 *)&ev->reason);
			memcpy(bssid_fallback, ev->bssid, ETH_ALEN);
		}

		spin_lock_irqsave(&wifi->state_lock, irqflags);
		was_connected = wifi->connected;
		was_connecting = wifi->connecting;
		wifi->connected = false;
		wifi->connecting = false;
		eth_zero_addr(wifi->bssid);
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);

		netif_carrier_off(wifi->ndev);
		pr_info(ESP32_DRV_NAME ": wifi disconnected bssid=%pM reason=%u was_conn=%d was_ing=%d\n",
			bssid_fallback, reason, was_connected, was_connecting);
		if (was_connected)
			cfg80211_disconnected(wifi->ndev, reason,
					      NULL, 0, false, GFP_ATOMIC);
		else if (was_connecting)
			cfg80211_connect_result(wifi->ndev, bssid_fallback,
						NULL, 0, NULL, 0,
						WLAN_STATUS_UNSPECIFIED_FAILURE,
						GFP_ATOMIC);
		break;
	}
	case ESP32_CTRL_EVT_WIFI_RSSI: {
		const struct esp32_wifi_rssi_evt *ev;

		if (len < sizeof(*ev))
			break;
		ev = (const struct esp32_wifi_rssi_evt *)data;
		spin_lock_irqsave(&wifi->state_lock, irqflags);
		wifi->rssi = ev->rssi;
		wifi->channel = ev->channel;
		spin_unlock_irqrestore(&wifi->state_lock, irqflags);
		break;
	}
	default:
		break;
	}
}

/* ---------------- Allocation / teardown ---------------- */

int esp32_wifi_create(struct esp32_dev *edev)
{
	struct wiphy *wiphy;
	struct net_device *ndev;
	struct esp32_wifi *wifi;
	int ret;

	wiphy = wiphy_new(&esp32_cfg80211_ops, sizeof(struct esp32_wifi *));
	if (!wiphy)
		return -ENOMEM;

	wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION);
	wiphy->bands[NL80211_BAND_2GHZ] = &esp32_band_2ghz;
	wiphy->signal_type = CFG80211_SIGNAL_TYPE_MBM;
	wiphy->max_scan_ssids = 1;
	wiphy->max_scan_ie_len = 256;
	wiphy->cipher_suites = esp32_cipher_suites;
	wiphy->n_cipher_suites = ARRAY_SIZE(esp32_cipher_suites);
	wiphy->akm_suites = esp32_akm_suites;
	wiphy->n_akm_suites = ARRAY_SIZE(esp32_akm_suites);
	wiphy->flags |= WIPHY_FLAG_NETNS_OK;

	/* Offload WPA2 4-way handshake and WPA3 SAE to ESP32 firmware */
	wiphy_ext_feature_set(wiphy, NL80211_EXT_FEATURE_4WAY_HANDSHAKE_STA_PSK);
	if (edev->caps & ESP32_CAP_WPA3_SAE) {
		wiphy->features |= NL80211_FEATURE_SAE;
		wiphy_ext_feature_set(wiphy, NL80211_EXT_FEATURE_SAE_OFFLOAD);
	}

	if (edev->tty && edev->tty->dev)
		set_wiphy_dev(wiphy, edev->tty->dev);

	memcpy(wiphy->perm_addr, edev->wifi_mac, ETH_ALEN);

	ndev = alloc_netdev(sizeof(*wifi), "wlan%d", NET_NAME_ENUM, ether_setup);
	if (!ndev) {
		wiphy_free(wiphy);
		return -ENOMEM;
	}

	wifi = netdev_priv(ndev);
	wifi->edev = edev;
	wifi->wiphy = wiphy;
	wifi->ndev = ndev;
	wifi->tx_power_mbm = 2000;
	spin_lock_init(&wifi->state_lock);
	INIT_WORK(&wifi->scan_done_work, esp32_scan_done_work);

	wifi->wdev.wiphy = wiphy;
	wifi->wdev.iftype = NL80211_IFTYPE_STATION;
	wifi->wdev.netdev = ndev;
	ndev->ieee80211_ptr = &wifi->wdev;
	ndev->netdev_ops = &esp32_netdev_ops;
	ndev->mtu = ETH_DATA_LEN;
	ndev->max_mtu = ETH_DATA_LEN;
	esp32_eth_hw_addr_set(ndev, edev->wifi_mac);
	SET_NETDEV_DEV(ndev, wiphy_dev(wiphy));

	*(struct esp32_wifi **)wiphy_priv(wiphy) = wifi;

	ret = wiphy_register(wiphy);
	if (ret < 0) {
		pr_err(ESP32_DRV_NAME ": wiphy_register failed: %d\n", ret);
		free_netdev(ndev);
		wiphy_free(wiphy);
		return ret;
	}

	netif_carrier_off(ndev);
	ret = register_netdev(ndev);
	if (ret < 0) {
		pr_err(ESP32_DRV_NAME ": register_netdev failed: %d\n", ret);
		wiphy_unregister(wiphy);
		free_netdev(ndev);
		wiphy_free(wiphy);
		return ret;
	}

	edev->wifi = wifi;
	pr_info(ESP32_DRV_NAME ": registered WiFi interface %s (%pM)\n",
		ndev->name, edev->wifi_mac);
	return 0;
}

void esp32_wifi_destroy(struct esp32_dev *edev)
{
	struct esp32_wifi *wifi = edev->wifi;
	unsigned long irqflags;
	bool was_connected, was_connecting;
	u8 prev_bssid[ETH_ALEN];

	if (!wifi)
		return;

	edev->wifi = NULL;
	cancel_work_sync(&wifi->scan_done_work);
	esp32_complete_scan(wifi, true);

	spin_lock_irqsave(&wifi->state_lock, irqflags);
	was_connected = wifi->connected;
	was_connecting = wifi->connecting;
	memcpy(prev_bssid, wifi->bssid, ETH_ALEN);
	wifi->connected = false;
	wifi->connecting = false;
	eth_zero_addr(wifi->bssid);
	spin_unlock_irqrestore(&wifi->state_lock, irqflags);

	if (wifi->ndev) {
		netif_carrier_off(wifi->ndev);
		pr_info(ESP32_DRV_NAME ": wifi disconnected bssid=%pM reason=%u was_conn=%d was_ing=%d\n",
			bssid_fallback, reason, was_connected, was_connecting);
		if (was_connected)
			cfg80211_disconnected(wifi->ndev,
					      WLAN_REASON_DEAUTH_LEAVING,
					      NULL, 0, true, GFP_KERNEL);
		else if (was_connecting)
			cfg80211_connect_result(wifi->ndev, prev_bssid,
						NULL, 0, NULL, 0,
						WLAN_STATUS_UNSPECIFIED_FAILURE,
						GFP_KERNEL);
		unregister_netdev(wifi->ndev);
	}
	if (wifi->wiphy) {
		wiphy_unregister(wifi->wiphy);
		wiphy_free(wifi->wiphy);
	}
	if (wifi->ndev)
		free_netdev(wifi->ndev);
}
