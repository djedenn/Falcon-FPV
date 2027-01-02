#define _POSIX_C_SOURCE 200809L

#include "tx_worker.h"
#include "falcon_link.h"
#include "h26x_util.h"
#include "venc_frame_ring.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* 5 x 256B SBI + 24B 802.11 header = 1304B (MTU <= 1500B). */
#define PACKET_MAX_SUBBLOCKS     5u
/* Cross-block air-packet staging: SBI subblocks from consecutive RS blocks (and adjacent
 * slices) are packed into full 5-subblock packets before TX. */
#define TX_PACK_BUF_SUBS         32u
/* Horizontal intra-frame interleaving wave width (<= 6 blocks fits well inside
 * FALCON_RX_SLOTS=16 and FALCON_CORE_REORDER_SLOTS=12). */
#define TX_INTERLEAVE_MAX_BLOCKS 6u
#define TX_INTERLEAVE_SCRATCH_SZ (TX_INTERLEAVE_MAX_BLOCKS * FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE)

struct falcon_tx_worker {
    falcon_config_t           cfg;
    falcon_radio_t           *radio;
    pthread_t                 thread;
    int                       running;
    int                       thread_started;

    pthread_mutex_t           mu;
    pthread_mutex_t           tx_mu;
    falcon_supervisor_state_t sup;
    uint8_t                   pending_tx_power;
    int                       tx_power_dirty;
    falcon_tx_stats_t         stats;
    uint32_t                  consec_tx_errors;
    int                       reopen_needed;
    uint32_t                  reopen_failures;
    uint64_t                  next_reopen_ms;

    uint32_t                  video_block_id;
    uint32_t                  telem_block_id;
    uint32_t                  msp_block_id;
    int                       reset_ring_req;
    falcon_tx_pacer_t         pacer;

    /* Cached Annex-B VPS+SPS+PPS for instant mid-GOP receiver lock */
    uint8_t                   param_cache[2048];
    size_t                    param_cache_len;
    uint64_t                  last_param_tx_ms;
};

static uint64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

static uint64_t mono_ms(void)
{
    return mono_us() / 1000ULL;
}

int16_t falcon_read_soc_temp_x10(void)
{
    FILE *f = fopen("/sys/devices/virtual/mstar/msys/TEMP_R", "r");
    if (f) {
        char buf[128];
        if (fgets(buf, sizeof(buf), f)) {
            fclose(f);
            /* Typical Star6E format: "Temperature 54" or integer */
            for (char *p = buf; *p; p++) {
                if ((*p >= '0' && *p <= '9') || *p == '-') {
                    long val = strtol(p, NULL, 10);
                    if (val > -50 && val < 200) {
                        return (int16_t)(val * 10L);
                    }
                    break;
                }
            }
        } else {
            fclose(f);
        }
    }

    f = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
    if (f) {
        long millic = 0;
        int ok = (fscanf(f, "%ld", &millic) == 1);
        fclose(f);
        if (ok) {
            return (int16_t)(millic / 100L);
        }
    }
    return 0;
}

uint32_t falcon_tx_airtime_us(size_t payload_bytes, uint8_t bw_mhz, uint8_t mcs)
{
    /* 52 data tones/symbol: QPSK 2/4/6 bits... MCS0 BPSK 1/2=26 bits/sym through
     * MCS7 64-QAM 5/6=260 bits/sym. 10 MHz HT-MF uses 8 us symbols + 72 us
     * preamble; 20 MHz halves symbol/preamble time. */
    static const uint16_t kBitsPerSym[8] = {26u, 52u, 78u, 104u, 156u, 208u, 234u, 260u};
    uint16_t bps = (mcs < 8u) ? kBitsPerSym[mcs] : kBitsPerSym[7];
    uint32_t sym_us = (bw_mhz == 10u) ? 8u : 4u;
    uint32_t pre_us = (bw_mhz == 10u) ? 72u : 40u;
    uint64_t psdu = 24u + (uint64_t)payload_bytes + 4u; /* 802.11 hdr + SBI + FCS */
    uint64_t bits = psdu * 8u + 16u + 6u;               /* SERVICE + tail */
    uint64_t syms = (bits + bps - 1u) / bps;
    uint32_t air_us = (uint32_t)(pre_us + syms * sym_us + 24u); /* + SIFS/backoff budget */
    if (bw_mhz == 20u && mcs >= 1u && mcs <= 4u) {
        /* Sparrow2 20 MHz receiver-aware pacing floor: keeps Door-2 ring (3.277 ms)
         * from overflowing while accounting for decode wall and inter-burst idle scan
         * (alpha=0.25 + 50 us margin; MCS3/4 include unfused OP35 16-QAM cost). */
        uint32_t wall_us = (mcs <= 2u)
            ? (455u + (uint32_t)((syms * 472u + 99u) / 100u) + ((syms >= 16u) ? 65u : 0u))
            : (455u + (uint32_t)((syms * 723u + 99u) / 100u));
        uint32_t floor_us = (wall_us * 4u > air_us)
            ? ((wall_us * 4u - air_us + 2u) / 3u + 50u)
            : air_us;
        if (floor_us > air_us) {
            return floor_us;
        }
    } else if (bw_mhz == 10u && mcs >= 3u && mcs <= 4u) {
        /* Sparrow2 10 MHz 16-QAM receiver-aware pacing floor: matches fused OP 35
         * 16-QAM decode wall (1.92 us/sym @ 580 MHz -> 4.78 us/sym total slope)
         * + 10 MS/s inter-burst idle scan (alpha=0.125 + 50 us margin). */
        uint32_t wall_us = 455u + (uint32_t)((syms * 478u + 99u) / 100u);
        uint32_t floor_us = (wall_us * 8u > air_us)
            ? ((wall_us * 8u - air_us + 6u) / 7u + 50u)
            : air_us;
        if (floor_us > air_us) {
            return floor_us;
        }
    }
    return air_us;
}

