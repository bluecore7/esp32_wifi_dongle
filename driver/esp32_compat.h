/* SPDX-License-Identifier: GPL-2.0 */
/*
 * esp32_compat.h - Linux kernel version compatibility layer
 *
 * Keeps esp32_dongle building cleanly across:
 *   - Linux 5.15 LTS (Ubuntu 22.04, Debian 11 backports, older PCs)
 *   - Linux 6.1 / 6.6 LTS (Debian 12, Raspberry Pi OS)
 *   - Linux 6.8 (Ubuntu 24.04 LTS — compile-verified baseline)
 *   - Linux 6.16 / 6.17 / 6.18 / 6.19 (timer + cfg80211 radio_idx updates)
 *   - Linux 7.0+ (Ubuntu 26.04.1 LTS "Resolute Raccoon")
 *   - Linux 7.3+ (cfg80211 wireless_dev refactor where applicable)
 */

#ifndef _ESP32_COMPAT_H_
#define _ESP32_COMPAT_H_

#include <linux/version.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/timer.h>
#include <linux/tty.h>

/* Ubuntu/Debian sometimes backport features; guard defensively */
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0)
static inline void esp32_eth_hw_addr_set(struct net_device *dev, const u8 *addr)
{
	memcpy(dev->dev_addr, addr, ETH_ALEN);
}
#else
#define esp32_eth_hw_addr_set(dev, addr) eth_hw_addr_set((dev), (addr))
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 18, 0)
#define esp32_netif_rx(skb) netif_rx_ni(skb)
#else
#define esp32_netif_rx(skb) netif_rx(skb)
#endif

/* Timer API renames in Linux 6.2 / 6.15 / 6.16 */
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 2, 0)
#define esp32_timer_delete_sync(t) del_timer_sync(t)
#define esp32_timer_delete(t)      del_timer(t)
#else
#define esp32_timer_delete_sync(t) timer_delete_sync(t)
#define esp32_timer_delete(t)      timer_delete(t)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 16, 0) && !defined(timer_container_of)
#define esp32_timer_container_of(var, callback_timer, timer_fieldname) \
	from_timer(var, callback_timer, timer_fieldname)
#else
#define esp32_timer_container_of(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)
#endif

/* tty_ldisc_ops->receive_buf2 signature changed in Linux 6.6 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
#define ESP32_LDISC_RX_RET   size_t
#define ESP32_LDISC_RX_CP    const u8 *
#define ESP32_LDISC_RX_FP    const u8 *
#define ESP32_LDISC_RX_COUNT size_t
#else
#define ESP32_LDISC_RX_RET   int
#define ESP32_LDISC_RX_CP    const unsigned char *
#define ESP32_LDISC_RX_FP    const char *
#define ESP32_LDISC_RX_COUNT int
#endif

/* tty_unregister_ldisc() became void in Linux 5.14 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 14, 0)
#define esp32_tty_unregister_ldisc(ldisc) tty_unregister_ldisc(ldisc)
#else
#define esp32_tty_unregister_ldisc(ldisc) \
	do { (void)tty_unregister_ldisc((ldisc)->num); } while (0)
#endif

/* cfg80211_ops->get_tx_power gained link_id in Linux 6.14 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 14, 0)
#define ESP32_CFG_TXPWR_HAS_LINK_ID 1
#else
#define ESP32_CFG_TXPWR_HAS_LINK_ID 0
#endif

/* cfg80211_ops gained radio_idx in Linux 6.17 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
#define ESP32_CFG_HAS_RADIO_IDX 1
#else
#define ESP32_CFG_HAS_RADIO_IDX 0
#endif

/* cfg80211_ops station callbacks moved from net_device* to wireless_dev* in Linux 7.3 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 3, 0)
#define ESP32_CFG_STA_USES_WDEV 1
#else
#define ESP32_CFG_STA_USES_WDEV 0
#endif

/* Older kernels (< 6.0) didn't pass link_id to cfg80211_connect_done or had slightly different helpers.
 * cfg80211_connect_bss() and cfg80211_disconnected() work uniformly across 5.15..7.x.
 */

/* N_DEVELOPMENT is 29 in upstream kernels; fallback defensively */
#ifndef N_DEVELOPMENT
#define N_DEVELOPMENT 29
#endif

/* tty->ops->write return/count type changed to ssize_t/size_t in 6.6 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
#define esp32_tty_write(tty, buf, len) \
	((tty)->ops->write((tty), (const u8 *)(buf), (size_t)(len)))
#else
#define esp32_tty_write(tty, buf, len) \
	((tty)->ops->write((tty), (const unsigned char *)(buf), (int)(len)))
#endif

/* netdev->stats is standard; strscpy replaced strncpy in 6.x */
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 10, 0)
#define esp32_strscpy(dst, src, size) strlcpy((dst), (src), (size))
#else
#define esp32_strscpy(dst, src, size) strscpy((dst), (src), (size))
#endif

#endif /* _ESP32_COMPAT_H_ */
