#include "mux_transport.h"

#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "esp_log.h"

#define MUX_UART_NUM      UART_NUM_0
#define MUX_UART_RX_BUF   8192
#define MUX_UART_TX_BUF   8192
#define MUX_TX_QUEUE_LEN  48
#define MUX_TX_TASK_STACK 4096
#define MUX_RX_TASK_STACK 6144

struct mux_tx_item {
	uint8_t *data;
	size_t   len;
};

static QueueHandle_t s_tx_queue = NULL;
static mux_rx_cb_t   s_rx_cb = NULL;
static struct esp32_slip_rx s_rx_state;

static void mux_tx_task(void *arg)
{
	struct mux_tx_item item;

	(void)arg;
	for (;;) {
		if (xQueueReceive(s_tx_queue, &item, portMAX_DELAY) == pdTRUE) {
			if (item.data && item.len > 0) {
				size_t off = 0;

				while (off < item.len) {
					int n = uart_write_bytes(MUX_UART_NUM,
								 item.data + off,
								 item.len - off);
					if (n <= 0)
						break;
					off += (size_t)n;
				}
			}
			free(item.data);
		}
	}
}

static void mux_rx_task(void *arg)
{
	uint8_t rbuf[512];

	(void)arg;
	esp32_slip_rx_init(&s_rx_state);

	for (;;) {
		int n = uart_read_bytes(MUX_UART_NUM, rbuf, sizeof(rbuf),
					pdMS_TO_TICKS(50));
		if (n <= 0)
			continue;

		for (int i = 0; i < n; i++) {
			emux_u8 ch = 0, flags = 0;
			emux_u16 seq = 0, plen = 0;
			const emux_u8 *payload = NULL;
			int rc = esp32_slip_rx_byte(&s_rx_state, rbuf[i],
						    &ch, &flags, &seq,
						    &payload, &plen);
			if (rc == 1 && s_rx_cb)
				s_rx_cb(ch, flags, seq, payload, plen);
		}
	}
}

esp_err_t mux_transport_init(int baudrate, mux_rx_cb_t rx_cb)
{
	uart_config_t cfg = {
		.baud_rate  = baudrate,
		.data_bits  = UART_DATA_8_BITS,
		.parity     = UART_PARITY_DISABLE,
		.stop_bits  = UART_STOP_BITS_1,
		.flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
		.source_clk = UART_SCLK_DEFAULT,
	};
	esp_err_t err;

	s_rx_cb = rx_cb;

	/* Silence ESP-IDF runtime logging completely so UART0 stays clean */
	esp_log_level_set("*", ESP_LOG_NONE);

	err = uart_driver_install(MUX_UART_NUM, MUX_UART_RX_BUF, MUX_UART_TX_BUF,
				  0, NULL, 0);
	if (err != ESP_OK)
		return err;

	err = uart_param_config(MUX_UART_NUM, &cfg);
	if (err != ESP_OK)
		return err;

	/* Explicitly bind UART0 TX=GPIO1, RX=GPIO3 (needed when CONFIG_ESP_CONSOLE_NONE=y) */
	err = uart_set_pin(MUX_UART_NUM, 1, 3,
			   UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
	if (err != ESP_OK)
		return err;

	s_tx_queue = xQueueCreate(MUX_TX_QUEUE_LEN, sizeof(struct mux_tx_item));
	if (!s_tx_queue)
		return ESP_ERR_NO_MEM;

	if (xTaskCreatePinnedToCore(mux_tx_task, "mux_tx", MUX_TX_TASK_STACK,
				    NULL, 10, NULL, 1) != pdPASS)
		return ESP_ERR_NO_MEM;

	if (xTaskCreatePinnedToCore(mux_rx_task, "mux_rx", MUX_RX_TASK_STACK,
				    NULL, 11, NULL, 1) != pdPASS)
		return ESP_ERR_NO_MEM;

	return ESP_OK;
}

esp_err_t mux_send_frame(uint8_t channel, uint8_t flags, uint16_t seq,
			 const uint8_t *payload, uint16_t len)
{
	struct mux_tx_item item;
	size_t max_enc;

	if (!s_tx_queue || len > ESP32_MUX_MAX_PAYLOAD)
		return ESP_ERR_INVALID_ARG;

	max_enc = 2 + (size_t)(ESP32_MUX_HDR_LEN + len + ESP32_MUX_CRC_LEN) * 2;
	item.data = (uint8_t *)malloc(max_enc);
	if (!item.data)
		return ESP_ERR_NO_MEM;

	item.len = esp32_slip_encode(channel, flags, seq, payload, len,
				     item.data, max_enc);
	if (item.len == 0) {
		free(item.data);
		return ESP_FAIL;
	}

	if (xQueueSend(s_tx_queue, &item, pdMS_TO_TICKS(20)) != pdTRUE) {
		free(item.data);
		return ESP_ERR_TIMEOUT;
	}
	return ESP_OK;
}

esp_err_t mux_send_ctrl_resp(uint8_t op, uint8_t status, uint16_t seq,
			     const void *body, uint16_t body_len)
{
	uint8_t buf[sizeof(struct esp32_ctrl_hdr) + 256];
	struct esp32_ctrl_hdr *hdr = (struct esp32_ctrl_hdr *)buf;

	if (body_len > 256)
		return ESP_ERR_INVALID_SIZE;
	hdr->op = op;
	hdr->status = status;
	if (body && body_len > 0)
		memcpy(buf + sizeof(*hdr), body, body_len);

	return mux_send_frame(ESP32_CH_CTRL, ESP32_FLAG_RESP, seq,
			      buf, (uint16_t)(sizeof(*hdr) + body_len));
}

esp_err_t mux_send_ctrl_evt(uint8_t op, const void *body, uint16_t body_len)
{
	uint8_t buf[sizeof(struct esp32_ctrl_hdr) + 256];
	struct esp32_ctrl_hdr *hdr = (struct esp32_ctrl_hdr *)buf;

	if (body_len > 256)
		return ESP_ERR_INVALID_SIZE;
	hdr->op = op;
	hdr->status = ESP32_STATUS_OK;
	if (body && body_len > 0)
		memcpy(buf + sizeof(*hdr), body, body_len);

	return mux_send_frame(ESP32_CH_CTRL, ESP32_FLAG_EVENT, 0,
			      buf, (uint16_t)(sizeof(*hdr) + body_len));
}
