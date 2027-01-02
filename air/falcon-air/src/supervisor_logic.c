#define _POSIX_C_SOURCE 200809L

#include "supervisor_logic.h"

#include <stdio.h>
#include <string.h>

const char *falcon_rf_state_name(uint8_t rf_state)
{
    switch (rf_state) {
    case FALCON_RF_STATE_FLIGHT:       return "FLIGHT";
    case FALCON_RF_STATE_USB_SAFE_OFF: return "USB_SAFE_OFF";
    case FALCON_RF_STATE_USB_BENCH_ON: return "USB_BENCH_ON";
    case FALCON_RF_STATE_SAFE_MODE:    return "SAFE_MODE";
    case FALCON_RF_STATE_FLASH_PREP:   return "FLASH_PREP";
    default:                           return "UNKNOWN";
    }
}

const char *falcon_apply_state_name(uint8_t apply_state)
{
    switch (apply_state) {
    case FALCON_APPLY_IDLE:               return "IDLE";
    case FALCON_APPLY_APPLYING:           return "APPLYING";
    case FALCON_APPLY_RESTARTING_ENCODER: return "RESTARTING_ENCODER";
    case FALCON_APPLY_REBOOTING:          return "REBOOTING";
    case FALCON_APPLY_PENDING_VERIFY:     return "PENDING_VERIFY";
    case FALCON_APPLY_ROLLED_BACK:        return "ROLLED_BACK";
    default:                              return "IDLE";
    }
}

void falcon_sup_logic_init(falcon_sup_logic_t *s,
                           uint32_t rollback_cnt,
                           int sd_safe_mode)
{
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->config_revision = 1u;
    s->apply_state = FALCON_APPLY_IDLE;
    s->rollback_cnt = rollback_cnt;
    s->health_committed = 1u;
    s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
    s->boot_settling = 1u;
    if (sd_safe_mode) {
        s->safe_mode = 1u;
        s->rf_state = FALCON_RF_STATE_SAFE_MODE;
        snprintf(s->safe_mode_fault, sizeof(s->safe_mode_fault),
                 "MicroSD FALCON_SAFE_MODE marker detected");
    } else {
        s->rf_state = FALCON_RF_STATE_USB_SAFE_OFF;
    }
}

void falcon_sup_logic_resolve(const falcon_sup_logic_t *s,
                              const falcon_config_t *cfg,
                              int eth0_up,
                              uint8_t *out_rf_state,
                              int *out_want_tx,
                              int *out_want_waybeam,
                              uint8_t *out_tx_power)
{
    uint8_t rf_state = FALCON_RF_STATE_USB_SAFE_OFF;
    int want_tx = 0;
    int want_wb = 0;
    uint8_t tx_pwr = 0;

    if (s && s->flash_prep) {
        rf_state = FALCON_RF_STATE_FLASH_PREP;
    } else if (s && s->safe_mode) {
        rf_state = FALCON_RF_STATE_SAFE_MODE;
    } else if (s && s->boot_settling) {
        /* Keep RF TX off while USB-C Ethernet negotiates. */
        want_wb = 1;
        rf_state = FALCON_RF_STATE_USB_SAFE_OFF;
    } else if (eth0_up) {
        want_wb = 1;
        if (s && (s->bench_rf_enabled || s->lipo_vbat_mv > 6000u)) {
            rf_state = FALCON_RF_STATE_USB_BENCH_ON;
            want_tx = 1;
            uint8_t flt = cfg ? falcon_clamp_flight_tx_power(cfg->flight_tx_power, cfg->stbc) : 1u;
            if (s->bench_high_power && !s->thermal_tx_clamped &&
                s->soc_temp_c_x10 < FALCON_BENCH_THERMAL_CLAMP_C_X10) {
                tx_pwr = flt;
            } else {
                tx_pwr = (flt > FALCON_BENCH_TX_CLAMP_DEFAULT) ? FALCON_BENCH_TX_CLAMP_DEFAULT : flt;
            }
        } else {
            rf_state = FALCON_RF_STATE_USB_SAFE_OFF;
        }
    } else if (s && s->usb_seen && s->lipo_vbat_mv <= 6000u) {
        /* The board booted/ran on USB-C and then lost the USB-C carrier without a LiPo
         * (vbat <= 6 V or no MSP telemetry). Falling back to FLIGHT here would fire the
         * RTL8812AU PA on PC USB power and cause a brownout/reboot loop, so stay safe
         * with RF TX and the encoder stopped until USB-C returns or a LiPo is present. */
        rf_state = FALCON_RF_STATE_USB_SAFE_OFF;
        want_tx = 0;
        want_wb = 0;
        tx_pwr = 0;
    } else {
        rf_state = FALCON_RF_STATE_FLIGHT;
        want_tx = 1;
        want_wb = 1;
        tx_pwr = cfg ? falcon_clamp_flight_tx_power(cfg->flight_tx_power, cfg->stbc) : 25u;
    }

    if (out_rf_state) *out_rf_state = rf_state;
    if (out_want_tx) *out_want_tx = want_tx;
    if (out_want_waybeam) *out_want_waybeam = want_wb;
    if (out_tx_power) *out_tx_power = tx_pwr;
}

