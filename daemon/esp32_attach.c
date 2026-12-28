// SPDX-License-Identifier: GPL-2.0 OR MIT
/*
 * esp32_attach.c - Userspace attach daemon for the esp32_dongle kernel driver
 *
 * Configures a serial/USB-UART TTY (CP2102, CH340, CH9102, FT232, native CDC),
 * optionally runs a non-destructive HELLO probe so unrelated serial devices
 * are left untouched, switches the TTY line discipline to esp32_dongle
 * (default 29 = N_DEVELOPMENT), and holds the port open until terminated.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "esp32_mux_proto.h"

#ifndef N_TTY
#define N_TTY 0
#endif
#ifndef N_DEVELOPMENT
#define N_DEVELOPMENT 29
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static speed_t baud_to_speed(int baud)
{
	switch (baud) {
	case 9600:    return B9600;
	case 19200:   return B19200;
	case 38400:   return B38400;
	case 57600:   return B57600;
	case 115200:  return B115200;
	case 230400:  return B230400;
	case 460800:  return B460800;
	case 500000:  return B500000;
	case 576000:  return B576000;
	case 921600:  return B921600;
	case 1000000: return B1000000;
	case 1152000: return B1152000;
	case 1500000: return B1500000;
	case 2000000: return B2000000;
	case 2500000: return B2500000;
	case 3000000: return B3000000;
	default:      return 0;
	}
}

static uint64_t monotonic_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int configure_tty(int fd, int baud, bool is_pty, bool no_modem_ctrl)
{
	struct termios tio;
	speed_t spd = baud_to_speed(baud);

	if (spd == 0 && !is_pty) {
		fprintf(stderr, "esp32-attach: unsupported baudrate %d\n", baud);
		return -1;
	}

	if (tcgetattr(fd, &tio) < 0) {
		perror("tcgetattr");
		return -1;
	}

	cfmakeraw(&tio);
	tio.c_cflag |= (CLOCAL | CREAD);
	tio.c_cflag &= ~(CRTSCTS | HUPCL | CSTOPB | PARENB | CSIZE);
	tio.c_cflag |= CS8;
	tio.c_cc[VMIN] = 1;
	tio.c_cc[VTIME] = 0;

	if (!is_pty) {
		cfsetispeed(&tio, spd);
		cfsetospeed(&tio, spd);
	}

	if (tcsetattr(fd, TCSANOW, &tio) < 0) {
		perror("tcsetattr");
		return -1;
	}

	/* Keep DTR/RTS deasserted so ESP32 DevKit auto-reset transistor stays idle */
	if (!is_pty && !no_modem_ctrl) {
		int mctrl = 0;

		if (ioctl(fd, TIOCMGET, &mctrl) == 0) {
			mctrl &= ~(TIOCM_DTR | TIOCM_RTS);
			(void)ioctl(fd, TIOCMSET, &mctrl);
		}
	}

	(void)tcflush(fd, TCIOFLUSH);
	return 0;
}

static int write_all(int fd, const uint8_t *buf, size_t len)
{
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, buf + off, len - off);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN) {
				struct pollfd pfd = { .fd = fd, .events = POLLOUT };

				(void)poll(&pfd, 1, 200);
				continue;
			}
			return -1;
		}
		off += (size_t)n;
	}
	return 0;
}

static const char *chip_name(uint8_t chip_id)
{
	switch (chip_id) {
	case 1:  return "ESP32";
	case 2:  return "ESP32-S2";
	case 3:  return "ESP32-S3";
	case 4:  return "ESP32-C3";
	case 5:  return "ESP32-C6";
	default: return "ESP32-unknown";
	}
}

static int probe_esp32(int fd, int retries, int timeout_ms,
		       struct esp32_hello_resp *out_hello, bool verbose)
{
	uint8_t req[sizeof(struct esp32_ctrl_hdr)];
	uint8_t enc[64];
	size_t enc_len;
	struct esp32_slip_rx rx;
	uint8_t rbuf[512];

	req[0] = ESP32_CTRL_CMD_HELLO;
	req[1] = ESP32_STATUS_OK;

