#!/bin/sh
# Falcon Zero-Serial microSD rescue / update (runs early from S39falcon-rescue,
# before falcon-air, waybeam or RF are started).
#
# Supported files on the microSD root:
#   FALCON_RESET.txt (or legacy FALCON_RESET)
#       Back up current configs to FALCON_BACKUP/, restore factory configs from the
#       read-only /rom lower rootfs, clear pending/rollback/OTA state, write
#       FALCON_RESET.done and append to FALCON_RESCUE.log. Both reset markers are
#       consumed. If /rom configs are absent the overlay configs are removed so
#       falcon-air boots compiled-in defaults.
#   falcon-update.tar.gz (+ falcon-update.tar.gz.sha256)
#       Rootfs-only update package containing falcon-update.manifest,
#       rootfs.squashfs and falcon-release.json. The outer SHA-256, manifest
#       partition/dev (only /dev/mtd3 rootfs), member names, inner size, inner
#       SHA-256 and SquashFS magic "hsqs" are verified before any write. On success
#       the package is renamed falcon-update.applied and the VTX reboots; on any
#       failure it is renamed falcon-update.failed and NO flash write occurs.
#       /dev/mtd0 (boot), /dev/mtd1 (env) and /dev/mtd2 (kernel) are never written.
#   FALCON_SAFE_MODE
#       Left for falcon-air, which boots into SAFE_MODE with RF TX off.
#
# Environment overrides exist only for offline sandbox tests:
#   FALCON_ROOT, FALCON_SD_DIR, FALCON_MTD3, FALCON_REBOOT_BIN

ROOT="${FALCON_ROOT:-}"
SD_OVERRIDE="${FALCON_SD_DIR:-}"
MTD3="${FALCON_MTD3:-$ROOT/dev/mtd3}"
REBOOT_BIN="${FALCON_REBOOT_BIN:-reboot}"
CFG_DIR="$ROOT/etc/falcon"
ROM_DIR="$ROOT/rom"
TMP_ROOT="$ROOT/tmp"
PKG_NAME="falcon-update.tar.gz"

log_msg()
{
    printf '%s %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || date)" "$*" >> "$SDROOT/FALCON_RESCUE.log" 2>/dev/null
}

has_any_trigger()
{
    [ -f "$SDROOT/FALCON_RESET.txt" ] || [ -f "$SDROOT/FALCON_RESET" ] || [ -f "$SDROOT/$PKG_NAME" ]
}

# ---------------------------------------------------------------------------
# Locate the microSD. Prefer the configured/already-mounted dir, otherwise probe
# /dev/mmcblk0p1 then /dev/mmcblk0 with a short mount timeout.
# ---------------------------------------------------------------------------
SDROOT=""
if [ -n "$SD_OVERRIDE" ]; then
    SDROOT="$SD_OVERRIDE"
else
    for mp in /mnt/mmcblk0p1 /mnt/mmcblk0; do
        if grep -q " ${ROOT}${mp} " /proc/mounts 2>/dev/null || grep -q " $mp " /proc/mounts 2>/dev/null; then
            SDROOT="$ROOT$mp"
            break
        fi
    done
    if [ -z "$SDROOT" ]; then
        for spec in "/dev/mmcblk0p1:/mnt/mmcblk0p1" "/dev/mmcblk0:/mnt/mmcblk0"; do
            dev="${spec%%:*}"
            mp="${spec#*:}"
            [ -e "${ROOT}${dev}" ] || continue
            mkdir -p "${ROOT}${mp}" 2>/dev/null
            if command -v timeout >/dev/null 2>&1; then
                timeout 3 mount -t vfat -o rw,noatime "${ROOT}${dev}" "${ROOT}${mp}" >/dev/null 2>&1 || continue
            else
                mount -t vfat -o rw,noatime "${ROOT}${dev}" "${ROOT}${mp}" >/dev/null 2>&1 || continue
            fi
            SDROOT="${ROOT}${mp}"
            break
        done
    fi
fi

if [ -z "$SDROOT" ] || [ ! -d "$SDROOT" ]; then
    echo "falcon-sd-rescue: no microSD recovery files present (no mount)"
    exit 0
fi

if ! has_any_trigger; then
    exit 0
fi

log_msg "rescue check start (sd=$SDROOT root=$ROOT)"