uint32_t falcon_tx_pacer_step(falcon_tx_pacer_t *p, uint64_t now_us,
                              uint32_t air_us, uint32_t lead_slots)
{
    if (!p) {
        return 0;
    }
    if (air_us == 0u) {
        air_us = 1u;
    }
    if (lead_slots == 0u) {
        lead_slots = 2u;
    }
    const uint64_t lead = (uint64_t)air_us * (uint64_t)lead_slots;
    if (!p->primed || p->next_us < now_us) {
        p->next_us = now_us;      /* channel idle: re-anchor wire clock */
        p->primed = 1;
    }
    const uint64_t start = p->next_us;
    p->next_us = start + (uint64_t)air_us;
    if (start > now_us + lead) {
        uint64_t wait = start - lead - now_us;
        return (wait > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)wait;
    }
    return 0;
}

static int transmit_subblocks(falcon_tx_worker_t *w,
                              const uint8_t *subblocks,
                              int count,
                              int abort_on_consec_err)
{
    if (!w->radio || count <= 0) {
        return 0;
    }

    int consec_err = 0;
    int fails = 0;
    for (int off = 0; off < count; off += (int)PACKET_MAX_SUBBLOCKS) {
        int n = count - off;
        if (n > (int)PACKET_MAX_SUBBLOCKS) {
            n = (int)PACKET_MAX_SUBBLOCKS;
        }
        pthread_mutex_lock(&w->mu);
        uint8_t bw_mhz = w->cfg.bw_mhz;
        uint8_t mcs = w->cfg.mcs;
        pthread_mutex_unlock(&w->mu);
        uint32_t air_us = falcon_tx_airtime_us((size_t)n * FALCON_SUBBLOCK_SIZE,
                                               bw_mhz, mcs);
        int rc;
        pthread_mutex_lock(&w->tx_mu);
        if (w->radio) {
            /* Pace submissions to wire airtime: the RTL8812AU TXDMA drops packets
             * older than 15 ms in silicon. Keeping <=2 packet airtimes queued lets
             * 80 KB multi-wave IDRs (and 16-QAM P-frames) arrive with tx_errors=0
             * and zero hardware FIFO overflow. */
            uint32_t lead_slots = (bw_mhz == 20u) ? 1u : 2u;
            uint32_t wait_us = falcon_tx_pacer_step(&w->pacer, mono_us(), air_us, lead_slots);
            if (wait_us > 0u) {
                struct timespec ts;
                ts.tv_sec = (time_t)(wait_us / 1000000u);
                ts.tv_nsec = (long)(wait_us % 1000000u) * 1000L;
                nanosleep(&ts, NULL);
            }
            rc = falcon_radio_send(w->radio,
                                   subblocks + (size_t)off * FALCON_SUBBLOCK_SIZE,
                                   (size_t)n * FALCON_SUBBLOCK_SIZE);
        } else {
            rc = -1;
        }
        pthread_mutex_unlock(&w->tx_mu);
        pthread_mutex_lock(&w->mu);
        if (rc == 0) {
            w->stats.tx_packets++;
            w->consec_tx_errors = 0u;
            consec_err = 0;
        } else {
            w->stats.tx_errors++;
            w->consec_tx_errors++;
            fails++;
            consec_err++;
            if (w->consec_tx_errors >= 50u) {
                __atomic_store_n(&w->reopen_needed, 1, __ATOMIC_RELEASE);
                if (w->stats.tx_packets == 0u || w->reopen_failures >= 2u) {
                    w->stats.radio_failed = 1;
                }
            }
        }
        pthread_mutex_unlock(&w->mu);
        if (abort_on_consec_err && consec_err >= 2) {
            pthread_mutex_lock(&w->mu);
            w->stats.tx_drops++;
            pthread_mutex_unlock(&w->mu);
            return -1;
        }
    }
    return fails;
}

static int tx_append_subblocks_cb(const uint8_t *subblocks, int n_sb,
                                  uint8_t *pack_buf, size_t *pack_count,
                                  falcon_tx_pkt_cb emit_pkt, void *user)
{
    if (n_sb <= 0) return 0;
    if (*pack_count + (size_t)n_sb > TX_PACK_BUF_SUBS) {
        if (emit_pkt(pack_buf, *pack_count, user) < 0) {
            *pack_count = 0;
            return -1;
        }
        *pack_count = 0;
    }
    memcpy(pack_buf + *pack_count * FALCON_SUBBLOCK_SIZE,
           subblocks, (size_t)n_sb * FALCON_SUBBLOCK_SIZE);
    *pack_count += (size_t)n_sb;
    while (*pack_count >= PACKET_MAX_SUBBLOCKS) {
        if (emit_pkt(pack_buf, PACKET_MAX_SUBBLOCKS, user) < 0) {
            *pack_count = 0;
            return -1;
        }
        size_t rem = *pack_count - PACKET_MAX_SUBBLOCKS;
        if (rem > 0) {
            memmove(pack_buf, pack_buf + PACKET_MAX_SUBBLOCKS * FALCON_SUBBLOCK_SIZE,
                    rem * FALCON_SUBBLOCK_SIZE);
        }
        *pack_count = rem;
    }
    return 0;
}

typedef struct {
    falcon_tx_worker_t *w;
    int abort_on_consec_err;
} tx_emit_ctx_t;

static int tx_emit_worker_pkt(const uint8_t *subblocks, size_t n_sb, void *user)
{
    tx_emit_ctx_t *ec = (tx_emit_ctx_t *)user;
    return transmit_subblocks(ec->w, subblocks, (int)n_sb, ec->abort_on_consec_err);
}

