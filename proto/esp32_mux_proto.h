/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/*
 * esp32_mux_proto.h - Shared multiplexed serial wire protocol
 *
 * Used identically by:
 *   - Linux kernel driver  (driver/)
 *   - Userspace attach tool (daemon/)
 *   - ESP32 FreeRTOS firmware (firmware/)
 *
 * Framing: RFC 1055 SLIP (END=0xC0, ESC=0xDB, ESC_END=0xDC, ESC_ESC=0xDD)
 * Leading END flushes stale bytes / ROM boot chatter before each frame.
 *
 * Inner frame layout (all multi-byte integers little-endian):
 *   +---------+-------+--------+--------+------------------+--------+
 *   | channel | flags |  seq   |  len   |     payload      | crc16  |
 *   |  1 B    |  1 B  |  2 B   |  2 B   |    0..1600 B     |  2 B   |
 *   +---------+-------+--------+--------+------------------+--------+
 *
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) covers the 6-byte header
 * plus all `len` payload bytes.
 */

#ifndef _ESP32_MUX_PROTO_H_
#define _ESP32_MUX_PROTO_H_

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/stddef.h>
typedef u8  emux_u8;
typedef s8  emux_s8;
typedef u16 emux_u16;
typedef u32 emux_u32;
#else
#include <stdint.h>
#include <stddef.h>
typedef uint8_t  emux_u8;
typedef int8_t   emux_s8;
typedef uint16_t emux_u16;
typedef uint32_t emux_u32;
#endif

/* Protocol versioning and sizing */
#define ESP32_MUX_PROTO_VERSION    1
#define ESP32_MUX_DEFAULT_BAUD     921600
#define ESP32_MUX_MAX_PAYLOAD      1600
#define ESP32_MUX_HDR_LEN          6
#define ESP32_MUX_CRC_LEN          2
#define ESP32_MUX_MAX_FRAME_LEN    (ESP32_MUX_HDR_LEN + ESP32_MUX_MAX_PAYLOAD + ESP32_MUX_CRC_LEN)
#define ESP32_MUX_MAGIC            0x32505345U /* "ESP2" little-endian */

/* SLIP framing special bytes */
#define ESP32_SLIP_END             0xC0
#define ESP32_SLIP_ESC             0xDB
#define ESP32_SLIP_ESC_END         0xDC
#define ESP32_SLIP_ESC_ESC         0xDD

/* Logical multiplexed channels */
#define ESP32_CH_CTRL              0x01 /* Control RPC + async WiFi events */
#define ESP32_CH_WIFI_DATA         0x02 /* Raw 802.3 Ethernet frames */
#define ESP32_CH_BT_HCI            0x03 /* Raw Bluetooth H4 packets (type + body) */

/* Frame header flags */
#define ESP32_FLAG_RESP            0x01 /* Response to a command with matching seq */
#define ESP32_FLAG_EVENT           0x02 /* Unsolicited asynchronous event */

/* Capability bits returned in HELLO response */
#define ESP32_CAP_WIFI             (1U << 0)
#define ESP32_CAP_BT_CLASSIC       (1U << 1)
#define ESP32_CAP_BT_BLE           (1U << 2)
#define ESP32_CAP_WPA3_SAE         (1U << 3)

/* Auth modes for scan results and connect requests */
#define ESP32_AUTH_OPEN            0x00
#define ESP32_AUTH_WEP             0x01
#define ESP32_AUTH_WPA_PSK         0x02
#define ESP32_AUTH_WPA2_PSK        0x03
#define ESP32_AUTH_WPA_WPA2_PSK    0x04
#define ESP32_AUTH_WPA3_SAE        0x05
#define ESP32_AUTH_WPA2_WPA3_PSK   0x06

/* PSK encoding type in WIFI_CONNECT request */
#define ESP32_PSK_NONE             0x00
#define ESP32_PSK_PASSPHRASE       0x01 /* ASCII passphrase (8..63 bytes) */
#define ESP32_PSK_RAW_PMK          0x02 /* Raw 32-byte PMK from nl80211/wpa_supplicant */

