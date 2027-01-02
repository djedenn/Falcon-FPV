#define _POSIX_C_SOURCE 200809L

#include "falcon_link.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t g_rng = 0x13579BDFu;
static uint32_t rng_next(void)
{
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Wall-clock latency assertions are meaningless (and flaky on shared CI VMs) when the
 * benchmark is built with ASan/UBSan or an explicit opt-out. */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define FALCON_TEST_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define FALCON_TEST_SANITIZED 1
#endif
#endif
#ifndef FALCON_TEST_SANITIZED
#define FALCON_TEST_SANITIZED 0
#endif

static int bench_timing_assert_enabled(void)
{
#if FALCON_TEST_SANITIZED
    return 0;
#else
#if defined(FALCON_SKIP_BENCH_ASSERT) && FALCON_SKIP_BENCH_ASSERT
    return 0;
#else
    const char *skip = getenv("FALCON_SKIP_BENCH_ASSERT");
    if (skip && *skip && strcmp(skip, "0") != 0) {
        return 0;
    }
    return 1;
#endif
#endif
}

static void test_crc16(void)
{
    const uint8_t vec[] = "123456789";
    uint16_t crc = falcon_crc16_ccitt(vec, 9);
    if (crc != 0x29B1u) {
        fprintf(stderr, "FAIL: CRC16 expected 0x29B1, got 0x%04X\n", crc);
        exit(1);
    }
    printf("[PASS] CRC16-CCITT standard vector = 0x%04X\n", crc);
}

static void test_rs_exhaustive(uint8_t k, uint8_t n)
{
    falcon_rs_t rs;
    assert(falcon_rs_init(&rs, k, n) == 0);

    uint8_t data[FALCON_FEC_MAX_K][FALCON_PAYLOAD_SIZE];
    uint8_t parity[FALCON_FEC_MAX_N][FALCON_PAYLOAD_SIZE];
    const uint8_t *dptrs[FALCON_FEC_MAX_K];
    uint8_t *pptrs[FALCON_FEC_MAX_N];

    for (uint8_t i = 0; i < k; i++) {
        for (size_t j = 0; j < FALCON_PAYLOAD_SIZE; j++) {
            data[i][j] = (uint8_t)(rng_next() & 0xFFu);
        }
        dptrs[i] = data[i];
    }
    for (uint8_t p = 0; p < (uint8_t)(n - k); p++) {
        pptrs[p] = parity[p];
    }

    assert(falcon_rs_encode(&rs, dptrs, pptrs, FALCON_PAYLOAD_SIZE) == 0);

    /* Test every 2-erasure pattern */
    for (uint8_t drop_a = 0; drop_a < n; drop_a++) {
        for (uint8_t drop_b = (uint8_t)(drop_a + 1u); drop_b < n; drop_b++) {
            const uint8_t *rx[FALCON_FEC_MAX_K];
            uint8_t idx[FALCON_FEC_MAX_K];
            uint8_t out[FALCON_FEC_MAX_K][FALCON_PAYLOAD_SIZE];
            uint8_t *out_ptrs[FALCON_FEC_MAX_K];
            uint8_t got = 0;

            for (uint8_t s = 0; s < n && got < k; s++) {
                if (s == drop_a || s == drop_b) {
                    continue;
                }
                idx[got] = s;
                rx[got] = (s < k) ? data[s] : parity[s - k];
                got++;
            }
            for (uint8_t j = 0; j < k; j++) {
                out_ptrs[j] = out[j];
            }
            assert(falcon_rs_decode(&rs, rx, idx, out_ptrs, FALCON_PAYLOAD_SIZE) == 0);
            for (uint8_t j = 0; j < k; j++) {
                if (memcmp(out[j], data[j], FALCON_PAYLOAD_SIZE) != 0) {
                    fprintf(stderr, "FAIL: RS(%u,%u) mismatch drop=(%u,%u) shard=%u\n",
                            k, n, drop_a, drop_b, j);
                    exit(1);
                }
            }
        }
    }
    printf("[PASS] RS(%u,%u) exhaustive 2-erasure recovery\n", k, n);
}

static void test_telemetry_roundtrip(void)
{
    falcon_telemetry_t in = {
        .magic = FALCON_TELEM_MAGIC,
        .frame_type = FALCON_FRAME_TYPE_TELEMETRY,
        .power_mode = FALCON_POWER_MODE_USB_BENCH,
        .tx_power = 1,
        .mcs = 2,
        .bw_mhz = 10,
        .channel = 149,
        .stbc = 0,
        .fec_k = 8,
        .fec_n = 12,
        .health_committed = 1,
        .soc_temp_c_x10 = 584,
        .fps_x10 = 1000,
        .rf_state = FALCON_RF_STATE_USB_SAFE_OFF,
        .vbat_dv = 158,
        .bitrate_kbps = 8192,
        .waybeam_drop_cnt = 3,
        .uptime_s = 421,
        .rollback_cnt = 1
    };
    uint8_t wire[FALCON_PAYLOAD_SIZE];
    int len = falcon_telemetry_encode(&in, wire, sizeof(wire));
    assert(len > 0);
    assert(len == 36);
    falcon_telemetry_t out;
    assert(falcon_telemetry_decode(wire, (size_t)len, &out) == 0);
    assert(memcmp(&in, &out, sizeof(in)) == 0);
    assert(out.rf_state == FALCON_RF_STATE_USB_SAFE_OFF);
    assert(out.vbat_dv == 158);
    printf("[PASS] Telemetry wire roundtrip (%d bytes)\n", len);
}

typedef struct {
    int got_msp;
    uint8_t msp_buf[64];
    size_t msp_len;
} msp_cap_t;

static void on_msp_block(uint32_t block_id,
                         uint8_t stream_id,
                         uint8_t flags,
                         const uint8_t *data,
                         size_t len,
                         void *user)
{
    (void)block_id;
    (void)flags;
    msp_cap_t *c = (msp_cap_t *)user;
    if (stream_id == FALCON_STREAM_MSP && len <= sizeof(c->msp_buf)) {
        memcpy(c->msp_buf, data, len);
        c->msp_len = len;
        c->got_msp = 1;
    }
}

static void test_msp_stream_fec(void)
{
    const uint8_t dp_frame[] = { 0x03, 1, 2, 0, '1', '5', '.', '8', 'V' };
    uint8_t subblocks[2 * FALCON_SUBBLOCK_SIZE];
    int n_sb = falcon_block_encode(42u, FALCON_STREAM_MSP,
                                   FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                   1u, 2u, 0,
                                   dp_frame, sizeof(dp_frame),
                                   subblocks, 2u);
    assert(n_sb == 2);

    msp_cap_t cap = {0};
    falcon_rx_ctx_t rx;
    falcon_rx_init(&rx, on_msp_block, &cap);
    /* Feed only parity shard (drop data shard 0) -> RS(1,2) recovers */
    assert(falcon_rx_feed_packet(&rx, subblocks + FALCON_SUBBLOCK_SIZE, FALCON_SUBBLOCK_SIZE) == 1);
    assert(cap.got_msp == 1);
    assert(cap.msp_len == sizeof(dp_frame));
    assert(memcmp(cap.msp_buf, dp_frame, sizeof(dp_frame)) == 0);
    printf("[PASS] FALCON_STREAM_MSP RS(1,2) recovery\n");
}

typedef struct {
    uint8_t  expected_slices[256][FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE];
    size_t   expected_lens[256];
    uint8_t  expected_flags[256];
    size_t   reconstructed_ok;
    size_t   reconstructed_mismatch;
} sim_capture_t;

static void on_sim_block(uint32_t block_id,
                         uint8_t stream_id,
                         uint8_t flags,
                         const uint8_t *data,
                         size_t len,
                         void *user)
{
    sim_capture_t *cap = (sim_capture_t *)user;
    if (stream_id != FALCON_STREAM_VIDEO || block_id >= 256u) {
        return;
    }
    if (len == cap->expected_lens[block_id] &&
        flags == cap->expected_flags[block_id] &&
        memcmp(data, cap->expected_slices[block_id], len) == 0) {
        cap->reconstructed_ok++;
    } else {
        cap->reconstructed_mismatch++;
        fprintf(stderr, "MISMATCH block=%u len=%zu (exp %zu) flags=0x%02X (exp 0x%02X)\n",
                block_id, len, cap->expected_lens[block_id], flags, cap->expected_flags[block_id]);
    }
}

static void build_synthetic_h265_slice(uint8_t *dst, size_t len, uint32_t id)
{
    /* Annex-B 4-byte start code + H.265 TRAIL_R / IDR_W_RADL NAL header */
    dst[0] = 0x00;
    dst[1] = 0x00;
    dst[2] = 0x00;
    dst[3] = 0x01;
    dst[4] = (id % 20u == 0) ? 0x26 : 0x02;
    dst[5] = 0x01;
    for (size_t i = 6; i < len; i++) {
        dst[i] = (uint8_t)(rng_next() & 0xFFu);
    }
}

static void test_sbi_and_fec_simulation(uint8_t fec_k, uint8_t fec_n)
{
    const uint32_t num_slices = 200;
    sim_capture_t *cap = calloc(1, sizeof(*cap));
    assert(cap != NULL);

    falcon_rx_ctx_t *rx = calloc(1, sizeof(*rx));
    assert(rx != NULL);
    falcon_rx_init(rx, on_sim_block, cap);

    uint8_t subblocks[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
    size_t total_pkts = 0;
    size_t corrupted_pkts = 0;
    size_t dropped_pkts = 0;
    size_t salvaged_from_corrupted = 0;
    size_t whole_pkt_baseline_recoverable = 0;

    for (uint32_t b = 0; b < num_slices; b++) {
        /* Vary slice size around 1700..1936 bytes (7..8 shards) */
        size_t slen = 1710u + (rng_next() % 226u);
        if (slen > (size_t)fec_k * FALCON_PAYLOAD_SIZE) {
            slen = (size_t)fec_k * FALCON_PAYLOAD_SIZE;
        }
        uint8_t flags = (uint8_t)(FALCON_FLAG_SOF | FALCON_FLAG_EOF |
                                  ((b % 20u == 0) ? FALCON_FLAG_IDR : 0u));
        build_synthetic_h265_slice(cap->expected_slices[b], slen, b);
        cap->expected_lens[b] = slen;
        cap->expected_flags[b] = flags;

        int n_sb = falcon_block_encode(b, FALCON_STREAM_VIDEO, flags,
                                       fec_k, fec_n, 1 /* keep_fixed_k=1 */,
                                       cap->expected_slices[b], slen,
                                       subblocks, FALCON_FEC_MAX_N);
        assert(n_sb == (int)fec_n);

        /* Pack up to 4 sub-blocks (1024B) per 802.11 packet, simulating realistic channel */
        size_t clean_whole_pkts_subblocks = 0;
        for (int s = 0; s < n_sb; s += 4) {
            int cnt = (n_sb - s >= 4) ? 4 : (n_sb - s);
            uint8_t pkt[4 * FALCON_SUBBLOCK_SIZE];
            size_t pkt_len = (size_t)cnt * FALCON_SUBBLOCK_SIZE;
            memcpy(pkt, subblocks + (size_t)s * FALCON_SUBBLOCK_SIZE, pkt_len);
            total_pkts++;

            uint32_t r = rng_next() % 100u;
            if (r < 6u) {
                /* 6% whole packet drop */
                dropped_pkts++;
                continue;
            } else if (r < 36u) {
                /* 30% packets receive localized 1-3 byte bit corruption (DEVOURER_RX_KEEP_CORRUPTED) */
                corrupted_pkts++;
                uint8_t victim_sb = (uint8_t)(rng_next() % (uint32_t)cnt);
                size_t base = (size_t)victim_sb * FALCON_SUBBLOCK_SIZE;
                uint32_t flip_cnt = 1u + (rng_next() % 3u);
                for (uint32_t f = 0; f < flip_cnt; f++) {
                    size_t pos;
                    if (f == 0 && (b % 3u == 0)) {
                        /* Explicitly corrupt magic or valid_len to test desync resistance */
                        pos = base + ((rng_next() & 1u) ? 0u : 11u);
                    } else {
                        pos = base + (rng_next() % FALCON_SUBBLOCK_SIZE);
                    }
                    pkt[pos] ^= (uint8_t)(1u + (rng_next() % 254u));
                }
                size_t got = falcon_rx_feed_packet(rx, pkt, pkt_len);
                salvaged_from_corrupted += got;
            } else {
                clean_whole_pkts_subblocks += (size_t)cnt;
                (void)falcon_rx_feed_packet(rx, pkt, pkt_len);
            }
        }
        if (clean_whole_pkts_subblocks >= fec_k) {
            whole_pkt_baseline_recoverable++;
        }
    }

    assert(cap->reconstructed_mismatch == 0);
    assert(cap->reconstructed_ok >= whole_pkt_baseline_recoverable);
    assert(salvaged_from_corrupted > 0);

    printf("[PASS] SBI+FEC(%u,%u) sim: slices=%u reconstructed=%zu/%u "
           "(no-SBI baseline=%zu/%u) | pkts=%zu dropped=%zu corrupted=%zu salvaged_subblocks=%zu\n",
           fec_k, fec_n, num_slices, cap->reconstructed_ok, num_slices,
           whole_pkt_baseline_recoverable, num_slices,
           total_pkts, dropped_pkts, corrupted_pkts, salvaged_from_corrupted);

    free(rx);
    free(cap);
}

static void bench_fec_latency(uint8_t fec_k, uint8_t fec_n)
{
    const int iters = 10000;
    falcon_rs_t rs;
    assert(falcon_rs_init(&rs, fec_k, fec_n) == 0);

    uint8_t subblocks[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
    uint8_t payload[FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE];
    uint8_t out_shards[FALCON_FEC_MAX_K][FALCON_PAYLOAD_SIZE];
    uint8_t *out_ptrs[FALCON_FEC_MAX_K];

    for (size_t i = 0; i < (size_t)fec_k * FALCON_PAYLOAD_SIZE; i++) {
        payload[i] = (uint8_t)(i * 31u + 7u);
    }
    for (uint8_t j = 0; j < fec_k; j++) {
        out_ptrs[j] = out_shards[j];
    }

    uint64_t enc_ns = 0;
    uint64_t dec_ns = 0;
    uint8_t parity_lost = (uint8_t)(fec_n - fec_k);
    if (parity_lost > fec_k) {
        parity_lost = fec_k;
    }

    for (int it = 0; it < iters; it++) {
        uint64_t t0 = now_ns();
        int n_sb = falcon_block_encode((uint32_t)it, FALCON_STREAM_VIDEO,
                                       FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                       fec_k, fec_n, 1,
                                       payload, (size_t)fec_k * FALCON_PAYLOAD_SIZE,
                                       subblocks, FALCON_FEC_MAX_N);
        uint64_t t1 = now_ns();
        enc_ns += (t1 - t0);
        assert(n_sb == (int)fec_n);

        /* Worst-case decode: lose the first `parity_lost` data shards, replace with parity */
        const uint8_t *rx[FALCON_FEC_MAX_K];
        uint8_t idx[FALCON_FEC_MAX_K];
        falcon_sbi_hdr_t hdr;
        uint8_t pos = 0;
        for (uint8_t s = parity_lost; s < fec_k; s++) {
            const uint8_t *pay = NULL;
            assert(falcon_sbi_validate_subblock(subblocks + (size_t)s * FALCON_SUBBLOCK_SIZE,
                                                &hdr, &pay) == 0);
            rx[pos] = pay;
            idx[pos] = hdr.sub_idx;
            pos++;
        }
        for (uint8_t s = fec_k; s < fec_k + parity_lost; s++) {
            const uint8_t *pay = NULL;
            assert(falcon_sbi_validate_subblock(subblocks + (size_t)s * FALCON_SUBBLOCK_SIZE,
                                                &hdr, &pay) == 0);
            rx[pos] = pay;
            idx[pos] = hdr.sub_idx;
            pos++;
        }

        uint64_t t2 = now_ns();
        assert(falcon_rs_decode(&rs, rx, idx, out_ptrs, FALCON_PAYLOAD_SIZE) == 0);
        uint64_t t3 = now_ns();
        dec_ns += (t3 - t2);
        /* Functional RS FEC correctness always runs, including sanitizer builds. */
        for (uint8_t j = 0; j < fec_k; j++) {
            assert(memcmp(out_shards[j],
                          payload + (size_t)j * FALCON_PAYLOAD_SIZE,
                          FALCON_PAYLOAD_SIZE) == 0);
        }
    }

    double avg_enc_us = (double)enc_ns / (double)iters / 1000.0;
    double avg_dec_us = (double)dec_ns / (double)iters / 1000.0;
    double total_us = avg_enc_us + avg_dec_us;
    printf("[BENCH] RS(%u,%u) %d blocks: encode=%.2f us, worst-case decode=%.2f us, total=%.2f us/block\n",
           fec_k, fec_n, iters, avg_enc_us, avg_dec_us, total_us);
    if (bench_timing_assert_enabled()) {
        assert(total_us < 1000.0);
    } else {
        printf("[INFO] RS(%u,%u) timing assertion relaxed (sanitizer or FALCON_SKIP_BENCH_ASSERT)\n",
               fec_k, fec_n);
    }
}

/* ---- multi-threaded RS encode/decode stress (also races first GF table init) ---- */
typedef struct {
    int tid;
    int failures;
} mt_arg_t;

static void *rs_stress_thread(void *p)
{
    mt_arg_t *arg = (mt_arg_t *)p;
    static const uint8_t ks[] = {8, 8, 4, 12, 16};
    static const uint8_t ns[] = {10, 12, 6, 24, 32};
    uint32_t rng = 0xC0FFEE11u ^ (uint32_t)(arg->tid * 2654435761u);

    for (int it = 0; it < 240; it++) {
        size_t idx = (size_t)((it + arg->tid) % 5u);
        uint8_t k = ks[idx];
        uint8_t n = ns[idx];
        uint8_t data[FALCON_FEC_MAX_K][FALCON_PAYLOAD_SIZE];
        uint8_t parity[FALCON_FEC_MAX_N][FALCON_PAYLOAD_SIZE];
        uint8_t out[FALCON_FEC_MAX_K][FALCON_PAYLOAD_SIZE];
        const uint8_t *dptrs[FALCON_FEC_MAX_K];
        uint8_t *pptrs[FALCON_FEC_MAX_N];
        const uint8_t *rx[FALCON_FEC_MAX_K];
        uint8_t ridx[FALCON_FEC_MAX_K];
        uint8_t *optrs[FALCON_FEC_MAX_K];
        falcon_rs_t rs;

        if (falcon_rs_init(&rs, k, n) != 0) { arg->failures++; continue; }
        for (uint8_t i = 0; i < k; i++) {
            for (size_t j = 0; j < FALCON_PAYLOAD_SIZE; j++) {
                rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
                data[i][j] = (uint8_t)rng;
            }
            dptrs[i] = data[i];
        }
        for (uint8_t i = 0; i < (uint8_t)(n - k); i++) pptrs[i] = parity[i];
        if (falcon_rs_encode(&rs, dptrs, pptrs, FALCON_PAYLOAD_SIZE) != 0) {
            arg->failures++;
            continue;
        }
        /* Drop first min(2, n-k) data shards and replace with parity */
        uint8_t drops = (uint8_t)(((int)n - (int)k) < 2 ? ((int)n - (int)k) : 2);
        uint8_t ri = 0;
        for (uint8_t s = drops; s < k; s++) { rx[ri] = data[s]; ridx[ri++] = s; }
        for (uint8_t s = 0; s < drops; s++) {
            rx[ri] = parity[s];
            ridx[ri++] = (uint8_t)(k + s);
        }
        for (uint8_t j = 0; j < k; j++) optrs[j] = out[j];
        if (falcon_rs_decode(&rs, rx, ridx, optrs, FALCON_PAYLOAD_SIZE) != 0) {
            arg->failures++;
            continue;
        }
        for (uint8_t j = 0; j < k; j++) {
            if (memcmp(out[j], data[j], FALCON_PAYLOAD_SIZE) != 0) {
                arg->failures++;
                break;
            }
        }
    }
    return NULL;
}

static void test_mt_rs_stress(void)
{
    enum { kThreads = 8 };
    pthread_t th[kThreads];
    mt_arg_t args[kThreads];
    for (int i = 0; i < kThreads; i++) {
        args[i].tid = i;
        args[i].failures = 0;
        assert(pthread_create(&th[i], NULL, rs_stress_thread, &args[i]) == 0);
    }
    int total_fail = 0;
    for (int i = 0; i < kThreads; i++) {
        assert(pthread_join(th[i], NULL) == 0);
        total_fail += args[i].failures;
    }
    if (total_fail != 0) {
        fprintf(stderr, "FAIL: MT RS stress failures=%d\n", total_fail);
        exit(1);
    }
    printf("[PASS] MT RS encode/decode stress: %d threads x 240 blocks, 0 errors\n", kThreads);
}

typedef struct {
    uint32_t expected_ids[64];
    uint8_t expected_data[64][FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE];
    size_t expected_lens[64];
    uint8_t expected_flags[64];
    size_t video_ok;
    size_t video_mismatch;
    uint8_t msp_data[64][FALCON_PAYLOAD_SIZE];
    size_t msp_lens[64];
    size_t msp_ok;
    size_t msp_mismatch;
    uint64_t out_hash;
} flc_verify_t;

static uint64_t fnv1a(uint64_t h, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void flc_on_verify_block(uint32_t block_id, uint8_t stream_id, uint8_t flags,
                                const uint8_t *data, size_t len, void *user)
{
    flc_verify_t *v = (flc_verify_t *)user;
    const uint64_t h = fnv1a(1469598103934665603ULL, data ? data : (const uint8_t *)"", len);
    v->out_hash ^= h ^ ((uint64_t)block_id << 32) ^ stream_id;
    if (stream_id == FALCON_STREAM_VIDEO) {
        if (block_id < 64u && block_id == v->expected_ids[block_id] &&
            len == v->expected_lens[block_id] && flags == v->expected_flags[block_id] &&
            memcmp(data, v->expected_data[block_id], len) == 0) {
            v->video_ok++;
        } else {
            v->video_mismatch++;
        }
    } else if (stream_id == FALCON_STREAM_MSP) {
        if (v->msp_ok + v->msp_mismatch < 64u &&
            len == v->msp_lens[v->msp_ok + v->msp_mismatch] &&
            memcmp(data, v->msp_data[v->msp_ok + v->msp_mismatch], len) == 0) {
            v->msp_ok++;
        } else {
            v->msp_mismatch++;
        }
    }
}

typedef struct {
    const uint8_t *data;
    size_t len;
} flc_buf_t;

typedef struct {
    falcon_rx_ctx_t *rx;
    falcon_rx_ctx_t *rx_msp;
    flc_verify_t *verify;
    uint32_t rng;
    uint8_t loss_pct;
    uint8_t blocks;
    uint8_t k;
    uint8_t n;
    uint16_t drop_mask[64];
    uint64_t total_subblocks;
    uint64_t dropped_subblocks;
    size_t msp_seen;
} flc_loss_replay_t;

static int popcount16(uint16_t v)
{
    int c = 0;
    while (v) { c += (int)(v & 1u); v >>= 1; }
    return c;
}

static void flc_loss_record_cb(const uint8_t *payload, size_t len, uint32_t ts, void *user)
{
    (void)ts;
    flc_loss_replay_t *r = (flc_loss_replay_t *)user;
    if (len == 0 || len > 5u * FALCON_SUBBLOCK_SIZE || (len % FALCON_SUBBLOCK_SIZE) != 0) {
        return;
    }
    uint8_t copy[5u * FALCON_SUBBLOCK_SIZE];
    memcpy(copy, payload, len);
    const size_t n_sb = len / FALCON_SUBBLOCK_SIZE;
    for (size_t i = 0; i < n_sb; i++) {
        uint8_t *sb = copy + i * FALCON_SUBBLOCK_SIZE;
        falcon_sbi_hdr_t hdr;
        const uint8_t *pay = NULL;
        if (falcon_sbi_validate_subblock(sb, &hdr, &pay) != 0) continue;
        r->total_subblocks++;
        if (hdr.stream_id == FALCON_STREAM_VIDEO && hdr.block_id < r->blocks) {
            const uint16_t bit = (uint16_t)(1u << hdr.sub_idx);
            if (r->drop_mask[hdr.block_id] & bit) {
                /* Simulate SDR sub-block corruption: CRC16 now fails, RS must salvage */
                sb[FALCON_HDR_SIZE + 17u] ^= 0xA5u;
                r->dropped_subblocks++;
            }
        } else if (hdr.stream_id == FALCON_STREAM_MSP && i == 0 && r->loss_pct >= 10u) {
            /* Damage one of the two MSP RS(1,2) shards -> must be salvaged */
            sb[FALCON_HDR_SIZE + 5u] ^= 0x5Au;
            r->dropped_subblocks++;
        }
    }
    const uint8_t stream_id = copy[3];
    (void)falcon_rx_feed_raw_payload(stream_id == FALCON_STREAM_MSP ? r->rx_msp : r->rx,
                                     copy, len);
}

static void test_flc_capture_replay(void)
{
    enum { kBlocks = 64, kK = 8, kN = 10, kMaxMsp = 16 };
    const char *path_a = "/tmp/falcon_golden_test_a.flc";
    const char *path_b = "/tmp/falcon_golden_test_b.flc";

    static uint8_t payloads[kBlocks][kK * FALCON_PAYLOAD_SIZE];
    static size_t payload_lens[kBlocks];
    static uint8_t flags_arr[kBlocks];
    static uint8_t msp_frames[kMaxMsp][FALCON_PAYLOAD_SIZE];
    static size_t msp_lens[kMaxMsp];
    size_t msp_count = 0;

    /* Build deterministic H.265 Annex-B NAL slices + stream-2 MSP DisplayPort frames */
    for (uint32_t b = 0; b < kBlocks; b++) {
        size_t len = 1700u + (rng_next() % 230u); /* 7 full shards + partial 8th -> 8/10 */
        payloads[b][0] = 0x00; payloads[b][1] = 0x00;
        payloads[b][2] = 0x00; payloads[b][3] = 0x01;
        payloads[b][4] = (b % 20u == 0) ? 0x26 : 0x02; /* IDR_W_RADL or TRAIL_R */
        payloads[b][5] = 0x01;
        for (size_t i = 6; i < len; i++) {
            payloads[b][i] = (uint8_t)(rng_next() & 0xFFu);
        }
        payload_lens[b] = len;
        flags_arr[b] = (uint8_t)(FALCON_FLAG_SOF | FALCON_FLAG_EOF |
                                 ((b % 20u == 0) ? FALCON_FLAG_IDR : 0u));
    }
    for (uint32_t m = 0; m < kMaxMsp; m++) {
        size_t len = 9u + (m % 12u);
        msp_frames[m][0] = 0x03u; /* MSP_DP draw string subcmd */
        msp_frames[m][1] = (uint8_t)(m % 20u);
        msp_frames[m][2] = (uint8_t)(m % 53u);
        msp_frames[m][3] = 0x00u;
        for (size_t i = 4; i < len; i++) {
            msp_frames[m][i] = (uint8_t)('A' + ((m + i) % 26u));
        }
        msp_lens[m] = len;
        msp_count++;
    }

    /* Capture to .flc twice using 5-subblock air packets (g3_sdr packing) */
    for (int pass = 0; pass < 2; pass++) {
        const char *path = pass == 0 ? path_a : path_b;
        falcon_flc_writer_t *w = falcon_flc_writer_open(path);
        assert(w != NULL);
        uint8_t subblocks[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
        for (uint32_t b = 0; b < kBlocks; b++) {
            int n_sb = falcon_block_encode(b, FALCON_STREAM_VIDEO, flags_arr[b],
                                           kK, kN, 1, payloads[b], payload_lens[b],
                                           subblocks, FALCON_FEC_MAX_N);
            assert(n_sb == kN);
            for (int s = 0; s < n_sb; s += 5) {
                int cnt = (n_sb - s >= 5) ? 5 : (n_sb - s);
                assert(falcon_flc_writer_append(w, subblocks + (size_t)s * FALCON_SUBBLOCK_SIZE,
                                                (size_t)cnt * FALCON_SUBBLOCK_SIZE,
                                                b * 8u + (uint32_t)(s / 5)) == 0);
            }
            if ((b % 4u) == 3u && msp_count > 0) {
                size_t mi = (b / 4u) % msp_count;
                int m_sb = falcon_block_encode(1000u + b, FALCON_STREAM_MSP,
                                               FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                               1u, 2u, 0, msp_frames[mi], msp_lens[mi],
                                               subblocks, 2u);
                assert(m_sb == 2);
                assert(falcon_flc_writer_append(w, subblocks, 2u * FALCON_SUBBLOCK_SIZE, b) == 0);
            }
        }
        assert(falcon_flc_writer_close(w) == 0);
    }

    /* Binary determinism: both captures are byte-identical */
    FILE *fa = fopen(path_a, "rb");
    FILE *fb = fopen(path_b, "rb");
    assert(fa && fb);
    int ca, cb;
    size_t total_bytes = 0;
    do {
        ca = fgetc(fa);
        cb = fgetc(fb);
        assert(ca == cb);
        if (ca != EOF) total_bytes++;
    } while (ca != EOF);
    fclose(fa);
    fclose(fb);
    assert(total_bytes > 20000u);

    static flc_verify_t verify;
    memset(&verify, 0, sizeof(verify));
    for (uint32_t b = 0; b < kBlocks; b++) {
        verify.expected_ids[b] = b;
        memcpy(verify.expected_data[b], payloads[b], payload_lens[b]);
        verify.expected_lens[b] = payload_lens[b];
        verify.expected_flags[b] = flags_arr[b];
    }
    size_t expected_msp = 0;
    for (uint32_t b = 0; b < kBlocks; b++) {
        if ((b % 4u) == 3u) {
            size_t mi = (b / 4u) % msp_count;
            memcpy(verify.msp_data[expected_msp], msp_frames[mi], msp_lens[mi]);
            verify.msp_lens[expected_msp] = msp_lens[mi];
            expected_msp++;
        }
    }

    const uint8_t losses[3] = {5u, 10u, 15u};
    for (int li = 0; li < 3; li++) {
        uint64_t prev_hash = 0;
        for (int run = 0; run < 2; run++) {
            memset(&verify.video_ok, 0, sizeof(verify.video_ok));
            memset(&verify.video_mismatch, 0, sizeof(verify.video_mismatch));
            memset(&verify.msp_ok, 0, sizeof(verify.msp_ok));
            memset(&verify.msp_mismatch, 0, sizeof(verify.msp_mismatch));
            verify.out_hash = 0;

            falcon_rx_ctx_t *rx = calloc(1, sizeof(*rx));
            falcon_rx_ctx_t *rx_msp = calloc(1, sizeof(*rx_msp));
            assert(rx != NULL && rx_msp != NULL);
            falcon_rx_init(rx, flc_on_verify_block, &verify);
            falcon_rx_init(rx_msp, flc_on_verify_block, &verify);

            flc_loss_replay_t lr;
            memset(&lr, 0, sizeof(lr));
            lr.rx = rx;
            lr.rx_msp = rx_msp;
            lr.verify = &verify;
            lr.rng = 0x51A7u + (uint32_t)li * 97u + (uint32_t)run;
            lr.loss_pct = losses[li];
            lr.blocks = kBlocks;
            lr.k = kK;
            lr.n = kN;

            /* Deterministic sub-block loss schedule with max 2 erasures per block
             * so RS(8,10) must recover 100% at 5%, 10%, and 15% loss. */
            double acc = 0.0;
            size_t planned = 0;
            for (uint32_t b = 0; b < kBlocks; b++) {
                acc += (double)kN * (double)lr.loss_pct / 100.0;
                int drops = (int)acc;
                if (drops > 2) drops = 2;
                acc -= (double)drops;
                uint16_t mask = 0;
                while (popcount16(mask) < drops) {
                    uint8_t shard = (uint8_t)(rng_next() % kN);
                    mask |= (uint16_t)(1u << shard);
                }
                lr.drop_mask[b] = mask;
                planned += (size_t)popcount16(mask);
            }
            (void)planned;

            long nrec = falcon_flc_replay_file(path_a, flc_loss_record_cb, &lr);
            assert(nrec > 0);
            assert(verify.video_mismatch == 0);
            assert(verify.video_ok == kBlocks);
            assert(verify.msp_mismatch == 0);
            assert(verify.msp_ok == expected_msp);
            assert(rx->blocks_completed == kBlocks);
            const double real_loss_pct = lr.total_subblocks
                ? (100.0 * (double)lr.dropped_subblocks / (double)lr.total_subblocks) : 0.0;
            assert(real_loss_pct >= (double)losses[li] - 1.0);
            if (run == 0) {
                prev_hash = verify.out_hash;
                printf("[PASS] .flc replay @ %u%% sub-block loss: records=%ld video=%zu/%d msp=%zu/%zu dropped=%llu/%llu (%.1f%%) fec_rec=%llu\n",
                       (unsigned)losses[li], nrec, verify.video_ok, kBlocks,
                       verify.msp_ok, expected_msp,
                       (unsigned long long)lr.dropped_subblocks,
                       (unsigned long long)lr.total_subblocks, real_loss_pct,
                       (unsigned long long)rx->blocks_fec_recovered);
            } else {
                assert(verify.out_hash == prev_hash);
            }
            free(rx);
            free(rx_msp);
        }
    }
    remove(path_a);
    remove(path_b);
    printf("[PASS] .flc capture/replay deterministic H.265 + MSP golden test (%zu bytes)\n", total_bytes);
}

static void test_rs_5erasure_and_partial(uint8_t k, uint8_t n)
{
    assert(n > k && (uint8_t)(n - k) >= 5u);
    falcon_rs_t rs;
    assert(falcon_rs_init(&rs, k, n) == 0);

    uint8_t *payload = calloc(1, (size_t)k * FALCON_PAYLOAD_SIZE);
    uint8_t *subblocks = calloc(1, (size_t)n * FALCON_SUBBLOCK_SIZE);
    assert(payload != NULL && subblocks != NULL);

    /* Partial last shard exercises last_valid_len carried in parity headers. */
    size_t len = (size_t)(k - 1u) * FALCON_PAYLOAD_SIZE + 137u;
    for (size_t i = 0; i < len; i++) {
        payload[i] = (uint8_t)(rng_next() & 0xFFu);
    }

    int n_sb = falcon_block_encode(777u, FALCON_STREAM_VIDEO,
                                   FALCON_FLAG_SOF | FALCON_FLAG_EOF | FALCON_FLAG_IDR,
                                   k, n, 1, payload, len, subblocks, FALCON_FEC_MAX_N);
    assert(n_sb == (int)n);

    /* Drop 5 consecutive shards including k-1 (simulating one lost 5-SB Wi-Fi packet). */
    const uint8_t drop_starts[3] = {0u, (uint8_t)(k - 3u), (uint8_t)(k - 5u)};
    for (int d = 0; d < 3; d++) {
        uint8_t start = drop_starts[d];
        falcon_rx_ctx_t *rx = calloc(1, sizeof(*rx));
        assert(rx != NULL);
        flc_verify_t *v = calloc(1, sizeof(*v));
        assert(v != NULL);
        uint8_t *got_buf = calloc(1, (size_t)k * FALCON_PAYLOAD_SIZE);
        assert(got_buf != NULL);
        falcon_rx_init(rx, NULL, NULL);
        for (uint8_t s = 0; s < n; s++) {
            if (s >= start && s < (uint8_t)(start + 5u)) {
                continue;
            }
            assert(falcon_rx_feed_packet(rx, subblocks + (size_t)s * FALCON_SUBBLOCK_SIZE,
                                         FALCON_SUBBLOCK_SIZE) == 1);
        }
        assert(rx->blocks_completed == 1u);
        assert(rx->blocks_fec_recovered == 1u);
        memcpy(got_buf, rx->out_buf, len);
        assert(memcmp(got_buf, payload, len) == 0);
        free(got_buf);
        free(v);
        free(rx);
    }

    free(subblocks);
    free(payload);
    printf("[PASS] RS(%u,%u) 5-consecutive-shard erasure + partial last shard (len=%zu)\n",
           k, n, len);
}

int main(void)
{
    test_crc16();
    test_mt_rs_stress();
    test_rs_exhaustive(8, 10);
    test_rs_exhaustive(8, 12);
    test_rs_exhaustive(4, 6);
    test_rs_exhaustive(1, 3);
    test_rs_exhaustive(48, 53);
    test_rs_exhaustive(56, 64);
    test_rs_5erasure_and_partial(48, 53);
    test_rs_5erasure_and_partial(48, 58);
    test_rs_5erasure_and_partial(56, 64);
    test_telemetry_roundtrip();
    test_msp_stream_fec();
    test_sbi_and_fec_simulation(8, 10);
    test_sbi_and_fec_simulation(8, 12);
    test_flc_capture_replay();
    bench_fec_latency(8, 10);
    bench_fec_latency(8, 12);
    bench_fec_latency(48, 53);
    bench_fec_latency(48, 58);
    printf("ALL falcon-link TESTS PASSED\n");
    return 0;
}