int falcon_tx_encode_slice_interleaved(uint32_t *video_block_id,
                                       uint8_t fec_k, uint8_t fec_n,
                                       const uint8_t *data, size_t len,
                                       int is_idr,
                                       uint8_t *pack_buf, size_t *pack_count,
                                       uint8_t *wave_scratch,
                                       falcon_tx_pkt_cb emit_pkt, void *user)
{
    if (!video_block_id || !data || len == 0 || !pack_buf || !pack_count ||
        !wave_scratch || !emit_pkt || fec_k == 0 || fec_n < fec_k ||
        fec_k > FALCON_FEC_MAX_K || fec_n > FALCON_FEC_MAX_N) {
        return -1;
    }

    const size_t total_shards = (len + FALCON_PAYLOAD_SIZE - 1u) / FALCON_PAYLOAD_SIZE;
    size_t total_blocks = (total_shards + fec_k - 1u) / fec_k;
    /* Never send a small single-block IDR as an isolated block: a 5-SB packet loss
     * hits one contiguous block, and 3 lost packets (15 shards) exceed the 10 parity
     * shards. Split any non-trivial IDR into at least two interleaved blocks so losses
     * spread across blocks; single-block P-frames keep their exact RS(k,n) behaviour. */
    if (is_idr && total_blocks == 1u && total_shards >= 2u) {
        total_blocks = 2u;
    }
    /* Balance blocks across waves instead of greedy 6+... remainder waves. A greedy
     * split leaves a 7-block (e.g. ~80 KB) IDR with a singleton tail block that loses
     * RS(48,58) recovery after 3 lost 5-SB packets. Balanced waves keep every
     * multi-block IDR wave at >=2 blocks (e.g. 7 -> 4+3, 13 -> 5+4+4). */
    const size_t n_waves = (total_blocks + TX_INTERLEAVE_MAX_BLOCKS - 1u) / TX_INTERLEAVE_MAX_BLOCKS;
    const size_t wave_base = total_blocks / n_waves;
    const size_t wave_extra = total_blocks % n_waves;
    const size_t block_stride = (size_t)FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE;

    size_t blk_done = 0;
    size_t wave_idx = 0;
    size_t off = 0;
    while (blk_done < total_blocks) {
        size_t wave_blocks = wave_base + (wave_idx < wave_extra ? 1u : 0u);
        wave_idx++;
        if (wave_blocks == 0u) continue;
        size_t rem_bytes = len - off;
        size_t rem_shards = (rem_bytes + FALCON_PAYLOAD_SIZE - 1u) / FALCON_PAYLOAD_SIZE;
        size_t wave_shards = wave_blocks * (size_t)fec_k;
        if (wave_shards > rem_shards) {
            wave_shards = rem_shards;
        }
        size_t base_shards = wave_shards / wave_blocks;
        size_t extra_shards = wave_shards % wave_blocks;

        size_t sh_arr[TX_INTERLEAVE_MAX_BLOCKS];
        uint8_t extra_par[TX_INTERLEAVE_MAX_BLOCKS];
        size_t wave_sb = 0u;
        size_t base_parity = (size_t)(fec_n - fec_k);
        for (size_t b = 0; b < wave_blocks; b++) {
            size_t sh_b = base_shards + (b < extra_shards ? 1u : 0u);
            sh_arr[b] = sh_b;
            extra_par[b] = 0u;
            if (sh_b > 0u) {
                wave_sb += sh_b + base_parity;
            }
        }
        /* Final-wave RS tail-fill: fill unused 256 B slots in the last 5-SB packet
         * with extra RS parity shards (0 extra packets, 0 extra latency, wire-v2 safe). */
        if (blk_done + wave_blocks == total_blocks && base_parity > 0u) {
            size_t rem = (*pack_count + wave_sb) % PACKET_MAX_SUBBLOCKS;
            if (rem != 0u) {
                size_t pad = PACKET_MAX_SUBBLOCKS - rem;
                for (size_t step = 0u; step < pad; step++) {
                    int placed = 0;
                    for (size_t bi = 0u; bi < wave_blocks; bi++) {
                        size_t idx = (step + bi) % wave_blocks;
                        if (sh_arr[idx] > 0u &&
                            sh_arr[idx] + base_parity + (size_t)extra_par[idx] < (size_t)FALCON_FEC_MAX_N) {
                            extra_par[idx]++;
                            placed = 1;
                            break;
                        }
                    }
                    if (!placed) break;
                }
            }
        }

        int n_sb[TX_INTERLEAVE_MAX_BLOCKS];
        int max_n_sb = 0;
        for (size_t b = 0; b < wave_blocks; b++) {
            size_t sh_b = sh_arr[b];
            if (sh_b == 0) {
                n_sb[b] = 0;
                continue;
            }
            size_t chunk = sh_b * FALCON_PAYLOAD_SIZE;
            if (chunk > len - off) {
                chunk = len - off;
            }
            uint8_t flags = 0;
            if (off == 0) {
                flags |= FALCON_FLAG_SOF;
            }
            if (off + chunk == len) {
                flags |= FALCON_FLAG_EOF;
            }
            if (is_idr) {
                flags |= FALCON_FLAG_IDR;
            }
            uint8_t blk_k = (uint8_t)sh_b;
            uint8_t blk_n = (uint8_t)(sh_b + base_parity + (size_t)extra_par[b]);
            uint8_t *dst = wave_scratch + b * block_stride;
            n_sb[b] = falcon_block_encode((*video_block_id)++,
                                          FALCON_STREAM_VIDEO,
                                          flags,
                                          blk_k, blk_n, 0,
                                          data + off, chunk,
                                          dst, FALCON_FEC_MAX_N);
            if (n_sb[b] > max_n_sb) {
                max_n_sb = n_sb[b];
            }
            off += chunk;
        }

        /* Horizontal round-robin interleaving across wave blocks so losing 1 whole
         * 5-SB Wi-Fi packet spreads erasures across blocks instead of knocking out
         * 5 consecutive shards from one block. */
        for (int s = 0; s < max_n_sb; s++) {
            for (size_t b = 0; b < wave_blocks; b++) {
                if (s < n_sb[b]) {
                    const uint8_t *sb = wave_scratch + b * block_stride +
                                        (size_t)s * FALCON_SUBBLOCK_SIZE;
                    if (tx_append_subblocks_cb(sb, 1, pack_buf, pack_count,
                                               emit_pkt, user) < 0) {
                        return -1;
                    }
                }
            }
        }
        blk_done += wave_blocks;
    }
    return 0;
}

