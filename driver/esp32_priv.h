/* SPDX-License-Identifier: GPL-2.0 */
/*
 * esp32_priv.h - Internal definitions for esp32_dongle kernel driver
 */

#ifndef _ESP32_PRIV_H_
#define _ESP32_PRIV_H_

#include <linux/completion.h>
#include <linux/mutex.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/tty.h>
#include <linux/workqueue.h>
#include <linux/atomic.h>
#include <net/cfg80211.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>

#include "esp32_compat.h"
#include "../proto/esp32_mux_proto.h"

#define ESP32_DRV_NAME       "esp32_dongle"
#define ESP32_DRV_VERSION    "1.0.0"
#define ESP32_CMD_TIMEOUT_MS 5000
#define ESP32_MAX_CTRL_RESP  256
#define ESP32_TX_QUEUE_MAX   256
#define ESP32_HEARTBEAT_MS   10000

/* Pending synchronous control command waiter */
struct esp32_cmd_waiter {
	struct list_head   list;
	u16                seq;
	u8                 op;
	u8                 status;
	u8                 resp[ESP32_MAX_CTRL_RESP];
	u16                resp_len;
	struct completion  done;
};

struct esp32_dev;

/* WiFi FullMAC state */
struct esp32_wifi {
	struct esp32_dev             *edev;
	struct wiphy                 *wiphy;
	struct net_device            *ndev;
	struct wireless_dev           wdev;

	spinlock_t                    state_lock;
	struct cfg80211_scan_request *scan_req;
	bool                          scanning;
	bool                          connected;
	bool                          connecting;
	u8                            bssid[ETH_ALEN];
	u8                            ssid[ESP32_MAX_SSID_LEN];
	u8                            ssid_len;
	u8                            channel;
	u8                            auth_mode;
	s8                            rssi;
	s32                           tx_power_mbm;

	struct net_device_stats       stats;
	struct work_struct            scan_done_work;
};

/* Bluetooth HCI state */
struct esp32_bt {
	struct esp32_dev *edev;
	struct hci_dev   *hdev;
	atomic_t          opened;
};

/* Per-TTY attached dongle device */
struct esp32_dev {
	struct tty_struct       *tty;
	struct workqueue_struct *wq;

	/* Line-discipline TX state */
	struct sk_buff_head      tx_queue;
	struct work_struct       tx_work;
	spinlock_t               tx_lock;
	u8                       tx_cur[ESP32_MUX_MAX_FRAME_LEN * 2 + 4];
	size_t                   tx_cur_len;
	size_t                   tx_cur_off;

	/* Line-discipline RX state (serialized by tty flip worker) */
	struct esp32_slip_rx     slip_rx;
	spinlock_t               rx_lock;
	unsigned long            rx_frames;
	unsigned long            rx_crc_errs;
	unsigned long            tx_frames;
	unsigned long            tx_drops;

	/* Control RPC layer */
	struct mutex             cmd_lock;
	spinlock_t               waiters_lock;
	struct list_head         waiters;
	atomic_t                 next_seq;

	/* Bring-up & keepalive */
	struct work_struct       init_work;
	struct delayed_work      hb_work;
	atomic_t                 closing;
	atomic_t                 ready;
	u32                      caps;
	u32                      fw_baud;
	u8                       wifi_mac[ETH_ALEN];
	u8                       bt_mac[ETH_ALEN];
	char                     fw_ver[ESP32_FW_VER_LEN];

	/* Sub-devices */
	struct esp32_wifi       *wifi;
	struct esp32_bt         *bt;
};

/* Module parameters (defined in esp32_main.c) */
extern int esp32_ldisc_num;
extern bool esp32_enable_wifi;
extern bool esp32_enable_bt;

/* Mux / line discipline (esp32_mux.c) */
extern struct tty_ldisc_ops esp32_ldisc_ops;
int esp32_mux_tx(struct esp32_dev *edev, u8 channel, u8 flags, u16 seq,
		 const void *payload, u16 len);

/* Control RPC & frame dispatch (esp32_main.c) */
void esp32_handle_frame(struct esp32_dev *edev, u8 channel, u8 flags, u16 seq,
			const u8 *payload, u16 len);
void esp32_init_work_fn(struct work_struct *work);
void esp32_hb_work_fn(struct work_struct *work);
int esp32_ctrl_cmd(struct esp32_dev *edev, u8 op,
		   const void *req, u16 req_len,
		   void *resp_buf, u16 resp_cap, u16 *resp_len_out,
		   u8 *status_out);
int esp32_ctrl_notify(struct esp32_dev *edev, u8 op,
		      const void *req, u16 req_len);
int esp32_status_to_errno(u8 status);

/* WiFi FullMAC cfg80211 interface (esp32_wifi.c) */
int esp32_wifi_create(struct esp32_dev *edev);
void esp32_wifi_destroy(struct esp32_dev *edev);
void esp32_wifi_rx_data(struct esp32_dev *edev, const u8 *data, u16 len);
void esp32_wifi_handle_event(struct esp32_dev *edev, u8 op,
			     const u8 *data, u16 len);

/* Bluetooth HCI interface (esp32_bt.c) */
int esp32_bt_create(struct esp32_dev *edev);
void esp32_bt_destroy(struct esp32_dev *edev);
void esp32_bt_rx_pkt(struct esp32_dev *edev, const u8 *data, u16 len);

#endif /* _ESP32_PRIV_H_ */
