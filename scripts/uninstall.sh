#!/usr/bin/env bash
set -euo pipefail

PKG_NAME="esp32-dongle"
PKG_VER="1.0.0"

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root: sudo $0" >&2
    exit 1
fi

echo "==> Stopping running esp32-dongle services..."
systemctl stop 'esp32-dongle@*.service' 2>/dev/null || true

echo "==> Removing udev rules, systemd unit, and module autoload..."
rm -f /etc/udev/rules.d/99-esp32-dongle.rules
rm -f /etc/systemd/system/esp32-dongle@.service
rm -f /etc/modules-load.d/esp32-dongle.conf
udevadm control --reload-rules || true
systemctl daemon-reload || true

echo "==> Removing esp32-attach daemon..."
rm -f /usr/local/sbin/esp32-attach

echo "==> Unloading and removing kernel module..."
rmmod esp32_dongle 2>/dev/null || true
if command -v dkms >/dev/null 2>&1; then
    dkms remove -m "${PKG_NAME}" -v "${PKG_VER}" --all 2>/dev/null || true
    rm -rf "/usr/src/${PKG_NAME}-${PKG_VER}"
fi

echo "Uninstalled esp32-linux-dongle cleanly."