/* Control operations (Host -> ESP32 commands) */
#define ESP32_CTRL_CMD_HELLO           0x01
#define ESP32_CTRL_CMD_PING            0x02
#define ESP32_CTRL_CMD_WIFI_POWER      0x10
#define ESP32_CTRL_CMD_WIFI_SCAN       0x11
#define ESP32_CTRL_CMD_WIFI_CONNECT    0x12
#define ESP32_CTRL_CMD_WIFI_DISCONNECT 0x13
#define ESP32_CTRL_CMD_WIFI_STATUS     0x14
#define ESP32_CTRL_CMD_WIFI_TX_POWER   0x15
#define ESP32_CTRL_CMD_BT_RESET        0x20

/* Control events (ESP32 -> Host asynchronous notifications) */
#define ESP32_CTRL_EVT_SCAN_RESULT     0x81
#define ESP32_CTRL_EVT_SCAN_DONE       0x82
#define ESP32_CTRL_EVT_WIFI_CONNECTED  0x83
#define ESP32_CTRL_EVT_WIFI_DISCONN    0x84
#define ESP32_CTRL_EVT_WIFI_RSSI       0x85

/* Portable status codes (positive byte inside esp32_ctrl_hdr.status) */
#define ESP32_STATUS_OK                0
#define ESP32_STATUS_ERR               1
#define ESP32_STATUS_EINVAL            2
#define ESP32_STATUS_ENOMEM            3
#define ESP32_STATUS_EBUSY             4
#define ESP32_STATUS_ENOTSUP           5
#define ESP32_STATUS_EAGAIN            6
#define ESP32_STATUS_ENETDOWN          7
#define ESP32_STATUS_EAUTH             8

/* Bluetooth H4 packet indicator bytes */
#define ESP32_H4_CMD                   0x01
#define ESP32_H4_ACL                   0x02
#define ESP32_H4_SCO                   0x03
#define ESP32_H4_EVT                   0x04

/* Maximum SSID / credential sizes */
#define ESP32_MAX_SSID_LEN             32
#define ESP32_MAX_PSK_LEN              64
#define ESP32_ETH_ALEN                 6
#define ESP32_FW_VER_LEN               16

#ifdef _MSC_VER
#pragma pack(push, 1)
#define EMUX_PACKED
#else
#define EMUX_PACKED __attribute__((packed))
#endif

/* Wire frame header (6 bytes) */
struct esp32_mux_hdr {
	emux_u8  channel;
	emux_u8  flags;
	emux_u16 seq;     /* little-endian */
	emux_u16 len;     /* little-endian */
} EMUX_PACKED;

/* Control message header (2 bytes, start of ESP32_CH_CTRL payload) */
struct esp32_ctrl_hdr {
	emux_u8 op;
	emux_u8 status;
} EMUX_PACKED;

/* CMD_HELLO response payload (following esp32_ctrl_hdr) */
struct esp32_hello_resp {
	emux_u32 magic;                     /* ESP32_MUX_MAGIC (LE) */
	emux_u8  proto_ver;                 /* ESP32_MUX_PROTO_VERSION */
	emux_u8  chip_id;                   /* 1 = ESP32, 2 = S2, 3 = S3, 4 = C3, 5 = C6 */
	emux_u16 reserved;
	emux_u32 caps;                      /* ESP32_CAP_* bitmask (LE) */
	emux_u32 max_baud;                  /* Recommended max UART baud (LE) */
	emux_u8  wifi_mac[ESP32_ETH_ALEN];  /* Factory STA MAC */
	emux_u8  bt_mac[ESP32_ETH_ALEN];    /* Factory BT BD_ADDR */
	char     fw_ver[ESP32_FW_VER_LEN];  /* NUL-terminated firmware version */
} EMUX_PACKED;

