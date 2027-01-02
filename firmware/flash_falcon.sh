#!/usr/bin/env bash
set -euo pipefail

VTX_HOST="${1:-192.168.1.10}"
SSH_USER="${2:-root}"
KERNEL_PATH="${KERNEL_PATH:-firmware/out/uImage.ssc338q}"
ROOTFS_PATH="${ROOTFS_PATH:-firmware/out/rootfs.squashfs.ssc338q}"
CONFIRM_LIPO="${CONFIRM_LIPO:-0}"
DRY_RUN="${DRY_RUN:-0}"

for arg in "$@"; do
  case "$arg" in
    --confirm-lipo) CONFIRM_LIPO=1 ;;
    --dry-run) DRY_RUN=1 ;;
  esac
done

if [ "$CONFIRM_LIPO" != "1" ]; then
  echo "ABORTED: LiPo flight battery confirmation required (--confirm-lipo or CONFIRM_LIPO=1)." >&2
  exit 1
fi

MAX_KERNEL=$((0x200000))
MAX_ROOTFS=$((0x800000))
KSIZE="$(stat -c%s "$KERNEL_PATH")"
RSIZE="$(stat -c%s "$ROOTFS_PATH")"

[ "$KSIZE" -gt 0 ] && [ "$KSIZE" -le "$MAX_KERNEL" ] || { echo "ABORTED: uImage size $KSIZE > 0x200000"; exit 1; }
[ "$RSIZE" -gt 0 ] && [ "$RSIZE" -le "$MAX_ROOTFS" ] || { echo "ABORTED: rootfs size $RSIZE > 0x800000"; exit 1; }

KSHA="$(sha256sum "$KERNEL_PATH" | awk '{print $1}')"
RSHA="$(sha256sum "$ROOTFS_PATH" | awk '{print $1}')"
echo "[flash] Kernel: ${KSIZE}B (${KSHA}) | Rootfs: ${RSIZE}B (${RSHA})"
echo "[flash] Zero-Serial SD rescue: firmware/out/falcon-update.tar.gz + .sha256 on the microSD root updates ONLY /dev/mtd3 (rootfs); FALCON_RESET.txt restores /rom configs."
echo "[flash] Hard-brick limits: this script writes only /dev/mtd2 and /dev/mtd3; it never touches /dev/mtd0 (U-Boot) or /dev/mtd1 (env). Corrupted U-Boot/env or dead hardware cannot be recovered by SD/OTA (needs UART/SPI programmer)."

if [ "$DRY_RUN" = "1" ]; then
  echo "[flash] DRY-RUN passed all local safety checks."
  exit 0
fi

curl -fsS -X POST "http://${VTX_HOST}:8080/api/v1/prepare_flash" -H "Content-Type: application/json" -d '{}' >/dev/null
for i in 1 2 3 4 5; do
  sleep 1
  curl -fsS "http://${VTX_HOST}:8080/api/status" >/dev/null
done

MTD_INFO="$(ssh -o StrictHostKeyChecking=accept-new "${SSH_USER}@${VTX_HOST}" "cat /proc/mtd")"
echo "$MTD_INFO" | grep -q 'mtd0: 00040000.*"boot"' || { echo "ABORTED: Unexpected mtd0 layout (0x00000-0x50000 protected)"; exit 1; }
echo "$MTD_INFO" | grep -q 'mtd1: 00010000.*"env"' || { echo "ABORTED: Unexpected mtd1 layout (0x00000-0x50000 protected)"; exit 1; }
MTD2_HEX="$(echo "$MTD_INFO" | awk -F'[ :]+' '/^mtd2:.*"kernel"/ {print $2}')"
MTD3_HEX="$(echo "$MTD_INFO" | awk -F'[ :]+' '/^mtd3:.*"rootfs"/ {print $2}')"
[ -n "$MTD2_HEX" ] && [ -n "$MTD3_HEX" ] || { echo "ABORTED: Unexpected mtd2/mtd3 layout"; exit 1; }
[ "$KSIZE" -le "$((0x${MTD2_HEX}))" ] || { echo "ABORTED: Kernel exceeds live mtd2 size"; exit 1; }
[ "$RSIZE" -le "$((0x${MTD3_HEX}))" ] || { echo "ABORTED: Rootfs exceeds live mtd3 size"; exit 1; }

scp -O "$KERNEL_PATH" "${SSH_USER}@${VTX_HOST}:/tmp/uImage.ssc338q"
scp -O "$ROOTFS_PATH" "${SSH_USER}@${VTX_HOST}:/tmp/rootfs.squashfs.ssc338q"
ssh "${SSH_USER}@${VTX_HOST}" "set -e; echo '${KSHA}  /tmp/uImage.ssc338q' | sha256sum -c -; echo '${RSHA}  /tmp/rootfs.squashfs.ssc338q' | sha256sum -c -; flashcp -v /tmp/uImage.ssc338q /dev/mtd2; flashcp -v /tmp/rootfs.squashfs.ssc338q /dev/mtd3; rm -f /tmp/uImage.ssc338q /tmp/rootfs.squashfs.ssc338q; sync; reboot"
echo "[flash] Flash written (mtd2+mtd3 only); VTX rebooting. For headless recovery use the microSD FALCON_RESET.txt / falcon-update.tar.gz workflow from docs/SAFETY.md."
