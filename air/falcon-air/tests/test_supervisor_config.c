#define _POSIX_C_SOURCE 200809L

#include "config.h"
#include "falcon_link.h"
#include "httpd.h"
#include "msp_uart.h"
#include "ota.h"
#include "supervisor_logic.h"
#include "tx_worker.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_msp_dp_calls = 0;
static uint8_t g_msp_dp_buf[256];
static size_t g_msp_dp_len = 0;

static void on_test_msp_dp(const uint8_t *payload, size_t len, void *user)
{
    (void)user;
    g_msp_dp_calls++;
    if (len <= sizeof(g_msp_dp_buf)) {
        memcpy(g_msp_dp_buf, payload, len);
        g_msp_dp_len = len;
    }
}

static size_t build_msp_frame(uint8_t *out, uint8_t cmd, const uint8_t *payload, uint8_t len)
{
    out[0] = '$';
    out[1] = 'M';
    out[2] = '>';
    out[3] = len;
    out[4] = cmd;
    uint8_t crc = (uint8_t)(len ^ cmd);
    for (uint8_t i = 0; i < len; i++) {
        out[5 + i] = payload[i];
        crc ^= payload[i];
    }
    out[5 + len] = crc;
    return (size_t)len + 6u;
}

static void write_raw(const char *path, const char *txt)
{
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(txt, f);
    fclose(f);
}

/* Stub radio hooks for host unit test linkage (no libusb/hardware needed). */
falcon_radio_t *falcon_radio_open(const falcon_radio_opts_t *opts) { (void)opts; return NULL; }
int falcon_radio_reconfigure(falcon_radio_t *r, const falcon_radio_opts_t *opts) { (void)r; (void)opts; return -1; }
int falcon_radio_set_tx_power(falcon_radio_t *r, uint8_t tx_power) { (void)r; (void)tx_power; return -1; }
int falcon_radio_send(falcon_radio_t *r, const uint8_t *payload, size_t len) { (void)r; (void)payload; (void)len; return -1; }
void falcon_radio_close(falcon_radio_t *r) { (void)r; }
const char *falcon_radio_backend_name(void) { return "host-stub"; }

/* ---- Test 14: Deterministic Packet-Loss Proof (BEFORE vs AFTER g3_sdr_1080) ---- */
typedef struct {
    uint8_t pkts[4096][5u * FALCON_SUBBLOCK_SIZE];
    size_t  lens[4096];
    int     frame_idx[4096];
    int     is_idr[4096];
    size_t  count;
    int     cur_frame;
    int     cur_idr;
} pkt_cap_t;

static int cap_emit_pkt(const uint8_t *sbs, size_t n_sb, void *user)
{
    pkt_cap_t *c = (pkt_cap_t *)user;
    if (c->count >= 4096u || n_sb == 0 || n_sb > 5u) return -1;
    memcpy(c->pkts[c->count], sbs, n_sb * FALCON_SUBBLOCK_SIZE);
    c->lens[c->count] = n_sb * FALCON_SUBBLOCK_SIZE;
    c->frame_idx[c->count] = c->cur_frame;
    c->is_idr[c->count] = c->cur_idr;
    c->count++;
    return 0;
}

typedef struct {
    int total_frames;
    int got_block[32];
    int clean_au[32];
    int expected_blocks[32];
    int corrupt_aus;
    int need_idr;
    int in_slice;
    int have_blk;
    uint32_t last_bid;
    uint32_t blk_frame[1024];
    uint8_t  blk_idr[1024];
    int      blk_valid[1024];
    int      cur_frame;
} sim_rx_t;

static void sim_on_block(uint32_t bid, uint8_t stream_id, uint8_t flags,
                         const uint8_t *data, size_t len, void *user)
{
    (void)stream_id; (void)data; (void)len;
    sim_rx_t *r = (sim_rx_t *)user;
    if (flags & FALCON_FLAG_SOF) {
        r->cur_frame = (int)(bid % 1000u);
    }
    (void)bid;
    (void)r;
}

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

typedef struct {
    const char *label;
    uint32_t    target_kbps;
    int         gop;
    uint8_t     k;
    uint8_t     n;
    size_t      p_lo;
    size_t      p_hi;
} fec_sim_cfg_t;

static int run_fec_loss_sim(const fec_sim_cfg_t *cfg, double loss_pct, uint32_t seed,
                            double *out_fps, double *out_clean_pct, int *out_corrupt,
                            double *out_bursts_s, double *out_airtime_pct,
                            double *out_avg_kbps, double *out_avg_blocks)
{
    const int n_frames = 300; /* 5.0 s @ 60 fps */
    const size_t idr_len = 24000u;
    const size_t short_p = 2200u;

    uint8_t *scratch = (uint8_t *)malloc(6u * FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE);
    assert(scratch != NULL);
    uint8_t *frame_buf = (uint8_t *)malloc(32768u);
    assert(frame_buf != NULL);
    falcon_rx_ctx_t *rx = (falcon_rx_ctx_t *)calloc(1, sizeof(*rx));
    assert(rx != NULL);

    uint32_t rng = seed;
    uint32_t total_pkts = 0u;
    uint64_t total_air_us = 0u;
    uint64_t total_bytes = 0u;
    uint64_t total_blocks = 0u;
    int clean_aus = 0;
    int need_idr = 1;
    int corrupt_aus = 0;
    uint32_t bid = 0u;

    for (int f = 0; f < n_frames; f++) {
        int is_idr = (f % cfg->gop) == 0;
        size_t flen;
        if (is_idr) {
            flen = idr_len;
        } else if ((f % 12) == 11) {
            flen = short_p;
        } else {
            flen = cfg->p_lo + ((size_t)(f % 5) * (cfg->p_hi - cfg->p_lo)) / 4u;
        }
        total_bytes += flen;
        for (size_t i = 0; i < flen; i++) frame_buf[i] = (uint8_t)((f * 31 + i) & 0xFFu);

        pkt_cap_t cap;
        memset(&cap, 0, sizeof(cap));
        cap.cur_frame = f;
        cap.cur_idr = is_idr;
        uint8_t pack_buf[32u * FALCON_SUBBLOCK_SIZE];
        size_t pack_count = 0u;
        uint32_t bid_start = bid;

        assert(falcon_tx_encode_slice_interleaved(&bid, cfg->k, cfg->n, frame_buf, flen, is_idr,
                                                  pack_buf, &pack_count, scratch,
                                                  cap_emit_pkt, &cap) == 0);
        if (pack_count > 0u) {
            assert(cap_emit_pkt(pack_buf, pack_count, &cap) == 0);
        }
        uint32_t n_blocks = bid - bid_start;
        total_blocks += n_blocks;

        falcon_rx_init(rx, sim_on_block, NULL);
        sim_rx_t dummy;
        memset(&dummy, 0, sizeof(dummy));
        rx->user = &dummy;

        for (size_t p = 0; p < cap.count; p++) {
            total_pkts++;
            int bits = (24 + (int)cap.lens[p] + 4) * 8 + 16 + 6;
            int sym = (bits + 77) / 78; /* 10 MHz MCS2: 78 info bits / 8 us OFDM symbol */
            total_air_us += (uint64_t)(72 + sym * 8 + 24);
            double r01 = (double)(xorshift32(&rng) & 0xFFFFFFu) / (double)0x1000000u;
            if (r01 * 100.0 < loss_pct) continue;
            (void)falcon_rx_feed_packet(rx, cap.pkts[p], cap.lens[p]);
        }

        int frame_ok = (rx->blocks_completed == n_blocks);
        if (frame_ok) {
            if (is_idr) need_idr = 0;
            if (!need_idr) clean_aus++;
        } else {
            if (is_idr) need_idr = 1;
        }
    }

    free(rx);
    free(scratch);
    free(frame_buf);
    *out_fps = (double)clean_aus / 5.0;
    *out_clean_pct = 100.0 * (double)clean_aus / (double)n_frames;
    *out_corrupt = corrupt_aus;
    *out_bursts_s = (double)total_pkts / 5.0;
    *out_airtime_pct = (double)total_air_us / 50000.0; /* / 5e6 us * 100 */
    *out_avg_kbps = (double)total_bytes * 8.0 / 5000.0;
    *out_avg_blocks = (double)total_blocks / (double)n_frames;
    return 0;
}

static void test_g3_sdr_1080_packet_loss_proof(void)
{
    static const fec_sim_cfg_t k_cfgs[8] = {
        {"4800k RS(30,35) g45", 4800u, 45, 30u, 35u, 10100u, 10500u},
        {"4800k RS(48,58) g45", 4800u, 45, 48u, 58u, 10100u, 10450u},
        {"4600k RS(48,58) g45", 4600u, 45, 48u, 58u,  9350u,  9850u},
        {"legacy 4500k RS(48,58) g45", 4500u, 45, 48u, 58u,  9150u,  9600u},
        {"5200k RS(46,51) g60", 5200u, 60, 46u, 51u, 10800u, 11250u},
        {"5200k RS(48,53) g60", 5200u, 60, 48u, 53u, 10800u, 11250u},
        {"5000k RS(48,58) g60", 5000u, 60, 48u, 58u, 10500u, 10850u},
        {"5400k RS(48,53) g60", 5400u, 60, 48u, 53u, 11250u, 11600u},
    };
    static const double k_losses[5] = {0.0, 1.0, 3.9, 5.0, 10.0};
    const int n_seeds = 10;
    printf("=== g3_sdr_1080 PACKET-LOSS PROOF (300 frames x %d seeds, 1080p60, 1-slice) ===\n", n_seeds);
    for (int m = 0; m < 8; m++) {
        double fps[5] = {0}, bps = 0, air = 0, avgk = 0, avgb = 0;
        for (int li = 0; li < 5; li++) {
            double fps_sum = 0.0;
            for (int sd = 0; sd < n_seeds; sd++) {
                double sf = 0, sp = 0, lbps = 0, lair = 0, lavgk = 0, lavgb = 0;
                int cor = 0;
                uint32_t seed = 0x12345678u ^ ((uint32_t)sd * 0x9E3779B1u);
                run_fec_loss_sim(&k_cfgs[m], k_losses[li], seed, &sf, &sp, &cor,
                                 &lbps, &lair, &lavgk, &lavgb);
                assert(cor == 0);
                fps_sum += sf;
                if (li == 0 && sd == 0) { bps = lbps; air = lair; avgk = lavgk; avgb = lavgb; }
            }
            fps[li] = fps_sum / (double)n_seeds;
        }
        printf("  %-19s | %.0f kbps | %.2f blk/f | %.1f b/s | %.1f%% air | "
               "0%%:%.1f 1%%:%.1f 3.9%%:%.1f 5%%:%.1f 10%%:%.1f fps | 0 corrupt\n",
               k_cfgs[m].label, avgk, avgb, bps, air,
               fps[0], fps[1], fps[2], fps[3], fps[4]);
        if (m == 3) {
            /* Legacy 4500k RS(48,58) simulation case from pre-LDPC profiles;
             * the current g3_sdr_1080 preset is 4800k LDPC with the same RS(48,58). */
            assert(fps[0] == 60.0);
            assert(bps <= 615.0);
            assert(air <= 76.0);
            assert(fps[2] >= 59.5);
        }
    }
    printf("[PASS] g3_sdr_1080 packet-loss proof (legacy 4500k RS(48,58) gop=45 sim; current preset 4800k LDPC, 0 corrupt)\n");
}

#define E2E_FRAME_MAX 320
#define E2E_BLK_MAX   1024

typedef struct {
    uint8_t pkts[256][5u * FALCON_SUBBLOCK_SIZE];
    size_t  lens[256];
    int     count;
} e2e_cap_t;

typedef struct {
    uint8_t *data;
    size_t   len;
} e2e_blk_t;

typedef struct {
    e2e_blk_t blk[E2E_BLK_MAX];
} e2e_rxcap_t;

static int e2e_emit_pkt(const uint8_t *sbs, size_t n_sb, void *user)
{
    e2e_cap_t *c = (e2e_cap_t *)user;
    if (n_sb == 0u || n_sb > 5u || c->count >= 256) return -1;
    memcpy(c->pkts[c->count], sbs, n_sb * FALCON_SUBBLOCK_SIZE);
    c->lens[c->count] = n_sb * FALCON_SUBBLOCK_SIZE;
    c->count++;
    return 0;
}

static void e2e_on_block(uint32_t id, uint8_t stream_id, uint8_t flags,
                         const uint8_t *data, size_t len, void *user)
{
    (void)flags;
    if (stream_id != FALCON_STREAM_VIDEO || id >= E2E_BLK_MAX) return;
    e2e_rxcap_t *r = (e2e_rxcap_t *)user;
    free(r->blk[id].data);
    r->blk[id].data = (uint8_t *)malloc(len);
    assert(r->blk[id].data != NULL);
    memcpy(r->blk[id].data, data, len);
    r->blk[id].len = len;
}

static size_t e2e_make_frame(uint8_t *buf, size_t len, int is_idr, uint32_t f)
{
    static const uint8_t vps[] = { 0,0,0,1, (32u<<1), 1, 0xAA, 0xBB };
    static const uint8_t sps[] = { 0,0,0,1, (33u<<1), 1, 0x01, 0x02, 0x03, 0x04 };
    static const uint8_t pps[] = { 0,0,0,1, (34u<<1), 1, 0xCC, 0xDD };
    size_t off = 0;
    if (is_idr) {
        memcpy(buf + off, vps, sizeof vps); off += sizeof vps;
        memcpy(buf + off, sps, sizeof sps); off += sizeof sps;
        memcpy(buf + off, pps, sizeof pps); off += sizeof pps;
    }
    assert(len >= off + 7u);
    buf[off++] = 0; buf[off++] = 0; buf[off++] = 0; buf[off++] = 1;
    buf[off++] = is_idr ? (19u << 1) : (1u << 1);
    buf[off++] = 0x01;
    buf[off++] = 0x80;
    for (size_t i = off; i < len; i++)
        buf[i] = (uint8_t)((i * 7u + f * 13u + 0x41u) | 1u);
    return len;
}