/* CMD_PING response payload */
struct esp32_ping_resp {
	emux_u32 uptime_ms;                 /* LE */
	emux_u32 free_heap;                 /* LE */
} EMUX_PACKED;

/* CMD_WIFI_POWER request */
struct esp32_wifi_power_req {
	emux_u8 enable;                     /* 0 = off, 1 = on */
} EMUX_PACKED;

/* CMD_WIFI_SCAN request */
struct esp32_wifi_scan_req {
	emux_u8 passive;                    /* 0 = active, 1 = passive */
	emux_u8 show_hidden;                /* 0/1 */
	emux_u8 channel;                    /* 0 = all channels 1..13, else specific channel */
	emux_u8 ssid_len;                   /* 0 = wildcard scan */
	emux_u8 ssid[ESP32_MAX_SSID_LEN];
} EMUX_PACKED;

/* EVT_SCAN_RESULT payload */
struct esp32_scan_result_evt {
	emux_u8 bssid[ESP32_ETH_ALEN];
	emux_u8 channel;
	emux_s8 rssi;                       /* dBm */
	emux_u8 auth_mode;                  /* ESP32_AUTH_* */
	emux_u8 ssid_len;
	emux_u8 ssid[ESP32_MAX_SSID_LEN];
} EMUX_PACKED;

/* EVT_SCAN_DONE payload */
struct esp32_scan_done_evt {
	emux_u8  aborted;                   /* 0 = normal, 1 = aborted */
	emux_u8  reserved;
	emux_u16 count;                     /* Number of BSS records emitted (LE) */
} EMUX_PACKED;

/* CMD_WIFI_CONNECT request */
struct esp32_wifi_connect_req {
	emux_u8 bssid[ESP32_ETH_ALEN];      /* All zeros = any BSSID */
	emux_u8 channel;                    /* 0 = auto */
	emux_u8 auth_mode;                  /* ESP32_AUTH_* */
	emux_u8 psk_type;                   /* ESP32_PSK_* */
	emux_u8 ssid_len;
	emux_u8 psk_len;                    /* 0..64 */
	emux_u8 reserved;
	emux_u8 ssid[ESP32_MAX_SSID_LEN];
	emux_u8 psk[ESP32_MAX_PSK_LEN];
} EMUX_PACKED;

/* EVT_WIFI_CONNECTED payload */
struct esp32_wifi_connected_evt {
	emux_u8 bssid[ESP32_ETH_ALEN];
	emux_u8 channel;
	emux_s8 rssi;                       /* dBm */
	emux_u8 auth_mode;
	emux_u8 ssid_len;
	emux_u8 ssid[ESP32_MAX_SSID_LEN];
} EMUX_PACKED;

/* EVT_WIFI_DISCONN payload */
struct esp32_wifi_disconn_evt {
	emux_u8  bssid[ESP32_ETH_ALEN];
	emux_u16 reason;                    /* IEEE 802.11 reason code (LE) */
} EMUX_PACKED;

/* EVT_WIFI_RSSI payload */
struct esp32_wifi_rssi_evt {
	emux_s8 rssi;                       /* dBm */
	emux_u8 channel;
} EMUX_PACKED;

/* CMD_WIFI_STATUS response payload */
struct esp32_wifi_status_resp {
	emux_u8  connected;                 /* 0/1 */
	emux_u8  channel;
	emux_s8  rssi;
	emux_u8  auth_mode;
	emux_u8  bssid[ESP32_ETH_ALEN];
	emux_u8  ssid_len;
	emux_u8  reserved;
	emux_u8  ssid[ESP32_MAX_SSID_LEN];
	emux_u32 tx_pkts;                   /* LE */
	emux_u32 rx_pkts;                   /* LE */
} EMUX_PACKED;

/* CMD_WIFI_TX_POWER request */
struct esp32_wifi_tx_power_req {
	emux_s8 power_qdbm;                 /* dBm * 4 (e.g., 80 = 20 dBm) */
} EMUX_PACKED;

