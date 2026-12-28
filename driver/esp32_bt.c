// SPDX-License-Identifier: GPL-2.0
/*
 * esp32_bt.c - Native BlueZ HCI controller driver for ESP32 (BR/EDR + BLE)
 *
 * Exposes an hci%d device backed by the ESP32 VHCI controller multiplexed
 * over ESP32_CH_BT_HCI using standard Bluetooth H4 packet framing.
 */

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/skbuff.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci.h>
#include <net/bluetooth/hci_core.h>

#include "esp32_priv.h"

#define ESP32_BT_MANUFACTURER 0x02E5 /* Espressif Systems */

static int esp32_bt_open(struct hci_dev *hdev)
{
	struct esp32_bt *bt = hci_get_drvdata(hdev);

	if (!bt || !bt->edev || atomic_read(&bt->edev->closing))
		return -ENODEV;

	atomic_set(&bt->opened, 1);
	/* BlueZ sends HCI_OP_RESET itself during hci_dev_open; injecting an
	 * extra BT_RESET here races with BlueZ and causes "unexpected event
	 * for opcode 0x0c03".
	 */
	return 0;
}

static int esp32_bt_close(struct hci_dev *hdev)
{
	struct esp32_bt *bt = hci_get_drvdata(hdev);

	if (bt)
		atomic_set(&bt->opened, 0);
	return 0;
}

static int esp32_bt_flush(struct hci_dev *hdev)
{
	return 0;
}

static int esp32_bt_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	struct esp32_bt *bt = hci_get_drvdata(hdev);
	u8 pkt_type;
	u8 *buf;
	size_t total_len;
	int ret;

	if (!bt || !bt->edev || atomic_read(&bt->edev->closing)) {
		kfree_skb(skb);
		return -ENODEV;
	}

	pkt_type = hci_skb_pkt_type(skb);
	total_len = (size_t)skb->len + 1;
	if (total_len > ESP32_MUX_MAX_PAYLOAD) {
		hdev->stat.err_tx++;
		kfree_skb(skb);
		return -EMSGSIZE;
	}

	buf = kmalloc(total_len, GFP_ATOMIC);
	if (!buf) {
		hdev->stat.err_tx++;
		kfree_skb(skb);
		return -ENOMEM;
	}

	buf[0] = pkt_type;
	memcpy(buf + 1, skb->data, skb->len);

	ret = esp32_mux_tx(bt->edev, ESP32_CH_BT_HCI, 0, 0, buf, (u16)total_len);
	kfree(buf);

	if (ret < 0) {
		hdev->stat.err_tx++;
	} else {
		hdev->stat.byte_tx += skb->len;
		if (pkt_type == HCI_COMMAND_PKT)
			hdev->stat.cmd_tx++;
		else if (pkt_type == HCI_ACLDATA_PKT)
			hdev->stat.acl_tx++;
		else if (pkt_type == HCI_SCODATA_PKT)
			hdev->stat.sco_tx++;
	}

	kfree_skb(skb);
	return ret;
}

void esp32_bt_rx_pkt(struct esp32_dev *edev, const u8 *data, u16 len)
{
	struct esp32_bt *bt = edev->bt;
	struct hci_dev *hdev;
	struct sk_buff *skb;
	u8 pkt_type;

	if (!bt || !bt->hdev || !atomic_read(&bt->opened) || len < 2)
		return;

	hdev = bt->hdev;
	pkt_type = data[0];
	if (pkt_type != HCI_EVENT_PKT &&
	    pkt_type != HCI_ACLDATA_PKT &&
	    pkt_type != HCI_SCODATA_PKT) {
		hdev->stat.err_rx++;
		return;
	}

	skb = bt_skb_alloc(len - 1, GFP_ATOMIC);
	if (!skb) {
		hdev->stat.err_rx++;
		return;
	}

	hci_skb_pkt_type(skb) = pkt_type;
	skb_put_data(skb, data + 1, len - 1);

	hdev->stat.byte_rx += (len - 1);
	if (pkt_type == HCI_EVENT_PKT)
		hdev->stat.evt_rx++;
	else if (pkt_type == HCI_ACLDATA_PKT)
		hdev->stat.acl_rx++;
	else if (pkt_type == HCI_SCODATA_PKT)
		hdev->stat.sco_rx++;

	hci_recv_frame(hdev, skb);
}

int esp32_bt_create(struct esp32_dev *edev)
{
	struct esp32_bt *bt;
	struct hci_dev *hdev;
	int ret;

	bt = kzalloc(sizeof(*bt), GFP_KERNEL);
	if (!bt)
		return -ENOMEM;

	hdev = hci_alloc_dev();
	if (!hdev) {
		kfree(bt);
		return -ENOMEM;
	}

	bt->edev = edev;
	bt->hdev = hdev;
	atomic_set(&bt->opened, 0);

	hdev->bus = HCI_UART;
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 10, 0) && defined(HCI_PRIMARY)
	hdev->dev_type = HCI_PRIMARY;
#endif
	hdev->manufacturer = ESP32_BT_MANUFACTURER;
	hci_set_drvdata(hdev, bt);

	if (edev->tty && edev->tty->dev)
		SET_HCIDEV_DEV(hdev, edev->tty->dev);

	hdev->open  = esp32_bt_open;
	hdev->close = esp32_bt_close;
	hdev->flush = esp32_bt_flush;
	hdev->send  = esp32_bt_send;

	ret = hci_register_dev(hdev);
	if (ret < 0) {
		pr_err(ESP32_DRV_NAME ": hci_register_dev failed: %d\n", ret);
		hci_free_dev(hdev);
		kfree(bt);
		return ret;
	}

	edev->bt = bt;
	pr_info(ESP32_DRV_NAME ": registered Bluetooth controller %s\n",
		hdev->name);
	return 0;
}

void esp32_bt_destroy(struct esp32_dev *edev)
{
	struct esp32_bt *bt = edev->bt;

	if (!bt)
		return;

	edev->bt = NULL;
	atomic_set(&bt->opened, 0);

	if (bt->hdev) {
		hci_unregister_dev(bt->hdev);
		hci_free_dev(bt->hdev);
	}
	kfree(bt);
}
