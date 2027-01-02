#ifndef FALCON_TX_WORKER_H
#define FALCON_TX_WORKER_H

#include "config.h"
#include "radio.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      ring_attached;
    int      radio_ready;
    int      radio_failed;
    int16_t  soc_temp_c_x10;
    uint16_t fps_x10;
    uint32_t bitrate_kbps;
    uint32_t waybeam_drop_cnt;
    uint64_t tx_frames;
    uint64_t tx_packets;
    uint64_t tx_errors;
    uint64_t tx_drops;
    uint32_t idr_max_bytes;
    uint32_t bursts_per_sec;
    uint16_t enc_to_tx_ms_x10;
} falcon_tx_stats_t;

typedef struct falcon_tx_worker falcon_tx_worker_t;

typedef struct {
    uint8_t  power_mode;       /* FALCON_POWER_MODE_USB_BENCH / FLIGHT */
    uint8_t  rf_state;         /* FALCON_RF_STATE_* */
    uint8_t  active_tx_power;  /* currently applied TX power */
    uint8_t  health_committed; /* 0 or 1 */
    uint8_t  vbat_dv;          /* LiPo voltage in decivolts */
    uint8_t  rollback_active;  /* 1 while in rolled-back/fallback state */
    uint16_t cpu_pct_x10;      /* SoC total CPU load in tenths of percent */
    uint32_t uptime_s;
    uint32_t rollback_cnt;
} falcon_supervisor_state_t;

falcon_tx_worker_t *falcon_tx_worker_start(const falcon_config_t *cfg);

/* Hot-reconfigure channel/bw/mcs/ldpc/stbc/FEC/power without USB teardown (<300ms). */
int falcon_tx_worker_reconfigure(falcon_tx_worker_t *w,
                                 const falcon_config_t *cfg,
                                 uint8_t tx_power);

/* Re-attach to /dev/shm ring after encoder hot-restart without tearing down radio. */
void falcon_tx_worker_reset_ring(falcon_tx_worker_t *w);

/* Update power mode / TX power / health state used by radio & 10 Hz telemetry. */
void falcon_tx_worker_set_sup_state(falcon_tx_worker_t *w,
                                    const falcon_supervisor_state_t *st);

/* Propagate live osd_enabled toggle without tearing down the radio. */
void falcon_tx_worker_set_osd_enabled(falcon_tx_worker_t *w, uint8_t enabled);

/* Transmit an MSP DisplayPort frame over FALCON_STREAM_MSP (thread-safe). */
void falcon_tx_worker_send_msp(falcon_tx_worker_t *w,
                               const uint8_t *payload,
                               size_t len);

/* Request clean stop and join thread. */
void falcon_tx_worker_stop(falcon_tx_worker_t *w);

/* Balanced slice block splitting + horizontal intra-frame interleaving.
 * Exposed for deterministic packet-loss tests. */
typedef int (*falcon_tx_pkt_cb)(const uint8_t *subblocks, size_t n_sb, void *user);
int falcon_tx_encode_slice_interleaved(uint32_t *video_block_id,
                                       uint8_t fec_k, uint8_t fec_n,
                                       const uint8_t *data, size_t len,
                                       int is_idr,
                                       uint8_t *pack_buf, size_t *pack_count,
                                       uint8_t *wave_scratch,
                                       falcon_tx_pkt_cb emit_pkt, void *user);

/* Wire-airtime TX pacer: keeps the RTL8812AU TXDMA queue shallow (<= lead_slots
 * packet airtimes, ~2.4 ms at MCS2/10 MHz) so large multi-wave IDR bursts are
 * never dropped by the 15 ms hardware packet-lifetime cap. */
typedef struct {
    uint64_t next_us;
    int      primed;
} falcon_tx_pacer_t;

/* Airtime in microseconds of one SBI air packet (1..5 sub-blocks) at 10/20 MHz
 * HT-MF BCC MCS0..7, including preamble and 24 us SIFS/backoff budget. */
uint32_t falcon_tx_airtime_us(size_t payload_bytes, uint8_t bw_mhz, uint8_t mcs);

/* Advance the pacer and return microseconds to wait before submitting the next
 * packet. Deterministic and clock-free so host tests can model the TX FIFO. */
uint32_t falcon_tx_pacer_step(falcon_tx_pacer_t *p, uint64_t now_us,
                              uint32_t air_us, uint32_t lead_slots);

/* Thread-safe snapshot of live stats. */
void falcon_tx_worker_get_stats(falcon_tx_worker_t *w, falcon_tx_stats_t *out);

/* Read real Star6E / Linux SoC temperature in tenths of deg C (0 if unavailable). */
int16_t falcon_read_soc_temp_x10(void);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_TX_WORKER_H */
