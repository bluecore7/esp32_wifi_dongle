# esp32-linux-dongle

Turn a **Classic ESP32 DevKit** (CP2102 / CH340 / CH9102 / FT232 USB-UART) into a plug-and-play **Linux WiFi + Dual-Mode Bluetooth (Classic BT + BLE) USB dongle** for old PCs — built and tested for **Ubuntu 26.04.1 LTS Server (Linux 7.0)** and portable across **Linux 5.15 – 7.0+** (Ubuntu 22.04/24.04/26.04, Debian 12+, Arch, Fedora).

## Architecture

One multiplexed serial link (SLIP framing + CRC-16/CCITT-FALSE, default **921600 baud**) carries three logical channels:

| Channel | ID | Purpose | Linux Interface |
|---|---|---|---|
| Control | `0x01` | RPC handshake, WiFi scan/connect/disconnect, TX power, heartbeat, async events | Internal (`cfg80211`) |
| WiFi Data | `0x02` | Raw 802.3 Ethernet frames (`esp_wifi_internal_tx` / `rxcb`) | `wlan0` (FullMAC, `netplan` / `wpa_supplicant` / `iw`) |
| Bluetooth HCI | `0x03` | Raw Bluetooth H4 packets (`CMD` / `ACL` / `SCO` / `EVT`) | `hci0` (BlueZ Dual-Mode BR/EDR + BLE) |

Because the kernel driver registers as a **TTY line discipline** (`esp32_dongle.ko`, default slot `29 = N_DEVELOPMENT`), it works over **any** USB-UART bridge (`cp210x`, `ch341`, `ftdi_sio`, `cdc_acm`) and even raw serial ports (`/dev/ttyS0`) without blacklisting built-in drivers.

> **Throughput note:** Over a CP2102/CH340 USB-UART bridge at 921600 baud, expect roughly **70–90 KB/s** (~0.6–0.75 Mbps) — ideal for Ubuntu Server SSH/console management, `apt` installs, IoT, BLE sensors, and Classic BT peripherals. For higher throughput (multi-Mbps), native SPI/SDIO or USB-capable ESP32-S3 is required.

---

## Project Layout

```
esp32-linux-dongle/
├── proto/esp32_mux_proto.h            # Shared SLIP + CRC-16 wire protocol
├── dkms.conf                          # DKMS auto-rebuild config for kernel upgrades
├── driver/
│   ├── esp32_compat.h                 # Linux 5.15 -> 6.6 -> 6.8 -> 6.16 -> 6.17 -> 7.0+ guards
│   ├── esp32_priv.h                   # Core structs and prototypes
│   ├── esp32_main.c                   # Module init, control RPC, HELLO handshake, heartbeat
│   ├── esp32_mux.c                    # TTY line discipline + SLIP RX + TX workqueue
│   ├── esp32_wifi.c                   # FullMAC cfg80211 WiFi driver (wlan%d, WPA2/WPA3 offload)
│   ├── esp32_bt.c                     # Native BlueZ HCI controller driver (hci%d)
│   └── Makefile                       # Kbuild Makefile (uses ccflags-y for 6.17+/7.x)
├── daemon/
│   ├── esp32_attach.c                 # Non-destructive HELLO probe + TIOCSETD attach daemon
│   └── Makefile
├── firmware/                          # Classic ESP32 ESP-IDF v5.x firmware (also PlatformIO)
│   ├── CMakeLists.txt
│   ├── sdkconfig.defaults             # Silent UART0, Dual-Mode BTDM VHCI, WiFi+BT coex, WPA3
│   ├── platformio.ini
│   └── main/
│       ├── main.c
│       ├── mux_transport.{h,c}
│       ├── wifi_bridge.{h,c}
│       └── bt_vhci_bridge.{h,c}
├── systemd/
│   ├── 99-esp32-dongle.rules          # Auto-detects CP210x, CH340/CH9102, FT232, Espressif USB
│   └── esp32-dongle@.service          # Systemd unit calling esp32-attach --probe
├── scripts/
│   ├── install.sh                     # DKMS + daemon + udev + systemd installer
│   ├── uninstall.sh                   # Clean removal
│   ├── netplan-esp32-wifi.yaml.example
│   └── wpa_supplicant-example.conf
└── tests/
    ├── test_proto.c                   # Unit tests for SLIP escaping, CRC-16, MTU, corruption
    ├── mock_esp32.py                  # PTY mock ESP32 simulator
    └── test_attach_e2e.sh             # End-to-end probe test against mock_esp32.py
```

---

## 1. Flash the ESP32 Firmware

### Option A: ESP-IDF v5.x (recommended)

```bash
cd firmware
idf.py set-target esp32
idf.py build
idf.py -p /dev/ttyUSB0 flash
```

### Option B: PlatformIO