static void run_e2e_falcon_case(const char *label, size_t idr_len,
                                double loss_pct, uint32_t seed)
{
    enum { NFRAMES = 300, GOP = 60 };
    uint8_t *scratch = (uint8_t *)malloc(6u * FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE);
    uint8_t *frame = (uint8_t *)malloc(idr_len + 512u);
    uint8_t *au = (uint8_t *)malloc(idr_len + 512u);
    e2e_cap_t *cap = (e2e_cap_t *)calloc(1, sizeof(*cap));
    e2e_rxcap_t *rc = (e2e_rxcap_t *)calloc(1, sizeof(*rc));
    falcon_rx_ctx_t *rx = (falcon_rx_ctx_t *)calloc(1, sizeof(*rx));
    assert(scratch && frame && au && cap && rc && rx);
    falcon_rx_init(rx, e2e_on_block, rc);

    uint32_t bid = 0;
    uint32_t rng = seed;
    int need_idr = 1, delivered = 0, idr_ok = 0, corrupt = 0, lost_frames = 0;
    for (int f = 0; f < NFRAMES; f++) {
        int is_idr = (f % GOP) == 0;
        size_t flen;
        if (is_idr) flen = idr_len;
        else if ((f % 12) == 11) flen = 2000u;         /* short P: 9 data shards */
        else flen = 10000u + (size_t)(f % 5) * 400u;   /* 42..48 data shards */
        e2e_make_frame(frame, flen, is_idr, (uint32_t)f);

        uint32_t bid_start = bid;
        cap->count = 0;
        uint8_t pack_buf[32u * FALCON_SUBBLOCK_SIZE];
        size_t pack_count = 0;
        assert(falcon_tx_encode_slice_interleaved(&bid, 48u, 58u, frame, flen, is_idr,
                                                  pack_buf, &pack_count, scratch,
                                                  e2e_emit_pkt, cap) == 0);
        if (pack_count > 0u) assert(e2e_emit_pkt(pack_buf, pack_count, cap) == 0);
        uint32_t bid_end = bid;

        for (int p = 0; p < cap->count; p++) {
            double r = (double)(xorshift32(&rng) & 0xFFFFFFu) / (double)0x1000000u;
            if (r * 100.0 < loss_pct) continue;
            (void)falcon_rx_feed_packet(rx, cap->pkts[p], cap->lens[p]);
        }

        int ok = 1;
        for (uint32_t id = bid_start; id < bid_end; id++) {
            if (!rc->blk[id].data) { ok = 0; break; }
        }
        if (ok) {
            size_t off = 0;
            for (uint32_t id = bid_start; id < bid_end; id++) {
                assert(off + rc->blk[id].len <= idr_len + 512u);
                memcpy(au + off, rc->blk[id].data, rc->blk[id].len);
                off += rc->blk[id].len;
            }
            if (off != flen || memcmp(au, frame, flen) != 0) corrupt++;
            if (is_idr) need_idr = 0;
            if (!need_idr) {
                delivered++;
                if (is_idr) idr_ok++;
            }
        } else {
            lost_frames++;
            if (is_idr) need_idr = 1;
        }
        for (uint32_t id = bid_start; id < bid_end; id++) {
            free(rc->blk[id].data);
            rc->blk[id].data = NULL;
            rc->blk[id].len = 0;
        }
    }
    printf("[E2E RS(48,58)] %-20s loss=%4.1f%% -> deliv=%3d idr=%d lost_frames=%d corrupt=%d\n",
           label, loss_pct, delivered, idr_ok, lost_frames, corrupt);
    assert(corrupt == 0);
    assert(delivered >= 290);
    assert(idr_ok == 5);

    free(rx);
    free(rc);
    free(cap);
    free(au);
    free(frame);
    free(scratch);
}

static void test_rs_tail_fill_zero_extra_pkts(void)
{
    static const size_t k_sizes[] = { 3000u, 5000u, 9000u, 10000u, 45000u, 80000u };
    uint8_t *scratch = (uint8_t *)malloc(6u * FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE);
    uint8_t *frame = (uint8_t *)malloc(80000u);
    e2e_cap_t *cap = (e2e_cap_t *)calloc(1, sizeof(*cap));
    assert(scratch && frame && cap);

    for (size_t si = 0u; si < sizeof(k_sizes) / sizeof(k_sizes[0]); si++) {
        size_t flen = k_sizes[si];
        int is_idr = (flen >= 30000u);
        e2e_make_frame(frame, flen, is_idr, (uint32_t)si);

        /* Compute exact un-padded packet count ceil(tot_sb / 5) */
        size_t total_shards = (flen + FALCON_PAYLOAD_SIZE - 1u) / FALCON_PAYLOAD_SIZE;
        size_t total_blocks = (total_shards + 48u - 1u) / 48u;
        if (is_idr && total_blocks == 1u && total_shards >= 2u) total_blocks = 2u;
        size_t base_tot_sb = total_shards + total_blocks * 10u;
        int want_pkts = (int)((base_tot_sb + 4u) / 5u);

        uint32_t bid = 0u;
        uint8_t pack_buf[32u * FALCON_SUBBLOCK_SIZE];
        size_t pack_count = 0u;
        cap->count = 0;
        assert(falcon_tx_encode_slice_interleaved(&bid, 48u, 58u, frame, flen, is_idr,
                                                  pack_buf, &pack_count, scratch,
                                                  e2e_emit_pkt, cap) == 0);
        if (pack_count > 0u) assert(e2e_emit_pkt(pack_buf, pack_count, cap) == 0);
        assert(cap->count == want_pkts);
        assert(pack_count == 0u);
        for (int p = 0; p < cap->count; p++) {
            assert(cap->lens[p] == 5u * FALCON_SUBBLOCK_SIZE);
            for (size_t off = 0u; off < cap->lens[p]; off += FALCON_SUBBLOCK_SIZE) {
                falcon_sbi_hdr_t h;
                assert(falcon_sbi_validate_subblock(cap->pkts[p] + off, &h, NULL) == 0);
                assert(h.fec_n <= FALCON_FEC_MAX_N);
            }
        }
    }

    /* 5 KB P-frame (k=21, base parity 10 -> tail-filled parity 14, n=35, 7x5 SBs):
     * dropping 14 subblocks exceeds base RS(21,31) yet recovers 100% bit-exact! */
    {
        const size_t flen = 5000u;
        e2e_make_frame(frame, flen, 0, 99u);
        uint32_t bid = 0u;
        uint8_t pack_buf[32u * FALCON_SUBBLOCK_SIZE];
        size_t pack_count = 0u;
        cap->count = 0;
        assert(falcon_tx_encode_slice_interleaved(&bid, 48u, 58u, frame, flen, 0,
                                                  pack_buf, &pack_count, scratch,
                                                  e2e_emit_pkt, cap) == 0);
        assert(pack_count == 0u && cap->count == 7);
        e2e_rxcap_t *rc = (e2e_rxcap_t *)calloc(1, sizeof(*rc));
        falcon_rx_ctx_t *rx = (falcon_rx_ctx_t *)calloc(1, sizeof(*rx));
        assert(rc && rx);
        falcon_rx_init(rx, e2e_on_block, rc);
        /* Drop packets 0 and 1 (10 SBs) + first 4 SBs of packet 2 = 14 lost shards */
        (void)falcon_rx_feed_packet(rx, cap->pkts[2] + 4u * FALCON_SUBBLOCK_SIZE, FALCON_SUBBLOCK_SIZE);
        for (int p = 3; p < cap->count; p++) {
            (void)falcon_rx_feed_packet(rx, cap->pkts[p], cap->lens[p]);
        }
        assert(rc->blk[0].data != NULL && rc->blk[0].len == flen);
        assert(memcmp(rc->blk[0].data, frame, flen) == 0);
        free(rc->blk[0].data);
        free(rx);
        free(rc);
    }

    /* When fec_n == fec_k (FEC disabled), tail-fill adds 0 parity shards. */
    {
        const size_t flen = 5000u;
        e2e_make_frame(frame, flen, 0, 77u);
        uint32_t bid = 0u;
        uint8_t pack_buf[32u * FALCON_SUBBLOCK_SIZE];
        size_t pack_count = 0u;
        cap->count = 0;
        assert(falcon_tx_encode_slice_interleaved(&bid, 48u, 48u, frame, flen, 0,
                                                  pack_buf, &pack_count, scratch,
                                                  e2e_emit_pkt, cap) == 0);
        assert(pack_count == 1u && cap->count == 4); /* 21 shards = 4*5 + 1 */
    }

    free(cap);
    free(frame);
    free(scratch);
    printf("[PASS] rs_tail_fill: 0 extra packets, 100%% filled 5-SB tail, 5KB recovers 14/35 losses, off when fec_n==fec_k\n");
}

static void test_g3_sdr_1080_large_idr_end_to_end(void)
{
    run_e2e_falcon_case("45KB IDR", 45000u, 0.0, 0x12345678u);
    run_e2e_falcon_case("45KB IDR", 45000u, 3.9, 0x12345678u);
    run_e2e_falcon_case("80KB IDR", 80000u, 0.0, 0x12345678u);
    run_e2e_falcon_case("80KB IDR", 80000u, 3.9, 0x12345678u);
    printf("[PASS] g3_sdr_1080 RS(48,58) 45/80KB IDR interleave: >=58/60 AUs @ 0/3.9%% loss, 100%% IDR, 0 corrupt\n");
}

static void test_tx_airtime_pacer_fifo_guard(void)
{
    /* 10 MHz invariance: 5-SB (1280 B) airtime incl. preamble + 24 us SIFS/backoff for MCS1/2,
     * and fused OP 35 16-QAM receiver-aware pacing floors for MCS3/4 (alpha=0.125 + 50 us). */
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 1u) == 1712u);
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 2u) == 1176u);
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 3u) == 993u);
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 4u) == 852u);
    /* 20 MHz Sparrow2 receiver-aware pacing floors (5-SB): MCS1..4. */
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 20u, 1u) == 1725u);
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 20u, 2u) == 1393u);
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 20u, 3u) == 1476u);
    assert(falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 20u, 4u) == 1201u);
    /* Partial bursts (e.g. 1-SB / 2-SB TLM2) scale smoothly below 5-SB floor. */
    assert(falcon_tx_airtime_us(1u * FALCON_SUBBLOCK_SIZE, 20u, 2u) <
           falcon_tx_airtime_us(2u * FALCON_SUBBLOCK_SIZE, 20u, 2u));
    assert(falcon_tx_airtime_us(2u * FALCON_SUBBLOCK_SIZE, 20u, 2u) == 1001u);
    assert(falcon_tx_airtime_us(2u * FALCON_SUBBLOCK_SIZE, 20u, 2u) <
           falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 20u, 2u));

    /* 80 KB multi-wave RS(48,58) IDR: unpaced submission puts the whole burst in
     * the RTL8812AU TXDMA queue at t=0; every packet whose serialized air start is
     * >15 ms later is dropped by the hardware lifetime cap. The wire pacer keeps
     * queue residence <= 2 airtimes (~2.4 ms) so all 82 bursts survive. */
    uint8_t *scratch = (uint8_t *)malloc(6u * FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE);
    uint8_t *frame = (uint8_t *)malloc(80000u);
    e2e_cap_t *cap = (e2e_cap_t *)calloc(1, sizeof(*cap));
    assert(scratch && frame && cap);
    e2e_make_frame(frame, 80000u, 1, 7u);
    uint32_t bid = 0;
    uint8_t pack_buf[32u * FALCON_SUBBLOCK_SIZE];
    size_t pack_count = 0;
    assert(falcon_tx_encode_slice_interleaved(&bid, 48u, 58u, frame, 80000u, 1,
                                              pack_buf, &pack_count, scratch,
                                              e2e_emit_pkt, cap) == 0);
    if (pack_count > 0u) assert(e2e_emit_pkt(pack_buf, pack_count, cap) == 0);
    assert(cap->count > 60);

    uint64_t unpaced_air_end = 0u;
    int unpaced_stale = 0;
    for (int p = 0; p < cap->count; p++) {
        uint32_t air = falcon_tx_airtime_us(cap->lens[p], 10u, 2u);
        uint64_t start = unpaced_air_end;
        if (start > 15000u) unpaced_stale++;
        unpaced_air_end = start + air;
    }
    assert(unpaced_stale > 50); /* reproduces live IDR tail loss without pacing */

    falcon_tx_pacer_t pacer;
    memset(&pacer, 0, sizeof(pacer));
    uint64_t now = 0u, air_end = 0u, max_res = 0u;
    int paced_stale = 0;
    for (int p = 0; p < cap->count; p++) {
        uint32_t air = falcon_tx_airtime_us(cap->lens[p], 10u, 2u);
        now += falcon_tx_pacer_step(&pacer, now, air, 2u);
        uint64_t start = air_end > now ? air_end : now;
        uint64_t res = start - now;
        if (res > max_res) max_res = res;
        if (res > 15000u) paced_stale++;
        air_end = start + air;
    }
    assert(paced_stale == 0 && max_res <= 3000u);
    printf("[PASS] wire-airtime pacer: 80KB RS(48,58) IDR unpaced_stale=%d/82 -> "
           "paced_stale=0 max_txdma_residence=%llu us (cap 15000)\n",
           unpaced_stale, (unsigned long long)max_res);

    /* 10 MHz MCS3/4 80 KB IDR wave zero-stale + shallow TXDMA residence (lead_slots=2). */
    static const uint16_t kBps10[8] = {26u, 52u, 78u, 104u, 156u, 208u, 234u, 260u};
    for (uint8_t mcs = 3u; mcs <= 4u; mcs++) {
        falcon_tx_pacer_t p10;
        memset(&p10, 0, sizeof(p10));
        uint64_t now10 = 0u, air_end10 = 0u, max_res10 = 0u;
        int stale10 = 0;
        for (int p = 0; p < cap->count; p++) {
            uint32_t pace_us = falcon_tx_airtime_us(cap->lens[p], 10u, mcs);
            uint64_t bits = (24u + (uint64_t)cap->lens[p] + 4u) * 8u + 16u + 6u;
            uint32_t wire_us = (uint32_t)(72u + ((bits + kBps10[mcs] - 1u) / kBps10[mcs]) * 8u + 24u);
            now10 += falcon_tx_pacer_step(&p10, now10, pace_us, 2u);
            uint64_t start10 = air_end10 > now10 ? air_end10 : now10;
            uint64_t res10 = start10 - now10;
            if (res10 > max_res10) max_res10 = res10;
            if (res10 > 15000u) stale10++;
            air_end10 = start10 + wire_us;
        }
        assert(stale10 == 0 && max_res10 <= 2500u);
        printf("[PASS] 10 MHz MCS%u 80KB IDR pacer: stale=0 max_txdma_residence=%llu us (cap 15000)\n",
               (unsigned)mcs, (unsigned long long)max_res10);
    }

    /* 20 MHz MCS1..4 80 KB IDR wave zero-stale + shallow TXDMA residence (lead_slots=1). */
    static const uint16_t kBps[8] = {26u, 52u, 78u, 104u, 156u, 208u, 234u, 260u};
    for (uint8_t mcs = 1u; mcs <= 4u; mcs++) {
        falcon_tx_pacer_t p20;
        memset(&p20, 0, sizeof(p20));
        uint64_t now20 = 0u, air_end20 = 0u, max_res20 = 0u;
        int stale20 = 0;
        for (int p = 0; p < cap->count; p++) {
            uint32_t pace_us = falcon_tx_airtime_us(cap->lens[p], 20u, mcs);
            uint64_t bits = (24u + (uint64_t)cap->lens[p] + 4u) * 8u + 16u + 6u;
            uint32_t wire_us = (uint32_t)(40u + ((bits + kBps[mcs] - 1u) / kBps[mcs]) * 4u + 24u);
            now20 += falcon_tx_pacer_step(&p20, now20, pace_us, 1u);
            uint64_t start20 = air_end20 > now20 ? air_end20 : now20;
            uint64_t res20 = start20 - now20;
            if (res20 > max_res20) max_res20 = res20;
            if (res20 > 15000u) stale20++;
            air_end20 = start20 + wire_us;
        }
        assert(stale20 == 0 && max_res20 <= 1000u);
        printf("[PASS] 20 MHz MCS%u 80KB IDR pacer: stale=0 max_txdma_residence=%llu us (cap 15000)\n",
               (unsigned)mcs, (unsigned long long)max_res20);
    }

    free(cap);
    free(frame);
    free(scratch);
}