# ---------------------------------------------------------------------------
# 1. Config reset from FALCON_RESET.txt / legacy FALCON_RESET
# ---------------------------------------------------------------------------
do_reset()
{
    marker="$1"
    log_msg "RESET start ($marker)"
    mkdir -p "$CFG_DIR" "$SDROOT/FALCON_BACKUP" 2>/dev/null
    for f in config.json last_good.json pending_config.json rollback_cnt rollback_active ota_status.json; do
        if [ -f "$CFG_DIR/$f" ]; then
            cp -f "$CFG_DIR/$f" "$SDROOT/FALCON_BACKUP/$f.bak" 2>/dev/null &&
                log_msg "RESET backup $f -> FALCON_BACKUP/$f.bak"
        fi
    done
    if [ -f "$ROOT/etc/waybeam.json" ]; then
        cp -f "$ROOT/etc/waybeam.json" "$SDROOT/FALCON_BACKUP/waybeam.json.bak" 2>/dev/null &&
            log_msg "RESET backup waybeam.json -> FALCON_BACKUP/waybeam.json.bak"
    fi

    restored=""
    for rel in etc/falcon/config.json etc/falcon/last_good.json etc/waybeam.json; do
        src="$ROM_DIR/$rel"
        dst="$ROOT/$rel"
        if [ -f "$src" ]; then
            mkdir -p "$(dirname "$dst")" 2>/dev/null
            if cp -f "$src" "$dst" 2>/dev/null; then
                log_msg "RESET restored $dst from /rom/$rel"
                [ "$rel" = "etc/falcon/config.json" ] && restored="yes"
            fi
        fi
    done
    if [ -z "$restored" ]; then
        # No /rom factory copy available: remove overlay configs so falcon-air
        # falls back to its compiled-in safe defaults.
        rm -f "$CFG_DIR/config.json" "$CFG_DIR/last_good.json" "$CFG_DIR/pending_config.json" 2>/dev/null
        log_msg "RESET no /rom/etc/falcon/config.json -> removed overlay config for compiled defaults"
    fi
    rm -f "$CFG_DIR/pending_config.json" "$CFG_DIR/rollback_active" "$CFG_DIR/rollback_cnt" \
          "$CFG_DIR/ota_status.json" 2>/dev/null
    sync 2>/dev/null || true
    rm -f "$SDROOT/FALCON_RESET.txt" "$SDROOT/FALCON_RESET" 2>/dev/null
    echo "reset $(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || date)" > "$SDROOT/FALCON_RESET.done"
    sync 2>/dev/null || true
    log_msg "RESET done"
}

if [ -f "$SDROOT/FALCON_RESET.txt" ] || [ -f "$SDROOT/FALCON_RESET" ]; then
    if [ -f "$SDROOT/FALCON_RESET.txt" ]; then
        do_reset "FALCON_RESET.txt"
    else
        do_reset "FALCON_RESET"
    fi
fi

# ---------------------------------------------------------------------------
# 2. Rootfs-only update package (falcon-update.tar.gz)
# ---------------------------------------------------------------------------
fail_update()
{
    msg="$1"
    log_msg "UPDATE failed: $msg"
    if [ -f "$PKG" ]; then
        mv -f "$PKG" "$SDROOT/falcon-update.failed" 2>/dev/null || true
    fi
    rm -rf "$TMP"
    sync 2>/dev/null || true
}

