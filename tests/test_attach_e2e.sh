#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ATTACH_BIN="${REPO_ROOT}/daemon/esp32-attach"

if [[ ! -x "${ATTACH_BIN}" ]]; then
    make -C "${REPO_ROOT}/daemon" all
fi

PTY_FILE="$(mktemp)"
python3 "${REPO_ROOT}/tests/mock_esp32.py" > "${PTY_FILE}" &
MOCK_PID=$!
trap 'kill "${MOCK_PID}" 2>/dev/null || true; rm -f "${PTY_FILE}"' EXIT

for _ in $(seq 1 30); do
    if [[ -s "${PTY_FILE}" ]]; then
        break
    fi
    sleep 0.1
done

SLAVE_PTY="$(head -n1 "${PTY_FILE}")"
if [[ -z "${SLAVE_PTY}" ]]; then
    echo "FAIL: mock_esp32.py did not publish a PTY path" >&2
    exit 1
fi

echo "==> Probing mock ESP32 on ${SLAVE_PTY}..."
OUT="$("${ATTACH_BIN}" --device "${SLAVE_PTY}" --probe-only --retries 3 --timeout 500 -v)"
echo "    Output: ${OUT}"

echo "${OUT}" | grep -q "chip=ESP32"
echo "${OUT}" | grep -q "fw=1.0.0-mock"
echo "${OUT}" | grep -q "WiFi,BT-Classic,BLE,WPA3"
echo "${OUT}" | grep -q "wifi_mac=24:0a:c4:11:22:33"
echo "${OUT}" | grep -q "bt_mac=24:0a:c4:11:22:34"

echo "test_attach_e2e: PASS!"
