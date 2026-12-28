// SPDX-License-Identifier: GPL-2.0
/*
 * esp32_mux.c - TTY line discipline + SLIP framing / CRC-16 mux transport
 *
 * Attaches to any serial/USB-UART TTY (CP2102, CH340, CH9102, FT232,
 * ESP32-S3/C3 native CDC-ACM, or hardware UART) using TIOCSETD.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/tty.h>
#include <linux/tty_ldisc.h>
#include <linux/errno.h>

#include "esp32_priv.h"

int esp32_mux_tx(struct esp32_dev *edev, u8 channel, u8 flags, u16 seq,
		 const void *payload, u16 len)
{
	struct sk_buff *skb;
	size_t max_enc;
	size_t enc_len;

	if (!edev || atomic_read(&edev->closing))
		return -ENODEV;
	if (len > ESP32_MUX_MAX_PAYLOAD)
		return -EMSGSIZE;
	if (skb_queue_len(&edev->tx_queue) >= ESP32_TX_QUEUE_MAX) {
		edev->tx_drops++;
		return -ENOBUFS;
	}

	/* Worst-case SLIP expansion: every byte escaped + leading/trailing END */
	max_enc = 2 + (size_t)(ESP32_MUX_HDR_LEN + len + ESP32_MUX_CRC_LEN) * 2;
	skb = alloc_skb(max_enc, GFP_ATOMIC);
	if (!skb)
		return -ENOMEM;

	enc_len = esp32_slip_encode(channel, flags, seq,
				    (const emux_u8 *)payload, len,
				    skb_put(skb, max_enc), max_enc);
	if (enc_len == 0) {
		kfree_skb(skb);
		return -EINVAL;
	}
	skb_trim(skb, enc_len);

	skb_queue_tail(&edev->tx_queue, skb);
	queue_work(edev->wq, &edev->tx_work);
	return 0;
}

static void esp32_tx_work(struct work_struct *work)
{
	struct esp32_dev *edev = container_of(work, struct esp32_dev, tx_work);
	struct tty_struct *tty = edev->tty;

	if (!tty || !tty->ops || !tty->ops->write)
		return;

	while (!atomic_read(&edev->closing)) {
		struct sk_buff *skb;
		int written;

		if (edev->tx_cur_off >= edev->tx_cur_len) {
			skb = skb_dequeue(&edev->tx_queue);
			if (!skb)
				break;
			if (skb->len > sizeof(edev->tx_cur)) {
				kfree_skb(skb);
				edev->tx_drops++;
				continue;
			}
			memcpy(edev->tx_cur, skb->data, skb->len);
			edev->tx_cur_len = skb->len;
			edev->tx_cur_off = 0;
			kfree_skb(skb);
		}

		set_bit(TTY_DO_WRITE_WAKEUP, &tty->flags);
		written = esp32_tty_write(tty,
					  edev->tx_cur + edev->tx_cur_off,
					  edev->tx_cur_len - edev->tx_cur_off);
		if (written < 0) {
			if (written == -EAGAIN || written == -ENOSPC)
				return;
			pr_debug(ESP32_DRV_NAME ": tty write error %d\n", written);
			edev->tx_cur_off = edev->tx_cur_len;
			edev->tx_drops++;
			continue;
		}
		if (written == 0)
			return; /* Wait for write_wakeup callback */

		edev->tx_cur_off += (size_t)written;
		if (edev->tx_cur_off >= edev->tx_cur_len)
			edev->tx_frames++;
	}

	if (tty)
		clear_bit(TTY_DO_WRITE_WAKEUP, &tty->flags);
}

static void esp32_ldisc_write_wakeup(struct tty_struct *tty)
{
	struct esp32_dev *edev = tty->disc_data;

	if (!edev || atomic_read(&edev->closing))
		return;

	clear_bit(TTY_DO_WRITE_WAKEUP, &tty->flags);
	queue_work(edev->wq, &edev->tx_work);
}

static ESP32_LDISC_RX_RET esp32_ldisc_receive_buf2(struct tty_struct *tty,
						   ESP32_LDISC_RX_CP cp,
						   ESP32_LDISC_RX_FP fp,
						   ESP32_LDISC_RX_COUNT count)
{
	struct esp32_dev *edev = tty->disc_data;
	size_t i;

	if (!edev || atomic_read(&edev->closing))
		return count;

	for (i = 0; i < (size_t)count; i++) {
		u8 ch, flags;
		u16 seq, plen;
		const u8 *payload;
		int rc;

		if (fp && fp[i] != TTY_NORMAL)
			continue;

		rc = esp32_slip_rx_byte(&edev->slip_rx, (emux_u8)cp[i],
					&ch, &flags, &seq, &payload, &plen);
		if (rc == 1) {
			edev->rx_frames++;
			esp32_handle_frame(edev, ch, flags, seq, payload, plen);
		} else if (rc < 0) {
			edev->rx_crc_errs++;
		}
	}

	return count;
}