int falcon_sup_logic_set_bench_rf_ex(falcon_sup_logic_t *s,
                                     int enable,
                                     int lipo_confirmed,
                                     int bench_high_power)
{
    if (!s) {
        return -1;
    }
    if (enable && !lipo_confirmed) {
        return -1;
    }
    if (bench_high_power && (!enable || !lipo_confirmed)) {
        return -1;
    }
    s->bench_rf_enabled = enable ? 1u : 0u;
    s->bench_high_power = (enable && bench_high_power) ? 1u : 0u;
    return 0;
}

int falcon_sup_logic_set_bench_rf(falcon_sup_logic_t *s,
                                  int enable,
                                  int lipo_confirmed)
{
    return falcon_sup_logic_set_bench_rf_ex(s, enable, lipo_confirmed, 0);
}

void falcon_sup_logic_update_thermal(falcon_sup_logic_t *s,
                                     int16_t soc_temp_c_x10)
{
    if (!s) {
        return;
    }
    s->soc_temp_c_x10 = soc_temp_c_x10;
    if (soc_temp_c_x10 >= FALCON_BENCH_THERMAL_CLAMP_C_X10) {
        s->thermal_tx_clamped = 1u;
    } else if (soc_temp_c_x10 < FALCON_BENCH_THERMAL_RESUME_C_X10) {
        s->thermal_tx_clamped = 0u;
    }
}

int falcon_sup_logic_record_strike(falcon_sup_logic_t *s,
                                   uint64_t now_sec,
                                   const char *reason)
{
    if (!s || s->safe_mode || s->flash_prep) {
        return 0;
    }
    if (s->strike_count < FALCON_STRIKE_LIMIT) {
        s->strike_times[s->strike_count++] = now_sec;
    } else {
        s->strike_times[0] = s->strike_times[1];
        s->strike_times[1] = s->strike_times[2];
        s->strike_times[2] = now_sec;
    }

    if (s->strike_count == FALCON_STRIKE_LIMIT &&
        (now_sec >= s->strike_times[0]) &&
        (now_sec - s->strike_times[0]) <= FALCON_STRIKE_WINDOW_SEC) {
        s->safe_mode = 1u;
        s->bench_rf_enabled = 0u;
        s->bench_high_power = 0u;
        s->rf_state = FALCON_RF_STATE_SAFE_MODE;
        snprintf(s->safe_mode_fault, sizeof(s->safe_mode_fault), "%s",
                 (reason && reason[0]) ? reason : "3 subsystem failures in 30s");
        return 1;
    }
    return 0;
}

void falcon_sup_logic_clear_safe_mode(falcon_sup_logic_t *s)
{
    if (!s) {
        return;
    }
    s->safe_mode = 0u;
    s->strike_count = 0u;
    memset(s->strike_times, 0, sizeof(s->strike_times));
    s->safe_mode_fault[0] = '\0';
}

void falcon_sup_logic_enter_flash_prep(falcon_sup_logic_t *s)
{
    if (!s) {
        return;
    }
    s->flash_prep = 1u;
    s->bench_rf_enabled = 0u;
    s->bench_high_power = 0u;
    s->rf_state = FALCON_RF_STATE_FLASH_PREP;
}

void falcon_sup_logic_begin_apply(falcon_sup_logic_t *s,
                                  uint64_t now_sec,
                                  int restarting_encoder)
{
    if (!s) {
        return;
    }
    s->config_revision++;
    s->pending_active = 1u;
    s->health_committed = 0u;
    s->healthy_since_sec = 0ULL;
    s->early_healthy_since_sec = 0ULL;
    s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
    s->pending_started_sec = now_sec;
    s->pending_unhealthy_since_sec = 0ULL;
    s->requires_reboot = 0u;
    s->last_error[0] = '\0';
    s->apply_state = restarting_encoder ? FALCON_APPLY_RESTARTING_ENCODER : FALCON_APPLY_APPLYING;
}