#ifdef _MSC_VER
#pragma pack(pop)
#endif

/* Little-endian helpers (safe on unaligned buffers) */
static inline emux_u16 esp32_get_le16(const emux_u8 *p)
{
	return (emux_u16)p[0] | ((emux_u16)p[1] << 8);
}

static inline void esp32_put_le16(emux_u8 *p, emux_u16 v)
{
	p[0] = (emux_u8)(v & 0xFF);
	p[1] = (emux_u8)((v >> 8) & 0xFF);
}

static inline emux_u32 esp32_get_le32(const emux_u8 *p)
{
	return (emux_u32)p[0] |
	       ((emux_u32)p[1] << 8) |
	       ((emux_u32)p[2] << 16) |
	       ((emux_u32)p[3] << 24);
}

static inline void esp32_put_le32(emux_u8 *p, emux_u32 v)
{
	p[0] = (emux_u8)(v & 0xFF);
	p[1] = (emux_u8)((v >> 8) & 0xFF);
	p[2] = (emux_u8)((v >> 16) & 0xFF);
	p[3] = (emux_u8)((v >> 24) & 0xFF);
}

/* CRC-16/CCITT-FALSE (polynomial 0x1021, initial value 0xFFFF) */
static inline emux_u16 esp32_crc16_update(emux_u16 crc, const emux_u8 *data, size_t len)
{
	size_t i;
	int bit;

	for (i = 0; i < len; i++) {
		crc ^= (emux_u16)data[i] << 8;
		for (bit = 0; bit < 8; bit++) {
			if (crc & 0x8000)
				crc = (emux_u16)((crc << 1) ^ 0x1021);
			else
				crc = (emux_u16)(crc << 1);
		}
	}
	return crc;
}

static inline emux_u16 esp32_crc16(const emux_u8 *data, size_t len)
{
	return esp32_crc16_update(0xFFFF, data, len);
}

/* Encode one complete frame into SLIP wire bytes.
 * Returns encoded byte count, or 0 if out_cap is too small.
 */
static inline size_t esp32_slip_encode(emux_u8 channel, emux_u8 flags,
				       emux_u16 seq,
				       const emux_u8 *payload, emux_u16 len,
				       emux_u8 *out, size_t out_cap)
{
	emux_u8 hdr[ESP32_MUX_HDR_LEN];
	emux_u8 crc_bytes[ESP32_MUX_CRC_LEN];
	emux_u16 crc;
	size_t pos = 0;
	size_t i;

	if (len > ESP32_MUX_MAX_PAYLOAD || out_cap < 2)
		return 0;

	hdr[0] = channel;
	hdr[1] = flags;
	esp32_put_le16(&hdr[2], seq);
	esp32_put_le16(&hdr[4], len);

	crc = esp32_crc16_update(0xFFFF, hdr, sizeof(hdr));
	if (payload && len > 0)
		crc = esp32_crc16_update(crc, payload, len);
	esp32_put_le16(crc_bytes, crc);

#define EMUX_PUT_SLIP(b_) do { \
	emux_u8 _b = (b_); \
	if (_b == ESP32_SLIP_END) { \
		if (pos + 2 > out_cap) return 0; \
		out[pos++] = ESP32_SLIP_ESC; \
		out[pos++] = ESP32_SLIP_ESC_END; \
	} else if (_b == ESP32_SLIP_ESC) { \
		if (pos + 2 > out_cap) return 0; \
		out[pos++] = ESP32_SLIP_ESC; \
		out[pos++] = ESP32_SLIP_ESC_ESC; \
	} else { \
		if (pos + 1 > out_cap) return 0; \
		out[pos++] = _b; \
	} \
} while (0)

	/* Leading END clears any stale noise on the UART line */
	out[pos++] = ESP32_SLIP_END;
	for (i = 0; i < sizeof(hdr); i++)
		EMUX_PUT_SLIP(hdr[i]);
	for (i = 0; i < len; i++)
		EMUX_PUT_SLIP(payload[i]);
	for (i = 0; i < sizeof(crc_bytes); i++)
		EMUX_PUT_SLIP(crc_bytes[i]);
	if (pos + 1 > out_cap)
		return 0;
	out[pos++] = ESP32_SLIP_END;