if [ -f "$SDROOT/$PKG_NAME" ]; then
    PKG="$SDROOT/$PKG_NAME"
    TMP="$TMP_ROOT/falcon-update.$$"
    rm -rf "$TMP"
    mkdir -p "$TMP" 2>/dev/null || { fail_update "cannot create temp dir"; exit 0; }
    log_msg "UPDATE start ($PKG_NAME)"

    SHAFILE="$SDROOT/$PKG_NAME.sha256"
    if [ ! -f "$SHAFILE" ]; then
        fail_update "missing $PKG_NAME.sha256"
    else
        expect=$(awk 'NR == 1 { print $1 }' "$SHAFILE" 2>/dev/null | tr 'A-F' 'a-f')
        got=$(sha256sum "$PKG" 2>/dev/null | awk '{ print $1 }' | tr 'A-F' 'a-f')
        if [ -z "$expect" ] || [ "$expect" != "$got" ]; then
            fail_update "outer sha256 mismatch (expected ${expect:-<none>}, got ${got:-<none>})"
        elif ! tar -xzf "$PKG" -C "$TMP" 2>/dev/null; then
            fail_update "tar extract failed"
        elif [ ! -f "$TMP/falcon-update.manifest" ]; then
            fail_update "falcon-update.manifest missing"
        else
            MAN="$TMP/falcon-update.manifest"
            mval()
            {
                sed -n "s/^$1=//p" "$MAN" 2>/dev/null | head -n 1 | tr -d '\r'
            }
            fmt=$(mval format)
            part=$(mval partition)
            dev=$(mval dev)
            file=$(mval file)
            want_size=$(mval size)
            want_sha=$(mval sha256 | tr 'A-F' 'a-f')
            max_size=$(mval max_size)
            u_commit=$(mval commit)

            # Validate every tar member is a plain top-level filename (no paths/symlinks).
            bad_member=""
            if tar -tzf "$PKG" > "$TMP/members.txt" 2>/dev/null; then
                while IFS= read -r entry; do
                    case "$entry" in
                        ""|*/*|*..*|*\\*|*:*|*" "*) bad_member="$entry" ;;
                    esac
                done < "$TMP/members.txt"
            else
                bad_member="tar-list-failed"
            fi

            if [ "$fmt" != "falcon-update-v1" ]; then
                fail_update "bad manifest format '${fmt}'"
            elif [ "$part" != "rootfs" ]; then
                fail_update "partition '${part}' is not rootfs (rootfs-only package required)"
            elif [ "$dev" != "/dev/mtd3" ]; then
                fail_update "target device '${dev}' is not /dev/mtd3 (boot/env/kernel blocked)"
            elif [ -n "$bad_member" ]; then
                fail_update "unsafe tar member '${bad_member}'"
            elif [ -z "$file" ] || [ ! -f "$TMP/$file" ]; then
                fail_update "missing image '$file'"
            elif ! printf '%s' "$want_size" | grep -qE '^[0-9]+$'; then
                fail_update "invalid manifest size '$want_size'"
            else
                IMG="$TMP/$file"
                have_size=$(wc -c < "$IMG" 2>/dev/null | tr -d ' ')
                have_sha=$(sha256sum "$IMG" 2>/dev/null | awk '{ print $1 }' | tr 'A-F' 'a-f')
                LIMIT=8388608
                [ -n "$max_size" ] && printf '%s' "$max_size" | grep -qE '^[0-9]+$' && [ "$max_size" -lt "$LIMIT" ] && LIMIT="$max_size"
                magic=$(dd if="$IMG" bs=1 count=4 2>/dev/null)

                if [ "$have_size" != "$want_size" ]; then
                    fail_update "inner size mismatch (expected $want_size, got $have_size)"
                elif [ "$have_size" -gt "$LIMIT" ]; then
                    fail_update "inner image too large ($have_size > $LIMIT)"
                elif [ -z "$want_sha" ] || [ "$have_sha" != "$want_sha" ]; then
                    fail_update "inner sha256 mismatch"
                elif [ "$magic" != "hsqs" ]; then
                    fail_update "bad SquashFS magic (expected hsqs)"
                elif [ ! -e "$MTD3" ]; then
                    fail_update "target $MTD3 does not exist"
                else
                    # Write ONLY the verified rootfs to /dev/mtd3.
                    flash_ok=0
                    if command -v flashcp >/dev/null 2>&1; then
                        if flashcp -v "$IMG" "$MTD3" >/dev/null 2>&1; then
                            flash_ok=1
                        fi
                    elif [ -x "$ROOT/usr/sbin/flashcp" ]; then
                        if "$ROOT/usr/sbin/flashcp" -v "$IMG" "$MTD3" >/dev/null 2>&1; then
                            flash_ok=1
                        fi
                    elif command -v mtd >/dev/null 2>&1; then
                        if mtd write "$IMG" "$MTD3" >/dev/null 2>&1; then
                            flash_ok=1
                        fi
                    fi
                    if [ "$flash_ok" != "1" ]; then
                        fail_update "flashcp/mtd write to /dev/mtd3 failed"
                    else
                        sync 2>/dev/null || true
                        log_msg "UPDATE applied: /dev/mtd3 <- $file size=$have_size sha256=$have_sha commit=${u_commit:-unknown}"
                        mv -f "$PKG" "$SDROOT/falcon-update.applied" 2>/dev/null || true
                        if [ -f "$SHAFILE" ]; then
                            cp -f "$SHAFILE" "$SDROOT/falcon-update.applied.sha256" 2>/dev/null || true
                        fi
                        rm -rf "$TMP"
                        sync 2>/dev/null || true
                        # Reboot so the new rootfs is mounted on the next boot.
                        if [ "${FALCON_NO_REBOOT:-0}" != "1" ]; then
                            log_msg "UPDATE reboot requested"
                            "$REBOOT_BIN" >/dev/null 2>&1 || true
                        fi
                    fi
                fi
            fi
        fi
    fi
fi

exit 0