	for (int attempt = 1; attempt <= retries && !g_stop; attempt++) {
		uint16_t seq = (uint16_t)attempt;
		uint64_t deadline;

		enc_len = esp32_slip_encode(ESP32_CH_CTRL, 0, seq,
					    req, sizeof(req),
					    enc, sizeof(enc));
		if (enc_len == 0)
			return -1;

		if (verbose)
			fprintf(stderr, "esp32-attach: probe attempt %d/%d (seq=%u)\n",
				attempt, retries, seq);

		if (write_all(fd, enc, enc_len) < 0)
			return -1;

		esp32_slip_rx_init(&rx);
		deadline = monotonic_ms() + (uint64_t)timeout_ms;

		while (!g_stop) {
			uint64_t now = monotonic_ms();
			struct pollfd pfd = { .fd = fd, .events = POLLIN };
			int wait_ms;
			int pr;
			ssize_t n;

			if (now >= deadline)
				break;
			wait_ms = (int)(deadline - now);

			pr = poll(&pfd, 1, wait_ms);
			if (pr < 0) {
				if (errno == EINTR)
					continue;
				return -1;
			}
			if (pr == 0)
				break;
			if (!(pfd.revents & POLLIN))
				continue;

			n = read(fd, rbuf, sizeof(rbuf));
			if (n < 0) {
				if (errno == EAGAIN || errno == EINTR)
					continue;
				return -1;
			}
			if (n == 0)
				return -1;

			for (ssize_t i = 0; i < n; i++) {
				emux_u8 ch = 0, flags = 0;
				emux_u16 rseq = 0, rlen = 0;
				const emux_u8 *payload = NULL;
				int rc = esp32_slip_rx_byte(&rx, rbuf[i],
							    &ch, &flags, &rseq,
							    &payload, &rlen);
				if (rc != 1)
					continue;
				if (ch != ESP32_CH_CTRL || !(flags & ESP32_FLAG_RESP) ||
				    rseq != seq)
					continue;
				if (rlen < sizeof(struct esp32_ctrl_hdr) + sizeof(*out_hello))
					continue;

				const struct esp32_ctrl_hdr *chdr =
					(const struct esp32_ctrl_hdr *)payload;
				if (chdr->op != ESP32_CTRL_CMD_HELLO ||
				    chdr->status != ESP32_STATUS_OK)
					continue;

				memcpy(out_hello, payload + sizeof(*chdr),
				       sizeof(*out_hello));
				if (esp32_get_le32((const emux_u8 *)&out_hello->magic) !=
				    ESP32_MUX_MAGIC)
					continue;

				out_hello->fw_ver[ESP32_FW_VER_LEN - 1] = '\0';
				return 0;
			}
		}
	}

	return -1;
}

static void print_hello(const char *dev, const struct esp32_hello_resp *h)
{
	uint32_t caps = esp32_get_le32((const emux_u8 *)&h->caps);
	uint32_t max_baud = esp32_get_le32((const emux_u8 *)&h->max_baud);

	printf("device=%s chip=%s fw=%s proto=%u max_baud=%u caps=0x%x(",
	       dev, chip_name(h->chip_id), h->fw_ver,
	       h->proto_ver, max_baud, caps);
	bool first = true;
	if (caps & ESP32_CAP_WIFI)       { printf("%sWiFi", first ? "" : ","); first = false; }
	if (caps & ESP32_CAP_BT_CLASSIC) { printf("%sBT-Classic", first ? "" : ","); first = false; }
	if (caps & ESP32_CAP_BT_BLE)     { printf("%sBLE", first ? "" : ","); first = false; }
	if (caps & ESP32_CAP_WPA3_SAE)   { printf("%sWPA3", first ? "" : ","); first = false; }
	printf(") wifi_mac=%02x:%02x:%02x:%02x:%02x:%02x bt_mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
	       h->wifi_mac[0], h->wifi_mac[1], h->wifi_mac[2],
	       h->wifi_mac[3], h->wifi_mac[4], h->wifi_mac[5],
	       h->bt_mac[0], h->bt_mac[1], h->bt_mac[2],
	       h->bt_mac[3], h->bt_mac[4], h->bt_mac[5]);
	fflush(stdout);
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s -d <tty_device> [options]\n"
		"Options:\n"
		"  -d, --device <path>   Serial device (e.g. /dev/ttyUSB0, /dev/ttyACM0)\n"
		"  -b, --baud <rate>     UART baudrate (default: %d)\n"
		"  -l, --ldisc <num>     TTY line discipline (default: %d)\n"
		"  -p, --probe           Probe ESP32 HELLO before attaching kernel driver\n"
		"      --probe-only      Probe ESP32, print device info, and exit\n"
		"  -r, --retries <n>     Probe retry count (default: 5)\n"
		"  -t, --timeout <ms>    Per-probe timeout in ms (default: 600)\n"
		"      --no-modem-ctrl   Do not touch DTR/RTS lines\n"
		"  -v, --verbose         Verbose logging\n"
		"  -h, --help            Show this help\n",
		prog, ESP32_MUX_DEFAULT_BAUD, N_DEVELOPMENT);
}