static int tx_flush_pack(falcon_tx_worker_t *w, uint8_t *pack_buf,
                         size_t *pack_count, int is_idr)
{
    if (*pack_count == 0) return 0;
    int rc = transmit_subblocks(w, pack_buf, (int)*pack_count, !is_idr);
    *pack_count = 0;
    return rc < 0 ? -1 : 0;
}

static int send_slice_data(falcon_tx_worker_t *w,
                           const falcon_config_t *cfg_snap,
                           const uint8_t *data,
                           size_t len,
                           int is_idr,
                           uint8_t *pack_buf,
                           size_t *pack_count,
                           uint8_t *wave_scratch)
{
    if (!w->radio || !data || len == 0 || !cfg_snap) {
        return 0;
    }
    if (!wave_scratch) {
        pthread_mutex_lock(&w->mu);
        w->stats.radio_failed = 1;
        pthread_mutex_unlock(&w->mu);
        return -1;
    }
    tx_emit_ctx_t ec = { .w = w, .abort_on_consec_err = !is_idr };
    return falcon_tx_encode_slice_interleaved(&w->video_block_id,
                                              cfg_snap->fec_k, cfg_snap->fec_n,
                                              data, len, is_idr,
                                              pack_buf, pack_count,
                                              wave_scratch,
                                              tx_emit_worker_pkt, &ec);
}

static void send_telemetry_tick(falcon_tx_worker_t *w,
                                const falcon_config_t *cfg_snap,
                                const falcon_supervisor_state_t *sup,
                                const falcon_tx_stats_t *st)
{
    if (!w->radio || !cfg_snap) {
        return;
    }

    falcon_telemetry_t t;
    memset(&t, 0, sizeof(t));
    t.magic = FALCON_TELEM_MAGIC;
    t.frame_type = FALCON_FRAME_TYPE_TELEMETRY;
    t.power_mode = sup->power_mode;
    t.tx_power = sup->active_tx_power;
    t.mcs = cfg_snap->mcs;
    t.bw_mhz = cfg_snap->bw_mhz;
    t.channel = cfg_snap->channel;
    t.stbc = cfg_snap->stbc;
    t.fec_k = cfg_snap->fec_k;
    t.fec_n = cfg_snap->fec_n;
    t.health_committed = sup->health_committed;
    t.soc_temp_c_x10 = st->soc_temp_c_x10;
    t.fps_x10 = st->fps_x10;
    t.rf_state = sup->rf_state;
    t.vbat_dv = sup->vbat_dv;
    t.bitrate_kbps = st->bitrate_kbps;
    t.waybeam_drop_cnt = st->waybeam_drop_cnt;
    t.uptime_s = sup->uptime_s;
    t.rollback_cnt = sup->rollback_cnt;

    uint8_t wire[FALCON_PAYLOAD_SIZE];
    int wire_len = falcon_telemetry_encode(&t, wire, sizeof(wire));
    if (wire_len <= 0) {
        return;
    }

    /* Send telemetry as a 1-shard block with 1 parity (2 sub-blocks = 512B) */
    uint8_t subblocks[2 * FALCON_SUBBLOCK_SIZE];
    int n_sb = falcon_block_encode(w->telem_block_id++,
                                   FALCON_STREAM_TELEMETRY,
                                   FALCON_FLAG_TELEMETRY | FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                   1u, 2u, 0,
                                   wire, (size_t)wire_len,
                                   subblocks, 2u);
    if (n_sb > 0) {
        (void)transmit_subblocks(w, subblocks, n_sb, 0);
    }
}

static int peek_is_idr(const uint8_t *buf, uint32_t len)
{
    if (!buf || len <= VENC_FRAME_META_SIZE) {
        return 0;
    }
    VencFrameMeta m;
    memcpy(&m, buf, VENC_FRAME_META_SIZE);
    return (m.flags & VENC_FRAME_FLAG_IDR) != 0;
}

