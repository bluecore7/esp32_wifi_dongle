#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp32_mux_proto.h"

static void test_endian_and_crc(void)
{
	emux_u8 b[4];
	const emux_u8 vec[] = "123456789";

	esp32_put_le16(b, 0xABCD);
	assert(b[0] == 0xCD && b[1] == 0xAB);
	assert(esp32_get_le16(b) == 0xABCD);

	esp32_put_le32(b, 0x12345678U);
	assert(b[0] == 0x78 && b[1] == 0x56 && b[2] == 0x34 && b[3] == 0x12);
	assert(esp32_get_le32(b) == 0x12345678U);

	/* Standard check value for CRC-16/CCITT-FALSE("123456789") == 0x29B1 */
	assert(esp32_crc16(vec, 9) == 0x29B1);
}

static void test_slip_roundtrip_special_bytes(void)
{
	emux_u8 payload[] = { 0xC0, 0xDB, 0xDC, 0xDD, 0x00, 0xFF, 0xC0, 0xDB };
	emux_u8 wire[256];
	size_t wlen;
	struct esp32_slip_rx rx;
	int got = 0;

	wlen = esp32_slip_encode(ESP32_CH_WIFI_DATA, ESP32_FLAG_EVENT, 0x1234,
				 payload, sizeof(payload), wire, sizeof(wire));
	assert(wlen > 0);

	esp32_slip_rx_init(&rx);
	/* Inject ROM boot banner garbage before valid frame */
	const char *noise = "ets Jun  8 2016 00:22:57\r\nrst:0x1\r\n";
	for (size_t i = 0; noise[i] != '\0'; i++) {
		emux_u8 ch = 0, fl = 0;
		emux_u16 seq = 0, plen = 0;
		const emux_u8 *p = NULL;
		(void)esp32_slip_rx_byte(&rx, (emux_u8)noise[i], &ch, &fl, &seq, &p, &plen);
	}

	for (size_t i = 0; i < wlen; i++) {
		emux_u8 ch = 0, fl = 0;
		emux_u16 seq = 0, plen = 0;
		const emux_u8 *p = NULL;
		int rc = esp32_slip_rx_byte(&rx, wire[i], &ch, &fl, &seq, &p, &plen);
		if (rc == 1) {
			assert(ch == ESP32_CH_WIFI_DATA);
			assert(fl == ESP32_FLAG_EVENT);
			assert(seq == 0x1234);
			assert(plen == sizeof(payload));
			assert(memcmp(p, payload, sizeof(payload)) == 0);
			got++;
		} else if (i == 0) {
			/* Leading END discards the preceding ROM boot text fragment */
			assert(rc == -1);
		} else {
			assert(rc == 0);
		}
	}
	assert(got == 1);
}

static void test_max_payload_and_crc_corruption(void)
{
	emux_u8 payload[ESP32_MUX_MAX_PAYLOAD];
	emux_u8 wire[ESP32_MUX_MAX_FRAME_LEN * 2 + 4];
	size_t wlen;
	struct esp32_slip_rx rx;
	int got = 0;
	int errs = 0;

	for (size_t i = 0; i < sizeof(payload); i++)
		payload[i] = (emux_u8)(i & 0xFF);

	wlen = esp32_slip_encode(ESP32_CH_BT_HCI, 0, 7,
				 payload, sizeof(payload), wire, sizeof(wire));
	assert(wlen > 0);

	/* Valid full MTU frame */
	esp32_slip_rx_init(&rx);
	for (size_t i = 0; i < wlen; i++) {
		emux_u8 ch = 0, fl = 0;
		emux_u16 seq = 0, plen = 0;
		const emux_u8 *p = NULL;
		int rc = esp32_slip_rx_byte(&rx, wire[i], &ch, &fl, &seq, &p, &plen);
		if (rc == 1) {
			assert(ch == ESP32_CH_BT_HCI && plen == sizeof(payload));
			assert(memcmp(p, payload, sizeof(payload)) == 0);
			got++;
		} else if (rc < 0) {
			errs++;
		}
	}
	assert(got == 1 && errs == 0);

	/* Corrupt one byte inside payload and confirm CRC rejects it */
	wire[10] ^= 0x55;
	esp32_slip_rx_init(&rx);
	got = 0;
	errs = 0;
	for (size_t i = 0; i < wlen; i++) {
		int rc = esp32_slip_rx_byte(&rx, wire[i], NULL, NULL, NULL, NULL, NULL);
		if (rc == 1) got++;
		if (rc < 0) errs++;
	}
	assert(got == 0 && errs == 1);
}

static void test_struct_sizes(void)
{
	assert(sizeof(struct esp32_mux_hdr) == 6);
	assert(sizeof(struct esp32_ctrl_hdr) == 2);
	assert(sizeof(struct esp32_hello_resp) == 44);
	assert(sizeof(struct esp32_wifi_connect_req) == 108);
	assert(sizeof(struct esp32_scan_result_evt) == 42);
}

int main(void)
{
	test_endian_and_crc();
	test_slip_roundtrip_special_bytes();
	test_max_payload_and_crc_corruption();
	test_struct_sizes();
	printf("test_proto: all tests passed!\n");
	return 0;
}
