#!/usr/bin/env bash
set -euo pipefail

# Falcon FPV stripped rootfs and kernel builder for OpenIPC Mario AIO (SSC338Q / Star6E)
# Uses an official OpenIPC ssc338q release strictly as read-only kernel + SigmaStar blob donor.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
WORK_DIR="${ROOT_DIR}/firmware/work"
OUT_DIR="${ROOT_DIR}/firmware/out"
CACHE_DIR="${HOME}/.cache/falcon/openipc-donor"

DONOR_URL="${DONOR_URL:-https://github.com/OpenIPC/builder/releases/download/latest/ssc338q_wfbng_openipc-mario-aio-nor.tgz}"
DONOR_TGZ="${DONOR_TGZ:-${CACHE_DIR}/ssc338q_wfbng_openipc-mario-aio-nor.tgz}"
SIGMASTAR_SDK_LIB="${SIGMASTAR_SDK_LIB:-${HOME}/.cache/falcon/toolchain.sigmastar-infinity6e/sdk/lib}"

MAX_KERNEL_BYTES=$((0x200000))  # 2,097,152 bytes (mtd2)
MAX_ROOTFS_BYTES=$((0x800000))  # 8,388,608 bytes (mtd3)

FALCON_GIT_HASH="unknown"
FALCON_GIT_DIRTY=0
if command -v git >/dev/null 2>&1 && git -C "$ROOT_DIR" rev-parse --verify HEAD >/dev/null 2>&1; then
    FALCON_GIT_HASH="$(git -C "$ROOT_DIR" rev-parse --short=12 HEAD)"
    if [ -n "$(git -C "$ROOT_DIR" status --porcelain --untracked-files=no -- air libs third_party firmware 2>/dev/null)" ]; then
        FALCON_GIT_DIRTY=1
    fi
fi
FALCON_COMMIT="${FALCON_GIT_HASH}"
if [ "$FALCON_GIT_DIRTY" = "1" ]; then
    FALCON_COMMIT="${FALCON_COMMIT}-dirty"
fi
FALCON_BUILD_TIME="${FALCON_BUILD_TIME:-$(date -u +%Y-%m-%dT%H:%M:%SZ)}"
FALCON_FW_VERSION="${FALCON_FW_VERSION:-1.0.0}"
echo "[fw] Source commit: ${FALCON_COMMIT} (dirty=${FALCON_GIT_DIRTY}) build=${FALCON_BUILD_TIME} version=${FALCON_FW_VERSION}"

for req in curl tar mksquashfs unsquashfs sha256sum make; do
    command -v "$req" >/dev/null 2>&1 || { echo "ERROR: Missing tool: $req" >&2; exit 1; }
done

for bin in "${ROOT_DIR}/out/star6e/waybeam" \
           "${ROOT_DIR}/air/configs/waybeam.mario-aio.json" \
           "${ROOT_DIR}/air/configs/falcon.default.json"; do
    if [ ! -f "$bin" ]; then
        echo "ERROR: Missing build artifact: $bin" >&2
        exit 1
    fi
done
for scr in "${SCRIPT_DIR}/scripts/falcon-netguard.sh" \
           "${SCRIPT_DIR}/scripts/falcon-sd-rescue.sh" \
           "${SCRIPT_DIR}/scripts/falcon-boot-guard.sh" \
           "${SCRIPT_DIR}/scripts/falcon-sync-overlay.sh"; do
    if [ ! -f "$scr" ]; then
        echo "ERROR: Missing firmware rescue script: $scr" >&2
        exit 1
    fi
done

# Always compile fresh falcon-air binaries unless explicitly skipped; with skip=1 the
# binaries must exist and be newer than every source/library file or the build fails.
if [ "${FALCON_SKIP_AIR_BUILD:-0}" != "1" ]; then
    echo "[fw] Building fresh falcon-air binaries (commit=${FALCON_COMMIT} build=${FALCON_BUILD_TIME})..."
    make -C "${ROOT_DIR}/air/falcon-air" arm-devourer arm-afpacket arm-shim \
        FALCON_GIT_COMMIT="${FALCON_COMMIT}" \
        FALCON_GIT_DIRTY="${FALCON_GIT_DIRTY}" \
        FALCON_BUILD_TIME="${FALCON_BUILD_TIME}" \
        FALCON_FW_VERSION="${FALCON_FW_VERSION}"