static void *tx_worker_thread(void *arg)
{
    falcon_tx_worker_t *w = (falcon_tx_worker_t *)arg;

    /* Open radio at bench-clamped TX power = 1 until supervisor updates */
    falcon_radio_opts_t ropts = {
        .usb_vid = w->cfg.usb_vid,
        .usb_pid = w->cfg.usb_pid,
        .channel = w->cfg.channel,
        .bw_mhz = w->cfg.bw_mhz,
        .mcs = w->cfg.mcs,
        .ldpc = w->cfg.ldpc,
        .stbc = w->cfg.stbc,
        .tx_power = FALCON_TX_PWR_BENCH,
        .ifname = w->cfg.ifname
    };

    w->radio = falcon_radio_open(&ropts);
    pthread_mutex_lock(&w->mu);
    w->stats.radio_ready = (w->radio != NULL);
    w->stats.radio_failed = (w->radio == NULL);
    pthread_mutex_unlock(&w->mu);
    if (!w->radio) {
        fprintf(stderr, "[tx] radio open failed (backend=%s) — continuing in supervisor-only mode\n",
                falcon_radio_backend_name());
    } else {
        fprintf(stderr, "[tx] radio ready (%s): ch=%u bw=%uMHz mcs=%u ldpc=%u stbc=%u\n",
                falcon_radio_backend_name(), w->cfg.channel, w->cfg.bw_mhz,
                w->cfg.mcs, w->cfg.ldpc, w->cfg.stbc);
    }

    venc_frame_ring_t *ring = NULL;
    uint8_t *frame_buf = NULL;
    uint8_t *pending_buf = NULL;
    uint32_t pending_len = 0;
    int pending_valid = 0;
    uint32_t frame_buf_sz = 0;
    uint8_t *slice_buf = NULL;
    size_t slice_cap = 0;

    uint64_t last_telem_ms = mono_ms();
    uint64_t last_rate_ms = last_telem_ms;
    uint64_t last_log_ms = last_telem_ms;
    uint64_t last_frame_ms = last_telem_ms;
    uint64_t interval_frames = 0;
    uint64_t interval_bytes = 0;
    uint64_t log_frames = 0;
    uint64_t log_bytes = 0;
    uint64_t log_pkts_start = 0;
    uint64_t log_tx_us_sum = 0;
    uint64_t log_tx_us_max = 0;
    uint32_t log_idr_max_b = 0;
    uint32_t log_ring_max = 0;
    uint8_t *scratch_buf = NULL;
    uint8_t *wave_scratch = (uint8_t *)malloc(TX_INTERLEAVE_SCRATCH_SZ);
    if (!wave_scratch) {
        fprintf(stderr, "[tx] OOM allocating %uB interleave scratch\n", (unsigned)TX_INTERLEAVE_SCRATCH_SZ);
        pthread_mutex_lock(&w->mu);
        w->stats.radio_ready = 0;
        w->stats.radio_failed = 1;
        pthread_mutex_unlock(&w->mu);
    }

    while (__atomic_load_n(&w->running, __ATOMIC_RELAXED)) {
        /* Apply pending TX power update and snapshot cfg on the radio thread */
        pthread_mutex_lock(&w->mu);
        int pwr_dirty = w->tx_power_dirty;
        uint8_t new_pwr = w->pending_tx_power;
        w->tx_power_dirty = 0;
        falcon_supervisor_state_t sup_snap = w->sup;
        falcon_config_t cfg_snap = w->cfg;
        uint32_t cur_reopen_fails = w->reopen_failures;
        uint64_t next_reopen_ms = w->next_reopen_ms;
        pthread_mutex_unlock(&w->mu);

        uint64_t now_loop = mono_ms();
        /* Bounded close-and-reopen recovery with 500 ms -> 2 s backoff when disconnected or
         * after >= 50 consecutive TX send failures. */
        if ((w->radio == NULL || __atomic_load_n(&w->reopen_needed, __ATOMIC_ACQUIRE)) &&
            now_loop >= next_reopen_ms) {
            falcon_radio_opts_t r_opts = {
                .usb_vid = cfg_snap.usb_vid,
                .usb_pid = cfg_snap.usb_pid,
                .channel = cfg_snap.channel,
                .bw_mhz = cfg_snap.bw_mhz,
                .mcs = cfg_snap.mcs,
                .ldpc = cfg_snap.ldpc,
                .stbc = cfg_snap.stbc,
                .tx_power = sup_snap.active_tx_power ? sup_snap.active_tx_power : FALCON_TX_PWR_BENCH,
                .ifname = cfg_snap.ifname
            };
            pthread_mutex_lock(&w->tx_mu);
            if (w->radio) {
                falcon_radio_close(w->radio);
                w->radio = NULL;
            }
            falcon_radio_t *reopened = falcon_radio_open(&r_opts);
            w->radio = reopened;
            memset(&w->pacer, 0, sizeof(w->pacer));
            pthread_mutex_unlock(&w->tx_mu);
            __atomic_store_n(&w->reopen_needed, 0, __ATOMIC_RELEASE);

            pthread_mutex_lock(&w->mu);
            if (reopened) {
                w->stats.radio_ready = 1;
                if (wave_scratch) w->stats.radio_failed = 0;
                w->consec_tx_errors = 0u;
                w->reopen_failures = 0u;
                w->next_reopen_ms = 0ULL;
            } else {
                w->stats.radio_ready = 0;
                w->reopen_failures++;
                cur_reopen_fails = w->reopen_failures;
                uint64_t backoff = 500ULL << (cur_reopen_fails > 2u ? 2u : (cur_reopen_fails - 1u));
                if (backoff > 2000ULL) backoff = 2000ULL;
                w->next_reopen_ms = now_loop + backoff;
                if (cur_reopen_fails >= 3u) {
                    w->stats.radio_failed = 1;
                }
            }
            pthread_mutex_unlock(&w->mu);
            if (reopened) {
                fprintf(stderr, "[tx] radio reopened (%s): ch=%u bw=%uMHz mcs=%u\n",
                        falcon_radio_backend_name(), cfg_snap.channel, cfg_snap.bw_mhz, cfg_snap.mcs);
            }
        }

        if (pwr_dirty && w->radio) {
            pthread_mutex_lock(&w->tx_mu);
            if (w->radio) (void)falcon_radio_set_tx_power(w->radio, new_pwr);
            pthread_mutex_unlock(&w->tx_mu);
        }
        if (__atomic_exchange_n(&w->reset_ring_req, 0, __ATOMIC_ACQ_REL) ||
            (ring && (now_loop - last_frame_ms >= 1500ULL))) {
            if (ring) {
                venc_frame_ring_destroy(ring);
                ring = NULL;
            }
            free(frame_buf);
            free(pending_buf);
            free(scratch_buf);
            free(slice_buf);
            frame_buf = NULL;
            pending_buf = NULL;
            pending_len = 0;
            pending_valid = 0;
            scratch_buf = NULL;
            slice_buf = NULL;
            frame_buf_sz = 0;
            slice_cap = 0;
            last_frame_ms = now_loop;
            pthread_mutex_lock(&w->mu);
            w->stats.ring_attached = 0;
            pthread_mutex_unlock(&w->mu);
        }

        if (!ring) {
            ring = venc_frame_ring_attach(cfg_snap.shm_name);
            if (ring) {
                frame_buf_sz = ring->slot_data_size;
                frame_buf = (uint8_t *)malloc(frame_buf_sz);
                pending_buf = (uint8_t *)malloc(frame_buf_sz);
                scratch_buf = (uint8_t *)malloc(frame_buf_sz);
                slice_cap = frame_buf_sz + 64u;
                slice_buf = (uint8_t *)malloc(slice_cap);
                if (!frame_buf || !pending_buf || !scratch_buf || !slice_buf) {
                    free(frame_buf);
                    free(pending_buf);
                    free(scratch_buf);
                    free(slice_buf);
                    frame_buf = NULL;
                    pending_buf = NULL;
                    scratch_buf = NULL;
                    slice_buf = NULL;
                    pending_valid = 0;
                    venc_frame_ring_destroy(ring);
                    ring = NULL;
                } else {
                    last_frame_ms = mono_ms();
                    pthread_mutex_lock(&w->mu);
                    w->stats.ring_attached = 1;
                    pthread_mutex_unlock(&w->mu);
                    fprintf(stderr, "[tx] attached to frame-shm://%s (%u slots x %u KB)\n",
                            cfg_snap.shm_name, ring->hdr->slot_count,
                            ring->hdr->slot_data_size / 1024u);
                }
            }
        }

        uint32_t out_len = 0;
        int got_frame = 0;
        if (pending_valid) {
            uint8_t *tmp = frame_buf;
            frame_buf = pending_buf;
            pending_buf = tmp;
            out_len = pending_len;
            pending_valid = 0;
            got_frame = 1;
        } else if (ring) {
            if (venc_frame_ring_read(ring, frame_buf, frame_buf_sz, &out_len) == 0) {
                got_frame = 1;
            } else if (venc_frame_ring_read_wait(ring, frame_buf, frame_buf_sz, &out_len, 50) == 0) {
                got_frame = 1;
            }
        } else {
            struct timespec ts = {0, 50000000L};
            nanosleep(&ts, NULL);
        }

        if (got_frame && out_len > VENC_FRAME_META_SIZE) {
            /* Drain-to-latest: keep ring <= 1 slot so frameGate never stalls and
             * stale P-frames are shed immediately instead of accumulating backlog.
             * Never discard an IDR unless a newer IDR is already waiting. */
            venc_frame_ring_fill_t fill;
            if (venc_frame_ring_get_fill(ring, &fill) == 0) {
                if (fill.used_slots > log_ring_max) {
                    log_ring_max = fill.used_slots;
                }
                while (fill.used_slots >= 1u) {
                    uint32_t next_len = 0;
                    if (venc_frame_ring_read(ring, scratch_buf, frame_buf_sz, &next_len) != 0) {
                        break;
                    }
                    int cur_idr = peek_is_idr(frame_buf, out_len);
                    int nxt_idr = peek_is_idr(scratch_buf, next_len);
                    if (cur_idr && !nxt_idr) {
                        /* Keep the IDR (transmit it now) and stash the newer P-frame for the
                         * next iteration instead of draining/dropping every frame behind it. */
                        uint8_t *tmp = pending_buf;
                        pending_buf = scratch_buf;
                        scratch_buf = tmp;
                        pending_len = next_len;
                        pending_valid = 1;
                        break;
                    }
                    uint8_t *tmp = frame_buf;
                    frame_buf = scratch_buf;
                    scratch_buf = tmp;
                    out_len = next_len;
                    pthread_mutex_lock(&w->mu);
                    w->stats.tx_drops++;
                    pthread_mutex_unlock(&w->mu);
                    if (venc_frame_ring_get_fill(ring, &fill) != 0) {
                        break;
                    }
                }
            }

            uint64_t tx_t0_us = mono_us();
            last_frame_ms = tx_t0_us / 1000ULL;
            VencFrameMeta meta;
            memcpy(&meta, frame_buf, VENC_FRAME_META_SIZE);
            const uint8_t *fd = frame_buf + VENC_FRAME_META_SIZE;
            size_t fd_len = out_len - VENC_FRAME_META_SIZE;
            int is_idr = (meta.flags & VENC_FRAME_FLAG_IDR) != 0;

            interval_frames++;
            interval_bytes += fd_len;
            log_frames++;
            log_bytes += fd_len;
            if (is_idr && fd_len > log_idr_max_b) {
                log_idr_max_b = (uint32_t)fd_len;
            }

            /* Walk Annex-B NALs: cache VPS/SPS/PPS and ensure periodic inline injection
             * on slice 0 so a ground RX joining mid-GOP locks immediately without
             * waiting for the next IDR interval. */
            size_t cursor = 0;
            const uint8_t *nal = NULL;
            size_t nal_len = 0;
            size_t prefix_len = 0;
            int first_vcl = 1;
            int shed_frame = 0;
            uint8_t pack_buf[TX_PACK_BUF_SUBS * FALCON_SUBBLOCK_SIZE];
            size_t pack_count = 0;
            static const uint8_t k_sc[4] = {0x00, 0x00, 0x00, 0x01};
            uint64_t frame_now_ms = tx_t0_us / 1000ULL;

            while (h26x_util_annexb_next(fd, fd_len, &cursor, &nal, &nal_len)) {
                uint8_t ntype = h26x_util_hevc_nalu_type(nal, nal_len);
                if (ntype >= 32u) {
                    if (prefix_len + 4u + nal_len <= slice_cap) {
                        memcpy(slice_buf + prefix_len, k_sc, 4u);
                        memcpy(slice_buf + prefix_len + 4u, nal, nal_len);
                        prefix_len += 4u + nal_len;
                    }
                } else {
                    if (prefix_len > 0 && prefix_len <= sizeof(w->param_cache)) {
                        memcpy(w->param_cache, slice_buf, prefix_len);
                        w->param_cache_len = prefix_len;
                        w->last_param_tx_ms = frame_now_ms;
                    } else if (first_vcl && prefix_len == 0 && w->param_cache_len > 0 &&
                               (is_idr || (frame_now_ms - w->last_param_tx_ms) >= 200ULL) &&
                               w->param_cache_len + 4u + nal_len <= slice_cap) {
                        memcpy(slice_buf, w->param_cache, w->param_cache_len);
                        prefix_len = w->param_cache_len;
                        w->last_param_tx_ms = frame_now_ms;
                    }
                    first_vcl = 0;

                    if (prefix_len + 4u + nal_len <= slice_cap) {
                        memcpy(slice_buf + prefix_len, k_sc, 4u);
                        memcpy(slice_buf + prefix_len + 4u, nal, nal_len);
                        if (send_slice_data(w, &cfg_snap, slice_buf, prefix_len + 4u + nal_len, is_idr,
                                            pack_buf, &pack_count, wave_scratch) < 0) {
                            shed_frame = 1;
                            prefix_len = 0;
                            pack_count = 0;
                            break;
                        }
                    }
                    prefix_len = 0;
                }
            }
            if (!shed_frame && prefix_len > 0) {
                if (send_slice_data(w, &cfg_snap, slice_buf, prefix_len, is_idr, pack_buf, &pack_count,
                                    wave_scratch) < 0) {
                    shed_frame = 1;
                    pack_count = 0;
                }
            }
            if (!shed_frame && pack_count > 0) {
                if (tx_flush_pack(w, pack_buf, &pack_count, is_idr) < 0) shed_frame = 1;
            }
            pack_count = 0;

            uint64_t tx_dt_us = mono_us() - tx_t0_us;
            log_tx_us_sum += tx_dt_us;
            if (tx_dt_us > log_tx_us_max) {
                log_tx_us_max = tx_dt_us;
            }

            pthread_mutex_lock(&w->mu);
            w->stats.tx_frames++;
            pthread_mutex_unlock(&w->mu);
        }

        uint64_t now = mono_ms();
        if (now - last_rate_ms >= 500ULL) {
            uint64_t dt_ms = now - last_rate_ms;
            uint16_t fps_x10 = (uint16_t)((interval_frames * 10000ULL) / dt_ms);
            uint32_t kbps = (uint32_t)((interval_bytes * 8ULL) / dt_ms);
            uint32_t drops = 0;
            if (ring && ring->hdr &&
                __atomic_load_n(&ring->hdr->health_magic, __ATOMIC_RELAXED) == VENC_FRAME_RING_HEALTH_MAGIC) {
                drops = (uint32_t)__atomic_load_n(&ring->hdr->full_drops, __ATOMIC_RELAXED);
            }
            int16_t temp_x10 = falcon_read_soc_temp_x10();

            pthread_mutex_lock(&w->mu);
            w->stats.fps_x10 = fps_x10;
            w->stats.bitrate_kbps = kbps;
            w->stats.waybeam_drop_cnt = drops;
            w->stats.soc_temp_c_x10 = temp_x10;
            pthread_mutex_unlock(&w->mu);

            interval_frames = 0;
            interval_bytes = 0;
            last_rate_ms = now;
        }

        if (now - last_log_ms >= 5000ULL) {
            uint64_t dt_ms = now - last_log_ms;
            uint64_t pkts_now = 0;
            uint64_t drops_now = 0;
            pthread_mutex_lock(&w->mu);
            pkts_now = w->stats.tx_packets;
            drops_now = w->stats.tx_drops;
            pthread_mutex_unlock(&w->mu);
            uint32_t bursts_s = (uint32_t)(((pkts_now - log_pkts_start) * 1000ULL) / dt_ms);
            double fps_avg = ((double)log_frames * 1000.0) / (double)dt_ms;
            uint32_t kbps_avg = (uint32_t)((log_bytes * 8ULL) / dt_ms);
            double avg_ms = log_frames ? ((double)log_tx_us_sum / (double)log_frames / 1000.0) : 0.0;
            double max_ms = (double)log_tx_us_max / 1000.0;
            pthread_mutex_lock(&w->mu);
            w->stats.idr_max_bytes = log_idr_max_b;
            w->stats.bursts_per_sec = bursts_s;
            w->stats.enc_to_tx_ms_x10 = (uint16_t)(avg_ms * 10.0);
            pthread_mutex_unlock(&w->mu);
            fprintf(stderr,
                    "[tx] fps=%.1f kbps=%u idr_max_B=%u bursts/s=%u tx_drop=%llu "
                    "enc_to_tx_ms=%.1f (max=%.1f) ring_fill=%u\n",
                    fps_avg, kbps_avg, log_idr_max_b, bursts_s,
                    (unsigned long long)drops_now, avg_ms, max_ms, log_ring_max);
            log_frames = 0;
            log_bytes = 0;
            log_pkts_start = pkts_now;
            log_tx_us_sum = 0;
            log_tx_us_max = 0;
            log_idr_max_b = 0;
            log_ring_max = 0;
            last_log_ms = now;
        }

        if (now - last_telem_ms >= 100ULL) {
            falcon_tx_stats_t st_snap;
            pthread_mutex_lock(&w->mu);
            st_snap = w->stats;
            pthread_mutex_unlock(&w->mu);
            send_telemetry_tick(w, &cfg_snap, &sup_snap, &st_snap);
            last_telem_ms = now;
        }
    }

    if (ring) {
        venc_frame_ring_destroy(ring);
    }
    free(frame_buf);
    free(pending_buf);
    free(scratch_buf);
    free(slice_buf);
    free(wave_scratch);
    if (w->radio) {
        falcon_radio_close(w->radio);
        w->radio = NULL;
    }
    return NULL;
}

