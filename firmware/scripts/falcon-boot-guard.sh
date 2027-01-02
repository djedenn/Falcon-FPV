#!/bin/sh
# Falcon boot guard: health-probes falcon-air after boot and switches to the
# known-good fallback binary (copied to /tmp/falcon-air.fallback by S90falcon)
# if the primary binary does not become healthy. State is kept in
# /tmp/falcon-boot-guard.state so S90falcon/falcon-air/Studio can inspect it.

ROOT="${FALCON_ROOT:-}"
STATE_DIR="${FALCON_STATE_DIR:-$ROOT/tmp}"
STATE_FILE="$STATE_DIR/falcon-boot-guard.state"
PIDFILE="$STATE_DIR/falcon-boot-guard.pid"
LOG="$STATE_DIR/falcon-boot-guard.log"
USE_FB="$STATE_DIR/falcon-air.use_fallback"
AIR_PIDFILE="$STATE_DIR/falcon-air.pid"
HEARTBEAT_FILE="${FALCON_HEARTBEAT_FILE:-$STATE_DIR/falcon-air.heartbeat}"
HEARTBEAT_MAX_AGE="${FALCON_BOOT_GUARD_HB_MAX_AGE:-15}"
FALLBACK_BIN="${FALCON_FALLBACK_BIN:-$STATE_DIR/falcon-air.fallback}"
HEALTH_CMD="${FALCON_HEALTH_CMD:-}"
OK_TICKS="${FALCON_BOOT_GUARD_OK_TICKS:-5}"
FAIL_TICKS="${FALCON_BOOT_GUARD_FAIL_TICKS:-10}"
INTERVAL="${FALCON_BOOT_GUARD_INTERVAL:-1}"

log()
{
    mkdir -p "$STATE_DIR" 2>/dev/null
    printf '%s boot-guard: %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || date)" "$*" >> "$LOG" 2>/dev/null
}

load_state()
{
    STATE="${STATE:-probing}"
    ATTEMPTS="${ATTEMPTS:-0}"
    FAILS="${FAILS:-0}"
    HEALTHY="${HEALTHY:-0}"
    FALLBACK="${FALLBACK:-0}"
    if [ -f "$STATE_FILE" ]; then
        # shellcheck disable=SC1090
        . "$STATE_FILE"
    fi
}

save_state()
{
    mkdir -p "$STATE_DIR" 2>/dev/null
    tmp="$STATE_FILE.tmp"
    printf 'STATE=%s\nATTEMPTS=%s\nFAILS=%s\nHEALTHY=%s\nFALLBACK=%s\n' \
        "$STATE" "$ATTEMPTS" "$FAILS" "$HEALTHY" "$FALLBACK" > "$tmp" 2>/dev/null &&
        mv -f "$tmp" "$STATE_FILE" 2>/dev/null
}

health_check()
{
    if [ -n "$HEALTH_CMD" ]; then
        sh -c "$HEALTH_CMD" >/dev/null 2>&1
        return $?
    fi
    pid=""
    [ -f "$AIR_PIDFILE" ] && pid=$(cat "$AIR_PIDFILE" 2>/dev/null)
    [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null || return 1
    [ -f "$HEARTBEAT_FILE" ] || return 1
    hb_ts=$(awk '{print $1}' "$HEARTBEAT_FILE" 2>/dev/null)
    case "$hb_ts" in
        ''|*[!0-9]*) return 1 ;;
    esac
    now_ts=$(date +%s 2>/dev/null)
    case "$now_ts" in
        ''|*[!0-9]*) return 1 ;;
    esac
    # Reject stale or implausibly future heartbeats (no fail-open if wget is absent).
    if [ "$hb_ts" -gt $((now_ts + 5)) ]; then
        return 1
    fi
    age=$((now_ts - hb_ts))
    [ "$age" -le "$HEARTBEAT_MAX_AGE" ] || return 1
    return 0
}

do_tick()
{
    load_state
    ATTEMPTS=$((ATTEMPTS + 1))
    if health_check; then
        FAILS=0
        HEALTHY=$((HEALTHY + 1))
        if [ "$HEALTHY" -ge "$OK_TICKS" ] && [ "$STATE" != "failed" ]; then
            if [ "$STATE" != "healthy" ]; then
                log "healthy after $ATTEMPTS attempts (fallback=$FALLBACK)"
            fi
            STATE=healthy
        fi
    else
        HEALTHY=0
        FAILS=$((FAILS + 1))
        if [ "$FAILS" -ge "$FAIL_TICKS" ]; then
            if [ "$STATE" = "failed" ]; then
                :
            elif [ "$FALLBACK" = "1" ] || [ "$STATE" = "rollback" ]; then
                STATE=failed
                log "fallback still unhealthy after $ATTEMPTS attempts -> failed"
            elif [ -x "$FALLBACK_BIN" ]; then
                STATE=rollback
                FALLBACK=1
                : > "$USE_FB" 2>/dev/null
                log "primary unhealthy after $FAILS failed ticks -> switching to known-good fallback"
                pid=""
                [ -f "$AIR_PIDFILE" ] && pid=$(cat "$AIR_PIDFILE" 2>/dev/null)
                if [ -n "$pid" ]; then
                    kill "$pid" 2>/dev/null || true
                fi
            else
                STATE=failed
                log "primary unhealthy and no fallback binary -> failed"
            fi
            FAILS=0
        fi
    fi
    save_state
}

case "$1" in
    tick)
        do_tick
        ;;
    daemon)
        mkdir -p "$STATE_DIR" 2>/dev/null
        echo $$ > "$PIDFILE"
        trap 'rm -f "$PIDFILE"; exit 0' TERM INT
        if [ -f "$USE_FB" ]; then
            load_state
            STATE="${STATE:-probing}"
            FALLBACK=1
            save_state
        fi
        log "daemon started"
        ticks=0
        while :; do
            do_tick
            ticks=$((ticks + 1))
            if [ -n "${FALCON_BOOT_GUARD_TICKS:-}" ] && [ "$ticks" -ge "$FALCON_BOOT_GUARD_TICKS" ]; then
                break
            fi
            sleep "$INTERVAL"
        done
        rm -f "$PIDFILE"
        ;;
    start)
        if [ -f "$PIDFILE" ]; then
            p=$(cat "$PIDFILE" 2>/dev/null)
            if [ -n "$p" ] && kill -0 "$p" 2>/dev/null; then
                exit 0
            fi
        fi
        if [ "${FALCON_BOOT_GUARD_FOREGROUND:-0}" = "1" ]; then
            "$0" daemon
        else
            ( trap '' HUP; exec "$0" daemon ) </dev/null >/dev/null 2>&1 &
        fi
        ;;
    stop)
        if [ -f "$PIDFILE" ]; then
            p=$(cat "$PIDFILE" 2>/dev/null)
            [ -n "$p" ] && kill "$p" 2>/dev/null || true
        fi
        rm -f "$PIDFILE"
        ;;
    status)
        if [ -f "$STATE_FILE" ]; then
            cat "$STATE_FILE"
            exit 0
        fi
        echo "STATE=probing"
        exit 1
        ;;
    *)
        echo "Usage: $0 {tick|start|daemon|stop|status}" >&2
        exit 1
        ;;
esac