#undef EMUX_PUT_SLIP
	return pos;
}

/* Stateful SLIP decoder usable in kernel, userspace, and firmware */
struct esp32_slip_rx {
	emux_u8 buf[ESP32_MUX_MAX_FRAME_LEN];
	size_t  len;
	emux_u8 esc;
	emux_u8 overflow;
};

static inline void esp32_slip_rx_init(struct esp32_slip_rx *rx)
{
	rx->len = 0;
	rx->esc = 0;
	rx->overflow = 0;
}

/* Feed one byte into decoder.
 * Returns:
 *   1 if a valid CRC-checked frame is now ready in rx->buf[0..rx->len-1]
 *     (caller reads channel/flags/seq/len/payload via helpers, then continues)
 *   0 if more bytes are needed
 *  -1 if a frame delimiter ended a corrupt/truncated/overflowed frame
 */
static inline int esp32_slip_rx_byte(struct esp32_slip_rx *rx, emux_u8 byte,
				     emux_u8 *out_ch, emux_u8 *out_flags,
				     emux_u16 *out_seq,
				     const emux_u8 **out_payload,
				     emux_u16 *out_len)
{
	if (byte == ESP32_SLIP_END) {
		size_t frame_len = rx->len;
		emux_u8 overflow = rx->overflow;
		emux_u8 esc_err = rx->esc;

		rx->len = 0;
		rx->esc = 0;
		rx->overflow = 0;

		if (frame_len == 0)
			return 0; /* Empty delimiter / back-to-back END */
		if (overflow || esc_err ||
		    frame_len < ESP32_MUX_HDR_LEN + ESP32_MUX_CRC_LEN)
			return -1;

		{
			emux_u16 payload_len = esp32_get_le16(&rx->buf[4]);
			emux_u16 calc_crc;
			emux_u16 wire_crc;

			if ((size_t)ESP32_MUX_HDR_LEN + payload_len + ESP32_MUX_CRC_LEN != frame_len ||
			    payload_len > ESP32_MUX_MAX_PAYLOAD)
				return -1;

			calc_crc = esp32_crc16(rx->buf, ESP32_MUX_HDR_LEN + payload_len);
			wire_crc = esp32_get_le16(&rx->buf[ESP32_MUX_HDR_LEN + payload_len]);
			if (calc_crc != wire_crc)
				return -1;

			if (out_ch)      *out_ch      = rx->buf[0];
			if (out_flags)   *out_flags   = rx->buf[1];
			if (out_seq)     *out_seq     = esp32_get_le16(&rx->buf[2]);
			if (out_payload) *out_payload = &rx->buf[ESP32_MUX_HDR_LEN];
			if (out_len)     *out_len     = payload_len;
			return 1;
		}
	}

	if (rx->overflow)
		return 0;

	if (rx->esc) {
		rx->esc = 0;
		if (byte == ESP32_SLIP_ESC_END)
			byte = ESP32_SLIP_END;
		else if (byte == ESP32_SLIP_ESC_ESC)
			byte = ESP32_SLIP_ESC;
		else {
			rx->overflow = 1; /* Invalid escape sequence; drop until next END */
			return 0;
		}
	} else if (byte == ESP32_SLIP_ESC) {
		rx->esc = 1;
		return 0;
	}

	if (rx->len >= sizeof(rx->buf)) {
		rx->overflow = 1;
		return 0;
	}

	rx->buf[rx->len++] = byte;
	return 0;
}

#endif /* _ESP32_MUX_PROTO_H_ */