else
    echo "[fw] FALCON_SKIP_AIR_BUILD=1: verifying existing falcon-air binaries are fresh..."
    for bin in "${ROOT_DIR}/out/star6e/falcon-air" "${ROOT_DIR}/out/star6e/falcon-air-afpacket"; do
        if [ ! -f "$bin" ]; then
            echo "ERROR: Missing air binary: $bin" >&2
            exit 1
        fi
        newer="$(find "${ROOT_DIR}/air/falcon-air/src" "${ROOT_DIR}/air/falcon-air/Makefile" \
                      "${ROOT_DIR}/libs/falcon-link/src" "${ROOT_DIR}/libs/falcon-link/include" \
                      -type f -newer "$bin" -print -quit 2>/dev/null || true)"
        if [ -n "$newer" ]; then
            echo "ERROR: $bin is older than source file: $newer (rebuild falcon-air)" >&2
            exit 1
        fi
    done
fi

for bin in "${ROOT_DIR}/out/star6e/falcon-air" "${ROOT_DIR}/out/star6e/falcon-air-afpacket"; do
    if [ ! -f "$bin" ]; then
        echo "ERROR: Missing freshly built air binary: $bin" >&2
        exit 1
    fi
    if ! grep -aqF "${FALCON_COMMIT}" "$bin"; then
        echo "ERROR: $bin does not embed commit ${FALCON_COMMIT} (stale binary?)" >&2
        exit 1
    fi
done
AIR_BINARY_SHA="$(sha256sum "${ROOT_DIR}/out/star6e/falcon-air" | awk '{print $1}')"
echo "[fw] falcon-air sha256=${AIR_BINARY_SHA}"

mkdir -p "$CACHE_DIR" "$OUT_DIR"
rm -f "${OUT_DIR}/falcon-update.tar.gz" "${OUT_DIR}/falcon-update.tar.gz.sha256"
rm -rf "$WORK_DIR"
mkdir -p "${WORK_DIR}/donor" "${WORK_DIR}/rootfs"

if [ ! -s "$DONOR_TGZ" ]; then
    echo "[fw] Downloading OpenIPC ssc338q donor release..."
    curl -fL --retry 3 -o "${DONOR_TGZ}.part" "$DONOR_URL"
    mv "${DONOR_TGZ}.part" "$DONOR_TGZ"
fi

DONOR_SHA256="$(sha256sum "$DONOR_TGZ" | awk '{print $1}')"
echo "[fw] Donor archive: ${DONOR_TGZ} (sha256=${DONOR_SHA256})"

tar -xzf "$DONOR_TGZ" -C "${WORK_DIR}/donor"
UIMAGE_SRC="$(find "${WORK_DIR}/donor" -maxdepth 2 -type f -name 'uImage*' | head -n 1)"
ROOTFS_SRC="$(find "${WORK_DIR}/donor" -maxdepth 2 -type f -name 'rootfs.squashfs*' | head -n 1)"

if [ -z "$UIMAGE_SRC" ] || [ -z "$ROOTFS_SRC" ]; then
    echo "ERROR: Could not locate uImage* and rootfs.squashfs* in donor archive" >&2
    exit 1
fi

STOCK_ROOTFS_BYTES="$(stat -c%s "$ROOTFS_SRC")"
KERNEL_BYTES="$(stat -c%s "$UIMAGE_SRC")"
echo "[fw] Stock kernel: ${KERNEL_BYTES} bytes | Stock rootfs: ${STOCK_ROOTFS_BYTES} bytes"

if [ "$KERNEL_BYTES" -gt "$MAX_KERNEL_BYTES" ]; then
    echo "ERROR: Donor uImage (${KERNEL_BYTES} B) exceeds 0x200000 (${MAX_KERNEL_BYTES} B)" >&2
    exit 1
fi

# Detect donor SquashFS compression & block size
SQ_INFO="$(unsquashfs -s "$ROOTFS_SRC")"
COMP="$(echo "$SQ_INFO" | awk '/Compression / {print $2; exit}')"
BLK_SZ="$(echo "$SQ_INFO" | awk '/Block size / {print $3; exit}')"
COMP="${COMP:-xz}"
BLK_SZ="${BLK_SZ:-131072}"
echo "[fw] Donor SquashFS: compression=${COMP}, block_size=${BLK_SZ}"