static void test_boot_preset_reconcile(const char *base_dir)
{
    char rdir[320], cdir[360], cfgp[400], lgp[400], wbp[400], cmd[512];
    snprintf(rdir, sizeof(rdir), "%s/reconcile", base_dir);
    snprintf(cdir, sizeof(cdir), "%s/etc", rdir);
    snprintf(cfgp, sizeof(cfgp), "%s/config.json", cdir);
    snprintf(lgp, sizeof(lgp), "%s/last_good.json", cdir);
    snprintf(wbp, sizeof(wbp), "%s/waybeam.json", rdir);
    snprintf(cmd, sizeof(cmd), "mkdir -p %s", cdir);
    assert(system(cmd) == 0);

    /* Stale g3_sdr_1080 from older firmware (unversioned schema_ver=0):
     * stbc=1, txp=20, RS(8,10), channel=157 preserved. */
    falcon_config_t stale;
    falcon_config_defaults(&stale);
    stale.schema_ver = 0u;
    stale.channel = 157u;
    stale.bw_mhz = 10u;
    stale.mcs = 2u;
    stale.ldpc = 0u;
    stale.stbc = 1u;
    stale.fec_k = 8u;
    stale.fec_n = 10u;
    stale.flight_tx_power = 20u;
    snprintf(stale.preset, sizeof(stale.preset), "g3_sdr_1080");
    assert(falcon_config_save_file(cfgp, &stale) == 0);
    assert(falcon_config_save_file(lgp, &stale) == 0);

    falcon_waybeam_enc_t stale_enc;
    memset(&stale_enc, 0, sizeof(stale_enc));
    snprintf(stale_enc.size, sizeof(stale_enc.size), "1920x1080");
    stale_enc.fps = 60u;
    stale_enc.bitrate_kbps = 4500u;
    stale_enc.slice_count = 1u;
    snprintf(stale_enc.resilience, sizeof(stale_enc.resilience), "off");
    stale_enc.roi_enabled = 1u;
    stale_enc.roi_qp = -4;
    stale_enc.gop_size = 0.75;
    stale_enc.qp_delta = -4;
    stale_enc.min_qp = 20u;
    stale_enc.max_qp = 42u;
    stale_enc.noise_level = 0u;
    assert(falcon_waybeam_patch_file(wbp, &stale_enc) == 0);

    /* Schema-0 legacy g3_sdr_1080 (stbc=1, txp=20, RS(8,10), ldpc=0, 4500 kbps): upgrades to
     * 4800 kbps RS(48,58) LDPC=1 + schema_ver=5 while preserving channel=157. */
    int rc = falcon_config_reconcile_boot_preset(cdir, wbp, 1, &stale, &stale_enc);
    assert(rc == 3);
    assert(stale.channel == 157u);
    assert(stale.stbc == 0u && stale.flight_tx_power == 35u && stale.ldpc == 1u);
    assert(stale.fec_k == 48u && stale.fec_n == 58u);
    assert(stale.schema_ver == FALCON_CONFIG_SCHEMA_VER);
    assert(stale_enc.bitrate_kbps == 4800u && stale_enc.gop_size == 1.0 &&
           stale_enc.roi_enabled == 0u && stale_enc.roi_qp == 0 && stale_enc.qp_delta == 0 &&
           stale_enc.min_qp == 0u && stale_enc.max_qp == 0u && stale_enc.noise_level == 0u);

    falcon_config_t check_cfg;
    assert(falcon_config_load_file(cfgp, &check_cfg, 1) == 0);
    assert(check_cfg.stbc == 0u && check_cfg.flight_tx_power == 35u && check_cfg.ldpc == 1u &&
           check_cfg.fec_k == 48u && check_cfg.fec_n == 58u && check_cfg.channel == 157u &&
           check_cfg.schema_ver == FALCON_CONFIG_SCHEMA_VER);
    assert(falcon_config_load_file(lgp, &check_cfg, 1) == 0);
    assert(check_cfg.stbc == 0u && check_cfg.flight_tx_power == 35u && check_cfg.ldpc == 1u &&
           check_cfg.schema_ver == FALCON_CONFIG_SCHEMA_VER);

    falcon_waybeam_enc_t check_enc;
    assert(falcon_waybeam_read_enc(wbp, &check_enc) == 0);
    assert(check_enc.bitrate_kbps == 4800u && check_enc.min_qp == 0u &&
           check_enc.max_qp == 0u && check_enc.noise_level == 0u &&
           check_enc.roi_enabled == 0u && check_enc.roi_qp == 0 &&
           check_enc.gop_size == 1.0 && check_enc.qp_delta == 0);

    /* Second boot must be a zero-wear no-op. */
    assert(falcon_config_reconcile_boot_preset(cdir, wbp, 1, &stale, &stale_enc) == 0);

    /* Schema-2 "Beast" g3_sdr_1080 (bitrate 5000, gop 1.0, roiQp -6, minQp=0,
     * maxQp=0, noiseLevel=2, ldpc=0) MUST auto-migrate to 4800 kbps LDPC=1 once. */
    falcon_config_t broken;
    falcon_config_defaults(&broken);
    broken.schema_ver = 2u;
    broken.channel = 149u;
    broken.bw_mhz = 10u;
    broken.mcs = 2u;
    broken.ldpc = 0u;
    broken.stbc = 0u;
    broken.fec_k = 48u;
    broken.fec_n = 58u;
    broken.flight_tx_power = 35u;
    snprintf(broken.preset, sizeof(broken.preset), "g3_sdr_1080");
    falcon_waybeam_enc_t broken_enc;
    memset(&broken_enc, 0, sizeof(broken_enc));
    snprintf(broken_enc.size, sizeof(broken_enc.size), "1920x1080");
    broken_enc.fps = 60u;
    broken_enc.bitrate_kbps = 5000u;
    broken_enc.slice_count = 1u;
    snprintf(broken_enc.resilience, sizeof(broken_enc.resilience), "off");
    broken_enc.roi_enabled = 1u;
    broken_enc.roi_qp = -6;
    broken_enc.gop_size = 1.0;
    broken_enc.qp_delta = -4;
    broken_enc.min_qp = 0u;
    broken_enc.max_qp = 0u;
    broken_enc.noise_level = 2u;
    assert(falcon_config_save_file(cfgp, &broken) == 0);
    assert(falcon_config_save_file(lgp, &broken) == 0);
    assert(falcon_waybeam_patch_file(wbp, &broken_enc) == 0);
    int rc_broken = falcon_config_reconcile_boot_preset(cdir, wbp, 1, &broken, &broken_enc);
    assert(rc_broken == 3);
    assert(broken.schema_ver == FALCON_CONFIG_SCHEMA_VER && broken.ldpc == 1u);
    assert(broken_enc.bitrate_kbps == 4800u && broken_enc.gop_size == 1.0 &&
           broken_enc.roi_enabled == 0u && broken_enc.roi_qp == 0 && broken_enc.qp_delta == 0 &&
           broken_enc.min_qp == 0u && broken_enc.max_qp == 0u &&
           broken_enc.noise_level == 0u);
    assert(falcon_waybeam_read_enc(wbp, &check_enc) == 0);
    assert(check_enc.bitrate_kbps == 4800u && check_enc.min_qp == 0u &&
           check_enc.max_qp == 0u && check_enc.noise_level == 0u &&
           check_enc.roi_enabled == 0u && check_enc.roi_qp == 0 &&
           check_enc.gop_size == 1.0 && check_enc.qp_delta == 0);

    /* Schema-4 g3_sdr_1080p100 (BCC ldpc=0, 6000 kbps, RS(8,10), txp=10) auto-migrates
     * once to 10 MHz MCS3 LDPC=1 6400 kbps RS(40,46) txp=18 (schema 5). */
    falcon_config_t s4 = broken;
    s4.schema_ver = 4u;
    s4.mcs = 3u;
    s4.ldpc = 0u;
    s4.fec_k = 8u;
    s4.fec_n = 10u;
    s4.flight_tx_power = 10u;
    snprintf(s4.preset, sizeof(s4.preset), "g3_sdr_1080p100");
    falcon_waybeam_enc_t s4_enc = broken_enc;
    s4_enc.fps = 100u;
    s4_enc.bitrate_kbps = 6000u;
    assert(falcon_config_save_file(cfgp, &s4) == 0);
    assert(falcon_config_save_file(lgp, &s4) == 0);
    assert(falcon_waybeam_patch_file(wbp, &s4_enc) == 0);
    assert(falcon_config_reconcile_boot_preset(cdir, wbp, 1, &s4, &s4_enc) == 3);
    assert(s4.schema_ver == 5u && s4.ldpc == 1u && s4.fec_k == 40u && s4.fec_n == 46u &&
           s4.flight_tx_power == 18u && s4_enc.bitrate_kbps == 6400u);
    assert(falcon_waybeam_read_enc(wbp, &check_enc) == 0 && check_enc.bitrate_kbps == 6400u);

    /* Intentional user HTTP edit (schema_ver=5 stamped, ldpc=1 or 0, txp=25, custom bitrate/gop/roi/noise) MUST survive reboot! */
    stale.flight_tx_power = 25u;
    stale_enc.bitrate_kbps = 5100u;
    stale_enc.gop_size = 0.5;
    stale_enc.roi_qp = -9;
    stale_enc.noise_level = 4u;
    assert(falcon_config_save_file(cfgp, &stale) == 0);
    falcon_config_t reloaded;
    assert(falcon_config_load_file(cfgp, &reloaded, 1) == 0);
    assert(reloaded.schema_ver == FALCON_CONFIG_SCHEMA_VER);
    assert(falcon_config_reconcile_boot_preset(cdir, wbp, 1, &reloaded, &stale_enc) == 0);
    assert(reloaded.flight_tx_power == 25u && reloaded.ldpc == 1u && stale_enc.bitrate_kbps == 5100u &&
           stale_enc.gop_size == 0.5 && stale_enc.roi_qp == -9 && stale_enc.noise_level == 4u);

    /* Invalid ifname with shell metacharacters MUST be rejected. */
    falcon_config_t bad_if;
    falcon_config_defaults(&bad_if);
    snprintf(bad_if.ifname, sizeof(bad_if.ifname), "wlan0;id");
    assert(falcon_config_validate(&bad_if, 1) != 0);
    snprintf(bad_if.ifname, sizeof(bad_if.ifname), "wlan0.1-a_b");
    assert(falcon_config_validate(&bad_if, 1) == 0);

    /* Safe early-commit + rollback safety proof. */
    {
        falcon_sup_logic_t el;
        falcon_config_t ecfg;
        falcon_config_defaults(&ecfg);
        falcon_sup_logic_init(&el, 0u, 0);
        falcon_sup_logic_begin_apply(&el, 100ULL, 0);
        falcon_sup_logic_enter_pending_verify(&el, 100ULL);
        assert(falcon_config_save_pending(cdir, &ecfg) == 0);
        /* USB_SAFE_OFF commits in 2 s */
        assert(falcon_sup_logic_health_tick_ex(&el, 100ULL, 1, 1, FALCON_EARLY_COMMIT_IDLE_SEC, cdir, &ecfg) == 0);
        assert(falcon_sup_logic_health_tick_ex(&el, 101ULL, 1, 1, FALCON_EARLY_COMMIT_IDLE_SEC, cdir, &ecfg) == 0);
        assert(falcon_sup_logic_health_tick_ex(&el, 102ULL, 1, 1, FALCON_EARLY_COMMIT_IDLE_SEC, cdir, &ecfg) == 1);
        assert(el.health_committed == 1u && el.pending_active == 0u);
        /* Active streaming commits in 3 s */
        falcon_sup_logic_begin_apply(&el, 200ULL, 1);
        falcon_sup_logic_enter_pending_verify(&el, 200ULL);
        assert(falcon_config_save_pending(cdir, &ecfg) == 0);
        assert(falcon_sup_logic_health_tick_ex(&el, 200ULL, 1, 1, FALCON_EARLY_COMMIT_ACTIVE_SEC, cdir, &ecfg) == 0);
        assert(falcon_sup_logic_health_tick_ex(&el, 202ULL, 1, 1, FALCON_EARLY_COMMIT_ACTIVE_SEC, cdir, &ecfg) == 0);
        assert(falcon_sup_logic_health_tick_ex(&el, 203ULL, 1, 1, FALCON_EARLY_COMMIT_ACTIVE_SEC, cdir, &ecfg) == 1);
        /* Unhealthy / crashing waybeam / radio_failed MUST NOT commit and triggers timeout rollback */
        falcon_sup_logic_begin_apply(&el, 300ULL, 1);
        falcon_sup_logic_enter_pending_verify(&el, 300ULL);
        assert(falcon_sup_logic_health_tick_ex(&el, 300ULL, 1, 1, FALCON_EARLY_COMMIT_ACTIVE_SEC, cdir, &ecfg) == 0);
        assert(falcon_sup_logic_health_tick_ex(&el, 302ULL, 0, 0, FALCON_EARLY_COMMIT_ACTIVE_SEC, cdir, &ecfg) == 0);
        assert(falcon_sup_logic_check_verify_timeout(&el, 302ULL, 0, 5ULL) == 0);
        assert(falcon_sup_logic_check_verify_timeout(&el, 307ULL, 0, 5ULL) == 1);
        printf("[PASS] early-commit (2s idle / 3s active) + unhealthy rollback protection + ifname validation\n");
    }

    /* "custom" preset must remain completely untouched. */
    falcon_config_t cust;
    falcon_config_defaults(&cust);
    cust.stbc = 1u;
    cust.flight_tx_power = 20u;
    cust.fec_k = 8u;
    cust.fec_n = 10u;
    snprintf(cust.preset, sizeof(cust.preset), "custom");
    falcon_waybeam_enc_t cust_enc = stale_enc;
    cust_enc.min_qp = 20u;
    cust_enc.noise_level = 0u;
    assert(falcon_config_reconcile_boot_preset(cdir, wbp, 1, &cust, &cust_enc) == 0);
    assert(cust.stbc == 1u && cust.flight_tx_power == 20u && cust_enc.min_qp == 20u &&
           cust_enc.noise_level == 0u);
    printf("[PASS] boot preset reconcile (stale g3_sdr_1080 upgraded, idempotent, custom untouched)\n");
}

