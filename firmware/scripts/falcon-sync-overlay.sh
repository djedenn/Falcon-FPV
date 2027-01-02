#!/bin/sh
# Refresh firmware-owned files from the read-only /rom lower rootfs when an
# old OpenIPC overlay upperdir copy shadows a newly flashed image.
# User configuration under /etc/falcon (config.json, last_good.json, etc.) is
# deliberately NOT in this list and stays persistent in the overlay.

ROOT="${FALCON_ROOT:-}"
OVERLAY="${FALCON_OVERLAY_DIR:-$ROOT/overlay}"
ROM="${FALCON_ROM_DIR:-$ROOT/rom}"
changed=0

sync_one()
{
    rel="$1"
    ovl="$OVERLAY/$rel"
    src="$ROM/$rel"
    dst="$ROOT/$rel"
    [ -f "$ovl" ] || return 0
    [ -f "$src" ] || return 0
    if [ -f "$dst" ] && cmp -s "$src" "$dst" 2>/dev/null; then
        return 0
    fi
    mkdir -p "$(dirname "$dst")" 2>/dev/null || true
    tmp="${dst}.tmp.$$"
    if cp -p "$src" "$tmp" 2>/dev/null && mv -f "$tmp" "$dst" 2>/dev/null; then
        changed=1
    else
        rm -f "$tmp" 2>/dev/null || true
    fi
    return 0
}

for rel in \
    usr/bin/falcon-air \
    usr/bin/waybeam \
    usr/sbin/mtd \
    usr/bin/falcon-netguard.sh \
    usr/bin/falcon-sd-rescue.sh \
    usr/bin/falcon-boot-guard.sh \
    usr/bin/falcon-sync-overlay.sh \
    etc/falcon-release \
    etc/falcon/falcon-release.json \
    etc/falcon/firmware-commit \
    etc/falcon/known_good/falcon-air \
    etc/init.d/S00falcon-sync-overlay \
    etc/init.d/S05falcon-net \
    etc/init.d/S39falcon-rescue \
    etc/init.d/S90falcon; do
    sync_one "$rel"
done

[ "$changed" = "1" ] && sync 2>/dev/null || true
exit 0