int main(int argc, char **argv)
{
	const char *dev = NULL;
	int baud = ESP32_MUX_DEFAULT_BAUD;
	int ldisc = N_DEVELOPMENT;
	int retries = 5;
	int timeout_ms = 600;
	bool do_probe = false;
	bool probe_only = false;
	bool no_modem_ctrl = false;
	bool verbose = false;
	int fd = -1;
	int old_ldisc = N_TTY;
	bool ldisc_attached = false;
	bool is_pty = false;
	struct esp32_hello_resp hello;

	static const struct option opts[] = {
		{ "device",        required_argument, NULL, 'd' },
		{ "baud",          required_argument, NULL, 'b' },
		{ "ldisc",         required_argument, NULL, 'l' },
		{ "probe",         no_argument,       NULL, 'p' },
		{ "probe-only",    no_argument,       NULL,  1  },
		{ "retries",       required_argument, NULL, 'r' },
		{ "timeout",       required_argument, NULL, 't' },
		{ "no-modem-ctrl", no_argument,       NULL,  2  },
		{ "verbose",       no_argument,       NULL, 'v' },
		{ "help",          no_argument,       NULL, 'h' },
		{ NULL,            0,                 NULL,  0  }
	};

	int c;

	while ((c = getopt_long(argc, argv, "d:b:l:pr:t:vh", opts, NULL)) != -1) {
		switch (c) {
		case 'd': dev = optarg; break;
		case 'b': baud = atoi(optarg); break;
		case 'l': ldisc = atoi(optarg); break;
		case 'p': do_probe = true; break;
		case  1 : do_probe = true; probe_only = true; break;
		case 'r': retries = atoi(optarg); break;
		case 't': timeout_ms = atoi(optarg); break;
		case  2 : no_modem_ctrl = true; break;
		case 'v': verbose = true; break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	if (!dev) {
		usage(argv[0]);
		return 1;
	}
	if (retries < 1)
		retries = 1;
	if (timeout_ms < 50)
		timeout_ms = 50;

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);

	is_pty = (strncmp(dev, "/dev/pts/", 9) == 0);

	fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (fd < 0) {
		fprintf(stderr, "esp32-attach: open(%s): %s\n", dev, strerror(errno));
		return 1;
	}

	if (!is_pty && ioctl(fd, TIOCEXCL) < 0 && verbose)
		fprintf(stderr, "esp32-attach: warning: TIOCEXCL failed: %s\n",
			strerror(errno));

	if (configure_tty(fd, baud, is_pty, no_modem_ctrl) < 0) {
		close(fd);
		return 1;
	}

	if (do_probe) {
		memset(&hello, 0, sizeof(hello));
		if (probe_esp32(fd, retries, timeout_ms, &hello, verbose) < 0) {
			if (verbose || probe_only)
				fprintf(stderr,
					"esp32-attach: no ESP32 dongle responded on %s\n",
					dev);
			close(fd);
			return 2;
		}
		print_hello(dev, &hello);
		if (probe_only) {
			close(fd);
			return 0;
		}
	}

	/* Make sure kernel ldisc is active and attach */
	(void)ioctl(fd, TIOCGETD, &old_ldisc);
	if (ioctl(fd, TIOCSETD, &ldisc) < 0) {
		fprintf(stderr,
			"esp32-attach: TIOCSETD(%d) on %s failed: %s\n"
			"  (Is esp32_dongle.ko loaded? Run: sudo modprobe esp32_dongle)\n",
			ldisc, dev, strerror(errno));
		close(fd);
		return 1;
	}
	ldisc_attached = true;

	fprintf(stderr,
		"esp32-attach: attached %s at %d baud (ldisc=%d). Press Ctrl+C to detach.\n",
		dev, baud, ldisc);

	/* Keep fd open while kernel driver runs; wake on hangup or signal */
	while (!g_stop) {
		struct pollfd pfd = { .fd = fd, .events = 0 };
		int pr = poll(&pfd, 1, 1000);

		if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) {
			fprintf(stderr, "esp32-attach: %s disconnected\n", dev);
			break;
		}
	}

	if (ldisc_attached) {
		int restore = old_ldisc;

		(void)ioctl(fd, TIOCSETD, &restore);
	}
	close(fd);
	return 0;
}
