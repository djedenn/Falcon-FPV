#ifndef FALCON_SUPERVISOR_LOGIC_H
#define FALCON_SUPERVISOR_LOGIC_H

#include "config.h"
#include "falcon_link.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FALCON_HEALTH_COMMIT_SEC          15ULL
#define FALCON_EARLY_COMMIT_IDLE_SEC      2ULL
#define FALCON_EARLY_COMMIT_ACTIVE_SEC    3ULL
#define FALCON_STRIKE_WINDOW_SEC          30ULL
#define FALCON_STRIKE_LIMIT               3u
#define FALCON_BOOT_SETTLE_SEC            4ULL
#define FALCON_BENCH_TX_CLAMP_DEFAULT     12u
#define FALCON_BENCH_THERMAL_CLAMP_C_X10  750
#define FALCON_BENCH_THERMAL_RESUME_C_X10 700

#define FALCON_APPLY_IDLE               0u
#define FALCON_APPLY_APPLYING           1u
#define FALCON_APPLY_RESTARTING_ENCODER 2u
#define FALCON_APPLY_REBOOTING          3u
#define FALCON_APPLY_PENDING_VERIFY     4u
#define FALCON_APPLY_ROLLED_BACK        5u

typedef struct {
    uint8_t  rf_state;           /* FALCON_RF_STATE_* */
    uint8_t  bench_rf_enabled;   /* volatile RAM-only, never persisted */
    uint8_t  bench_high_power;   /* volatile RAM-only, resets on reboot */
    uint8_t  thermal_tx_clamped; /* 1 when SoC >= 75.0 C (releases < 70.0 C) */
    int16_t  soc_temp_c_x10;     /* latest sampled SoC temp in 0.1 C */
    uint8_t  boot_settling;      /* 1 during first 4s while SR9900 USB-C negotiates */
    uint8_t  usb_seen;           /* 1 once eth0 carrier has ever been UP since boot */
    uint8_t  flash_prep;         /* 1 after /api/v1/prepare_flash */
    uint8_t  safe_mode;          /* 1 after 3 strikes or SD FALCON_SAFE_MODE */
    uint8_t  pending_active;     /* 1 while pending_config awaits 15s gate */
    uint8_t  health_committed;   /* 1 when active config is committed */
    uint8_t  apply_state;        /* FALCON_APPLY_* */
    uint8_t  requires_reboot;    /* 0 normally, 1 only for flash/reboot */
    uint32_t config_revision;    /* monotonic counter bumped on every apply or rollback */
    uint32_t lipo_vbat_mv;       /* live FC VBAT (mV) from MSP UART */
    uint32_t rollback_cnt;
    uint8_t  rollback_active;    /* 1 while running from rolled-back/fallback state */
    uint64_t healthy_since_sec;
    uint64_t early_healthy_since_sec;
    uint64_t commit_target_sec;
    uint64_t pending_started_sec;
    uint64_t pending_unhealthy_since_sec;
    uint64_t strike_times[FALCON_STRIKE_LIMIT];
    uint8_t  strike_count;
    char     safe_mode_fault[128];
    char     last_error[160];
} falcon_sup_logic_t;

const char *falcon_rf_state_name(uint8_t rf_state);
const char *falcon_apply_state_name(uint8_t apply_state);

void falcon_sup_logic_init(falcon_sup_logic_t *s,
                           uint32_t rollback_cnt,
                           int sd_safe_mode);

/* Layer 1 & 3 & 5 effective mode resolver. */
void falcon_sup_logic_resolve(const falcon_sup_logic_t *s,
                              const falcon_config_t *cfg,
                              int eth0_up,
                              uint8_t *out_rf_state,
                              int *out_want_tx,
                              int *out_want_waybeam,
                              uint8_t *out_tx_power);

/* Layer 1 volatile bench RF toggle (rejects enable without lipo_confirmed). */
int falcon_sup_logic_set_bench_rf(falcon_sup_logic_t *s,
                                  int enable,
                                  int lipo_confirmed);

/* Layer 1 extended volatile bench RF toggle with RAM-only high-power unlock. */
int falcon_sup_logic_set_bench_rf_ex(falcon_sup_logic_t *s,
                                     int enable,
                                     int lipo_confirmed,
                                     int bench_high_power);

/* Update SoC temperature (0.1 C) and apply 75 C / 70 C thermal TX clamp hysteresis. */
void falcon_sup_logic_update_thermal(falcon_sup_logic_t *s,
                                     int16_t soc_temp_c_x10);

/* Layer 3 crash strike tracker: returns 1 if 3 strikes within 30s triggered Safe Mode. */
int falcon_sup_logic_record_strike(falcon_sup_logic_t *s,
                                   uint64_t now_sec,
                                   const char *reason);

void falcon_sup_logic_clear_safe_mode(falcon_sup_logic_t *s);

/* Layer 5 pre-flash lockdown. */
void falcon_sup_logic_enter_flash_prep(falcon_sup_logic_t *s);

/* Layer 2 15-second continuous health gate & non-blocking apply state machine. */
void falcon_sup_logic_begin_apply(falcon_sup_logic_t *s,
                                  uint64_t now_sec,
                                  int restarting_encoder);

void falcon_sup_logic_enter_pending_verify(falcon_sup_logic_t *s,
                                           uint64_t now_sec);

void falcon_sup_logic_mark_rolled_back(falcon_sup_logic_t *s,
                                       const char *reason);

int falcon_sup_logic_check_verify_timeout(falcon_sup_logic_t *s,
                                          uint64_t now_sec,
                                          int healthy,
                                          uint64_t max_unhealthy_sec);

void falcon_sup_logic_set_rollback_active(falcon_sup_logic_t *s, int active);

int falcon_sup_logic_health_tick_ex(falcon_sup_logic_t *s,
                                    uint64_t now_sec,
                                    int healthy,
                                    int early_proven,
                                    uint64_t early_commit_sec,
                                    const char *config_dir,
                                    falcon_config_t *cfg);

int falcon_sup_logic_health_tick(falcon_sup_logic_t *s,
                                 uint64_t now_sec,
                                 int healthy,
                                 const char *config_dir,
                                 falcon_config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_SUPERVISOR_LOGIC_H */