falcon_tx_worker_t *falcon_tx_worker_start(const falcon_config_t *cfg)
{
    if (!cfg) {
        return NULL;
    }
    falcon_tx_worker_t *w = (falcon_tx_worker_t *)calloc(1, sizeof(*w));
    if (!w) {
        return NULL;
    }
    w->cfg = *cfg;
    pthread_mutex_init(&w->mu, NULL);
    pthread_mutex_init(&w->tx_mu, NULL);
    w->running = 1;
    if (pthread_create(&w->thread, NULL, tx_worker_thread, w) != 0) {
        pthread_mutex_destroy(&w->mu);
        pthread_mutex_destroy(&w->tx_mu);
        free(w);
        return NULL;
    }
    w->thread_started = 1;
    return w;
}

int falcon_tx_worker_reconfigure(falcon_tx_worker_t *w,
                                 const falcon_config_t *cfg,
                                 uint8_t tx_power)
{
    if (!w || !cfg) {
        return -1;
    }
    falcon_radio_opts_t ropts = {
        .usb_vid = cfg->usb_vid,
        .usb_pid = cfg->usb_pid,
        .channel = cfg->channel,
        .bw_mhz = cfg->bw_mhz,
        .mcs = cfg->mcs,
        .ldpc = cfg->ldpc,
        .stbc = cfg->stbc,
        .tx_power = tx_power ? tx_power : FALCON_TX_PWR_BENCH,
        .ifname = cfg->ifname
    };
    pthread_mutex_lock(&w->tx_mu);
    int rc = w->radio ? falcon_radio_reconfigure(w->radio, &ropts) : -1;
    if (rc == 0) {
        memset(&w->pacer, 0, sizeof(w->pacer));
    }
    pthread_mutex_unlock(&w->tx_mu);

    pthread_mutex_lock(&w->mu);
    if (rc == 0) {
        w->cfg = *cfg;
        w->sup.active_tx_power = tx_power;
        w->tx_power_dirty = 0;
        w->consec_tx_errors = 0u;
    } else {
        w->stats.radio_failed = 1;
    }
    pthread_mutex_unlock(&w->mu);
    return rc;
}

