#!/usr/bin/env bash
# Portable installer for esp32-linux-dongle (Ubuntu 22.04/24.04/26.04.1, Debian, Arch, Fedora)
set -euo pipefail

PKG_NAME="esp32-dongle"
PKG_VER="1.0.0"
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DKMS_SRC="/usr/src/${PKG_NAME}-${PKG_VER}"

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root: sudo $0" >&2
    exit 1
fi

echo "==> Checking build dependencies..."
if command -v apt-get >/dev/null 2>&1; then
    echo "    (On Ubuntu/Debian ensure: build-essential dkms linux-headers-\$(uname -r) bluez wpasupplicant)"
elif command -v dnf >/dev/null 2>&1; then
    echo "    (On Fedora ensure: gcc make dkms kernel-devel bluez wpa_supplicant)"
elif command -v pacman >/dev/null 2>&1; then
    echo "    (On Arch ensure: base-devel dkms linux-headers bluez bluez-utils wpa_supplicant)"
fi

if command -v dkms >/dev/null 2>&1; then
    echo "==> Installing kernel module via DKMS (${DKMS_SRC})..."
    rm -rf "${DKMS_SRC}"
    mkdir -p "${DKMS_SRC}"
    cp -r "${REPO_ROOT}/dkms.conf" "${REPO_ROOT}/proto" "${REPO_ROOT}/driver" "${DKMS_SRC}/"
    dkms remove -m "${PKG_NAME}" -v "${PKG_VER}" --all >/dev/null 2>&1 || true
    dkms add -m "${PKG_NAME}" -v "${PKG_VER}"
    dkms build -m "${PKG_NAME}" -v "${PKG_VER}"
    dkms install -m "${PKG_NAME}" -v "${PKG_VER}" --force
else
    echo "==> DKMS not found; building and installing kernel module directly..."
    make -C "${REPO_ROOT}/driver" all
    make -C "${REPO_ROOT}/driver" modules_install
fi

echo "==> Building and installing esp32-attach daemon..."
make -C "${REPO_ROOT}/daemon" clean all install

echo "==> Installing udev rule and systemd service..."
install -m 0644 "${REPO_ROOT}/systemd/99-esp32-dongle.rules" /etc/udev/rules.d/99-esp32-dongle.rules
install -m 0644 "${REPO_ROOT}/systemd/esp32-dongle@.service" /etc/systemd/system/esp32-dongle@.service

echo "==> Registering module autoload and reloading udev/systemd..."
echo "esp32_dongle" > /etc/modules-load.d/esp32-dongle.conf
modprobe esp32_dongle || true
udevadm control --reload-rules
systemctl daemon-reload

echo ""
echo "Installation complete!"
echo "  1. Plug in your flashed Classic ESP32 DevKit via USB."
echo "  2. Check attach status:  systemctl status 'esp32-dongle@ttyUSB*.service'"
echo "  3. Check WiFi interface: iw dev   (look for wlan0)"
echo "  4. Check BT controller:  bluetoothctl list   (look for hci0)"
echo "  5. For Ubuntu 26.04.1 Server WiFi, see scripts/netplan-esp32-wifi.yaml.example"
