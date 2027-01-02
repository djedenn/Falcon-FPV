#!/usr/bin/env bash
# Offline sandbox verification of the Zero-Serial VTX recovery path and vbat contract.
# No hardware is touched: every path lives under a temporary directory and fake
# flashcp/reboot/ifconfig/udhcpd helpers are injected through PATH/FALCON_ROOT.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
SCRIPTS="$REPO/firmware/scripts"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/falcon_vtx_sandbox.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

PASS=0
ok() { PASS=$((PASS + 1)); echo "[PASS] $*"; }
die() { echo "FAIL: $*" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Fake system helpers (never touch real /dev/mtd* or reboot)
# ---------------------------------------------------------------------------
FAKE="$TMP/fakebin"
mkdir -p "$FAKE"
FAKE_LOG="$TMP/fake.log"
: > "$FAKE_LOG"

cat > "$FAKE/ifconfig" <<'EOF'
#!/bin/sh
echo "ifconfig $*" >> "$FAKE_LOG"
exit 0
EOF
cat > "$FAKE/pidof" <<'EOF'
#!/bin/sh
# Always report "not running" so netguard starts the fake udhcpd.
exit 1
EOF
cat > "$FAKE/flashcp" <<'EOF'
#!/bin/sh
echo "flashcp $*" >> "$FAKE_LOG"
if [ "${FALCON_FAIL_FLASH:-0}" = "1" ]; then
    exit 1
fi
# flashcp -v <src> <dst>
for last; do :; done
dst="$last"
prev=""
for a in "$@"; do
    [ "$a" = "$dst" ] && break
    prev="$a"
done
[ -n "$prev" ] && [ -n "$dst" ] && cp -f "$prev" "$dst"
exit 0
EOF
cat > "$FAKE/reboot" <<'EOF'
#!/bin/sh
echo "reboot $*" >> "$FAKE_LOG"
exit 0
EOF
chmod +x "$FAKE/ifconfig" "$FAKE/pidof" "$FAKE/flashcp" "$FAKE/reboot"
export FAKE_LOG
export PATH="$FAKE:$PATH"

# ---------------------------------------------------------------------------
# 1. Ethernet-first netguard: static interfaces.d/eth0 + ifconfig + udhcpd
# ---------------------------------------------------------------------------
NG_ROOT="$TMP/ng_root"
NG_STATE="$TMP/ng_state"
mkdir -p "$NG_ROOT/etc/network/interfaces.d" "$NG_ROOT/etc" "$NG_ROOT/usr/sbin" "$NG_STATE"
cat > "$NG_ROOT/etc/udhcpd-eth0.conf" <<'EOF'
start 192.168.1.50
end 192.168.1.100
interface eth0
EOF
cat > "$NG_ROOT/usr/sbin/udhcpd" <<'EOF'
#!/bin/sh
echo "udhcpd $*" >> "$FAKE_LOG"
exit 0
EOF
chmod +x "$NG_ROOT/usr/sbin/udhcpd"
# Simulate a stale DHCP config that must be replaced by the static service address.
echo "iface eth0 inet dhcp" > "$NG_ROOT/etc/network/interfaces.d/eth0"
: > "$FAKE_LOG"
FALCON_ROOT="$NG_ROOT" FALCON_STATE_DIR="$NG_STATE" sh "$SCRIPTS/falcon-netguard.sh" once
grep -q 'iface eth0 inet static' "$NG_ROOT/etc/network/interfaces.d/eth0" || die "netguard did not write static eth0 config"
grep -q 'address 192.168.1.10' "$NG_ROOT/etc/network/interfaces.d/eth0" || die "netguard static address missing"
grep -q 'ifconfig eth0 192.168.1.10 netmask 255.255.255.0 up' "$FAKE_LOG" || die "netguard did not configure eth0"
grep -q 'udhcpd' "$FAKE_LOG" || die "netguard did not start udhcpd"
FALCON_ROOT="$NG_ROOT" FALCON_STATE_DIR="$NG_STATE" FALCON_NETGUARD_INTERVAL=0 \
    FALCON_NETGUARD_TICKS=2 sh "$SCRIPTS/falcon-netguard.sh" daemon
ok "netguard static 192.168.1.10/24 interfaces.d/eth0 + ifconfig + udhcpd daemon"

# ---------------------------------------------------------------------------
# 2. MicroSD reset (FALCON_RESET.txt): backup -> restore /rom configs -> .done + log
# ---------------------------------------------------------------------------
RESET_ROOT="$TMP/reset_root"
SD_RESET="$TMP/sd_reset"
mkdir -p "$RESET_ROOT/rom/etc/falcon" "$RESET_ROOT/etc/falcon" "$RESET_ROOT/tmp" \
         "$RESET_ROOT/dev" "$SD_RESET"
cp "$REPO/air/configs/falcon.default.json" "$RESET_ROOT/rom/etc/falcon/config.json"
cp "$RESET_ROOT/rom/etc/falcon/config.json" "$RESET_ROOT/rom/etc/falcon/last_good.json"
printf '{"rom":true}\n' > "$RESET_ROOT/rom/etc/waybeam.json"
printf '{"overlay":"modified"}\n' > "$RESET_ROOT/etc/falcon/config.json"
printf '{"overlay":"last_good"}\n' > "$RESET_ROOT/etc/falcon/last_good.json"
printf '{}' > "$RESET_ROOT/etc/falcon/pending_config.json"
printf 'rollback\n' > "$RESET_ROOT/etc/falcon/rollback_active"
printf '3\n' > "$RESET_ROOT/etc/falcon/rollback_cnt"
printf '{"overlay":"waybeam"}\n' > "$RESET_ROOT/etc/waybeam.json"
printf 'reset\n' > "$SD_RESET/FALCON_RESET.txt"

FALCON_ROOT="$RESET_ROOT" FALCON_SD_DIR="$SD_RESET" FALCON_NO_REBOOT=1 \
    sh "$SCRIPTS/falcon-sd-rescue.sh"
cmp -s "$SD_RESET/FALCON_BACKUP/config.json.bak" <(printf '{"overlay":"modified"}\n') || die "reset backup config.json.bak mismatch"
cmp -s "$SD_RESET/FALCON_BACKUP/waybeam.json.bak" <(printf '{"overlay":"waybeam"}\n') || die "reset backup waybeam.json.bak mismatch"
cmp -s "$RESET_ROOT/etc/falcon/config.json" "$RESET_ROOT/rom/etc/falcon/config.json" || die "reset did not restore /rom config.json"
cmp -s "$RESET_ROOT/etc/falcon/last_good.json" "$RESET_ROOT/rom/etc/falcon/last_good.json" || die "reset did not restore /rom last_good.json"
cmp -s "$RESET_ROOT/etc/waybeam.json" "$RESET_ROOT/rom/etc/waybeam.json" || die "reset did not restore /rom waybeam.json"
[ ! -e "$RESET_ROOT/etc/falcon/pending_config.json" ] || die "reset left pending_config.json"
[ ! -e "$RESET_ROOT/etc/falcon/rollback_active" ] || die "reset left rollback_active"
[ ! -e "$SD_RESET/FALCON_RESET.txt" ] || die "reset did not consume FALCON_RESET.txt"
[ -f "$SD_RESET/FALCON_RESET.done" ] || die "reset did not write FALCON_RESET.done"
grep -q 'RESET done' "$SD_RESET/FALCON_RESCUE.log" || die "reset log missing RESET done"
grep -q 'RESET backup config.json' "$SD_RESET/FALCON_RESCUE.log" || die "reset log missing backup"
ok "microSD FALCON_RESET.txt backup + /rom restore + FALCON_RESET.done + FALCON_RESCUE.log"

# ---------------------------------------------------------------------------
# 3. MicroSD update package validation + fake /dev/mtd3 flash + reboot hook
# ---------------------------------------------------------------------------
make_pkg()
{
    sd="$1"; img="$2"; shift 2
    stage="$TMP/pkgstage.$$"
    rm -rf "$stage"; mkdir -p "$stage"
    cp "$img" "$stage/rootfs.squashfs"
    printf '{"test":true}\n' > "$stage/falcon-release.json"
    sz=$(wc -c < "$stage/rootfs.squashfs" | tr -d ' ')
    sha=$(sha256sum "$stage/rootfs.squashfs" | awk '{ print $1 }')
    printf '%s\n' \
        "format=falcon-update-v1" \
        "partition=${PKG_PART:-rootfs}" \
        "dev=${PKG_DEV:-/dev/mtd3}" \
        "file=${PKG_FILE:-rootfs.squashfs}" \
        "size=$sz" \
        "sha256=${PKG_SHA:-$sha}" \
        "max_size=8388608" \
        "commit=testcommit" \
        "build_time=2026-12-22T00:00:00Z" \
        "fw_version=1.0.0" \
        "target=openipc-mario-aio-ssc338q" > "$stage/falcon-update.manifest"
    tar -czf "$sd/falcon-update.tar.gz" -C "$stage" \
        falcon-update.manifest rootfs.squashfs falcon-release.json
    sha256sum "$sd/falcon-update.tar.gz" | awk '{ print $1 "  falcon-update.tar.gz" }' \
        > "$sd/falcon-update.tar.gz.sha256"
    rm -rf "$stage"
}

UPD_ROOT="$TMP/upd_root"
mkdir -p "$UPD_ROOT/dev" "$UPD_ROOT/tmp" "$UPD_ROOT/etc/falcon"
IMG="$TMP/rootfs.good"
printf 'hsqsFAKE_SQUASHFS_PAYLOAD_FOR_SANDBOX_TEST\n' > "$IMG"

# 3a. Valid package -> applied, fake flashcp writes mtd3, reboot hook called
SD_OK="$TMP/sd_ok"; mkdir -p "$SD_OK"
make_pkg "$SD_OK" "$IMG"
printf 'OLD_MTD3' > "$UPD_ROOT/dev/mtd3"
: > "$FAKE_LOG"
FALCON_ROOT="$UPD_ROOT" FALCON_SD_DIR="$SD_OK" FALCON_MTD3="$UPD_ROOT/dev/mtd3" \
    FALCON_REBOOT_BIN="$FAKE/reboot" sh "$SCRIPTS/falcon-sd-rescue.sh"
[ -f "$SD_OK/falcon-update.applied" ] || die "valid update not renamed .applied"
[ ! -e "$SD_OK/falcon-update.tar.gz" ] || die "valid update package still present"
[ ! -e "$SD_OK/falcon-update.failed" ] || die "valid update produced .failed"
cmp -s "$UPD_ROOT/dev/mtd3" "$IMG" || die "valid update did not write fake /dev/mtd3"
grep -q "flashcp -v .* $UPD_ROOT/dev/mtd3" "$FAKE_LOG" || die "flashcp was not called with fake mtd3"
grep -q '^reboot' "$FAKE_LOG" || die "reboot hook was not called"
grep -q 'UPDATE applied:' "$SD_OK/FALCON_RESCUE.log" || die "update log missing applied"
ok "valid microSD update: outer SHA + manifest + inner SHA + hsqs + fake mtd3 write + reboot"

# 3b. Bad outer SHA -> .failed, no flashcp, no mtd3 write
SD_BAD="$TMP/sd_bad"; mkdir -p "$SD_BAD"
make_pkg "$SD_BAD" "$IMG"
printf '%064d  falcon-update.tar.gz\n' 0 > "$SD_BAD/falcon-update.tar.gz.sha256"
printf 'OLD_MTD3' > "$UPD_ROOT/dev/mtd3"
: > "$FAKE_LOG"
FALCON_ROOT="$UPD_ROOT" FALCON_SD_DIR="$SD_BAD" FALCON_MTD3="$UPD_ROOT/dev/mtd3" \
    FALCON_REBOOT_BIN="$FAKE/reboot" sh "$SCRIPTS/falcon-sd-rescue.sh"
[ -f "$SD_BAD/falcon-update.failed" ] || die "bad-SHA update not renamed .failed"
[ ! -e "$SD_BAD/falcon-update.applied" ] || die "bad-SHA update marked applied"
[ "$(cat "$UPD_ROOT/dev/mtd3")" = "OLD_MTD3" ] || die "bad-SHA update wrote mtd3"
! grep -q '^flashcp' "$FAKE_LOG" || die "bad-SHA update called flashcp"
! grep -q '^reboot' "$FAKE_LOG" || die "bad-SHA update rebooted"
grep -q 'outer sha256 mismatch' "$SD_BAD/FALCON_RESCUE.log" || die "bad-SHA log missing reason"
ok "bad outer SHA update rejected: .failed, zero flash writes, no reboot"

# 3c. Bad inner SHA -> .failed, no flash; bad magic -> .failed, no flash
SD_INNER="$TMP/sd_inner"; mkdir -p "$SD_INNER"
make_pkg "$SD_INNER" "$IMG"
# Rebuild with a wrong inner sha but a valid outer sha.
PKG_SHA=0000000000000000000000000000000000000000000000000000000000000000 make_pkg "$SD_INNER" "$IMG"
: > "$FAKE_LOG"
FALCON_ROOT="$UPD_ROOT" FALCON_SD_DIR="$SD_INNER" FALCON_MTD3="$UPD_ROOT/dev/mtd3" \
    FALCON_REBOOT_BIN="$FAKE/reboot" sh "$SCRIPTS/falcon-sd-rescue.sh"
[ -f "$SD_INNER/falcon-update.failed" ] || die "bad-inner-sha not renamed .failed"
[ "$(cat "$UPD_ROOT/dev/mtd3")" = "OLD_MTD3" ] || die "bad-inner-sha wrote mtd3"
! grep -q '^flashcp' "$FAKE_LOG" || die "bad-inner-sha called flashcp"

SD_MAGIC="$TMP/sd_magic"; mkdir -p "$SD_MAGIC"
BADIMG="$TMP/rootfs.badmagic"
printf 'XXXXNOT_SQUASHFS\n' > "$BADIMG"
make_pkg "$SD_MAGIC" "$BADIMG"
: > "$FAKE_LOG"
FALCON_ROOT="$UPD_ROOT" FALCON_SD_DIR="$SD_MAGIC" FALCON_MTD3="$UPD_ROOT/dev/mtd3" \
    FALCON_REBOOT_BIN="$FAKE/reboot" sh "$SCRIPTS/falcon-sd-rescue.sh"
[ -f "$SD_MAGIC/falcon-update.failed" ] || die "bad-magic not renamed .failed"
[ "$(cat "$UPD_ROOT/dev/mtd3")" = "OLD_MTD3" ] || die "bad-magic wrote mtd3"
! grep -q '^flashcp' "$FAKE_LOG" || die "bad-magic called flashcp"

# 3d. Non-rootfs/dangerous target -> .failed, no flash
SD_PART="$TMP/sd_part"; mkdir -p "$SD_PART"
PKG_PART=kernel PKG_DEV=/dev/mtd2 make_pkg "$SD_PART" "$IMG"
: > "$FAKE_LOG"
FALCON_ROOT="$UPD_ROOT" FALCON_SD_DIR="$SD_PART" FALCON_MTD3="$UPD_ROOT/dev/mtd3" \
    FALCON_REBOOT_BIN="$FAKE/reboot" sh "$SCRIPTS/falcon-sd-rescue.sh"
[ -f "$SD_PART/falcon-update.failed" ] || die "non-rootfs package not rejected"
! grep -q '^flashcp' "$FAKE_LOG" || die "non-rootfs package called flashcp"
ok "inner SHA / SquashFS magic / non-rootfs target checks reject to .failed with zero writes"

# ---------------------------------------------------------------------------
# 4. Boot-guard state machine with fake health command
# ---------------------------------------------------------------------------
BG_STATE="$TMP/bg_state"
mkdir -p "$BG_STATE"
FBF="$BG_STATE/falcon-air.fallback"
printf '#!/bin/sh\nexit 0\n' > "$FBF"; chmod +x "$FBF"
BG_ENV="FALCON_STATE_DIR=$BG_STATE FALCON_FALLBACK_BIN=$FBF FALCON_BOOT_GUARD_OK_TICKS=2 FALCON_BOOT_GUARD_FAIL_TICKS=2 FALCON_BOOT_GUARD_INTERVAL=0"
# Two unhealthy ticks -> rollback to known-good fallback
env $BG_ENV FALCON_HEALTH_CMD=false sh "$SCRIPTS/falcon-boot-guard.sh" tick
env $BG_ENV FALCON_HEALTH_CMD=false sh "$SCRIPTS/falcon-boot-guard.sh" tick
grep -q '^STATE=rollback$' "$BG_STATE/falcon-boot-guard.state" || die "boot-guard did not enter rollback"
grep -q '^FALLBACK=1$' "$BG_STATE/falcon-boot-guard.state" || die "boot-guard fallback flag not set"
[ -f "$BG_STATE/falcon-air.use_fallback" ] || die "boot-guard did not create use_fallback marker"
grep -q 'switching to known-good fallback' "$BG_STATE/falcon-boot-guard.log" || die "boot-guard rollback log missing"
# Two healthy ticks -> healthy (still running fallback)
env $BG_ENV FALCON_HEALTH_CMD=true sh "$SCRIPTS/falcon-boot-guard.sh" tick
env $BG_ENV FALCON_HEALTH_CMD=true sh "$SCRIPTS/falcon-boot-guard.sh" tick
grep -q '^STATE=healthy$' "$BG_STATE/falcon-boot-guard.state" || die "boot-guard did not become healthy"
# Fallback also unhealthy -> failed
env $BG_ENV FALCON_HEALTH_CMD=false sh "$SCRIPTS/falcon-boot-guard.sh" tick
env $BG_ENV FALCON_HEALTH_CMD=false sh "$SCRIPTS/falcon-boot-guard.sh" tick
grep -q '^STATE=failed$' "$BG_STATE/falcon-boot-guard.state" || die "boot-guard did not enter failed"
# No fallback binary + unhealthy -> failed immediately at threshold
BG2="$TMP/bg_state2"; mkdir -p "$BG2"
FALCON_STATE_DIR="$BG2" FALCON_FALLBACK_BIN="$BG2/missing.fallback" \
    FALCON_BOOT_GUARD_OK_TICKS=2 FALCON_BOOT_GUARD_FAIL_TICKS=1 FALCON_HEALTH_CMD=false \
    sh "$SCRIPTS/falcon-boot-guard.sh" tick
grep -q '^STATE=failed$' "$BG2/falcon-boot-guard.state" || die "boot-guard no-fallback did not fail"
# daemon with fake healthy command exits after configured ticks
BG3="$TMP/bg_state3"; mkdir -p "$BG3"
FALCON_STATE_DIR="$BG3" FALCON_FALLBACK_BIN="$BG3/missing.fallback" \
    FALCON_BOOT_GUARD_OK_TICKS=2 FALCON_BOOT_GUARD_FAIL_TICKS=2 \
    FALCON_BOOT_GUARD_INTERVAL=0 FALCON_BOOT_GUARD_TICKS=3 FALCON_HEALTH_CMD=true \
    sh "$SCRIPTS/falcon-boot-guard.sh" daemon
grep -q '^STATE=healthy$' "$BG3/falcon-boot-guard.state" || die "boot-guard daemon did not reach healthy"
ok "boot-guard state machine: probing -> rollback -> healthy -> failed (fake health command)"

# ---------------------------------------------------------------------------
# 5. vbat JSON + Studio formatting contract (full checks in C/C++ host tests)
# ---------------------------------------------------------------------------
if [ -x "$REPO/air/falcon-air/test_supervisor_config" ]; then
    OUT_AIR="$("$REPO/air/falcon-air/test_supervisor_config")"
    echo "$OUT_AIR" | grep -q '/api/v1/status exposes lipo_vbat_mv=15400 and rollback_active=true' ||
        die "air status JSON vbat/rollback_active test missing"
    ok "air /api/v1/status exposes lipo_vbat_mv + rollback_active (host binary)"
else
    echo "[SKIP] air test_supervisor_config not built; run make -C air/falcon-air test first"
fi
grep -q 'format_vbat' "$REPO/studio/src/vtx/vtx_client.cpp" || die "Studio format_vbat missing"
grep -q 'N/A (no FC)' "$REPO/studio/src/vtx/vtx_client.cpp" || die "Studio format_vbat no-FC text missing"
ok "Studio format_vbat contract present (N/A (no FC) / X.Y V); ctest covers runtime formatting"

# ---------------------------------------------------------------------------
# 6. Overlay refresh: stale firmware copies in /overlay are replaced from /rom,
#    while user config under /etc/falcon stays persistent.
# ---------------------------------------------------------------------------
OV_ROOT="$TMP/ovl_root"
mkdir -p "$OV_ROOT/rom/usr/bin" "$OV_ROOT/overlay/usr/bin" "$OV_ROOT/usr/bin" \
         "$OV_ROOT/rom/etc/falcon" "$OV_ROOT/overlay/etc/falcon" "$OV_ROOT/etc/falcon"
printf 'NEWBIN' > "$OV_ROOT/rom/usr/bin/falcon-air"
printf 'OLDBIN' > "$OV_ROOT/overlay/usr/bin/falcon-air"
printf 'OLDBIN' > "$OV_ROOT/usr/bin/falcon-air"
printf 'NEWCFG' > "$OV_ROOT/rom/etc/falcon/config.json"
printf 'OLDCFG' > "$OV_ROOT/overlay/etc/falcon/config.json"
printf 'OLDCFG' > "$OV_ROOT/etc/falcon/config.json"
FALCON_ROOT="$OV_ROOT" sh "$SCRIPTS/falcon-sync-overlay.sh"
[ "$(cat "$OV_ROOT/usr/bin/falcon-air")" = "NEWBIN" ] || die "overlay refresh did not update shadowed firmware binary"
[ "$(cat "$OV_ROOT/etc/falcon/config.json")" = "OLDCFG" ] || die "overlay refresh clobbered persistent user config"
ok "overlay refresh updates firmware-owned files from /rom and keeps user config"

# ---------------------------------------------------------------------------
# 7. Heartbeat boot-guard (FLIGHT mode, HTTP OFF): fresh heartbeat stays
#    healthy for 15+ ticks; frozen/stale heartbeat triggers fallback.
# ---------------------------------------------------------------------------
BG_HB="$TMP/bg_hb"
mkdir -p "$BG_HB"
FBF_HB="$BG_HB/falcon-air.fallback"
printf '#!/bin/sh\nexit 0\n' > "$FBF_HB"; chmod +x "$FBF_HB"
sleep 30 &
ALIVE_PID=$!
echo "$ALIVE_PID" > "$BG_HB/falcon-air.pid"
date +%s > "$BG_HB/falcon-air.heartbeat"
for _i in $(seq 1 16); do
    date +%s > "$BG_HB/falcon-air.heartbeat"
    FALCON_STATE_DIR="$BG_HB" FALCON_FALLBACK_BIN="$FBF_HB" \
        FALCON_BOOT_GUARD_OK_TICKS=2 FALCON_BOOT_GUARD_FAIL_TICKS=2 \
        FALCON_BOOT_GUARD_HB_MAX_AGE=15 sh "$SCRIPTS/falcon-boot-guard.sh" tick
done
grep -q '^STATE=healthy$' "$BG_HB/falcon-boot-guard.state" || die "boot-guard failed with fresh FLIGHT heartbeat"
[ ! -e "$BG_HB/falcon-air.use_fallback" ] || die "boot-guard rolled back despite fresh heartbeat"
# Freeze heartbeat to 60s ago -> must trigger rollback!
echo "$(( $(date +%s) - 60 )) $ALIVE_PID" > "$BG_HB/falcon-air.heartbeat"
FALCON_STATE_DIR="$BG_HB" FALCON_FALLBACK_BIN="$FBF_HB" \
    FALCON_BOOT_GUARD_OK_TICKS=2 FALCON_BOOT_GUARD_FAIL_TICKS=2 \
    FALCON_BOOT_GUARD_HB_MAX_AGE=15 sh "$SCRIPTS/falcon-boot-guard.sh" tick
FALCON_STATE_DIR="$BG_HB" FALCON_FALLBACK_BIN="$FBF_HB" \
    FALCON_BOOT_GUARD_OK_TICKS=2 FALCON_BOOT_GUARD_FAIL_TICKS=2 \
    FALCON_BOOT_GUARD_HB_MAX_AGE=15 sh "$SCRIPTS/falcon-boot-guard.sh" tick
kill "$ALIVE_PID" 2>/dev/null || true
wait "$ALIVE_PID" 2>/dev/null || true
grep -q '^STATE=rollback$' "$BG_HB/falcon-boot-guard.state" || die "boot-guard did not rollback on stale heartbeat"
[ -f "$BG_HB/falcon-air.use_fallback" ] || die "boot-guard did not write use_fallback on stale heartbeat"
ok "boot-guard FLIGHT heartbeat: 16 healthy ticks (no HTTP) + rollback on frozen heartbeat"

echo "ALL VTX SANDBOX TESTS PASSED ($PASS checks)"