void falcon_tx_worker_reset_ring(falcon_tx_worker_t *w)
{
    if (w) {
        __atomic_store_n(&w->reset_ring_req, 1, __ATOMIC_RELEASE);
    }
}

void falcon_tx_worker_set_sup_state(falcon_tx_worker_t *w,
                                    const falcon_supervisor_state_t *st)
{
    if (!w || !st) {
        return;
    }
    pthread_mutex_lock(&w->mu);
    if (w->sup.active_tx_power != st->active_tx_power) {
        w->pending_tx_power = st->active_tx_power;
        w->tx_power_dirty = 1;
    }
    w->sup = *st;
    pthread_mutex_unlock(&w->mu);
}

void falcon_tx_worker_set_osd_enabled(falcon_tx_worker_t *w, uint8_t enabled)
{
    if (!w) {
        return;
    }
    pthread_mutex_lock(&w->mu);
    w->cfg.osd_enabled = enabled ? 1u : 0u;
    pthread_mutex_unlock(&w->mu);
}

void falcon_tx_worker_send_msp(falcon_tx_worker_t *w,
                               const uint8_t *payload,
                               size_t len)
{
    if (!w || !w->radio || !payload || len == 0 || len > FALCON_PAYLOAD_SIZE) {
        return;
    }
    pthread_mutex_lock(&w->mu);
    int osd_on = w->cfg.osd_enabled ? 1 : 0;
    pthread_mutex_unlock(&w->mu);
    if (!osd_on) {
        return;
    }
    uint8_t subblocks[2 * FALCON_SUBBLOCK_SIZE];
    uint32_t blk_id = __atomic_fetch_add(&w->msp_block_id, 1u, __ATOMIC_RELAXED);
    int n_sb = falcon_block_encode(blk_id,
                                   FALCON_STREAM_MSP,
                                   FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                   1u, 2u, 0,
                                   payload, len,
                                   subblocks, 2u);
    if (n_sb > 0) {
        (void)transmit_subblocks(w, subblocks, n_sb, 0);
    }
}

void falcon_tx_worker_stop(falcon_tx_worker_t *w)
{
    if (!w) {
        return;
    }
    __atomic_store_n(&w->running, 0, __ATOMIC_RELAXED);
    if (w->thread_started) {
        pthread_join(w->thread, NULL);
    }
    pthread_mutex_destroy(&w->mu);
    pthread_mutex_destroy(&w->tx_mu);
    free(w);
}

void falcon_tx_worker_get_stats(falcon_tx_worker_t *w, falcon_tx_stats_t *out)
{
    if (!w || !out) {
        return;
    }
    pthread_mutex_lock(&w->mu);
    *out = w->stats;
    pthread_mutex_unlock(&w->mu);
}