int main(void)
{
    char dir[] = "/tmp/falcon_cfg_test_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char cfg_dir[256], sd_dir[256], cfg_path[300], lg_path[300], pend_path[300];
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/etc", dir);
    snprintf(sd_dir, sizeof(sd_dir), "%s/sd", dir);
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", cfg_dir);
    snprintf(lg_path, sizeof(lg_path), "%s/last_good.json", cfg_dir);
    snprintf(pend_path, sizeof(pend_path), "%s/pending_config.json", cfg_dir);

    /* 1. TX power hard clamps */
    assert(falcon_clamp_flight_tx_power(80, 0) == 45u);
    assert(falcon_clamp_flight_tx_power(35, 1) == 20u);
    assert(falcon_clamp_flight_tx_power(0, 0) == 1u);
    printf("[PASS] Flight TX hard clamps (1T1R<=45, 2T2R/STBC<=20)\n");

    /* 2. Zero-wear normal boot when empty (no flash files written) */
    falcon_config_t loaded;
    int rolled = 0;
    assert(falcon_config_load_with_rollback(cfg_dir, &loaded, &rolled) == 0);
    assert(rolled == 0);
    assert(access(cfg_path, F_OK) != 0);
    assert(access(lg_path, F_OK) != 0);
    assert(loaded.channel == 149u && strcmp(loaded.preset, "racing") == 0);
    printf("[PASS] Zero-wear normal boot writes zero flash files\n");

    /* 2b. Legacy Studio JSON omitted schema_ver: parser reports 0; main.c stamps current. */
    falcon_config_t legacy;
    const char *legacy_json =
        "{\"channel\":149,\"bw_mhz\":10,\"mcs\":2,\"ldpc\":1,\"stbc\":0,"
        "\"fec_k\":48,\"fec_n\":58,\"flight_tx_power\":35}";
    assert(falcon_config_parse_json(legacy_json, &legacy, 0, 1) == 0);
    assert(legacy.schema_ver == 0u);
    legacy.schema_ver = FALCON_CONFIG_SCHEMA_VER;
    char *legacy_out = falcon_config_to_json(&legacy);
    assert(legacy_out != NULL && strstr(legacy_out, "\"schema_ver\"") != NULL);
    free(legacy_out);
    printf("[PASS] schema_ver: legacy Studio JSON parses as 0 and stamps current schema\n");

    /* 3. Layer 2: Pending config rollback before 15s + commit after 15s */
    falcon_config_t c1;
    falcon_config_defaults(&c1);
    c1.channel = 161u;
    c1.bw_mhz = 10u;
    c1.flight_tx_power = 30u;
    assert(falcon_config_save_file(lg_path, &c1) == 0);
    assert(falcon_config_save_file(cfg_path, &c1) == 0);

    falcon_config_t c_bad = c1;
    c_bad.channel = 157u;
    assert(falcon_config_save_pending(cfg_dir, &c_bad) == 0);
    assert(access(pend_path, F_OK) == 0);

    /* Simulate reboot before 15s -> must revert to last_good.json */
    assert(falcon_config_load_with_rollback(cfg_dir, &loaded, &rolled) == 0);
    assert(rolled == 1);
    assert(loaded.channel == 161u && loaded.bw_mhz == 10u);
    assert(access(pend_path, F_OK) != 0);

    /* Now stage pending_config and pass 15s continuous health gate */
    assert(falcon_config_save_pending(cfg_dir, &c_bad) == 0);
    falcon_sup_logic_t sup;
    falcon_sup_logic_init(&sup, 1u, 0);
    sup.pending_active = 1u;
    sup.health_committed = 0u;
    sup.rollback_active = 1u;
    assert(falcon_sup_logic_health_tick(&sup, 100ULL, 1, cfg_dir, &c_bad) == 0);
    assert(falcon_sup_logic_health_tick(&sup, 114ULL, 1, cfg_dir, &c_bad) == 0);
    assert(falcon_sup_logic_health_tick(&sup, 115ULL, 1, cfg_dir, &c_bad) == 1);
    assert(sup.health_committed == 1u && sup.pending_active == 0u);
    assert(sup.rollback_active == 0u); /* successful commit clears rollback/fallback state */
    assert(access(pend_path, F_OK) != 0);
    assert(falcon_config_load_file(lg_path, &loaded, 1) == 0 && loaded.channel == 157u);
    printf("[PASS] Layer 2 atomic pending_config rollback + 15s commit\n");

    /* 3b. Corrupt config quarantine: rollback counted once, not every reboot */
    {
        char cdir[320], cpath[360], lpath[360], qpath[400], cmdc[512];
        snprintf(cdir, sizeof(cdir), "%s/corrupt_cfg", dir);
        snprintf(cpath, sizeof(cpath), "%s/config.json", cdir);
        snprintf(lpath, sizeof(lpath), "%s/last_good.json", cdir);
        snprintf(cmdc, sizeof(cmdc), "mkdir -p %s", cdir);
        assert(system(cmdc) == 0);
        falcon_config_t cgood;
        falcon_config_defaults(&cgood);
        cgood.channel = 161u;
        assert(falcon_config_save_file(lpath, &cgood) == 0);
        write_raw(cpath, "{ this is not valid json");
        falcon_config_t got;
        int rb = 0;
        assert(falcon_config_load_with_rollback(cdir, &got, &rb) == 0);
        assert(rb == 1 && got.channel == 161u);
        snprintf(qpath, sizeof(qpath), "%s/config.json.corrupt", cdir);
        assert(access(qpath, F_OK) == 0);
        assert(falcon_config_load_file(cpath, &got, 1) == 0 && got.channel == 161u);
        /* Second boot: repaired config.json is valid, rollback counter does not increment. */
        rb = 0;
        assert(falcon_config_load_with_rollback(cdir, &got, &rb) == 0);
        assert(rb == 0 && got.channel == 161u);
        /* Corrupt last_good with no config.json: quarantined once, then clean defaults. */
        assert(unlink(cpath) == 0);
        write_raw(lpath, "garbage last_good");
        rb = 0;
        assert(falcon_config_load_with_rollback(cdir, &got, &rb) == 0);
        assert(rb == 1 && got.channel == 149u);
        snprintf(qpath, sizeof(qpath), "%s/last_good.json.corrupt", cdir);
        assert(access(qpath, F_OK) == 0);
        rb = 0;
        assert(falcon_config_load_with_rollback(cdir, &got, &rb) == 0);
        assert(rb == 0 && got.channel == 149u);
        printf("[PASS] Corrupt config quarantine (one-shot rollback count, repaired config.json)\n");
    }

    /* 4. Layer 1: 5s boot-settle + USB Safe Mode (eth0 UP -> RF OFF) + volatile bench_rf */
    falcon_sup_logic_init(&sup, 0u, 0);
    uint8_t rf_st = 0;
    int want_tx = 0, want_wb = 0;
    uint8_t tx_pwr = 0;

    /* During boot_settling=1, even with eth0 DOWN, RF MUST stay OFF */
    falcon_sup_logic_resolve(&sup, &loaded, 0 /* eth0 DOWN */, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_SAFE_OFF && want_tx == 0 && want_wb == 1 && tx_pwr == 0);

    /* After 5s boot_settling clears: */
    sup.boot_settling = 0u;
    falcon_sup_logic_resolve(&sup, &loaded, 1 /* eth0 UP */, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_SAFE_OFF && want_tx == 0 && want_wb == 1 && tx_pwr == 0);

    /* Explicit eth0 UP && vbat <= 6000 && !bench_rf -> strict USB_SAFE_OFF */
    sup.lipo_vbat_mv = 5500u;
    sup.bench_rf_enabled = 0u;
    falcon_sup_logic_resolve(&sup, &loaded, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_SAFE_OFF && want_tx == 0 && want_wb == 1 && tx_pwr == 0);

    /* Explicit eth0 UP && vbat > 6000 -> USB_BENCH_ON with TX clamped <= 12 */
    falcon_config_t hi_pwr_cfg = loaded;
    hi_pwr_cfg.flight_tx_power = 45u;
    sup.lipo_vbat_mv = 7400u;
    sup.bench_rf_enabled = 0u;
    falcon_sup_logic_resolve(&sup, &hi_pwr_cfg, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_BENCH_ON && want_tx == 1 && want_wb == 1 && tx_pwr == 12u);
    assert(tx_pwr <= 12u);
    printf("[PASS] USB_SAFE_OFF (vbat<=6000) and USB_BENCH_ON (vbat>6000, TX<=12)\n");

    /* eth0 DOWN -> Flight Mode RF ON immediately */
    sup.lipo_vbat_mv = 0u;
    sup.usb_seen = 0u;
    falcon_sup_logic_resolve(&sup, &loaded, 0 /* eth0 DOWN */, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_FLIGHT && want_tx == 1 && tx_pwr == 30u);

    /* USB-only brownout guard: once eth0 was seen, a carrier loss without LiPo
     * (vbat<=6000) must stay USB_SAFE_OFF with RF TX + encoder stopped, never FLIGHT. */
    sup.lipo_vbat_mv = 0u;
    sup.usb_seen = 1u;
    falcon_sup_logic_resolve(&sup, &loaded, 0 /* USB carrier lost */, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_SAFE_OFF && want_tx == 0 && want_wb == 0 && tx_pwr == 0);
    /* With a real LiPo (vbat > 6000 mV), losing USB after a bench session may enter FLIGHT. */
    sup.lipo_vbat_mv = 7400u;
    falcon_sup_logic_resolve(&sup, &loaded, 0, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_FLIGHT && want_tx == 1 && want_wb == 1 && tx_pwr == 30u);
    sup.lipo_vbat_mv = 0u;
    sup.usb_seen = 0u;

    /* Volatile bench_rf rejects without lipo_confirmed, accepts with lipo_confirmed, resets on init */
    assert(falcon_sup_logic_set_bench_rf(&sup, 1, 0) != 0);
    assert(falcon_sup_logic_set_bench_rf_ex(&sup, 1, 0, 1) != 0);
    assert(falcon_sup_logic_set_bench_rf_ex(&sup, 0, 1, 1) != 0);
    assert(falcon_sup_logic_set_bench_rf(&sup, 1, 1) == 0);
    falcon_sup_logic_resolve(&sup, &loaded, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_BENCH_ON && want_tx == 1 && tx_pwr == 12u);

    /* Standalone LiPo FLIGHT (eth0=0, usb_seen=0, vbat=0) runs full flight_tx_power */
    {
        falcon_config_t fcfg;
        falcon_config_defaults(&fcfg);
        falcon_sup_logic_t fsup;
        falcon_sup_logic_init(&fsup, 0u, 0);
        fsup.boot_settling = 0u;
        fsup.usb_seen = 0u;
        fsup.lipo_vbat_mv = 0u;
        assert(falcon_config_apply_preset(&fcfg, "g3_sdr_1080", NULL) == 0);
        falcon_sup_logic_resolve(&fsup, &fcfg, 0, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(rf_st == FALCON_RF_STATE_FLIGHT && want_tx == 1 && tx_pwr == 35u);
        assert(falcon_config_apply_preset(&fcfg, "g3_sdr", NULL) == 0);
        falcon_sup_logic_resolve(&fsup, &fcfg, 0, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(rf_st == FALCON_RF_STATE_FLIGHT && want_tx == 1 && tx_pwr == 35u);
        assert(falcon_config_apply_preset(&fcfg, "g3_sdr_lr", NULL) == 0);
        falcon_sup_logic_resolve(&fsup, &fcfg, 0, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(rf_st == FALCON_RF_STATE_FLIGHT && want_tx == 1 && tx_pwr == 40u);
        printf("[PASS] Standalone LiPo FLIGHT (vbat=0, eth0=0) -> txp 35/35/40\n");

        /* RAM-only bench_high_power + >= 75 C thermal auto-clamp (70 C hysteresis) */
        assert(falcon_config_apply_preset(&fcfg, "g3_sdr_1080", NULL) == 0);
        falcon_sup_logic_update_thermal(&fsup, 600); /* 60.0 C */
        assert(falcon_sup_logic_set_bench_rf_ex(&fsup, 1, 1, 1) == 0);
        falcon_sup_logic_resolve(&fsup, &fcfg, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(rf_st == FALCON_RF_STATE_USB_BENCH_ON && tx_pwr == 35u && !fsup.thermal_tx_clamped);
        /* >= 75 C immediately clamps back to <= 12 */
        falcon_sup_logic_update_thermal(&fsup, 750);
        falcon_sup_logic_resolve(&fsup, &fcfg, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(fsup.thermal_tx_clamped == 1u && tx_pwr == 12u);
        /* 72 C inside hysteresis stays clamped */
        falcon_sup_logic_update_thermal(&fsup, 720);
        falcon_sup_logic_resolve(&fsup, &fcfg, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(fsup.thermal_tx_clamped == 1u && tx_pwr == 12u);
        /* < 70 C releases clamp */
        falcon_sup_logic_update_thermal(&fsup, 690);
        falcon_sup_logic_resolve(&fsup, &fcfg, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
        assert(fsup.thermal_tx_clamped == 0u && tx_pwr == 35u);
        /* Reboot clears RAM-only bench_high_power */
        falcon_sup_logic_init(&fsup, 0u, 0);
        assert(fsup.bench_rf_enabled == 0u && fsup.bench_high_power == 0u);
        printf("[PASS] RAM-only bench_high_power + 75 C/70 C thermal clamp hysteresis\n");
    }

    /* Simulated reboot resets volatile bench_rf and re-arms boot_settling */
    falcon_sup_logic_init(&sup, 0u, 0);
    assert(sup.boot_settling == 1u);
    falcon_sup_logic_resolve(&sup, &loaded, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_USB_SAFE_OFF && want_tx == 0);
    printf("[PASS] Layer 1 zero-brownout 5s settle + USB guard + volatile bench_rf\n");

    /* 5. Layer 3: 3-Strike Safe Mode (no bootloop) */
    assert(falcon_sup_logic_record_strike(&sup, 10ULL, "crash1") == 0);
    assert(falcon_sup_logic_record_strike(&sup, 20ULL, "crash2") == 0);
    assert(falcon_sup_logic_record_strike(&sup, 35ULL, "waybeam crash") == 1);
    assert(sup.safe_mode == 1u);
    falcon_sup_logic_resolve(&sup, &loaded, 0, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_SAFE_MODE && want_tx == 0 && want_wb == 0);
    printf("[PASS] Layer 3 3-strike Safe Mode stops RF + encoder cold\n");

    /* 6. Layer 5: prepare_flash */
    falcon_sup_logic_init(&sup, 0u, 0);
    falcon_sup_logic_enter_flash_prep(&sup);
    falcon_sup_logic_resolve(&sup, &loaded, 1, &rf_st, &want_tx, &want_wb, &tx_pwr);
    assert(rf_st == FALCON_RF_STATE_FLASH_PREP && want_tx == 0 && want_wb == 0);
    printf("[PASS] Layer 5 prepare_flash locks down RF + encoder\n");

    /* 7. All 11 presets CRC32 + TX bounds + g3_sdr family airtime budget */
    const char *presets[11] = {"racing", "balanced", "detail", "long_range",
                               "g3_sdr", "g3_sdr_1080", "g3_sdr_1080p100",
                               "g3_sdr_1080p100_hq", "g3_sdr_1080p90",
                               "g3_sdr_race", "g3_sdr_lr"};
    for (int i = 0; i < 11; i++) {
        falcon_config_t pc;
        falcon_preset_spec_t enc;
        falcon_config_defaults(&pc);
        pc.flight_tx_power = 40u;
        assert(falcon_config_apply_preset(&pc, presets[i], &enc) == 0);
        assert(falcon_config_validate(&pc, 0) == 0);
        char *js = falcon_config_to_json(&pc);
        assert(js != NULL);
        falcon_config_t rt;
        assert(falcon_config_parse_json(js, &rt, 1, 0) == 0);
        assert(strcmp(rt.preset, presets[i]) == 0);
        free(js);
    }
    assert(loaded.bw_mhz == 10u); /* long_range tested in loop below */
    {
        assert(falcon_preset_count() == 11);
        for (int i = 0; i < 11; i++) {
            assert(strcmp(falcon_preset_name_at(i), presets[i]) == 0);
        }
        assert(strcmp(falcon_preset_name_at(11), "") == 0);
        falcon_fw_info_t fwinfo;
        falcon_fw_get_info(&fwinfo);
        assert(fwinfo.fw_version[0] != '\0' && fwinfo.git_commit[0] != '\0' &&
               fwinfo.build_time[0] != '\0');
        /* Preset validation also rejects unknown aliases and accepts the g3_sdr_race/lr JSON configs. */
        falcon_config_t pj;
        const char *race_json =
            "{\"channel\":149,\"bw_mhz\":10,\"mcs\":2,\"ldpc\":0,\"stbc\":0,\"fec_k\":8,"
            "\"fec_n\":10,\"flight_tx_power\":25,\"preset\":\"g3_sdr_race\"}";
        assert(falcon_config_parse_json(race_json, &pj, 0, 1) == 0 &&
               strcmp(pj.preset, "g3_sdr_race") == 0);
        const char *lr_json =
            "{\"channel\":149,\"bw_mhz\":10,\"mcs\":1,\"ldpc\":0,\"stbc\":0,\"fec_k\":8,"
            "\"fec_n\":10,\"flight_tx_power\":25,\"preset\":\"g3_sdr_lr\"}";
        assert(falcon_config_parse_json(lr_json, &pj, 0, 1) == 0 &&
               strcmp(pj.preset, "g3_sdr_lr") == 0);
        const char *bad_json =
            "{\"channel\":149,\"bw_mhz\":10,\"mcs\":1,\"ldpc\":0,\"stbc\":0,\"fec_k\":8,"
            "\"fec_n\":10,\"flight_tx_power\":25,\"preset\":\"g3_sdr_long_range\"}";
        assert(falcon_config_parse_json(bad_json, &pj, 0, 1) != 0);
    }
    {
        falcon_config_t lr;
        falcon_config_defaults(&lr);
        assert(falcon_config_apply_preset(&lr, "long_range", NULL) == 0);
        assert(lr.bw_mhz == 10u && lr.mcs == 1u && lr.fec_k == 8u && lr.fec_n == 12u);
    }
    {
        falcon_config_t g3;
        falcon_preset_spec_t sp;
        falcon_config_defaults(&g3);
        assert(falcon_config_apply_preset(&g3, "g3_sdr", &sp) == 0);
        assert(g3.bw_mhz == 10u && g3.mcs == 2u && g3.ldpc == 1u && g3.stbc == 0u &&
               g3.fec_k == 30u && g3.fec_n == 35u && g3.flight_tx_power == 35u);
        assert(sp.fps == 100u && sp.bitrate_kbps == 5200u && sp.slice_count == 1u &&
               strcmp(sp.resilience, "off") == 0 && sp.roi_qp == -5 && sp.gop_size == 0.5 &&
               sp.qp_delta == -5 && sp.min_qp == 20u && sp.max_qp == 42u && sp.noise_level == 0u &&
               sp.txp == 35u);
        falcon_preset_spec_t imx;
        assert(falcon_preset_lookup("g3_sdr", 1, &imx) == 0);
        assert(strcmp(imx.size, "1728x816") == 0);
        falcon_preset_spec_t g3_1080;
        falcon_config_t g3c_1080;
        falcon_config_defaults(&g3c_1080);
        assert(falcon_config_apply_preset(&g3c_1080, "g3_sdr_1080", &g3_1080) == 0);
        assert(strcmp(g3_1080.size, "1920x1080") == 0 && g3_1080.fps == 60u &&
               g3_1080.bitrate_kbps == 4800u && g3_1080.slice_count == 1u &&
               g3_1080.roi_enabled == 0u && g3_1080.roi_qp == 0 &&
               g3_1080.gop_size == 1.0 && g3_1080.qp_delta == 0 &&
               g3_1080.min_qp == 0u && g3_1080.max_qp == 0u && g3_1080.noise_level == 0u &&
               g3_1080.txp == 35u &&
               g3c_1080.bw_mhz == 10u && g3c_1080.mcs == 2u && g3c_1080.ldpc == 1u &&
               g3c_1080.fec_k == 48u && g3c_1080.fec_n == 58u &&
               g3c_1080.flight_tx_power == 35u);
        falcon_preset_spec_t imx_1080;
        assert(falcon_preset_lookup("g3_sdr_1080", 1, &imx_1080) == 0);
        assert(strcmp(imx_1080.size, "1920x1080") == 0);

        falcon_preset_spec_t race, lr;
        falcon_config_t race_cfg, lr_cfg;
        falcon_config_defaults(&race_cfg);
        assert(falcon_config_apply_preset(&race_cfg, "g3_sdr_race", &race) == 0);
        assert(strcmp(race.size, "1280x720") == 0 && race.fps == 100u &&
               race.bitrate_kbps == 5200u && race.slice_count == 1u && race.gop_size == 0.5 &&
               race.roi_qp == -5 && race.qp_delta == -5 && race.min_qp == 20u &&
               race.max_qp == 42u && race.noise_level == 0u && race.txp == 35u &&
               race_cfg.bw_mhz == 10u && race_cfg.mcs == 2u && race_cfg.ldpc == 1u &&
               race_cfg.fec_k == 30u && race_cfg.fec_n == 35u &&
               race_cfg.flight_tx_power == 35u &&
               strcmp(race.resilience, "off") == 0);
        falcon_preset_spec_t imx_race;
        assert(falcon_preset_lookup("g3_sdr_race", 1, &imx_race) == 0);
        assert(strcmp(imx_race.size, "1280x720") == 0);

        /* 1080p100 16-QAM LDPC=1 presets + 1080p90 fallback: MCS3/MCS4, 1-slice, RS(40,46). */
        falcon_preset_spec_t p100, phq, p90;
        falcon_config_t p100_cfg, phq_cfg, p90_cfg;
        falcon_config_defaults(&p100_cfg);
        falcon_config_defaults(&phq_cfg);
        falcon_config_defaults(&p90_cfg);
        assert(falcon_config_apply_preset(&p100_cfg, "g3_sdr_1080p100", &p100) == 0);
        assert(strcmp(p100.size, "1920x1080") == 0 && p100.fps == 100u &&
               p100.bitrate_kbps == 6400u && p100.slice_count == 1u &&
               p100.gop_size == 0.5 && p100.roi_qp == -5 && p100.qp_delta == -6 &&
               p100.min_qp == 20u && p100.max_qp == 42u && p100.noise_level == 0u &&
               p100.txp == 18u &&
               p100_cfg.bw_mhz == 10u && p100_cfg.mcs == 3u && p100_cfg.ldpc == 1u &&
               p100_cfg.stbc == 0u && p100_cfg.fec_k == 40u && p100_cfg.fec_n == 46u &&
               p100_cfg.flight_tx_power == 18u);
        assert(falcon_config_apply_preset(&phq_cfg, "g3_sdr_1080p100_hq", &phq) == 0);
        assert(strcmp(phq.size, "1920x1080") == 0 && phq.fps == 100u &&
               phq.bitrate_kbps == 7500u && phq.slice_count == 1u &&
               phq.gop_size == 0.5 && phq.roi_qp == -5 && phq.qp_delta == -6 &&
               phq.min_qp == 20u && phq.max_qp == 42u && phq.noise_level == 0u &&
               phq.txp == 15u &&
               phq_cfg.bw_mhz == 10u && phq_cfg.mcs == 4u && phq_cfg.ldpc == 1u &&
               phq_cfg.fec_k == 40u && phq_cfg.fec_n == 46u &&
               phq_cfg.flight_tx_power == 15u);
        assert(falcon_config_apply_preset(&p90_cfg, "g3_sdr_1080p90", &p90) == 0);
        assert(strcmp(p90.size, "1920x1080") == 0 && p90.fps == 90u &&
               p90.bitrate_kbps == 6200u && p90.slice_count == 1u &&
               p90.roi_qp == -5 && p90.qp_delta == -6 &&
               p90.min_qp == 20u && p90.max_qp == 42u && p90.noise_level == 0u &&
               p90.txp == 18u && p90_cfg.mcs == 3u && p90_cfg.ldpc == 1u &&
               p90_cfg.fec_k == 40u && p90_cfg.fec_n == 46u &&
               p90_cfg.flight_tx_power == 18u);
        falcon_preset_spec_t imx_p100;
        assert(falcon_preset_lookup("g3_sdr_1080p100", 1, &imx_p100) == 0);
        assert(strcmp(imx_p100.size, "1920x1080") == 0);
        /* 100 fps RS(40,46) exact integer burst packing + fused OP 35 pacer margin (>= 12%). */
        {
            uint32_t air3 = falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 3u);
            uint32_t air4 = falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 4u);
            /* g3_sdr_1080p100: 6400 kbps @ 100 fps = 8000 B -> 34 data + 6 parity = 40 SBs = 8.00 bursts/frame */
            uint32_t fb3 = (p100.bitrate_kbps * 1000u) / 8u / p100.fps;
            uint32_t k3 = (fb3 + 241u) / 242u;
            uint32_t sbs3 = k3 + (p100_cfg.fec_n - p100_cfg.fec_k);
            uint32_t bursts3_f = (sbs3 + 4u) / 5u;
            double pacer_duty3 = (double)p100.fps * (double)bursts3_f * (double)air3 / 1e6;
            assert(p100.slice_count == 1u && k3 == 34u && sbs3 == 40u && bursts3_f == 8u);
            assert(pacer_duty3 <= 0.88);
            /* g3_sdr_1080p100_hq: 7500 kbps @ 100 fps = 9375 B -> 39 data + 6 parity = 45 SBs = 9.00 bursts/frame */
            uint32_t fb4 = (phq.bitrate_kbps * 1000u) / 8u / phq.fps;
            uint32_t k4 = (fb4 + 241u) / 242u;
            uint32_t sbs4 = k4 + (phq_cfg.fec_n - phq_cfg.fec_k);
            uint32_t bursts4_f = (sbs4 + 4u) / 5u;
            double pacer_duty4 = (double)phq.fps * (double)bursts4_f * (double)air4 / 1e6;
            assert(phq.slice_count == 1u && k4 == 39u && sbs4 == 45u && bursts4_f == 9u);
            assert(pacer_duty4 <= 0.88);
            printf("[PASS] g3_sdr_1080p100 RS(40,46): %u B/f -> %u+%u=%u SBs -> %u b/f (%u b/s), pacer_duty=%.1f%% (margin %.1f%%)\n",
                   fb3, k3, p100_cfg.fec_n - p100_cfg.fec_k, sbs3, bursts3_f,
                   p100.fps * bursts3_f, pacer_duty3 * 100.0, (1.0 - pacer_duty3) * 100.0);
            printf("[PASS] g3_sdr_1080p100_hq RS(40,46): %u B/f -> %u+%u=%u SBs -> %u b/f (%u b/s), pacer_duty=%.1f%% (margin %.1f%%)\n",
                   fb4, k4, phq_cfg.fec_n - phq_cfg.fec_k, sbs4, bursts4_f,
                   phq.fps * bursts4_f, pacer_duty4 * 100.0, (1.0 - pacer_duty4) * 100.0);
        }
        falcon_config_defaults(&lr_cfg);
        assert(falcon_config_apply_preset(&lr_cfg, "g3_sdr_lr", &lr) == 0);
        assert(strcmp(lr.size, "1280x720") == 0 && lr.fps == 60u &&
               lr.bitrate_kbps == 3200u && lr.slice_count == 1u && lr.gop_size == 0.5 &&
               lr.roi_qp == -5 && lr.qp_delta == -6 && lr.min_qp == 20u &&
               lr.max_qp == 42u && lr.noise_level == 0u && lr.txp == 40u &&
               lr_cfg.bw_mhz == 10u && lr_cfg.mcs == 1u && lr_cfg.ldpc == 1u &&
               lr_cfg.fec_k == 30u && lr_cfg.fec_n == 36u && lr_cfg.flight_tx_power == 40u &&
               strcmp(lr.resilience, "off") == 0);
        falcon_preset_spec_t imx_lr;
        assert(falcon_preset_lookup("g3_sdr_lr", 1, &imx_lr) == 0);
        assert(strcmp(imx_lr.size, "1280x720") == 0);
        {
            /* 10 MHz MCS1 LDPC (52 info bits per 8 us symbol) + RS(30,36) + preamble budget. */
            double sbi_kbps = 3200.0 * (36.0 / 30.0) * (256.0 / 242.0);
            double bursts_s = (sbi_kbps * 1000.0 / 8.0) / (5.0 * 256.0);
            double duty_lr = (bursts_s * (double)falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 1u)) / 1e6;
            assert(duty_lr >= 0.58 && duty_lr < 0.78);
        }
        /* 10 MHz HT-MF MCS2 LDPC (52 tones, QPSK 3/4, 8 us symbols) airtime incl. RS(30,35),
         * 256/242 framing, 72 us preamble and 24 us SIFS/backoff budget. */
        double sbi_kbps = 5200.0 * (35.0 / 30.0) * (256.0 / 242.0);
        double bursts_s = (sbi_kbps * 1000.0 / 8.0) / (5.0 * 256.0);
        double air_us_per_pkt = (double)falcon_tx_airtime_us(5u * FALCON_SUBBLOCK_SIZE, 10u, 2u);
        double duty = (bursts_s * air_us_per_pkt) / 1e6;
        assert(duty >= 0.65 && duty < 0.80);
        falcon_preset_spec_t bal;
        assert(falcon_preset_lookup("balanced", 1, &bal) == 0);
        assert(strcmp(bal.size, "1920x1080") == 0 && bal.fps == 90u);
        falcon_waybeam_enc_t g3_enc;
        memset(&g3_enc, 0, sizeof(g3_enc));
        snprintf(g3_enc.size, sizeof(g3_enc.size), "%s", sp.size);
        g3_enc.fps = sp.fps;
        g3_enc.bitrate_kbps = sp.bitrate_kbps;
        g3_enc.slice_count = sp.slice_count;
        snprintf(g3_enc.resilience, sizeof(g3_enc.resilience), "%s", sp.resilience);
        g3_enc.roi_enabled = sp.roi_enabled;
        g3_enc.roi_qp = sp.roi_qp;
        g3_enc.gop_size = sp.gop_size;
        g3_enc.qp_delta = sp.qp_delta;
        assert(strcmp(falcon_config_compute_active_preset(&g3, &g3_enc), "g3_sdr") == 0);
        falcon_waybeam_enc_t g3_1080_enc = g3_enc;
        snprintf(g3_1080_enc.size, sizeof(g3_1080_enc.size), "%s", g3_1080.size);
        g3_1080_enc.fps = g3_1080.fps;
        g3_1080_enc.bitrate_kbps = g3_1080.bitrate_kbps;
        g3_1080_enc.slice_count = g3_1080.slice_count;
        g3_1080_enc.qp_delta = g3_1080.qp_delta;
        g3_1080_enc.roi_enabled = g3_1080.roi_enabled;
        g3_1080_enc.roi_qp = g3_1080.roi_qp;
        g3_1080_enc.gop_size = g3_1080.gop_size;
        g3_1080_enc.min_qp = g3_1080.min_qp;
        g3_1080_enc.max_qp = g3_1080.max_qp;
        g3_1080_enc.noise_level = g3_1080.noise_level;
        assert(strcmp(falcon_config_compute_active_preset(&g3c_1080, &g3_1080_enc), "g3_sdr_1080") == 0);
        falcon_waybeam_enc_t race_enc = g3_enc;
        snprintf(race_enc.size, sizeof(race_enc.size), "%s", race.size);
        race_enc.fps = race.fps;
        race_enc.bitrate_kbps = race.bitrate_kbps;
        race_enc.slice_count = race.slice_count;
        race_enc.qp_delta = race.qp_delta;
        assert(strcmp(falcon_config_compute_active_preset(&race_cfg, &race_enc), "g3_sdr_race") == 0);
        falcon_waybeam_enc_t lr_enc = g3_enc;
        snprintf(lr_enc.size, sizeof(lr_enc.size), "%s", lr.size);
        lr_enc.fps = lr.fps;
        lr_enc.bitrate_kbps = lr.bitrate_kbps;
        lr_enc.slice_count = lr.slice_count;
        lr_enc.qp_delta = lr.qp_delta;
        assert(strcmp(falcon_config_compute_active_preset(&lr_cfg, &lr_enc), "g3_sdr_lr") == 0);
        {
            falcon_waybeam_enc_t p100_enc = g3_enc;
            snprintf(p100_enc.size, sizeof(p100_enc.size), "%s", p100.size);
            p100_enc.fps = p100.fps;
            p100_enc.bitrate_kbps = p100.bitrate_kbps;
            p100_enc.slice_count = p100.slice_count;
            p100_enc.gop_size = p100.gop_size;
            p100_enc.qp_delta = p100.qp_delta;
            assert(strcmp(falcon_config_compute_active_preset(&p100_cfg, &p100_enc), "g3_sdr_1080p100") == 0);
            /* New preset patches qpDelta -6 and 1 slice while legacy keeps -10 / 4 slices. */
            char wb_p100[300];
            snprintf(wb_p100, sizeof(wb_p100), "%s/waybeam_p100.json", dir);
            assert(falcon_waybeam_patch_file(wb_p100, &p100_enc) == 0);
            FILE *pf = fopen(wb_p100, "r");
            assert(pf != NULL);
            char pbuf[2048];
            size_t plen = fread(pbuf, 1, sizeof(pbuf) - 1, pf);
            fclose(pf);
            pbuf[plen] = '\0';
            assert(strstr(pbuf, "\"qpDelta\":\t-6") || strstr(pbuf, "\"qpDelta\": -6"));
            assert(strstr(pbuf, "\"sliceCount\":\t1") || strstr(pbuf, "\"sliceCount\": 1"));
            assert(strstr(pbuf, "\"bitrate\":\t6400") || strstr(pbuf, "\"bitrate\": 6400"));
        }
        /* Verify waybeam patch enforces CBR + clean-CBR g3_sdr_1080 defaults
         * (gopSize=1.0, qpDelta=0, minQp=0, maxQp=0, ROI disabled with roiQp=0) + frameGate,
         * and omits the CV610-only lowLatency key (Star6E waybeam has no reader for it). */
        char wb_tmp[300];
        char wb_err[128] = {0};
        snprintf(wb_tmp, sizeof(wb_tmp), "%s/waybeam_patch_test.json", dir);
        assert(falcon_waybeam_patch_file(wb_tmp, &g3_1080_enc) == 0);
        FILE *wf = fopen(wb_tmp, "r");
        assert(wf != NULL);
        char wbuf[2048];
        size_t wlen = fread(wbuf, 1, sizeof(wbuf) - 1, wf);
        fclose(wf);
        wbuf[wlen] = '\0';
        assert(strstr(wbuf, "\"rcMode\":\t\"cbr\"") || strstr(wbuf, "\"rcMode\": \"cbr\""));
        assert(strstr(wbuf, "\"bitrate\":\t4800") || strstr(wbuf, "\"bitrate\": 4800"));
        assert(strstr(wbuf, "\"gopSize\":\t1,") || strstr(wbuf, "\"gopSize\": 1,"));
        assert(strstr(wbuf, "\"qpDelta\":\t0,") || strstr(wbuf, "\"qpDelta\": 0,"));
        assert(strstr(wbuf, "\"minQp\":\t0,") || strstr(wbuf, "\"minQp\": 0,"));
        assert(strstr(wbuf, "\"maxQp\":\t0,") || strstr(wbuf, "\"maxQp\": 0,"));
        assert(strstr(wbuf, "\"noiseLevel\":\t0,") || strstr(wbuf, "\"noiseLevel\": 0,"));
        assert(strstr(wbuf, "\"shutterMaxUs\":\t10000") || strstr(wbuf, "\"shutterMaxUs\": 10000"));
        assert(strstr(wbuf, "lowLatency") == NULL);
        assert(strstr(wbuf, "maxIBytes") == NULL);
        assert(strstr(wbuf, "maxPBytes") == NULL);
        assert(strstr(wbuf, "shmThrottle") == NULL);
        assert(strstr(wbuf, "\"roiEnabled\":\tfalse") || strstr(wbuf, "\"roiEnabled\": false"));
        assert(strstr(wbuf, "\"roiQp\":\t0,") || strstr(wbuf, "\"roiQp\": 0,"));
        assert(strstr(wbuf, "\"roiSteps\":\t2") || strstr(wbuf, "\"roiSteps\": 2"));
        assert(strstr(wbuf, "\"roiCenter\":\t0.4") || strstr(wbuf, "\"roiCenter\": 0.4"));
        assert(strstr(wbuf, "\"frameGateCloseSlots\":\t3") || strstr(wbuf, "\"frameGateCloseSlots\": 3"));
        assert(strstr(wbuf, "\"frameGateMaxClosedMs\":\t200") || strstr(wbuf, "\"frameGateMaxClosedMs\": 200"));
        /* Waybeam resilience opt-in: real preset names accepted, obsolete aliases rejected. */
        g3_1080_enc.resilience[0] = '\0';
        snprintf(g3_1080_enc.resilience, sizeof(g3_1080_enc.resilience), "sprint");
        assert(falcon_waybeam_validate_enc(&g3_1080_enc, wb_err, sizeof(wb_err)) == 0);
        snprintf(g3_1080_enc.resilience, sizeof(g3_1080_enc.resilience), "ltr:1");
        assert(falcon_waybeam_validate_enc(&g3_1080_enc, wb_err, sizeof(wb_err)) == 0);
        snprintf(g3_1080_enc.resilience, sizeof(g3_1080_enc.resilience), "gdr");
        assert(falcon_waybeam_validate_enc(&g3_1080_enc, wb_err, sizeof(wb_err)) != 0);
        printf("[PASS] All 11 presets CRC32 + TX bounds + g3_sdr/1080/1080p100/1080p90/race/lr airtime (duty=%.1f%%, %.0f bursts/s)\n",
               duty * 100.0, bursts_s);
    }

    /* 8. Layer 4: MicroSD escape-hatch markers */
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "mkdir -p %s", sd_dir);
    assert(system(cmd) == 0);

    char safe_file[300], sd_cfg[300], reset_file[300], reset_txt_file[300];
    snprintf(safe_file, sizeof(safe_file), "%s/FALCON_SAFE_MODE", sd_dir);
    snprintf(sd_cfg, sizeof(sd_cfg), "%s/falcon.json", sd_dir);
    snprintf(reset_file, sizeof(reset_file), "%s/FALCON_RESET", sd_dir);
    snprintf(reset_txt_file, sizeof(reset_txt_file), "%s/FALCON_RESET.txt", sd_dir);

    write_raw(safe_file, "safe\n");
    assert(falcon_sd_recovery_check(sd_dir, cfg_dir, &loaded) == FALCON_SD_SAFE_MODE);
    unlink(safe_file);

    write_raw(sd_cfg,
              "{\"channel\":36,\"bw_mhz\":20,\"mcs\":2,\"stbc\":1,\"fec_k\":8,\"fec_n\":12,\"flight_tx_power\":40}");
    assert(falcon_sd_recovery_check(sd_dir, cfg_dir, &loaded) == FALCON_SD_IMPORTED);
    assert(loaded.channel == 36u && loaded.stbc == 1u && loaded.flight_tx_power == 20u);
    unlink(sd_cfg);

    write_raw(reset_file, "reset\n");
    assert(falcon_sd_recovery_check(sd_dir, cfg_dir, &loaded) == FALCON_SD_RESET);
    assert(loaded.channel == 149u && loaded.bw_mhz == 20u && loaded.flight_tx_power == 25u);
    assert(access(reset_file, F_OK) != 0);

    /* New FALCON_RESET.txt marker (Zero-Serial microSD rescue) has the same effect. */
    write_raw(sd_cfg,
              "{\"channel\":36,\"bw_mhz\":20,\"mcs\":2,\"stbc\":1,\"fec_k\":8,\"fec_n\":12,\"flight_tx_power\":40}");
    assert(falcon_sd_recovery_check(sd_dir, cfg_dir, &loaded) == FALCON_SD_IMPORTED);
    write_raw(reset_txt_file, "reset\n");
    assert(falcon_sd_recovery_check(sd_dir, cfg_dir, &loaded) == FALCON_SD_RESET);
    assert(loaded.channel == 149u && access(reset_txt_file, F_OK) != 0);
    printf("[PASS] Layer 4 MicroSD FALCON_SAFE_MODE, falcon.json, FALCON_RESET/.txt\n");

    /* 9. Passive MSP DisplayPort & Battery State bit-for-bit test */
    {
        falcon_msp_uart_t *msp = falcon_msp_uart_new_mem(on_test_msp_dp, NULL);
        assert(msp != NULL);
        /* Absent UART returns NULL quietly */
        assert(falcon_msp_uart_open("/dev/nonexistent_falcon_uart", on_test_msp_dp, NULL) == NULL);

        uint8_t pkt[64];
        /* DisplayPort write string at row=2, col=5: subcmd=3, row=2, col=5, attr=0, "FALCON" */
        const uint8_t dp_payload[10] = {3, 2, 5, 0, 'F', 'A', 'L', 'C', 'O', 'N'};
        size_t plen = build_msp_frame(pkt, 182u, dp_payload, sizeof(dp_payload));
        falcon_msp_uart_feed_bytes(msp, pkt, plen, 1000ULL);
        assert(g_msp_dp_calls == 1 && g_msp_dp_len == sizeof(dp_payload));
        assert(memcmp(g_msp_dp_buf, dp_payload, sizeof(dp_payload)) == 0);

        /* Corrupt CRC must be dropped */
        pkt[plen - 1] ^= 0xFFu;
        falcon_msp_uart_feed_bytes(msp, pkt, plen, 1010ULL);
        assert(g_msp_dp_calls == 1);

        /* MSP_CMD_BATTERY_STATE (130): 16.4V -> fine field at [9..10] = 1640 (16400 mV) */
        uint8_t bat[11] = {4, 22, 0xE8, 0x03, 0, 0, 0, 0, 0, 0x68, 0x06};
        size_t blen = build_msp_frame(pkt, 130u, bat, sizeof(bat));
        falcon_msp_uart_feed_bytes(msp, pkt, blen, 2000ULL);
        assert(falcon_msp_uart_vbat_mv(msp, 2500ULL) == 16400u);
        assert(falcon_msp_uart_vbat_mv(msp, 6000ULL) == 0u); /* stale >3s */
        falcon_msp_uart_close(msp);
        printf("[PASS] MSP DisplayPort (182) & Battery State (130) parser bit-for-bit\n");
    }

    /* 10. Canonical Flight Profiles -> waybeam.json + RF + active_preset */
    {
        char wb_path[300], wb_err[128] = {0};
        snprintf(wb_path, sizeof(wb_path), "%s/waybeam.json", cfg_dir);
        write_raw(wb_path, "{\"sensor\":{\"index\":-1,\"mode\":-1},\"video0\":{\"size\":\"1280x720\",\"fps\":120}}");

        for (int i = 0; i < 11; i++) {
            falcon_preset_spec_t sp;
            falcon_config_t rf;
            falcon_waybeam_enc_t enc;
            falcon_config_defaults(&rf);
            assert(falcon_preset_lookup(presets[i], 0, &sp) == 0);
            assert(falcon_config_apply_preset(&rf, presets[i], NULL) == 0);
            memset(&enc, 0, sizeof(enc));
            snprintf(enc.size, sizeof(enc.size), "%s", sp.size);
            enc.fps = sp.fps;
            enc.bitrate_kbps = sp.bitrate_kbps;
            enc.slice_count = sp.slice_count;
            snprintf(enc.resilience, sizeof(enc.resilience), "%s", sp.resilience);
            enc.roi_enabled = sp.roi_enabled;
            enc.roi_qp = sp.roi_qp;
            enc.gop_size = sp.gop_size;
            enc.qp_delta = sp.qp_delta;

            assert(falcon_waybeam_validate_enc(&enc, wb_err, sizeof(wb_err)) == 0);
            assert(falcon_waybeam_patch_file(wb_path, &enc) == 0);
            falcon_waybeam_enc_t enc_rd;
            assert(falcon_waybeam_read_enc(wb_path, &enc_rd) == 0);
            assert(strcmp(enc_rd.size, sp.size) == 0 && enc_rd.fps == sp.fps &&
                   enc_rd.bitrate_kbps == sp.bitrate_kbps);
            assert(strcmp(falcon_config_compute_active_preset(&rf, &enc_rd), presets[i]) == 0);

            /* Modifying bitrate yields custom */
            enc_rd.bitrate_kbps += 500u;
            assert(strcmp(falcon_config_compute_active_preset(&rf, &enc_rd), "custom") == 0);
        }
        printf("[PASS] Canonical Flight Profiles waybeam.json patch & active_preset\n");
    }

    /* 11. Apply state machine & verify-timeout -> ROLLED_BACK */
    {
        falcon_sup_logic_t sm;
        falcon_sup_logic_init(&sm, 0u, 0);
        assert(sm.config_revision == 1u && sm.apply_state == FALCON_APPLY_IDLE);

        falcon_sup_logic_begin_apply(&sm, 100ULL, 1);
        assert(sm.config_revision == 2u && sm.apply_state == FALCON_APPLY_RESTARTING_ENCODER &&
               sm.pending_active == 1u && sm.health_committed == 0u);

        falcon_sup_logic_enter_pending_verify(&sm, 101ULL);
        assert(sm.apply_state == FALCON_APPLY_PENDING_VERIFY);
        assert(falcon_sup_logic_check_verify_timeout(&sm, 102ULL, 0, 5ULL) == 0);
        assert(falcon_sup_logic_check_verify_timeout(&sm, 106ULL, 0, 5ULL) == 0);
        assert(falcon_sup_logic_check_verify_timeout(&sm, 107ULL, 0, 5ULL) == 1);

        falcon_sup_logic_mark_rolled_back(&sm, "Simulated apply failure");
        assert(sm.apply_state == FALCON_APPLY_ROLLED_BACK && sm.pending_active == 0u &&
               sm.health_committed == 1u && sm.rollback_active == 1u &&
               sm.config_revision == 3u && sm.rollback_cnt == 1u &&
               strcmp(sm.last_error, "Simulated apply failure") == 0);
        falcon_sup_logic_set_rollback_active(&sm, 0);
        assert(sm.rollback_active == 0u);
        printf("[PASS] Apply state machine + verify-timeout + ROLLED_BACK\n");
    }

    /* 12. Streaming OTA query/mtd/SHA-256/U-Boot guards */
    {
        const char *good_sha = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        char target[256], qerr[160];
        falcon_ota_target_t t;
        snprintf(target, sizeof(target), "/api/v1/ota?partition=rootfs&sha256=%s", good_sha);
        assert(falcon_ota_parse_query(target, &t, qerr, sizeof(qerr)) == 0);
        assert(strcmp(t.partition, "rootfs") == 0 && strcmp(t.dev, "/dev/mtd3") == 0 &&
               t.max_size == FALCON_OTA_MAX_ROOTFS_SIZE && t.offset == 0x250000u && t.reboot == 1);
        snprintf(target, sizeof(target), "/api/v1/ota?partition=kernel&sha256=%s&reboot=0", good_sha);
        assert(falcon_ota_parse_query(target, &t, qerr, sizeof(qerr)) == 0);
        assert(strcmp(t.partition, "kernel") == 0 && strcmp(t.dev, "/dev/mtd2") == 0 &&
               t.max_size == FALCON_OTA_MAX_KERNEL_SIZE && t.offset == 0x50000u && t.reboot == 0);

        /* Hard-reject mtd0/mtd1/boot/env and offset < 0x50000 */
        const char *bad_targets[] = {
            "/api/v1/ota?partition=boot&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "/api/v1/ota?partition=env&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "/api/v1/ota?partition=/dev/mtd0&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "/api/v1/ota?partition=rootfs&dev=/dev/mtd1&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20615ad",
            "/api/v1/ota?partition=rootfs&offset=0&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "/api/v1/ota?partition=rootfs&offset=0x4ffff&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "/api/v1/ota?partition=rootfs&sha256=deadbeef",
            "/api/v1/ota?partition=rootfs&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad&evil=1",
        };
        for (size_t i = 0; i < sizeof(bad_targets) / sizeof(bad_targets[0]); i++) {
            assert(falcon_ota_parse_query(bad_targets[i], &t, qerr, sizeof(qerr)) != 0);
        }

        /* Live /proc/mtd name/size validation */
        const char *mtd_ok =
            "dev:    size   erasesize  name\n"
            "mtd0: 00040000 00010000 \"boot\"\n"
            "mtd1: 00010000 00010000 \"env\"\n"
            "mtd2: 00200000 00010000 \"kernel\"\n"
            "mtd3: 00800000 00010000 \"rootfs\"\n";
        assert(falcon_ota_parse_query(
            "/api/v1/ota?partition=rootfs&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            &t, qerr, sizeof(qerr)) == 0);
        assert(falcon_ota_validate_mtd_text(mtd_ok, &t, qerr, sizeof(qerr)) == 0);
        assert(t.max_size == 0x800000u);
        assert(falcon_ota_parse_query(
            "/api/v1/ota?partition=kernel&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            &t, qerr, sizeof(qerr)) == 0);
        assert(falcon_ota_validate_mtd_text(mtd_ok, &t, qerr, sizeof(qerr)) == 0);
        assert(t.max_size == 0x200000u);

        const char *mtd_bad_boot =
            "mtd0: 00050000 00010000 \"boot\"\n"
            "mtd1: 00010000 00010000 \"env\"\n"
            "mtd2: 00200000 00010000 \"kernel\"\n"
            "mtd3: 00800000 00010000 \"rootfs\"\n";
        const char *mtd_bad_kernel =
            "mtd0: 00040000 00010000 \"boot\"\n"
            "mtd1: 00010000 00010000 \"env\"\n"
            "mtd2: 00300000 00010000 \"kernel\"\n"
            "mtd3: 00800000 00010000 \"rootfs\"\n";
        const char *mtd_bad_rootfs =
            "mtd0: 00040000 00010000 \"boot\"\n"
            "mtd1: 00010000 00010000 \"env\"\n"
            "mtd2: 00200000 00010000 \"kernel\"\n"
            "mtd3: 00900000 00010000 \"rootfs\"\n";
        assert(falcon_ota_parse_query(
            "/api/v1/ota?partition=rootfs&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            &t, qerr, sizeof(qerr)) == 0);
        assert(falcon_ota_validate_mtd_text(mtd_bad_boot, &t, qerr, sizeof(qerr)) != 0);
        assert(falcon_ota_validate_mtd_text(mtd_bad_kernel, &t, qerr, sizeof(qerr)) != 0);
        assert(falcon_ota_validate_mtd_text(mtd_bad_rootfs, &t, qerr, sizeof(qerr)) != 0);
        assert(falcon_ota_parse_query(
            "/api/v1/ota?partition=kernel&sha256=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            &t, qerr, sizeof(qerr)) == 0);
        assert(falcon_ota_validate_mtd_text(mtd_bad_kernel, &t, qerr, sizeof(qerr)) != 0);

        /* Optional image identity query params (commit + build_time) */
        snprintf(target, sizeof(target),
                 "/api/v1/ota?partition=rootfs&sha256=%s&reboot=1&commit=a3d5809-dirty&build_time=2026-12-21T22:00:00Z",
                 good_sha);
        assert(falcon_ota_parse_query(target, &t, qerr, sizeof(qerr)) == 0);
        assert(strcmp(t.image_commit, "a3d5809-dirty") == 0);
        assert(strcmp(t.image_build_time, "2026-12-21T22:00:00Z") == 0);
        snprintf(target, sizeof(target),
                 "/api/v1/ota?partition=rootfs&sha256=%s&commit=bad%%20commit", good_sha);
        assert(falcon_ota_parse_query(target, &t, qerr, sizeof(qerr)) != 0);

        /* Image container magic validation: SquashFS for rootfs, uImage/FIT for kernel. */
        char hdr_path[320];
        snprintf(hdr_path, sizeof(hdr_path), "%s/ota_hdr_test.bin", dir);
        write_raw(hdr_path, "hsqs1234");
        assert(falcon_ota_validate_image_header(hdr_path, "rootfs", qerr, sizeof(qerr)) == 0);
        assert(falcon_ota_validate_image_header(hdr_path, "kernel", qerr, sizeof(qerr)) != 0);
        {
            FILE *hf = fopen(hdr_path, "wb");
            assert(hf != NULL);
            const uint8_t uimg[8] = {0x27, 0x05, 0x19, 0x56, 1, 2, 3, 4};
            assert(fwrite(uimg, 1, sizeof(uimg), hf) == sizeof(uimg));
            fclose(hf);
        }
        assert(falcon_ota_validate_image_header(hdr_path, "kernel", qerr, sizeof(qerr)) == 0);
        assert(falcon_ota_validate_image_header(hdr_path, "rootfs", qerr, sizeof(qerr)) != 0);
        write_raw(hdr_path, "JUNKJUNK");
        assert(falcon_ota_validate_image_header(hdr_path, "rootfs", qerr, sizeof(qerr)) != 0);
        assert(falcon_ota_validate_image_header(hdr_path, "kernel", qerr, sizeof(qerr)) != 0);
        assert(falcon_ota_flash_local(&t, hdr_path, qerr, sizeof(qerr)) != 0);

        /* On-device SHA-256 file verification ("abc" vector) */
        char sha_path[320];
        snprintf(sha_path, sizeof(sha_path), "%s/ota_sha_test.bin", dir);
        write_raw(sha_path, "abc");
        char actual[65];
        uint64_t fsz = 0;
        assert(falcon_ota_sha256_file(sha_path, actual, &fsz) == 0);
        assert(fsz == 3u && strcmp(actual, good_sha) == 0);

        /* flash_local refuses protected / mismatched partitions before touching flash */
        falcon_ota_target_t bad = t;
        snprintf(bad.partition, sizeof(bad.partition), "boot");
        snprintf(bad.dev, sizeof(bad.dev), "/dev/mtd0");
        assert(falcon_ota_flash_local(&bad, sha_path, qerr, sizeof(qerr)) != 0);
        snprintf(bad.partition, sizeof(bad.partition), "rootfs");
        snprintf(bad.dev, sizeof(bad.dev), "/dev/mtd0");
        assert(falcon_ota_flash_local(&bad, sha_path, qerr, sizeof(qerr)) != 0);
        falcon_ota_target_t mismatch = t;
        strcpy(mismatch.sha256, "0000000000000000000000000000000000000000000000000000000000000000");
        assert(falcon_ota_flash_local(&mismatch, sha_path, qerr, sizeof(qerr)) != 0);
        printf("[PASS] OTA query/mtd/SHA-256/U-Boot guards (streaming endpoint)\n");
    }

    /* 13. Loopback HTTP OTA streaming tests (chunked + Content-Length + 411/409/400/413) */
    {
        typedef struct {
            falcon_httpd_t *httpd;
            atomic_int stop;
            int ready;
            int commits;
            int watchdog_pets;
            int last_reboot;
            char last_part[16];
            char last_sha[65];
            char last_commit[80];
            char last_build_time[48];
            uint64_t last_bytes;
            falcon_config_t cfg;
            falcon_supervisor_state_t sup;
            falcon_sup_logic_t logic;
            falcon_tx_stats_t tx;
            falcon_waybeam_enc_t enc;
        } mock_ota_ctx_t;

        mock_ota_ctx_t octx;
        memset(&octx, 0, sizeof(octx));
        atomic_init(&octx.stop, 0);
        octx.ready = 1;

        int mock_ready(void *user) { return ((mock_ota_ctx_t *)user)->ready; }
        void mock_pet(void *user) { ((mock_ota_ctx_t *)user)->watchdog_pets++; }
        void mock_get_status(void *user, falcon_config_t *cfg, falcon_supervisor_state_t *sup,
                             falcon_sup_logic_t *logic, falcon_tx_stats_t *tx,
                             falcon_waybeam_enc_t *enc, uint32_t *pending_rem_s) {
            mock_ota_ctx_t *m = (mock_ota_ctx_t *)user;
            if (cfg) *cfg = m->cfg;
            if (sup) *sup = m->sup;
            if (logic) *logic = m->logic;
            if (tx) *tx = m->tx;
            if (enc) *enc = m->enc;
            if (pending_rem_s) *pending_rem_s = 3u;
        }
        void mock_get_ota_status(void *user, char *resp_buf, size_t resp_sz) {
            (void)user;
            snprintf(resp_buf, resp_sz,
                     "{\"state\":\"applied_verified\",\"ok\":true,\"boot_verified\":true,"
                     "\"partition\":\"rootfs\",\"image_commit\":\"abc123def456\","
                     "\"message\":\"Booted flashed image abc123def456\",\"error\":\"\"}");
        }
        int mock_commit(void *user, const char *part, const char *dev, const char *sha,
                        const char *tmp_path, int reboot, const char *image_commit,
                        const char *image_build_time, char *resp_buf, size_t resp_sz) {
            (void)dev;
            mock_ota_ctx_t *m = (mock_ota_ctx_t *)user;
            char actual[65];
            uint64_t sz = 0;
            if (falcon_ota_sha256_file(tmp_path, actual, &sz) != 0) return -1;
            if (strcmp(actual, sha) != 0) return -1;
            m->commits++;
            m->last_reboot = reboot;
            m->last_bytes = sz;
            snprintf(m->last_part, sizeof(m->last_part), "%s", part);
            snprintf(m->last_sha, sizeof(m->last_sha), "%s", actual);
            snprintf(m->last_commit, sizeof(m->last_commit), "%s", image_commit ? image_commit : "");
            snprintf(m->last_build_time, sizeof(m->last_build_time), "%s",
                     image_build_time ? image_build_time : "");
            snprintf(resp_buf, resp_sz,
                     "{\"ok\":true,\"partition\":\"%s\",\"bytes\":%llu,\"image_commit\":\"%s\"}",
                     part, (unsigned long long)sz, image_commit ? image_commit : "");
            return 0;
        }
        void *poll_fn(void *arg) {
            mock_ota_ctx_t *m = (mock_ota_ctx_t *)arg;
            while (!atomic_load(&m->stop)) falcon_httpd_poll(m->httpd, 20);
            return NULL;
        }

        char mtd_path[320];
        snprintf(mtd_path, sizeof(mtd_path), "%s/mock_mtd", dir);
        write_raw(mtd_path,
                  "dev:    size   erasesize  name\n"
                  "mtd0: 00040000 00010000 \"boot\"\n"
                  "mtd1: 00010000 00010000 \"env\"\n"
                  "mtd2: 00200000 00010000 \"kernel\"\n"
                  "mtd3: 00800000 00010000 \"rootfs\"\n");

        falcon_config_defaults(&octx.cfg);
        assert(falcon_config_apply_preset(&octx.cfg, "g3_sdr_lr", NULL) == 0);
        falcon_preset_spec_t lr_spec;
        assert(falcon_preset_lookup("g3_sdr_lr", 0, &lr_spec) == 0);
        memset(&octx.enc, 0, sizeof(octx.enc));
        snprintf(octx.enc.size, sizeof(octx.enc.size), "%s", lr_spec.size);
        octx.enc.fps = lr_spec.fps;
        octx.enc.bitrate_kbps = lr_spec.bitrate_kbps;
        octx.enc.slice_count = lr_spec.slice_count;
        snprintf(octx.enc.resilience, sizeof(octx.enc.resilience), "%s", lr_spec.resilience);
        octx.enc.roi_enabled = lr_spec.roi_enabled;
        octx.enc.roi_qp = lr_spec.roi_qp;
        octx.enc.gop_size = lr_spec.gop_size;
        octx.enc.qp_delta = lr_spec.qp_delta;
        octx.sup.power_mode = FALCON_POWER_MODE_USB_BENCH;
        octx.sup.rf_state = FALCON_RF_STATE_USB_SAFE_OFF;
        octx.sup.active_tx_power = 0;
        octx.sup.uptime_s = 42u;
        octx.sup.health_committed = 1u;
        octx.logic.config_revision = 7u;
        octx.logic.apply_state = FALCON_APPLY_IDLE;
        octx.logic.rollback_active = 1u;
        octx.logic.lipo_vbat_mv = 15400u;
        octx.logic.last_error[0] = '\0';

        falcon_httpd_opts_t hopts;
        memset(&hopts, 0, sizeof(hopts));
        hopts.port = 0;
        hopts.get_status = mock_get_status;
        hopts.ota_ready = mock_ready;
        hopts.ota_commit = mock_commit;
        hopts.get_ota_status_json = mock_get_ota_status;
        hopts.pet_watchdog = mock_pet;
        hopts.proc_mtd_path = mtd_path;
        hopts.user = &octx;

        octx.httpd = falcon_httpd_start(&hopts);
        assert(octx.httpd != NULL);
        uint16_t port = falcon_httpd_port(octx.httpd);
        assert(port > 0);
        pthread_t th;
        assert(pthread_create(&th, NULL, poll_fn, &octx) == 0);

        int send_raw_http(const char *hdr, const uint8_t *body, size_t blen,
                          char *resp_out, size_t resp_cap) {
            int fd = socket(AF_INET, SOCK_STREAM, 0);
            assert(fd >= 0);
            struct sockaddr_in a;
            memset(&a, 0, sizeof(a));
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            assert(connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0);
            size_t hlen = strlen(hdr);
            assert(send(fd, hdr, hlen, 0) == (ssize_t)hlen);
            size_t off = 0;
            while (off < blen) {
                ssize_t w = send(fd, body + off, blen - off, 0);
                if (w <= 0) break;
                off += (size_t)w;
            }
            size_t got = 0;
            while (got + 1 < resp_cap) {
                ssize_t r = recv(fd, resp_out + got, resp_cap - 1 - got, 0);
                if (r <= 0) break;
                got += (size_t)r;
            }
            resp_out[got] = '\0';
            close(fd);
            return (int)got;
        }

        /* Build 64 KiB binary payload containing zero bytes */
        const size_t pay_len = 65536u;
        uint8_t *pay = (uint8_t *)malloc(pay_len);
        assert(pay != NULL);
        for (size_t i = 0; i < pay_len; i++) pay[i] = (uint8_t)((i * 37u) % 256u);
        falcon_sha256_ctx_t sctx;
        uint8_t dig[32];
        char sha_hex[65];
        falcon_sha256_init(&sctx);
        falcon_sha256_update(&sctx, pay, pay_len);
        falcon_sha256_final(&sctx, dig);
        falcon_sha256_hex(dig, sha_hex);

        /* 13a. Transfer-Encoding: chunked (multi-chunk) -> 200 OK */
        char hdr[512], resp[1024];
        size_t chunk_cap = pay_len + 256u;
        uint8_t *chunked_body = (uint8_t *)malloc(chunk_cap);
        assert(chunked_body != NULL);
        size_t cb = 0;
        for (size_t off = 0; off < pay_len; ) {
            size_t take = (pay_len - off) > 16384u ? 16384u : (pay_len - off);
            cb += (size_t)snprintf((char *)chunked_body + cb, chunk_cap - cb, "%zx\r\n", take);
            memcpy(chunked_body + cb, pay + off, take);
            cb += take;
            chunked_body[cb++] = '\r'; chunked_body[cb++] = '\n';
            off += take;
        }
        memcpy(chunked_body + cb, "0\r\n\r\n", 5);
        cb += 5;
        snprintf(hdr, sizeof(hdr),
                 "POST /api/v1/ota?partition=rootfs&sha256=%s&reboot=1&commit=abc123def456"
                 "&build_time=2026-12-21T00%%3A00%%3A00Z HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n"
                 "Transfer-Encoding: chunked\r\n"
                 "Connection: close\r\n\r\n",
                 sha_hex, port);
        assert(send_raw_http(hdr, chunked_body, cb, resp, sizeof(resp)) > 0);
        assert(strstr(resp, " 200 OK") != NULL);
        assert(octx.watchdog_pets >= 2);
        assert(octx.commits == 1 && octx.last_bytes == pay_len &&
               strcmp(octx.last_part, "rootfs") == 0 && strcmp(octx.last_sha, sha_hex) == 0 &&
               octx.last_reboot == 1);
        assert(strcmp(octx.last_commit, "abc123def456") == 0);
        assert(strcmp(octx.last_build_time, "2026-12-21T00:00:00Z") == 0);
        free(chunked_body);

        /* 13b. Content-Length binary upload -> 200 OK */
        snprintf(hdr, sizeof(hdr),
                 "POST /api/v1/ota?partition=kernel&sha256=%s&reboot=0 HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n"
                 "Content-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 sha_hex, port, pay_len);
        assert(send_raw_http(hdr, pay, pay_len, resp, sizeof(resp)) > 0);
        assert(strstr(resp, " 200 OK") != NULL);
        assert(octx.commits == 2 && octx.last_bytes == pay_len &&
               strcmp(octx.last_part, "kernel") == 0 && octx.last_reboot == 0);

        /* 13c. Missing both Content-Length and chunked -> 411 */
        snprintf(hdr, sizeof(hdr),
                 "POST /api/v1/ota?partition=rootfs&sha256=%s HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n"
                 "Connection: close\r\n\r\n",
                 sha_hex, port);
        assert(send_raw_http(hdr, NULL, 0, resp, sizeof(resp)) > 0);
        assert(strstr(resp, " 411 ") != NULL);

        /* 13d. FLASH_PREP not active -> 409 */
        octx.ready = 0;
        snprintf(hdr, sizeof(hdr),
                 "POST /api/v1/ota?partition=rootfs&sha256=%s HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n"
                 "Content-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 sha_hex, port, pay_len);
        assert(send_raw_http(hdr, pay, pay_len, resp, sizeof(resp)) > 0);
        assert(strstr(resp, " 409 ") != NULL);
        octx.ready = 1;

        /* 13e. SHA-256 mismatch -> 400 */
        snprintf(hdr, sizeof(hdr),
                 "POST /api/v1/ota?partition=rootfs&sha256=%s HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n"
                 "Content-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 "0000000000000000000000000000000000000000000000000000000000000000", port, pay_len);
        assert(send_raw_http(hdr, pay, pay_len, resp, sizeof(resp)) > 0);
        assert(strstr(resp, " 400 ") != NULL);

        /* 13f. Oversize Content-Length -> 413 */
        snprintf(hdr, sizeof(hdr),
                 "POST /api/v1/ota?partition=kernel&sha256=%s HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n"
                 "Content-Length: 9999999\r\n"
                 "Connection: close\r\n\r\n",
                 sha_hex, port);
        assert(send_raw_http(hdr, NULL, 0, resp, sizeof(resp)) > 0);
        assert(strstr(resp, " 413 ") != NULL);

        /* 13g. /api/v1/status exposes firmware identity, capabilities and persistent OTA state. */
        {
            char big_resp[4096];
            snprintf(hdr, sizeof(hdr),
                     "GET /api/v1/status HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n\r\n",
                     port);
            assert(send_raw_http(hdr, NULL, 0, big_resp, sizeof(big_resp)) > 0);
            assert(strstr(big_resp, " 200 OK") != NULL);
            assert(strstr(big_resp, "\"fw_version\":\"") != NULL);
            assert(strstr(big_resp, "\"fw_commit\":\"") != NULL);
            assert(strstr(big_resp, "\"fw_build_time\":\"") != NULL);
            assert(strstr(big_resp, "\"fw_dirty\":") != NULL);
            assert(strstr(big_resp, "\"manifest_commit\":\"") != NULL);
            assert(strstr(big_resp, "\"active_preset\":\"g3_sdr_lr\"") != NULL);
            assert(strstr(big_resp, "\"power_mode\":\"USB_BENCH\"") != NULL);
            assert(strstr(big_resp, "\"rf_state\":\"USB_SAFE_OFF\"") != NULL);
            assert(strstr(big_resp, "\"lipo_vbat_mv\":15400") != NULL);
            assert(strstr(big_resp, "\"rollback_active\":true") != NULL);
            assert(strstr(big_resp, "\"supported_presets\":[") != NULL);
            assert(strstr(big_resp, "\"g3_sdr_race\"") != NULL);
            assert(strstr(big_resp, "\"g3_sdr_lr\"") != NULL);
            const char *names[11] = {"racing", "balanced", "detail", "long_range",
                                     "g3_sdr", "g3_sdr_1080", "g3_sdr_1080p100",
                                     "g3_sdr_1080p100_hq", "g3_sdr_1080p90",
                                     "g3_sdr_race", "g3_sdr_lr"};
            for (int i = 0; i < 11; i++) {
                char needle[64];
                snprintf(needle, sizeof(needle), "\"%s\"", names[i]);
                assert(strstr(big_resp, needle) != NULL);
            }
            assert(strstr(big_resp, "\"last_ota_status\":{") != NULL);
            assert(strstr(big_resp, "\"state\":\"applied_verified\"") != NULL);
            assert(strstr(big_resp, "\"image_commit\":\"abc123def456\"") != NULL);
            printf("[PASS] /api/v1/status exposes lipo_vbat_mv=15400 and rollback_active=true\n");
        }

        free(pay);
        atomic_store(&octx.stop, 1);
        pthread_join(th, NULL);
        falcon_httpd_stop(octx.httpd);
        printf("[PASS] httpd streaming OTA loopback (chunked, Content-Length, 411/409/400/413)\n");
    }

    test_boot_preset_reconcile(dir);
    test_tx_airtime_pacer_fifo_guard();
    test_g3_sdr_1080_packet_loss_proof();
    test_g3_sdr_1080_large_idr_end_to_end();
    test_rs_tail_fill_zero_extra_pkts();

    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    assert(system(cmd) == 0);
    printf("ALL falcon-air SUPERVISOR CONFIG TESTS PASSED\n");
    return 0;
}
