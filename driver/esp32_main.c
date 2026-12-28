// SPDX-License-Identifier: GPL-2.0
/*
 * esp32_main.c - Core module init, RPC control layer, and frame dispatcher
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/jiffies.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/tty.h>
#include <linux/tty_ldisc.h>

#include "esp32_priv.h"

int esp32_ldisc_num = N_DEVELOPMENT;
module_param_named(ldisc_num, esp32_ldisc_num, int, 0444);
MODULE_PARM_DESC(ldisc_num, "TTY line discipline slot (default 29 = N_DEVELOPMENT)");

bool esp32_enable_wifi = true;
module_param_named(enable_wifi, esp32_enable_wifi, bool, 0644);
MODULE_PARM_DESC(enable_wifi, "Expose FullMAC cfg80211 WiFi interface (default true)");

bool esp32_enable_bt = true;
module_param_named(enable_bt, esp32_enable_bt, bool, 0644);
MODULE_PARM_DESC(enable_bt, "Expose BlueZ Bluetooth HCI interface (default true)");

int esp32_status_to_errno(u8 status)
{
	switch (status) {
	case ESP32_STATUS_OK:       return 0;
	case ESP32_STATUS_EINVAL:   return -EINVAL;
	case ESP32_STATUS_ENOMEM:   return -ENOMEM;
	case ESP32_STATUS_EBUSY:    return -EBUSY;
	case ESP32_STATUS_ENOTSUP:  return -EOPNOTSUPP;
	case ESP32_STATUS_EAGAIN:   return -EAGAIN;
	case ESP32_STATUS_ENETDOWN: return -ENETDOWN;
	case ESP32_STATUS_EAUTH:    return -EACCES;
	default:                    return -EIO;
	}
}

static u16 esp32_alloc_seq(struct esp32_dev *edev)
{
	u16 seq;

	do {
		seq = (u16)(atomic_inc_return(&edev->next_seq) & 0xFFFF);
	} while (seq == 0);
	return seq;
}

int esp32_ctrl_notify(struct esp32_dev *edev, u8 op,
		      const void *req, u16 req_len)
{
	u8 buf[sizeof(struct esp32_ctrl_hdr) + ESP32_MAX_CTRL_RESP];
	struct esp32_ctrl_hdr *hdr = (struct esp32_ctrl_hdr *)buf;

	if (req_len > ESP32_MAX_CTRL_RESP)
		return -EMSGSIZE;

	hdr->op = op;
	hdr->status = ESP32_STATUS_OK;
	if (req && req_len > 0)
		memcpy(buf + sizeof(*hdr), req, req_len);

	return esp32_mux_tx(edev, ESP32_CH_CTRL, 0, 0,
			    buf, (u16)(sizeof(*hdr) + req_len));
}

int esp32_ctrl_cmd(struct esp32_dev *edev, u8 op,
		   const void *req, u16 req_len,
		   void *resp_buf, u16 resp_cap, u16 *resp_len_out,
		   u8 *status_out)
{
	struct esp32_cmd_waiter *w;
	u8 frame[sizeof(struct esp32_ctrl_hdr) + ESP32_MAX_CTRL_RESP];
	struct esp32_ctrl_hdr *hdr = (struct esp32_ctrl_hdr *)frame;
	unsigned long irqflags;
	long left;
	int ret;

	if (!edev || atomic_read(&edev->closing))
		return -ENODEV;
	if (req_len > ESP32_MAX_CTRL_RESP)
		return -EMSGSIZE;

	w = kzalloc(sizeof(*w), GFP_KERNEL);
	if (!w)
		return -ENOMEM;

	w->seq = esp32_alloc_seq(edev);
	w->op = op;
	w->status = ESP32_STATUS_ERR;
	init_completion(&w->done);

	mutex_lock(&edev->cmd_lock);

	spin_lock_irqsave(&edev->waiters_lock, irqflags);
	list_add_tail(&w->list, &edev->waiters);
	spin_unlock_irqrestore(&edev->waiters_lock, irqflags);

	hdr->op = op;
	hdr->status = ESP32_STATUS_OK;
	if (req && req_len > 0)
		memcpy(frame + sizeof(*hdr), req, req_len);

	ret = esp32_mux_tx(edev, ESP32_CH_CTRL, 0, w->seq,
			   frame, (u16)(sizeof(*hdr) + req_len));
	if (ret < 0)
		goto out_remove;

	left = wait_for_completion_timeout(&w->done,
					   msecs_to_jiffies(ESP32_CMD_TIMEOUT_MS));
	if (left == 0) {
		ret = -ETIMEDOUT;
		goto out_remove;
	}

	if (atomic_read(&edev->closing)) {
		ret = -ENODEV;
		goto out_remove;
	}

	if (status_out)
		*status_out = w->status;
	if (resp_buf && resp_cap > 0) {
		u16 copy = min(resp_cap, w->resp_len);

		memcpy(resp_buf, w->resp, copy);
		if (resp_len_out)
			*resp_len_out = copy;
	} else if (resp_len_out) {
		*resp_len_out = w->resp_len;
	}
	ret = esp32_status_to_errno(w->status);

out_remove:
	spin_lock_irqsave(&edev->waiters_lock, irqflags);
	list_del(&w->list);
	spin_unlock_irqrestore(&edev->waiters_lock, irqflags);
	mutex_unlock(&edev->cmd_lock);
	kfree(w);
	return ret;
}

static void esp32_handle_ctrl(struct esp32_dev *edev, u8 flags, u16 seq,
			      const u8 *payload, u16 len)
{
	const struct esp32_ctrl_hdr *hdr;
	const u8 *body;
	u16 body_len;

	if (len < sizeof(*hdr))
		return;

	hdr = (const struct esp32_ctrl_hdr *)payload;
	body = payload + sizeof(*hdr);
	body_len = (u16)(len - sizeof(*hdr));

	if (flags & ESP32_FLAG_RESP) {
		struct esp32_cmd_waiter *w;
		unsigned long irqflags;

		spin_lock_irqsave(&edev->waiters_lock, irqflags);
		list_for_each_entry(w, &edev->waiters, list) {
			if (w->seq == seq && w->op == hdr->op) {
				u16 copy = min_t(u16, body_len, sizeof(w->resp));

				w->status = hdr->status;
				if (copy > 0)
					memcpy(w->resp, body, copy);
				w->resp_len = copy;
				complete(&w->done);
				break;
			}
		}
		spin_unlock_irqrestore(&edev->waiters_lock, irqflags);
		return;
	}

	if (flags & ESP32_FLAG_EVENT)
		esp32_wifi_handle_event(edev, hdr->op, body, body_len);
}

void esp32_handle_frame(struct esp32_dev *edev, u8 channel, u8 flags, u16 seq,
			const u8 *payload, u16 len)
{
	switch (channel) {
	case ESP32_CH_CTRL:
		esp32_handle_ctrl(edev, flags, seq, payload, len);
		break;
	case ESP32_CH_WIFI_DATA:
		esp32_wifi_rx_data(edev, payload, len);
		break;
	case ESP32_CH_BT_HCI:
		esp32_bt_rx_pkt(edev, payload, len);
		break;
	default:
		pr_debug(ESP32_DRV_NAME ": unknown channel 0x%02x (len=%u)\n",
			 channel, len);
		break;
	}
}

void esp32_hb_work_fn(struct work_struct *work)
{
	struct esp32_dev *edev =
		container_of(to_delayed_work(work), struct esp32_dev, hb_work);
	struct esp32_ping_resp ping;
	u16 rlen = 0;
	int ret;

	if (atomic_read(&edev->closing))
		return;

	ret = esp32_ctrl_cmd(edev, ESP32_CTRL_CMD_PING, NULL, 0,
			     &ping, sizeof(ping), &rlen, NULL);
	if (ret < 0)
		pr_debug(ESP32_DRV_NAME ": heartbeat failed (%d)\n", ret);

	if (!atomic_read(&edev->closing))
		schedule_delayed_work(&edev->hb_work,
				      msecs_to_jiffies(ESP32_HEARTBEAT_MS));
}

void esp32_init_work_fn(struct work_struct *work)
{
	struct esp32_dev *edev = container_of(work, struct esp32_dev, init_work);
	struct esp32_hello_resp hello;
	u16 rlen = 0;
	int attempt;
	int ret = -ETIMEDOUT;

	/* Retry HELLO in case the ESP32 DevKit auto-reset when TTY opened */
	for (attempt = 0; attempt < 5 && !atomic_read(&edev->closing); attempt++) {
		memset(&hello, 0, sizeof(hello));
		ret = esp32_ctrl_cmd(edev, ESP32_CTRL_CMD_HELLO, NULL, 0,
				     &hello, sizeof(hello), &rlen, NULL);
		if (ret == 0 && rlen >= sizeof(hello) &&
		    esp32_get_le32((const emux_u8 *)&hello.magic) == ESP32_MUX_MAGIC)
			break;
		msleep(300);
	}

	if (atomic_read(&edev->closing))
		return;

	if (ret != 0 || rlen < sizeof(hello) ||
	    esp32_get_le32((const emux_u8 *)&hello.magic) != ESP32_MUX_MAGIC) {
		pr_err(ESP32_DRV_NAME ": ESP32 HELLO handshake failed (ret=%d, len=%u)\n",
		       ret, rlen);
		return;
	}

	if (hello.proto_ver != ESP32_MUX_PROTO_VERSION) {
		pr_err(ESP32_DRV_NAME ": protocol mismatch (fw=%u, drv=%u)\n",
		       hello.proto_ver, ESP32_MUX_PROTO_VERSION);
		return;
	}

	edev->caps = esp32_get_le32((const emux_u8 *)&hello.caps);
	edev->fw_baud = esp32_get_le32((const emux_u8 *)&hello.max_baud);
	memcpy(edev->wifi_mac, hello.wifi_mac, ETH_ALEN);
	memcpy(edev->bt_mac, hello.bt_mac, ETH_ALEN);
	hello.fw_ver[ESP32_FW_VER_LEN - 1] = '\0';
	esp32_strscpy(edev->fw_ver, hello.fw_ver, sizeof(edev->fw_ver));

	pr_info(ESP32_DRV_NAME ": connected fw='%s' caps=0x%x wifi=%pM bt=%pM\n",
		edev->fw_ver, edev->caps, edev->wifi_mac, edev->bt_mac);

	if (esp32_enable_wifi && (edev->caps & ESP32_CAP_WIFI)) {
		ret = esp32_wifi_create(edev);
		if (ret < 0)
			pr_err(ESP32_DRV_NAME ": failed to register WiFi iface (%d)\n", ret);
	}

	if (esp32_enable_bt &&
	    (edev->caps & (ESP32_CAP_BT_CLASSIC | ESP32_CAP_BT_BLE))) {
		ret = esp32_bt_create(edev);
		if (ret < 0)
			pr_err(ESP32_DRV_NAME ": failed to register BT HCI (%d)\n", ret);
	}

	atomic_set(&edev->ready, 1);
	schedule_delayed_work(&edev->hb_work,
			      msecs_to_jiffies(ESP32_HEARTBEAT_MS));
}