unsquashfs -no-xattrs -f -d "${WORK_DIR}/rootfs" "$ROOTFS_SRC" >/dev/null
RF="${WORK_DIR}/rootfs"

# Strip OpenIPC userland bloat while preserving kernel modules, libmi_*.so, sensors, BusyBox, dropbear, sysupgrade/mtd
rm -rf "${RF}/var/www" "${RF}/usr/share/doc" "${RF}/usr/share/man" "${RF}/usr/share/info"
rm -f "${RF}/usr/bin/majestic" "${RF}/usr/bin/msposd" "${RF}/usr/bin/telemetry_rx" "${RF}/usr/bin/telemetry_tx" \
      "${RF}/usr/bin/wfb_tx" "${RF}/usr/bin/wfb_rx" "${RF}/usr/bin/wfb_keygen" "${RF}/usr/bin/wfb_tun" \
      "${RF}/usr/bin/vdec" "${RF}/usr/bin/pixelpilot" "${RF}/usr/sbin/vtund" "${RF}/usr/bin/vtund" "${RF}/usr/sbin/ntpd" "${RF}/usr/sbin/crond" \
      "${RF}/etc/majestic.yaml" "${RF}/etc/wfb.conf" "${RF}/etc/datalink.conf" "${RF}/etc/telemetry.conf" \
      "${RF}/etc/vtund.conf" "${RF}/etc/rc.local"
rm -rf "${RF}/etc/crontabs"
rm -f "${RF}/etc/init.d/S95majestic" "${RF}/etc/init.d/S98wifibroadcast" "${RF}/etc/init.d/S98datalink" \
      "${RF}/etc/init.d/S98telemetry" "${RF}/etc/init.d/S49ntpd" "${RF}/etc/init.d/S50crond" "${RF}/etc/init.d/S60crond" \
      "${RF}/etc/init.d/S50httpd" "${RF}/etc/init.d/S90httpd" "${RF}/etc/init.d/S98vtun" "${RF}/etc/init.d/S99vtund" "${RF}/etc/init.d/S99rc.local" \
      "${RF}/etc/init.d/S30customizer" "${RF}/etc/init.d/S40network"
