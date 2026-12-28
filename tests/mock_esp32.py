#!/usr/bin/env python3
"""PTY-based mock Classic ESP32 dongle for testing esp32-attach and protocol flow."""
import os
import pty
import select
import struct
import sys
import tty

END = 0xC0
ESC = 0xDB
ESC_END = 0xDC
ESC_ESC = 0xDD

CH_CTRL = 0x01
CH_WIFI_DATA = 0x02
CH_BT_HCI = 0x03

FLAG_RESP = 0x01
FLAG_EVENT = 0x02

CMD_HELLO = 0x01
CMD_PING = 0x02
CMD_WIFI_SCAN = 0x11
CMD_WIFI_CONNECT = 0x12
CMD_WIFI_DISCONNECT = 0x13
CMD_WIFI_STATUS = 0x14

MAGIC = 0x32505345
PROTO_VER = 1
CAPS = 0x0F  # WiFi | BT-Classic | BLE | WPA3


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def slip_encode(ch: int, flags: int, seq: int, payload: bytes) -> bytes:
    hdr = struct.pack("<BBHH", ch, flags, seq, len(payload))
    crc = struct.pack("<H", crc16_ccitt(hdr + payload))
    out = bytearray([END])
    for b in hdr + payload + crc:
        if b == END:
            out.extend([ESC, ESC_END])
        elif b == ESC:
            out.extend([ESC, ESC_ESC])
        else:
            out.append(b)
    out.append(END)
    return bytes(out)


class SlipDecoder:
    def __init__(self):
        self.buf = bytearray()
        self.esc = False

    def feed(self, data: bytes):
        frames = []
        for b in data:
            if b == END:
                if len(self.buf) >= 8 and not self.esc:
                    ch, flags, seq, plen = struct.unpack_from("<BBHH", self.buf, 0)
                    if len(self.buf) == 6 + plen + 2:
                        calc = crc16_ccitt(bytes(self.buf[: 6 + plen]))
                        wire = struct.unpack_from("<H", self.buf, 6 + plen)[0]
                        if calc == wire:
                            frames.append((ch, flags, seq, bytes(self.buf[6 : 6 + plen])))
                self.buf.clear()
                self.esc = False
            elif self.esc:
                self.esc = False
                if b == ESC_END:
                    self.buf.append(END)
                elif b == ESC_ESC:
                    self.buf.append(ESC)
                else:
                    self.buf.clear()
            elif b == ESC:
                self.esc = True
            else:
                self.buf.append(b)
        return frames


def handle_frame(master_fd: int, ch: int, _flags: int, seq: int, payload: bytes):
    if ch == CH_CTRL and len(payload) >= 2:
        op, _st = payload[0], payload[1]
        if op == CMD_HELLO:
            resp = struct.pack(
                "<IBBHII6s6s16s",
                MAGIC,
                PROTO_VER,
                1,  # Classic ESP32
                0,
                CAPS,
                921600,
                bytes([0x24, 0x0A, 0xC4, 0x11, 0x22, 0x33]),
                bytes([0x24, 0x0A, 0xC4, 0x11, 0x22, 0x34]),
                b"1.0.0-mock\x00",
            )
            os.write(master_fd, slip_encode(CH_CTRL, FLAG_RESP, seq, bytes([op, 0]) + resp))
        elif op == CMD_PING:
            resp = struct.pack("<II", 12345, 180000)
            os.write(master_fd, slip_encode(CH_CTRL, FLAG_RESP, seq, bytes([op, 0]) + resp))
        elif op in (CMD_WIFI_SCAN, CMD_WIFI_CONNECT, CMD_WIFI_DISCONNECT):
            os.write(master_fd, slip_encode(CH_CTRL, FLAG_RESP, seq, bytes([op, 0])))
    elif ch == CH_BT_HCI and len(payload) >= 4 and payload[0] == 0x01:
        # Echo Command Complete for HCI Reset (opcode 0x0C03)
        if payload[1] == 0x03 and payload[2] == 0x0C:
            evt = bytes([0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00])
            os.write(master_fd, slip_encode(CH_BT_HCI, 0, 0, evt))


def main():
    master_fd, slave_fd = pty.openpty()
    tty.setraw(master_fd)
    tty.setraw(slave_fd)
    slave_path = os.ttyname(slave_fd)
    print(slave_path, flush=True)

    # Emit simulated ROM boot text once to verify noise resilience
    os.write(master_fd, b"ets Jun  8 2016 00:22:57\r\nrst:0x1 (POWERON_RESET)\r\n")

    dec = SlipDecoder()
    try:
        while True:
            r, _, _ = select.select([master_fd], [], [], 1.0)
            if not r:
                continue
            try:
                chunk = os.read(master_fd, 1024)
            except OSError:
                break
            if not chunk:
                break
            for ch, flags, seq, payload in dec.feed(chunk):
                handle_frame(master_fd, ch, flags, seq, payload)
    finally:
        os.close(master_fd)
        os.close(slave_fd)


if __name__ == "__main__":
    main()