void falcon_sup_logic_enter_pending_verify(falcon_sup_logic_t *s,
                                           uint64_t now_sec)
{
    if (!s) {
        return;
    }
    s->apply_state = FALCON_APPLY_PENDING_VERIFY;
    s->pending_started_sec = now_sec;
    s->healthy_since_sec = 0ULL;
    s->early_healthy_since_sec = 0ULL;
    s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
    s->pending_unhealthy_since_sec = 0ULL;
}

void falcon_sup_logic_mark_rolled_back(falcon_sup_logic_t *s,
                                       const char *reason)
{
    if (!s) {
        return;
    }
    s->pending_active = 0u;
    s->health_committed = 1u;
    s->healthy_since_sec = 0ULL;
    s->early_healthy_since_sec = 0ULL;
    s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
    s->pending_unhealthy_since_sec = 0ULL;
    s->requires_reboot = 0u;
    s->apply_state = FALCON_APPLY_ROLLED_BACK;
    s->rollback_active = 1u;
    s->config_revision++;
    s->rollback_cnt++;
    snprintf(s->last_error, sizeof(s->last_error), "%s",
             (reason && reason[0]) ? reason : "Apply verification failed; rolled back");
}

int falcon_sup_logic_check_verify_timeout(falcon_sup_logic_t *s,
                                          uint64_t now_sec,
                                          int healthy,
                                          uint64_t max_unhealthy_sec)
{
    if (!s || !s->pending_active || s->apply_state != FALCON_APPLY_PENDING_VERIFY) {
        return 0;
    }
    if (healthy) {
        s->pending_unhealthy_since_sec = 0ULL;
        return 0;
    }
    if (s->pending_unhealthy_since_sec == 0ULL) {
        s->pending_unhealthy_since_sec = now_sec;
        return 0;
    }
    return ((now_sec - s->pending_unhealthy_since_sec) >= max_unhealthy_sec) ? 1 : 0;
}

int falcon_sup_logic_health_tick_ex(falcon_sup_logic_t *s,
                                    uint64_t now_sec,
                                    int healthy,
                                    int early_proven,
                                    uint64_t early_commit_sec,
                                    const char *config_dir,
                                    falcon_config_t *cfg)
{
    if (!s) {
        return 0;
    }
    if (s->safe_mode || s->flash_prep || !healthy) {
        s->healthy_since_sec = 0ULL;
        s->early_healthy_since_sec = 0ULL;
        s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
        return 0;
    }
    if (s->healthy_since_sec == 0ULL) {
        s->healthy_since_sec = now_sec;
    }
    uint64_t target_early = (early_commit_sec > 0ULL && early_commit_sec < FALCON_HEALTH_COMMIT_SEC)
        ? early_commit_sec : FALCON_HEALTH_COMMIT_SEC;
    if (early_proven) {
        if (s->early_healthy_since_sec == 0ULL) {
            s->early_healthy_since_sec = now_sec;
        }
        s->commit_target_sec = target_early;
    } else {
        s->early_healthy_since_sec = 0ULL;
        s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
    }
    int max_reached = ((now_sec - s->healthy_since_sec) >= FALCON_HEALTH_COMMIT_SEC);
    int early_reached = (early_proven && s->early_healthy_since_sec != 0ULL &&
                         (now_sec - s->early_healthy_since_sec) >= s->commit_target_sec);
    if (s->pending_active && !s->health_committed && (max_reached || early_reached)) {
        if (config_dir && cfg && falcon_config_commit_pending(config_dir, cfg) == 0) {
            s->health_committed = 1u;
            s->pending_active = 0u;
            s->healthy_since_sec = 0ULL;
            s->early_healthy_since_sec = 0ULL;
            s->commit_target_sec = FALCON_HEALTH_COMMIT_SEC;
            s->pending_unhealthy_since_sec = 0ULL;
            s->apply_state = FALCON_APPLY_IDLE;
            s->rollback_active = 0u;
            s->last_error[0] = '\0';
            return 1;
        }
    }
    return 0;
}

int falcon_sup_logic_health_tick(falcon_sup_logic_t *s,
                                 uint64_t now_sec,
                                 int healthy,
                                 const char *config_dir,
                                 falcon_config_t *cfg)
{
    return falcon_sup_logic_health_tick_ex(s, now_sec, healthy, 0,
                                           FALCON_HEALTH_COMMIT_SEC, config_dir, cfg);
}

void falcon_sup_logic_set_rollback_active(falcon_sup_logic_t *s, int active)
{
    if (!s) {
        return;
    }
    s->rollback_active = active ? 1u : 0u;
}
