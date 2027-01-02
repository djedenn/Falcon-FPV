#!/usr/bin/env bash
set -euo pipefail

# RAM-only bench runner for Mario AIO (SSC338Q Star6E).
# Stages all binaries and configs strictly inside /tmp/falcon with ZERO flash writes.
# Rebooting the Mario AIO restores stock firmware completely.

TARGET_IP="${1:-192.168.1.10}"
TARGET_USER="${2:-root}"
SSH_TARGET="${TARGET_USER}@${TARGET_IP}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

WAYBEAM_BIN="${ROOT_DIR}/out/star6e/waybeam"
FALCON_BIN="${ROOT_DIR}/out/star6e/falcon-air"
TMPCFG_SO="${ROOT_DIR}/out/star6e/libfalcon_tmpcfg.so"
WAYBEAM_CFG="${ROOT_DIR}/air/configs/waybeam.mario-aio.json"
FALCON_CFG="${ROOT_DIR}/air/configs/falcon.default.json"

for f in "$WAYBEAM_BIN" "$FALCON_BIN" "$TMPCFG_SO" "$WAYBEAM_CFG" "$FALCON_CFG"; do
  if [ ! -f "$f" ]; then
    echo "ERROR: Missing required artifact: $f" >&2
    exit 1
  fi
done

echo "[bench] Staging Falcon into ${SSH_TARGET}:/tmp/falcon (RAM-only, zero flash writes)..."
ssh -o StrictHostKeyChecking=accept-new "$SSH_TARGET" "mkdir -p /tmp/falcon/etc"

scp -q "$WAYBEAM_BIN" "$FALCON_BIN" "$TMPCFG_SO" "${SSH_TARGET}:/tmp/falcon/"
scp -q "$WAYBEAM_CFG" "${SSH_TARGET}:/tmp/falcon/etc/waybeam.json"
scp -q "$FALCON_CFG" "${SSH_TARGET}:/tmp/falcon/etc/config.json"
scp -q "$FALCON_CFG" "${SSH_TARGET}:/tmp/falcon/etc/last_good.json"

echo "[bench] Temporarily stopping stock majestic/wifibroadcast in RAM and launching Falcon..."
ssh -t "$SSH_TARGET" '
  set -e
  chmod +x /tmp/falcon/waybeam /tmp/falcon/falcon-air
  killall -9 majestic wfb_tx wfb_rx wifibroadcast msposd waybeam falcon-air 2>/dev/null || true
  sleep 1
  rm -f /dev/shm/venc_frames 2>/dev/null || true
  cleanup() {
    killall -TERM falcon-air waybeam 2>/dev/null || true
    rm -f /dev/shm/venc_frames 2>/dev/null || true
    echo "[bench] Stopped Falcon in /tmp. Reboot Mario AIO to restore stock firmware."
  }
  trap cleanup INT TERM EXIT
  /tmp/falcon/falcon-air \
    --config-dir /tmp/falcon/etc \
    --waybeam-bin /tmp/falcon/waybeam \
    --waybeam-cfg /tmp/falcon/etc/waybeam.json \
    --tmpcfg-so /tmp/falcon/libfalcon_tmpcfg.so \
    --no-watchdog
'
