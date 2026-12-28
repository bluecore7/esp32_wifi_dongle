#include "bt_vhci_bridge.h"
#include "mux_transport.h"

#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_bt.h"
#include "esp_mac.h"

#define BT_TX_QUEUE_LEN 24

struct bt_tx_pkt {
	uint8_t *data;
	uint16_t len;
};

static QueueHandle_t     s_bt_tx_queue = NULL;
static SemaphoreHandle_t s_bt_send_ready = NULL;

static void vhci_host_send_available(void)
{
	if (s_bt_send_ready)
		xSemaphoreGive(s_bt_send_ready);
}

static int vhci_host_recv(uint8_t *data, uint16_t len)
{
	if (!data || len < 2 || len > ESP32_MUX_MAX_PAYLOAD)
		return 0;

	/* Forward raw H4 packet (evt/acl/sco) straight to Linux BlueZ */
	(void)mux_send_frame(ESP32_CH_BT_HCI, 0, 0, data, len);
	return 0;
}

static const esp_vhci_host_callback_t s_vhci_cb = {
	.notify_host_send_available = vhci_host_send_available,
	.notify_host_recv           = vhci_host_recv,
};

static void bt_vhci_tx_task(void *arg)
{
	struct bt_tx_pkt pkt;

	(void)arg;
	for (;;) {
		if (xQueueReceive(s_bt_tx_queue, &pkt, portMAX_DELAY) != pdTRUE)
			continue;

		while (!esp_vhci_host_check_send_available())
			(void)xSemaphoreTake(s_bt_send_ready, pdMS_TO_TICKS(10));

		if (pkt.data && pkt.len > 0)
			esp_vhci_host_send_packet(pkt.data, pkt.len);

		free(pkt.data);
	}
}

esp_err_t bt_vhci_bridge_init(uint8_t out_bd_addr[ESP32_ETH_ALEN])
{
	esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
	esp_err_t err;

	s_bt_tx_queue = xQueueCreate(BT_TX_QUEUE_LEN, sizeof(struct bt_tx_pkt));
	s_bt_send_ready = xSemaphoreCreateBinary();
	if (!s_bt_tx_queue || !s_bt_send_ready)
		return ESP_ERR_NO_MEM;

	err = esp_read_mac(out_bd_addr, ESP_MAC_BT);
	if (err != ESP_OK)
		return err;

	err = esp_bt_controller_init(&bt_cfg);
	if (err != ESP_OK)
		return err;

	/* Dual-mode Classic Bluetooth (BR/EDR) + BLE controller */
	err = esp_bt_controller_enable(ESP_BT_MODE_BTDM);
	if (err != ESP_OK)
		return err;

	err = esp_vhci_host_register_callback(&s_vhci_cb);
	if (err != ESP_OK)
		return err;

	if (xTaskCreatePinnedToCore(bt_vhci_tx_task, "bt_vhci_tx", 3072,
				    NULL, 9, NULL, 0) != pdPASS)
		return ESP_ERR_NO_MEM;

	return ESP_OK;
}

void bt_vhci_bridge_handle_tx(const uint8_t *h4_pkt, uint16_t len)
{
	struct bt_tx_pkt pkt;

	if (!s_bt_tx_queue || !h4_pkt || len < 2 || len > ESP32_MUX_MAX_PAYLOAD)
		return;

	pkt.data = (uint8_t *)malloc(len);
	if (!pkt.data)
		return;
	memcpy(pkt.data, h4_pkt, len);
	pkt.len = len;

	if (xQueueSend(s_bt_tx_queue, &pkt, pdMS_TO_TICKS(10)) != pdTRUE)
		free(pkt.data);
}

void bt_vhci_bridge_reset(void)
{
	/* Standard HCI Reset command (OGF=0x03, OCF=0x0003, param_len=0) */
	static const uint8_t hci_reset[4] = { ESP32_H4_CMD, 0x03, 0x0C, 0x00 };

	bt_vhci_bridge_handle_tx(hci_reset, sizeof(hci_reset));
}