static int esp32_ldisc_open(struct tty_struct *tty)
{
	struct esp32_dev *edev;

	if (!tty->ops || !tty->ops->write)
		return -EOPNOTSUPP;
	if (tty->disc_data)
		return -EEXIST;

	edev = kzalloc(sizeof(*edev), GFP_KERNEL);
	if (!edev)
		return -ENOMEM;

	edev->wq = alloc_ordered_workqueue(ESP32_DRV_NAME "_wq", WQ_MEM_RECLAIM);
	if (!edev->wq) {
		kfree(edev);
		return -ENOMEM;
	}

	edev->tty = tty;
	skb_queue_head_init(&edev->tx_queue);
	INIT_WORK(&edev->tx_work, esp32_tx_work);
	spin_lock_init(&edev->tx_lock);
	spin_lock_init(&edev->rx_lock);
	mutex_init(&edev->cmd_lock);
	spin_lock_init(&edev->waiters_lock);
	INIT_LIST_HEAD(&edev->waiters);
	atomic_set(&edev->next_seq, 1);
	atomic_set(&edev->closing, 0);
	atomic_set(&edev->ready, 0);
	esp32_slip_rx_init(&edev->slip_rx);

	INIT_WORK(&edev->init_work, esp32_init_work_fn);
	INIT_DELAYED_WORK(&edev->hb_work, esp32_hb_work_fn);

	tty->disc_data = edev;
	tty->receive_room = 65536;

	pr_info(ESP32_DRV_NAME ": attached to %s (ldisc %d)\n",
		tty_name(tty), esp32_ldisc_num);

	/* Probe ESP32 and create wlan%d + hci%d asynchronously */
	schedule_work(&edev->init_work);
	return 0;
}

static void esp32_wake_all_waiters(struct esp32_dev *edev)
{
	struct esp32_cmd_waiter *w;
	unsigned long irqflags;

	spin_lock_irqsave(&edev->waiters_lock, irqflags);
	list_for_each_entry(w, &edev->waiters, list) {
		w->status = ESP32_STATUS_ENETDOWN;
		complete(&w->done);
	}
	spin_unlock_irqrestore(&edev->waiters_lock, irqflags);
}

static void esp32_ldisc_close(struct tty_struct *tty)
{
	struct esp32_dev *edev = tty->disc_data;

	if (!edev)
		return;

	pr_info(ESP32_DRV_NAME ": detaching from %s (rx=%lu tx=%lu crc_err=%lu drops=%lu)\n",
		tty_name(tty), edev->rx_frames, edev->tx_frames,
		edev->rx_crc_errs, edev->tx_drops);

	atomic_set(&edev->closing, 1);
	atomic_set(&edev->ready, 0);
	clear_bit(TTY_DO_WRITE_WAKEUP, &tty->flags);

	esp32_wake_all_waiters(edev);
	cancel_delayed_work_sync(&edev->hb_work);
	cancel_work_sync(&edev->init_work);

	esp32_bt_destroy(edev);
	esp32_wifi_destroy(edev);

	cancel_work_sync(&edev->tx_work);
	skb_queue_purge(&edev->tx_queue);
	destroy_workqueue(edev->wq);

	tty->disc_data = NULL;
	kfree(edev);
}

static void esp32_ldisc_hangup(struct tty_struct *tty)
{
	struct esp32_dev *edev = tty->disc_data;

	if (!edev)
		return;

	pr_info(ESP32_DRV_NAME ": hangup on %s\n", tty_name(tty));
	atomic_set(&edev->closing, 1);
	atomic_set(&edev->ready, 0);
	esp32_wake_all_waiters(edev);
	cancel_delayed_work(&edev->hb_work);
	cancel_work(&edev->init_work);
	if (edev->wifi && edev->wifi->ndev)
		netif_carrier_off(edev->wifi->ndev);
}

struct tty_ldisc_ops esp32_ldisc_ops = {
	.owner        = THIS_MODULE,
	.name         = ESP32_DRV_NAME,
	.open         = esp32_ldisc_open,
	.close        = esp32_ldisc_close,
	.hangup       = esp32_ldisc_hangup,
	.receive_buf2 = esp32_ldisc_receive_buf2,
	.write_wakeup = esp32_ldisc_write_wakeup,
};