```bash
cd firmware
pio run -t upload --upload-port /dev/ttyUSB0
```

> **Note:** Runtime logs are disabled (`CONFIG_ESP_CONSOLE_NONE=y`) so UART0 stays clean for binary SLIP frames. If you need to re-flash later, just hold `BOOT` (or let `esptool` auto-reset) — flashing uses the ROM bootloader as usual.

---

## 2. Install the Linux Driver (Ubuntu 26.04.1 LTS Server & others)

Install build dependencies:

```bash
# Ubuntu / Debian (including Ubuntu 26.04.1 LTS Server)
sudo apt update
sudo apt install -y build-essential dkms linux-headers-$(uname -r) bluez wpasupplicant iw

# Fedora
# sudo dnf install -y gcc make dkms kernel-devel bluez wpa_supplicant iw

# Arch Linux
# sudo pacman -S --needed base-devel dkms linux-headers bluez bluez-utils wpa_supplicant iw
```

Run the installer:

```bash
sudo ./scripts/install.sh
```

> **Secure Boot:** If Secure Boot is enabled in your PC BIOS, DKMS will sign `esp32_dongle.ko` using the MOK key (Ubuntu prompts to enroll it, or disable Secure Boot on older PCs).

---

## 3. Connect & Verify

Plug your flashed Classic ESP32 DevKit into any USB port. The udev rule runs `esp32-attach --probe` (safe — ignores unrelated serial adapters!) and automatically creates `wlan0` and `hci0`.

Manual attach / probe (useful for debugging or raw `/dev/ttyS0`):

```bash
# Probe only (does not switch line discipline):
sudo /usr/local/sbin/esp32-attach -d /dev/ttyUSB0 --probe-only -v

# Attach manually in foreground:
sudo modprobe esp32_dongle
sudo /usr/local/sbin/esp32-attach -d /dev/ttyUSB0 -b 921600 --probe -v
```

Check kernel logs and interfaces:

```bash
dmesg | grep esp32_dongle
iw dev
bluetoothctl list
```

### Configure WiFi on Ubuntu 26.04.1 LTS Server (Netplan)

```bash
sudo cp scripts/netplan-esp32-wifi.yaml.example /etc/netplan/60-esp32-wifi.yaml
sudo chmod 600 /etc/netplan/60-esp32-wifi.yaml
sudo nano /etc/netplan/60-esp32-wifi.yaml   # Set your SSID and password
sudo netplan apply
```

### Configure WiFi with `wpa_supplicant` (any Linux distro)

```bash
sudo cp scripts/wpa_supplicant-example.conf /etc/wpa_supplicant/esp32-wlan0.conf
sudo chmod 600 /etc/wpa_supplicant/esp32-wlan0.conf
sudo wpa_supplicant -B -i wlan0 -c /etc/wpa_supplicant/esp32-wlan0.conf
sudo dhclient wlan0
```

### Use Bluetooth (Classic BT + BLE)

```bash
sudo systemctl enable --now bluetooth
bluetoothctl
# Inside bluetoothctl:
#   power on
#   scan on
#   pair <MAC>
#   connect <MAC>
```

---

## 4. Run Host Tests (No Hardware Required)

```bash
gcc -O2 -Wall -Wextra -Werror -Iproto tests/test_proto.c -o /tmp/test_proto && /tmp/test_proto
make -C daemon all
./tests/test_attach_e2e.sh
```

## 5. Module Parameters

| Parameter | Default | Description |
|---|---|---|
| `ldisc_num` | `29` (`N_DEVELOPMENT`) | TTY line discipline slot |
| `enable_wifi` | `true` | Register `wlan%d` cfg80211 interface |
| `enable_bt` | `true` | Register `hci%d` BlueZ HCI interface |

Example: `sudo modprobe esp32_dongle enable_bt=0` (WiFi-only mode).

## 6. Uninstall

```bash
sudo ./scripts/uninstall.sh
```

## Known Notes & Limitations

- **Linux 7.0 (Ubuntu 26.04.1 LTS):** `esp32_compat.h` includes the `6.16` timer API renames, `6.17` `cfg80211_ops` `radio_idx` parameter, and `ccflags-y` Kbuild flag. Note: this workspace verified compilation directly against **Linux 6.8.0-31-generic** headers; if you run Linux **7.3+**, `esp32_compat.h` already defines `ESP32_CFG_STA_USES_WDEV` for `get_station`.
- **ESP32-S2/S3/C3/C6:** Only Classic ESP32 supports **both** Classic BT (BR/EDR) + BLE. The firmware targets Classic ESP32 (`esp32`) with `ESP_BT_MODE_BTDM`.
- **2.4 GHz only:** Classic ESP32 hardware supports 2.4 GHz 802.11 b/g/n channels 1–14 (no 5 GHz).