# Never let stock first-boot customization write the U-Boot environment (fw_setenv)
# or let S40network DHCP watchers clobber the fixed eth0 service address.
rm -f "${RF}/usr/share/openipc/customizer.sh" "${RF}/usr/share/openipc/muxes.sh" 2>/dev/null || true
rm -f "${RF}"/usr/bin/wfb_* "${RF}"/etc/init.d/*wifibroadcast* "${RF}"/etc/init.d/*majestic* 2>/dev/null || true
rm -rf "${RF}"/usr/share/webui* "${RF}"/var/www* "${RF}"/www "${RF}"/etc/webui* 2>/dev/null || true
find "${RF}" -maxdepth 6 -iname '*webui*' -exec rm -rf {} + 2>/dev/null || true

# Keep dropbear SSH listening on port 22 (eth0 USB-C interface)
mkdir -p "${RF}/etc/default"
cat > "${RF}/etc/default/dropbear" <<'EOF'
DROPBEAR_ARGS="-p 22 -R"
EOF

# Install SigmaStar MI shared libraries required by waybeam (dlopen)
mkdir -p "${RF}/usr/lib"
for so in "${SIGMASTAR_SDK_LIB}"/libmi_*.so "${SIGMASTAR_SDK_LIB}"/libispalgo.so "${SIGMASTAR_SDK_LIB}"/libcus3a.so; do
    if [ -f "$so" ]; then
        cp -f "$so" "${RF}/usr/lib/"
        chmod 0755 "${RF}/usr/lib/$(basename "$so")"
    fi
done

# Install Falcon air binaries + defaults + init script
mkdir -p "${RF}/usr/bin" "${RF}/etc/falcon" "${RF}/etc/falcon/known_good" "${RF}/etc/init.d" \
         "${RF}/etc/network/interfaces.d" "${RF}/mnt/mmcblk0p1" "${RF}/mnt/mmcblk0"
cp "${ROOT_DIR}/out/star6e/waybeam" "${RF}/usr/bin/waybeam"
cp "${ROOT_DIR}/out/star6e/falcon-air" "${RF}/usr/bin/falcon-air"
chmod 0755 "${RF}/usr/bin/waybeam" "${RF}/usr/bin/falcon-air"

# Zero-Serial anti-brick boot helpers + known-good fallback binary
for scr in falcon-netguard.sh falcon-sd-rescue.sh falcon-boot-guard.sh falcon-sync-overlay.sh; do
    cp "${SCRIPT_DIR}/scripts/${scr}" "${RF}/usr/bin/${scr}"
    chmod 0755 "${RF}/usr/bin/${scr}"
done
cp "${ROOT_DIR}/out/star6e/falcon-air" "${RF}/etc/falcon/known_good/falcon-air"
chmod 0755 "${RF}/etc/falcon/known_good/falcon-air"

# Static Ethernet-first service address (S05falcon-net also restores this at runtime).
cat > "${RF}/etc/network/interfaces.d/eth0" <<'EOF'
auto eth0
iface eth0 inet static
    address 192.168.1.10
    netmask 255.255.255.0
EOF
chmod 0644 "${RF}/etc/network/interfaces.d/eth0"

cp "${ROOT_DIR}/air/configs/waybeam.mario-aio.json" "${RF}/etc/waybeam.json"
cp "${ROOT_DIR}/air/configs/falcon.default.json" "${RF}/etc/falcon/config.json"
cp "${ROOT_DIR}/air/configs/falcon.default.json" "${RF}/etc/falcon/last_good.json"
chmod 0644 "${RF}/etc/waybeam.json" "${RF}/etc/falcon/config.json" "${RF}/etc/falcon/last_good.json"
printf '%s\n' "${FALCON_COMMIT}" > "${RF}/etc/falcon/firmware-commit"
chmod 0644 "${RF}/etc/falcon/firmware-commit"
if [ "$FALCON_GIT_DIRTY" = "1" ]; then
    FALCON_DIRTY_BOOL="true"
else
    FALCON_DIRTY_BOOL="false"
fi
cat > "${RF}/etc/falcon-release" <<EOF
{
  "fw_version": "${FALCON_FW_VERSION}",
  "git_commit": "${FALCON_COMMIT}",
  "build_timestamp": "${FALCON_BUILD_TIME}",
  "dirty": ${FALCON_DIRTY_BOOL},
  "target": "openipc-mario-aio-ssc338q",
  "air_binary_sha256": "${AIR_BINARY_SHA}"
}
EOF
cp "${RF}/etc/falcon-release" "${RF}/etc/falcon/falcon-release.json"
chmod 0644 "${RF}/etc/falcon-release" "${RF}/etc/falcon/falcon-release.json"
if ! grep -qF "${FALCON_COMMIT}" "${RF}/etc/falcon-release"; then
    echo "ERROR: rootfs manifest missing commit ${FALCON_COMMIT}" >&2
    exit 1
fi
if ! grep -aqF "${FALCON_COMMIT}" "${RF}/usr/bin/falcon-air"; then
    echo "ERROR: installed falcon-air does not embed commit ${FALCON_COMMIT}" >&2
    exit 1
fi

cat > "${RF}/etc/udhcpd-eth0.conf" <<'EOF'
start 192.168.1.50
end 192.168.1.100
interface eth0
opt subnet 255.255.255.0
option lease 86400
EOF
chmod 0644 "${RF}/etc/udhcpd-eth0.conf"

cat > "${RF}/etc/init.d/S00falcon-sync-overlay" <<'EOF'
#!/bin/sh
# Runs first: unmask newly flashed firmware if an old per-file copy is still in
# the OpenIPC overlay upperdir from an earlier direct-copy deployment.
case "$1" in
  start)
    [ -x /usr/bin/falcon-sync-overlay.sh ] && /usr/bin/falcon-sync-overlay.sh
    ;;
  stop)
    ;;
  *)
    echo "Usage: $0 {start|stop}"
    exit 1
    ;;
esac
EOF
chmod 0755 "${RF}/etc/init.d/S00falcon-sync-overlay"

cat > "${RF}/etc/init.d/S05falcon-net" <<'EOF'
#!/bin/sh
# Ethernet-first boot guard: bring up eth0 static IP + udhcpd before userland and
# keep it guarded even if USB-C enumerates later or another script touches eth0.
case "$1" in
  start)
    echo "Starting Falcon Ethernet netguard..."
    [ -x /usr/bin/falcon-netguard.sh ] && /usr/bin/falcon-netguard.sh start
    ;;
  stop)
    [ -x /usr/bin/falcon-netguard.sh ] && /usr/bin/falcon-netguard.sh stop
    ;;
  restart)
    "$0" stop
    "$0" start
    ;;
  *)
    echo "Usage: $0 {start|stop|restart}"
    exit 1
    ;;
esac
EOF
chmod 0755 "${RF}/etc/init.d/S05falcon-net"

cat > "${RF}/etc/init.d/S39falcon-rescue" <<'EOF'
#!/bin/sh
# Early MicroSD rescue/update: runs BEFORE waybeam, falcon-air and RF start.
# Handles FALCON_RESET.txt / FALCON_RESET and falcon-update.tar.gz on the SD card.
case "$1" in
  start)
    [ -x /usr/bin/falcon-sd-rescue.sh ] && /usr/bin/falcon-sd-rescue.sh
    ;;
  stop)
    ;;
  *)
    echo "Usage: $0 {start|stop}"
    exit 1
    ;;
esac
EOF
chmod 0755 "${RF}/etc/init.d/S39falcon-rescue"

cat > "${RF}/etc/init.d/S90falcon" <<'EOF'
#!/bin/sh
# Falcon supervisor: Ethernet-first network, respawn loop for falcon-air with a
# known-good fallback binary (/tmp/falcon-air.fallback) and the boot-guard daemon.
LOG=/tmp/falcon-air.log
STOP=/tmp/falcon-respawn.stop
PIDF=/tmp/falcon-air.pid
FBF=/tmp/falcon-air.fallback
KNOWN=/etc/falcon/known_good/falcon-air
USE_FB=/tmp/falcon-air.use_fallback

prepare_fallback()
{
  if [ -x "$KNOWN" ]; then
    cp -f "$KNOWN" "$FBF" 2>/dev/null && chmod 0755 "$FBF" 2>/dev/null || true
  fi
}

respawn_loop()
{
  rm -f "$STOP"
  fails=0
  while [ ! -f "$STOP" ]; do
    bin=/usr/bin/falcon-air
    if [ -f "$USE_FB" ] && [ -x "$FBF" ]; then
      bin="$FBF"
    fi
    if [ ! -x "$bin" ] && [ -x "$FBF" ]; then
      bin="$FBF"
    fi
    if [ ! -x "$bin" ]; then
      echo "falcon-air missing and no fallback binary; waiting for rescue/OTA" >> "$LOG" 2>&1
      sleep 2
      continue
    fi
    "$bin" \
      --config-dir /etc/falcon \
      --sd-dir /mnt/mmcblk0 \
      --waybeam-bin /usr/bin/waybeam \
      --waybeam-cfg /etc/waybeam.json \
      --heartbeat-file /tmp/falcon-air.heartbeat >>"$LOG" 2>&1 &
    echo $! > "$PIDF"
    started=$(date +%s 2>/dev/null || echo 0)
    wait $! 2>/dev/null
    [ -f "$STOP" ] && break
    now=$(date +%s 2>/dev/null || echo 0)
    if [ $((now - started)) -lt 10 ] 2>/dev/null; then
      fails=$((fails + 1))
    else
      fails=0
    fi
    if [ "$fails" -ge 3 ] && [ -x "$FBF" ]; then
      echo "respawn: falcon-air exited quickly $fails times -> selecting known-good fallback" >> "$LOG" 2>&1
      : > "$USE_FB"
    fi
    sleep 1
  done
  rm -f "$PIDF"
}

case "$1" in
  start)
    echo "Starting Falcon supervisor..."
    mkdir -p /mnt/mmcblk0 /mnt/mmcblk0p1 /var/lib/misc /tmp /etc/falcon
    if [ -x /usr/bin/falcon-netguard.sh ]; then
      /usr/bin/falcon-netguard.sh start 2>/dev/null || true
    fi
    touch /var/lib/misc/udhcpd.leases
    devmem 0x1F207890 16 0x8 2>/dev/null || true
    prepare_fallback
    rm -f "$STOP"
    if [ -x /usr/bin/falcon-boot-guard.sh ]; then
      /usr/bin/falcon-boot-guard.sh start 2>/dev/null || true
    fi
    respawn_loop &
    ;;
  stop)
    touch "$STOP"
    if [ -x /usr/bin/falcon-boot-guard.sh ]; then
      /usr/bin/falcon-boot-guard.sh stop 2>/dev/null || true
    fi
    if [ -f "$PIDF" ]; then
      kill "$(cat "$PIDF")" 2>/dev/null || true
    fi
    killall -TERM falcon-air waybeam udhcpd 2>/dev/null || true
    ;;
  restart)
    "$0" stop
    sleep 1
    "$0" start
    ;;
  *)
    echo "Usage: $0 {start|stop|restart}"
    exit 1
    ;;
esac
EOF
chmod 0755 "${RF}/etc/init.d/S90falcon"

# Provide mtd-utils compatible `mtd write <file> <device>` recovery helper backed by BusyBox flashcp
cat > "${RF}/usr/sbin/mtd" <<'EOF'
#!/bin/sh
# Falcon OTA/rootfs recovery helper: mtd write <file> <device>
if [ "$1" = "write" ] && [ -n "$2" ] && [ -n "$3" ]; then
  exec /usr/sbin/flashcp -v "$2" "$3"
fi
echo "usage: mtd write <file> <device>" >&2
exit 1
EOF
chmod 0755 "${RF}/usr/sbin/mtd"

OUT_KERNEL="${OUT_DIR}/uImage.ssc338q"
OUT_ROOTFS="${OUT_DIR}/rootfs.squashfs.ssc338q"
cp "$UIMAGE_SRC" "$OUT_KERNEL"

COMP_FLAGS="-comp ${COMP}"
if [ "$COMP" = "xz" ]; then
    COMP_FLAGS="-comp xz -Xbcj arm"
fi
mksquashfs "$RF" "$OUT_ROOTFS" $COMP_FLAGS -b "$BLK_SZ" -noappend -all-root >/dev/null

STRIPPED_ROOTFS_BYTES="$(stat -c%s "$OUT_ROOTFS")"
if [ "$STRIPPED_ROOTFS_BYTES" -gt "$MAX_ROOTFS_BYTES" ]; then
    echo "ERROR: Stripped rootfs (${STRIPPED_ROOTFS_BYTES} B) exceeds 0x800000 (${MAX_ROOTFS_BYTES} B)" >&2
    exit 1
fi

# Verify contents via unsquashfs -l
LISTING="$(unsquashfs -l "$OUT_ROOTFS")"
for must_have in "usr/bin/falcon-air" "usr/bin/waybeam" "usr/bin/falcon-sync-overlay.sh" "etc/init.d/S00falcon-sync-overlay" "etc/init.d/S05falcon-net" "etc/init.d/S39falcon-rescue" "etc/init.d/S90falcon" \
                "usr/bin/falcon-netguard.sh" "usr/bin/falcon-sd-rescue.sh" "usr/bin/falcon-boot-guard.sh" \
                "etc/network/interfaces.d/eth0" "etc/falcon/known_good/falcon-air" \
                "etc/udhcpd-eth0.conf" "etc/falcon/config.json" "etc/falcon-release" "etc/falcon/falcon-release.json" "libmi_vif.so" "libmi_venc.so"; do
    if ! echo "$LISTING" | grep -q "$must_have"; then
        echo "ERROR: Stripped rootfs missing required path: $must_have" >&2
        exit 1
    fi
done
for must_have_tool in "dropbear" "mtd" "sysupgrade" "firstboot" "sha256sum" "flashcp"; do
    if ! echo "$LISTING" | grep -Eq "(^|/)${must_have_tool}$"; then
        echo "ERROR: Stripped rootfs missing required recovery tool: $must_have_tool" >&2
        exit 1
    fi
done
for must_not_have in "usr/bin/majestic" "usr/bin/wfb_tx" "usr/bin/wfb_rx" "wfb_" "var/www" "webui" "etc/init.d/S60crond" "etc/init.d/S98vtun" "etc/init.d/S99rc.local" "etc/init.d/S40network" "etc/init.d/S30customizer" "customizer.sh"; do
    if echo "$LISTING" | grep -qi "$must_not_have"; then
        echo "ERROR: Stripped rootfs still contains bloated path: $must_not_have" >&2
        exit 1
    fi
done

OUT_KERNEL_SHA="$(sha256sum "$OUT_KERNEL" | awk '{print $1}')"
OUT_ROOTFS_SHA="$(sha256sum "$OUT_ROOTFS" | awk '{print $1}')"
SAVED_BYTES=$((STOCK_ROOTFS_BYTES - STRIPPED_ROOTFS_BYTES))
SAVED_PCT="$(awk -v s="$SAVED_BYTES" -v t="$STOCK_ROOTFS_BYTES" 'BEGIN { printf "%.1f", (s * 100.0) / t }')"
SAVED_MB="$(awk -v s="$SAVED_BYTES" 'BEGIN { printf "%.2f", s / 1048576.0 }')"

cat > "${OUT_DIR}/falcon-release.json" <<EOF
{
  "version": "${FALCON_FW_VERSION}",
  "fw_version": "${FALCON_FW_VERSION}",
  "commit": "${FALCON_COMMIT}",
  "git_commit": "${FALCON_COMMIT}",
  "build_timestamp": "${FALCON_BUILD_TIME}",
  "dirty": ${FALCON_DIRTY_BOOL},
  "air_binary_sha256": "${AIR_BINARY_SHA}",
  "target": "openipc-mario-aio-ssc338q",
  "donor_url": "${DONOR_URL}",
  "donor_sha256": "${DONOR_SHA256}",
  "squashfs_compression": "${COMP}",
  "squashfs_block_size": ${BLK_SZ},
  "kernel": {
    "file": "uImage.ssc338q",
    "bytes": ${KERNEL_BYTES},
    "max_bytes": ${MAX_KERNEL_BYTES},
    "sha256": "${OUT_KERNEL_SHA}"
  },
  "rootfs": {
    "file": "rootfs.squashfs.ssc338q",
    "bytes": ${STRIPPED_ROOTFS_BYTES},
    "max_bytes": ${MAX_ROOTFS_BYTES},
    "stock_bytes": ${STOCK_ROOTFS_BYTES},
    "saved_bytes": ${SAVED_BYTES},
    "saved_mb": ${SAVED_MB},
    "saved_pct": ${SAVED_PCT},
    "sha256": "${OUT_ROOTFS_SHA}"
  }
}
EOF

# Rootfs-only MicroSD update package (Zero-Serial rescue path). The package is
# verified on-device by falcon-sd-rescue.sh (outer SHA, manifest, member names,
# inner size/SHA, SquashFS magic) and only ever writes /dev/mtd3.
UPDATE_STAGE="${WORK_DIR}/update_pkg"
rm -rf "$UPDATE_STAGE"
mkdir -p "$UPDATE_STAGE"
cp "$OUT_ROOTFS" "${UPDATE_STAGE}/rootfs.squashfs"
cp "${OUT_DIR}/falcon-release.json" "${UPDATE_STAGE}/falcon-release.json"
cat > "${UPDATE_STAGE}/falcon-update.manifest" <<EOF
format=falcon-update-v1
partition=rootfs
dev=/dev/mtd3
file=rootfs.squashfs
size=${STRIPPED_ROOTFS_BYTES}
sha256=${OUT_ROOTFS_SHA}
max_size=${MAX_ROOTFS_BYTES}
commit=${FALCON_COMMIT}
build_time=${FALCON_BUILD_TIME}
fw_version=${FALCON_FW_VERSION}
target=openipc-mario-aio-ssc338q
EOF
OUT_UPDATE="${OUT_DIR}/falcon-update.tar.gz"
tar -czf "$OUT_UPDATE" -C "$UPDATE_STAGE" falcon-update.manifest rootfs.squashfs falcon-release.json
UPDATE_SHA="$(sha256sum "$OUT_UPDATE" | awk '{print $1}')"
printf '%s  falcon-update.tar.gz\n' "$UPDATE_SHA" > "${OUT_UPDATE}.sha256"
echo "[fw] MicroSD update package: ${OUT_UPDATE} (${UPDATE_SHA})"

rm -rf "$WORK_DIR"
echo "[fw] PASS: uImage=${KERNEL_BYTES}B (<= ${MAX_KERNEL_BYTES}B), rootfs=${STRIPPED_ROOTFS_BYTES}B (<= ${MAX_ROOTFS_BYTES}B)"
echo "[fw] Size reduction vs stock OpenIPC: -${SAVED_MB} MB (-${SAVED_PCT}%)"
echo "[fw] Release manifest: ${OUT_DIR}/falcon-release.json"
echo "[fw] MicroSD rescue package: ${OUT_UPDATE} (+ .sha256)"
