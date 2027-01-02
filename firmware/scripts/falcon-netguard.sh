#!/bin/sh
# Falcon Ethernet-first boot guard.
# Keeps eth0 on the fixed 192.168.1.10/24 service address and udhcpd running even if
# a stock network watcher or DHCP client touches the interface later. Runs from
# /etc/init.d/S05falcon-net before the rest of userland and stays resident as a
# lightweight daemon so USB-C hotplug/enumeration always yields a reachable VTX.

ROOT="${FALCON_ROOT:-}"
ETH="${FALCON_ETH:-eth0}"
IP="${FALCON_VTX_IP:-192.168.1.10}"
MASK="${FALCON_VTX_MASK:-255.255.255.0}"
STATE_DIR="${FALCON_STATE_DIR:-$ROOT/tmp}"
PIDFILE="$STATE_DIR/falcon-netguard.pid"
LOG="$STATE_DIR/falcon-netguard.log"
IFACE_FILE="$ROOT/etc/network/interfaces.d/eth0"
UDHCPD="${FALCON_UDHCPD_BIN:-$ROOT/usr/sbin/udhcpd}"
UDHCPD_CONF="$ROOT/etc/udhcpd-eth0.conf"
INTERVAL="${FALCON_NETGUARD_INTERVAL:-5}"

log()
{
    mkdir -p "$STATE_DIR" 2>/dev/null
    printf '%s netguard: %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || date)" "$*" >> "$LOG" 2>/dev/null
}

write_interfaces()
{
    mkdir -p "$(dirname "$IFACE_FILE")" 2>/dev/null
    if grep -q "address $IP" "$IFACE_FILE" 2>/dev/null &&
       grep -q 'iface eth0 inet static' "$IFACE_FILE" 2>/dev/null; then
        return 0
    fi
    cat > "$IFACE_FILE" <<EOF
auto eth0
iface eth0 inet static
    address $IP
    netmask $MASK
EOF
    log "wrote static $IFACE_FILE ($IP/$MASK)"
}

ensure_net()
{
    write_interfaces
    ifconfig lo 127.0.0.1 up >/dev/null 2>&1 || true
    ifconfig "$ETH" "$IP" netmask "$MASK" up >/dev/null 2>&1 || true
    mkdir -p "$ROOT/var/lib/misc" 2>/dev/null
    touch "$ROOT/var/lib/misc/udhcpd.leases" 2>/dev/null || true
    if [ -x "$UDHCPD" ] && [ -f "$UDHCPD_CONF" ]; then
        if ! pidof udhcpd >/dev/null 2>&1; then
            "$UDHCPD" "$UDHCPD_CONF" >/dev/null 2>&1 &
        fi
    fi
}

running_pid()
{
    [ -f "$PIDFILE" ] || return 1
    p=$(cat "$PIDFILE" 2>/dev/null)
    [ -n "$p" ] && kill -0 "$p" 2>/dev/null && { echo "$p"; return 0; }
    return 1
}

case "$1" in
    once)
        ensure_net
        ;;
    daemon)
        mkdir -p "$STATE_DIR" 2>/dev/null
        echo $$ > "$PIDFILE"
        trap 'rm -f "$PIDFILE"; exit 0' TERM INT
        log "daemon started (eth=$ETH ip=$IP)"
        ticks=0
        while :; do
            ensure_net
            ticks=$((ticks + 1))
            if [ -n "${FALCON_NETGUARD_TICKS:-}" ] && [ "$ticks" -ge "$FALCON_NETGUARD_TICKS" ]; then
                break
            fi
            sleep "$INTERVAL"
        done
        rm -f "$PIDFILE"
        ;;
    start)
        ensure_net
        if running_pid >/dev/null; then
            exit 0
        fi
        if [ "${FALCON_NETGUARD_FOREGROUND:-0}" = "1" ]; then
            "$0" daemon
        else
            ( trap '' HUP; exec "$0" daemon ) </dev/null >/dev/null 2>&1 &
        fi
        ;;
    stop)
        if p=$(running_pid); then
            kill "$p" 2>/dev/null
        fi
        rm -f "$PIDFILE"
        ;;
    status)
        if p=$(running_pid); then
            echo "falcon-netguard: running (pid $p, $IP/$MASK on $ETH)"
            exit 0
        fi
        echo "falcon-netguard: stopped"
        exit 1
        ;;
    *)
        echo "Usage: $0 {once|start|daemon|stop|status}" >&2
        exit 1
        ;;
esac