static int __init esp32_dongle_init(void)
{
	int ret;

	if (esp32_ldisc_num < 0 || esp32_ldisc_num >= NR_LDISCS) {
		pr_err(ESP32_DRV_NAME ": invalid ldisc_num %d\n", esp32_ldisc_num);
		return -EINVAL;
	}

	esp32_ldisc_ops.num = esp32_ldisc_num;
	ret = tty_register_ldisc(&esp32_ldisc_ops);
	if (ret) {
		pr_err(ESP32_DRV_NAME ": tty_register_ldisc(%d) failed: %d\n",
		       esp32_ldisc_num, ret);
		return ret;
	}

	pr_info(ESP32_DRV_NAME " v%s loaded (ldisc=%d, wifi=%d, bt=%d)\n",
		ESP32_DRV_VERSION, esp32_ldisc_num,
		esp32_enable_wifi, esp32_enable_bt);
	return 0;
}

static void __exit esp32_dongle_exit(void)
{
	esp32_tty_unregister_ldisc(&esp32_ldisc_ops);
	pr_info(ESP32_DRV_NAME ": unloaded\n");
}

module_init(esp32_dongle_init);
module_exit(esp32_dongle_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("esp32-linux-dongle");
MODULE_DESCRIPTION("ESP32 multiplexed USB-UART FullMAC WiFi + Dual-Mode Bluetooth HCI dongle driver");
MODULE_VERSION(ESP32_DRV_VERSION);
