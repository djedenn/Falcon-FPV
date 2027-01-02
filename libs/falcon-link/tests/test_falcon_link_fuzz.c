/* Deterministic corrupt-RF / malformed-input fuzz suite for falcon-link.
 * Built and run by `make test`; meant to run under ASan + UBSan.
 * Wire format is untouched: every test only feeds hostile bytes into the parsers. */
#define _POSIX_C_SOURCE 200809L

#include "falcon_link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_rng = 0x9E3779B9u;

static uint32_t rng_next(void)
{
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

static uint32_t rng_range(uint32_t n)
{
    return n ? rng_next() % n : 0;
}

static void fail(const char *what, int line)
{
    fprintf(stderr, "FAIL fuzz line %d: %s\n", line, what);
    exit(1);
}

#define CHECK(expr) do { if (!(expr)) fail(#expr, __LINE__); } while (0)

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void fix_crc(uint8_t *sb)
{
    put_be16(sb + FALCON_HDR_SIZE + FALCON_PAYLOAD_SIZE,
             falcon_crc16_ccitt(sb, FALCON_HDR_SIZE + FALCON_PAYLOAD_SIZE));
}

typedef struct {
    uint64_t blocks;
    uint64_t bytes;
    size_t max_len;
    int bad_cb;
    uint8_t last[FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE];
    size_t last_len;
    uint8_t last_stream;
    uint8_t last_flags;
    uint32_t last_id;
} fuzz_sink_t;

static void fuzz_cb(uint32_t block_id, uint8_t stream_id, uint8_t flags,
                    const uint8_t *data, size_t len, void *user)
{
    fuzz_sink_t *s = (fuzz_sink_t *)user;
    if (!data || len == 0 || len > sizeof s->last) {
        s->bad_cb++;
        return;
    }
    s->blocks++;
    s->bytes += len;
    if (len > s->max_len) s->max_len = len;
    if (len <= sizeof s->last) {
        memcpy(s->last, data, len);
        s->last_len = len;
        s->last_stream = stream_id;
        s->last_flags = flags;
        s->last_id = block_id;
    }
}

/* Every field validator must reject the mutation even when the CRC16 is valid. */
static void test_header_validation(void)
{
    uint8_t payload[7 * FALCON_PAYLOAD_SIZE + 130];
    for (size_t i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)rng_next();
    uint8_t blk[10 * FALCON_SUBBLOCK_SIZE];
    int n = falcon_block_encode(0x12345678u, FALCON_STREAM_VIDEO,
                                FALCON_FLAG_IDR | FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                8, 10, 1, payload, sizeof payload, blk, 10);
    CHECK(n == 10);

    uint8_t sb[FALCON_SUBBLOCK_SIZE];
    memcpy(sb, blk, sizeof sb);
    falcon_sbi_hdr_t hdr;
    const uint8_t *pay = NULL;
    CHECK(falcon_sbi_validate_subblock(sb, &hdr, &pay) == 0);
    CHECK(hdr.magic == FALCON_MAGIC && hdr.fec_k == 8 && hdr.fec_n == 10 && hdr.sub_idx == 0);

#define REJECT_MUTATION(edit) do { \
        uint8_t m[FALCON_SUBBLOCK_SIZE]; \
        memcpy(m, blk, sizeof m); \
        edit; \
        fix_crc(m); \
        CHECK(falcon_sbi_validate_subblock(m, &hdr, &pay) != 0); \
    } while (0)

    /* bad magic (with recomputed CRC) */
    REJECT_MUTATION(m[0] = 0x00);
    REJECT_MUTATION(m[1] = 0x1D);
    REJECT_MUTATION(m[0] = 0xFB);
    /* unsupported version nibble */
    REJECT_MUTATION(m[2] = (uint8_t)((1u << 4) | 0x0F));
    REJECT_MUTATION(m[2] = (uint8_t)((3u << 4) | 0x0F));
    REJECT_MUTATION(m[2] = (uint8_t)((15u << 4) | 0x0F));
    REJECT_MUTATION(m[2] = 0x0F);
    /* fec_k == 0 */
    REJECT_MUTATION(m[9] = 0);
    /* fec_k > fec_n */
    REJECT_MUTATION(m[9] = 11);
    /* fec_k > FALCON_FEC_MAX_K and fec_n > FALCON_FEC_MAX_N */
    REJECT_MUTATION(m[9] = FALCON_FEC_MAX_K + 1u);
    REJECT_MUTATION(m[10] = FALCON_FEC_MAX_N + 1u);
    REJECT_MUTATION(m[10] = 255);
    /* sub_idx >= fec_n */
    REJECT_MUTATION(m[8] = 10);
    REJECT_MUTATION(m[8] = 255);
    /* valid_len > 242 */
    REJECT_MUTATION(m[11] = 243);
    REJECT_MUTATION(m[11] = 255);

    /* negative control: legal field changes with a fixed CRC are accepted */
    {
        uint8_t m[FALCON_SUBBLOCK_SIZE];
        memcpy(m, blk, sizeof m);
        m[11] = 242;
        fix_crc(m);
        CHECK(falcon_sbi_validate_subblock(m, &hdr, &pay) == 0 && hdr.valid_len == 242);
    }

    /* flipped CRC16 bits: every single-bit flip in the CRC or the body is rejected */
    for (unsigned bit = 0; bit < 16; bit++) {
        uint8_t m[FALCON_SUBBLOCK_SIZE];
        memcpy(m, blk, sizeof m);
        m[FALCON_HDR_SIZE + FALCON_PAYLOAD_SIZE + (bit >> 3)] ^= (uint8_t)(1u << (bit & 7u));
        CHECK(falcon_sbi_validate_subblock(m, &hdr, &pay) != 0);
    }
    for (unsigned trial = 0; trial < 512; trial++) {
        uint8_t m[FALCON_SUBBLOCK_SIZE];
        memcpy(m, blk, sizeof m);
        size_t pos = rng_range(FALCON_SUBBLOCK_SIZE);
        m[pos] ^= (uint8_t)(1u << rng_range(8));
        CHECK(falcon_sbi_validate_subblock(m, &hdr, &pay) != 0);
    }

    /* null pointers */
    CHECK(falcon_sbi_validate_subblock(NULL, &hdr, &pay) == -1);
    CHECK(falcon_sbi_validate_subblock(sb, NULL, &pay) == -1);
    printf("[PASS] fuzz: SBI header field validation + flipped CRC16 bits\n");
}

static void count_cb(const falcon_sbi_hdr_t *hdr, const uint8_t *payload, void *user)
{
    (void)hdr;
    (void)payload;
    (*(int *)user)++;
}

/* Truncated packets (0..255 bytes): no read past pkt_len, no callback, 0 accepted. */
static void test_truncated_packets(void)
{
    uint8_t payload[242];
    memset(payload, 0xA5, sizeof payload);
    uint8_t blk[2 * FALCON_SUBBLOCK_SIZE];
    CHECK(falcon_block_encode(7, FALCON_STREAM_VIDEO, FALCON_FLAG_SOF, 1, 2, 1,
                              payload, sizeof payload, blk, 2) == 2);
    uint8_t *exact = (uint8_t *)malloc(FALCON_SUBBLOCK_SIZE);
    CHECK(exact != NULL);
    memcpy(exact, blk, FALCON_SUBBLOCK_SIZE);
    for (size_t len = 0; len < FALCON_SUBBLOCK_SIZE; len++) {
        int cb_calls = 0;
        CHECK(falcon_sbi_parse_packet(exact, len, count_cb, &cb_calls) == 0);
        CHECK(cb_calls == 0);
        falcon_rx_ctx_t rx;
        fuzz_sink_t sink;
        memset(&sink, 0, sizeof sink);
        falcon_rx_init(&rx, fuzz_cb, &sink);
        CHECK(falcon_rx_feed_packet(&rx, exact, len) == 0);
        CHECK(falcon_rx_feed_raw_payload(&rx, exact, len) == 0);
        CHECK(sink.blocks == 0 && sink.bad_cb == 0);
    }
    CHECK(falcon_sbi_parse_packet(NULL, 256, count_cb, NULL) == 0);
    CHECK(falcon_rx_feed_packet(NULL, exact, 256) == 0);
    CHECK(falcon_rx_feed_packet(&(falcon_rx_ctx_t){0}, NULL, 256) == 0);
    free(exact);
    printf("[PASS] fuzz: truncated packets 0..255 bytes\n");
}

/* Extreme but valid RS parameters still round-trip, and hostile API calls fail soft. */
static void test_extreme_rs_params(void)
{
    static const uint8_t pairs[][2] = {
        {1, 1}, {1, 2}, {1, 64}, {32, 32}, {32, 64}, {48, 53}, {56, 64}, {2, 64}, {16, 24}, {31, 33},
    };
    static uint8_t payload[FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE];
    static uint8_t blk[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
    for (size_t p = 0; p < sizeof pairs / sizeof pairs[0]; p++) {
        uint8_t k = pairs[p][0], n = pairs[p][1];
        /* keep_fixed_k needs payload longer than (k-1) full shards, as on the air link */
        size_t minimum = (size_t)(k - 1u) * FALCON_PAYLOAD_SIZE + 1u;
        if (p == 0) minimum = 1;
        size_t len = minimum + (size_t)rng_range((uint32_t)((size_t)k * FALCON_PAYLOAD_SIZE - minimum + 1u));
        if (p == 3) len = (size_t)k * FALCON_PAYLOAD_SIZE;
        for (size_t i = 0; i < len; i++) payload[i] = (uint8_t)rng_next();
        int nsb = falcon_block_encode(1000u + (uint32_t)p, FALCON_STREAM_VIDEO,
                                      FALCON_FLAG_SOF | FALCON_FLAG_EOF | FALCON_FLAG_IDR,
                                      k, n, 1, payload, len, blk, FALCON_FEC_MAX_N);
        CHECK(nsb == (int)n);
        falcon_rx_ctx_t rx;
        fuzz_sink_t sink;
        memset(&sink, 0, sizeof sink);
        falcon_rx_init(&rx, fuzz_cb, &sink);
        size_t accepted = falcon_rx_feed_packet(&rx, blk, (size_t)nsb * FALCON_SUBBLOCK_SIZE);
        CHECK(accepted == (size_t)nsb);
        CHECK(sink.blocks == 1 && sink.last_len == len && sink.last_id == 1000u + (uint32_t)p);
        CHECK(memcmp(sink.last, payload, len) == 0);
    }
    /* adaptive k: any tiny payload round-trips exactly */
    for (uint32_t t = 0; t < 64; t++) {
        uint8_t k = 8, n = 10;
        size_t len = 1 + (size_t)rng_range(FALCON_PAYLOAD_SIZE);
        for (size_t i = 0; i < len; i++) payload[i] = (uint8_t)rng_next();
        int nsb = falcon_block_encode(2000u + t, FALCON_STREAM_VIDEO, FALCON_FLAG_SOF, k, n, 0,
                                      payload, len, blk, FALCON_FEC_MAX_N);
        CHECK(nsb > 0 && nsb <= (int)n);
        falcon_rx_ctx_t rx;
        fuzz_sink_t sink;
        memset(&sink, 0, sizeof sink);
        falcon_rx_init(&rx, fuzz_cb, &sink);
        CHECK(falcon_rx_feed_packet(&rx, blk, (size_t)nsb * FALCON_SUBBLOCK_SIZE) > 0);
        CHECK(sink.blocks == 1 && sink.last_len == len && memcmp(sink.last, payload, len) == 0);
    }

    /* malformed encoder calls */
    CHECK(falcon_block_encode(1, 0, 0, 0, 10, 0, payload, 1, blk, 10) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 9, 7, 0, payload, 1, blk, 20) == -1);
    CHECK(falcon_block_encode(1, 0, 0, FALCON_FEC_MAX_K + 1u, 60, 0, payload, 1, blk, 64) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 1, 65, 0, payload, 1, blk, 64) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 1, 2, 0, NULL, 1, blk, 2) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 1, 2, 0, payload, FALCON_PAYLOAD_SIZE + 1, blk, 2) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 1, 2, 0, payload, 1, blk, 1) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 1, 2, 0, payload, 0, blk, 2) == 2);  /* empty payload allowed (k 1) */
    /* fixed k refuses payloads that would leave an empty shard after a partial one */
    CHECK(falcon_block_encode(1, 0, 0, 8, 10, 1, payload, 0, blk, 10) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 8, 10, 1, payload, 7u * FALCON_PAYLOAD_SIZE - 1u, blk, 10) == -1);
    CHECK(falcon_block_encode(1, 0, 0, 8, 10, 1, payload, 7u * FALCON_PAYLOAD_SIZE, blk, 10) == 10);

    /* hostile RS API calls */
    falcon_rs_t rs;
    CHECK(falcon_rs_init(&rs, 0, 2) == -1);
    CHECK(falcon_rs_init(&rs, 4, 3) == -1);
    CHECK(falcon_rs_init(&rs, FALCON_FEC_MAX_K + 1u, 60) == -1);
    CHECK(falcon_rs_init(&rs, 2, 65) == -1);
    CHECK(falcon_rs_init(NULL, 2, 4) == -1);
    CHECK(falcon_rs_init(&rs, 4, 6) == 0);

    uint8_t shards[6][FALCON_PAYLOAD_SIZE];
    uint8_t out[4][FALCON_PAYLOAD_SIZE];
    memset(shards, 0x5A, sizeof shards);
    const uint8_t *dp[4] = { shards[0], shards[1], NULL, shards[3] };
    uint8_t *pp[3] = { shards[4], shards[5], NULL };
    CHECK(falcon_rs_encode(&rs, dp, pp, FALCON_PAYLOAD_SIZE) == -1);       /* null data shard */
    pp[2] = out[0];
    CHECK(falcon_rs_encode(&rs, dp, pp, FALCON_PAYLOAD_SIZE) == -1);       /* null parity shard */
    CHECK(falcon_rs_encode(NULL, dp, pp, FALCON_PAYLOAD_SIZE) == -1);
    CHECK(falcon_rs_encode(&rs, NULL, pp, FALCON_PAYLOAD_SIZE) == -1);
    const uint8_t *valid_dp[4] = { shards[0], shards[1], shards[2], shards[3] };
    CHECK(falcon_rs_encode(&rs, valid_dp, pp, FALCON_PAYLOAD_SIZE) == 0);

    uint8_t idx[4] = { 0, 1, 2, 3 };
    const uint8_t *rxp[4] = { shards[0], shards[1], shards[2], shards[3] };
    uint8_t *op[4] = { out[0], out[1], out[2], out[3] };
    CHECK(falcon_rs_decode(NULL, rxp, idx, op, FALCON_PAYLOAD_SIZE) == -1);
    CHECK(falcon_rs_decode(&rs, NULL, idx, op, FALCON_PAYLOAD_SIZE) == -1);
    CHECK(falcon_rs_decode(&rs, rxp, NULL, op, FALCON_PAYLOAD_SIZE) == -1);
    CHECK(falcon_rs_decode(&rs, rxp, idx, NULL, FALCON_PAYLOAD_SIZE) == -1);
    /* duplicate / out-of-range index */
    idx[3] = 0;
    CHECK(falcon_rs_decode(&rs, rxp, idx, op, FALCON_PAYLOAD_SIZE) == -1);
    idx[3] = 6;
    CHECK(falcon_rs_decode(&rs, rxp, idx, op, FALCON_PAYLOAD_SIZE) == -1);
    /* null shard or null output shard */
    idx[3] = 3;
    rxp[2] = NULL;
    CHECK(falcon_rs_decode(&rs, rxp, idx, op, FALCON_PAYLOAD_SIZE) == -1);
    rxp[2] = shards[2];
    op[2] = NULL;
    CHECK(falcon_rs_decode(&rs, rxp, idx, op, FALCON_PAYLOAD_SIZE) == -1);
    op[2] = out[2];
    /* systematic erasure path with parity recovery and a null output buffer */
    uint8_t eidx[4] = { 1, 2, 3, 4 };
    const uint8_t *erx[4] = { shards[1], shards[2], shards[3], shards[4] };
    uint8_t *eop[4] = { out[0], out[1], out[2], out[3] };
    eop[3] = NULL;
    CHECK(falcon_rs_decode(&rs, erx, eidx, eop, FALCON_PAYLOAD_SIZE) == -1);
    eop[3] = out[3];
    CHECK(falcon_rs_decode(&rs, erx, eidx, eop, FALCON_PAYLOAD_SIZE) == 0);
    CHECK(memcmp(out[0], shards[0], FALCON_PAYLOAD_SIZE) == 0);
    printf("[PASS] fuzz: extreme RS(k,n) round-trip + hostile RS API calls\n");
}

static void fuzz_feed_random_noise(falcon_rx_ctx_t *rx, size_t max_len)
{
    uint8_t noise[1024];
    size_t len = rng_range((uint32_t)(max_len < sizeof noise ? max_len : sizeof noise));
    for (size_t i = 0; i < len; i++) noise[i] = (uint8_t)rng_next();
    if (len >= 2 && (rng_next() & 1u)) { noise[0] = 0xFA; noise[1] = 0x1C; }
    (void)falcon_rx_feed_packet(rx, noise, len);
}

/* Random bit-flips across 5,200 generated SBI/RS blocks with full-band RS(k,n) sweeps. */
static void test_random_bitflip_stress(void)
{
    enum { kIterations = 5200 };
    static const uint8_t pairs[][2] = {
        {8, 10}, {8, 12}, {4, 6}, {1, 2}, {12, 16}, {16, 24}, {1, 3}, {2, 4}, {48, 53}, {56, 64},
    };
    static uint8_t payload[FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE];
    static uint8_t blk[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
    static uint8_t corrupted[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE + 64];

    falcon_rx_ctx_t *rxp = (falcon_rx_ctx_t *)calloc(1, sizeof(*rxp));
    CHECK(rxp != NULL);
    falcon_rx_ctx_t *freshp = (falcon_rx_ctx_t *)calloc(1, sizeof(*freshp));
    CHECK(freshp != NULL);
    fuzz_sink_t sink;
    memset(&sink, 0, sizeof sink);
    falcon_rx_init(rxp, fuzz_cb, &sink);

    uint64_t valid_roundtrips = 0;
    uint64_t corrupted_feeds = 0;
    for (uint32_t it = 0; it < kIterations; it++) {
        if ((it % 256u) == 0) {   /* periodic fresh receiver state as well */
            falcon_rx_init(rxp, fuzz_cb, &sink);
        }
        uint8_t pair_sel = (uint8_t)(it % (sizeof pairs / sizeof pairs[0]));
        if ((it % 17u) == 0) pair_sel = (uint8_t)rng_range((uint32_t)(sizeof pairs / sizeof pairs[0]));
        uint8_t k = pairs[pair_sel][0];
        uint8_t n = pairs[pair_sel][1];
        uint8_t stream = (uint8_t)rng_range(5);  /* includes unknown stream ids */
        uint8_t flags = (uint8_t)(rng_next() & 0x0Fu);
        size_t max_payload = (size_t)k * FALCON_PAYLOAD_SIZE;
        size_t minimum = (size_t)(k - 1u) * FALCON_PAYLOAD_SIZE + 1u;
        size_t len = minimum + (size_t)rng_range((uint32_t)(max_payload - minimum + 1u));
        if ((it % 29u) == 0) len = max_payload;
        for (size_t i = 0; i < len; i++) payload[i] = (uint8_t)rng_next();

        /* wildly varying, wrapping and backwards block ids */
        uint32_t block_id = (it % 97u == 0) ? (uint32_t)rng_next() : (it % 997u);
        int nsb = falcon_block_encode(block_id, stream, flags, k, n, 1,
                                      payload, len, blk, FALCON_FEC_MAX_N);
        CHECK(nsb == (int)n);

        /* clean block decodes bit-exactly in a fresh receiver */
        if ((it % 25u) == 0) {
            fuzz_sink_t fs;
            memset(&fs, 0, sizeof fs);
            falcon_rx_init(freshp, fuzz_cb, &fs);
            CHECK(falcon_rx_feed_packet(freshp, blk, (size_t)n * FALCON_SUBBLOCK_SIZE) == (size_t)n);
            /* unknown stream ids still reach the generic callback; the core filters them later */
            CHECK(fs.blocks == 1 && fs.bad_cb == 0);
            CHECK(fs.last_len == len && memcmp(fs.last, payload, len) == 0);
            valid_roundtrips++;
        }

        /* random bit flips anywhere in the block: header, payload or CRC16 */
        size_t total = (size_t)n * FALCON_SUBBLOCK_SIZE;
        memcpy(corrupted, blk, total);
        uint32_t flips = 1u + rng_range(12u);
        for (uint32_t f = 0; f < flips; f++) {
            size_t pos = rng_range((uint32_t)total);
            corrupted[pos] ^= (uint8_t)(1u << rng_range(8));
        }
        /* feed as one packet, as split 5-subblock packets, or truncated mid-subblock */
        int mode = (int)rng_range(3);
        if (mode == 0) {
            (void)falcon_rx_feed_raw_payload(rxp, corrupted, total);
        } else if (mode == 1) {
            for (size_t off = 0; off < total; off += 5u * FALCON_SUBBLOCK_SIZE) {
                size_t chunk = total - off < 5u * FALCON_SUBBLOCK_SIZE ? total - off : 5u * FALCON_SUBBLOCK_SIZE;
                (void)falcon_rx_feed_packet(rxp, corrupted + off, chunk);
            }
        } else {
            size_t cut = rng_range((uint32_t)(total + 32u));
            (void)falcon_rx_feed_packet(rxp, corrupted, cut);
        }
        corrupted_feeds++;

        /* occasional header-valid / CRC-valid but semantically hostile shard */
        if ((it % 41u) == 0) {
            uint8_t sb[FALCON_SUBBLOCK_SIZE];
            memcpy(sb, blk, sizeof sb);
            if (rng_next() & 1u) sb[9] = 0;                     /* fec_k == 0 */
            else sb[10] = (uint8_t)(sb[9] > 1 ? sb[9] - 1 : 0);  /* fec_n < fec_k */
            fix_crc(sb);
            falcon_sbi_hdr_t h;
            const uint8_t *p = NULL;
            CHECK(falcon_sbi_validate_subblock(sb, &h, &p) != 0);
        }
        if ((it % 13u) == 0) fuzz_feed_random_noise(rxp, 1100);
    }
    free(freshp);
    free(rxp);
    CHECK(valid_roundtrips > 150);
    CHECK(corrupted_feeds == kIterations);
    CHECK(sink.bad_cb == 0);
    CHECK(sink.max_len <= FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE);
    printf("[PASS] fuzz: %u bit-flipped RS blocks (%llu clean round-trips, %llu callbacks, max %zu B)\n",
           (unsigned)kIterations, (unsigned long long)valid_roundtrips,
           (unsigned long long)sink.blocks, sink.max_len);
}

/* Direct fec_rx_feed_subblock with synthetic hostile headers (no validate step). */
static void test_direct_feed_hostile_headers(void)
{
    falcon_rx_ctx_t rx;
    fuzz_sink_t sink;
    memset(&sink, 0, sizeof sink);
    falcon_rx_init(&rx, fuzz_cb, &sink);
    uint8_t pay[FALCON_PAYLOAD_SIZE];
    memset(pay, 0x3C, sizeof pay);
    for (unsigned trial = 0; trial < 20000; trial++) {
        falcon_sbi_hdr_t h;
        memset(&h, 0, sizeof h);
        h.magic = FALCON_MAGIC;
        h.ver_flags = (uint8_t)((FALCON_PROTO_VER << 4) | (rng_next() & 0x0Fu));
        h.stream_id = (uint8_t)rng_range(6);
        h.block_id = (uint32_t)rng_range(64);
        h.sub_idx = (uint8_t)rng_range(70);
        h.fec_k = (uint8_t)rng_range(64);
        h.fec_n = (uint8_t)rng_range(70);
        h.valid_len = (uint8_t)rng_range(256);
        if ((trial & 3u) == 0) {           /* bias to valid regimes */
            h.fec_k = (uint8_t)(1u + rng_range(FALCON_FEC_MAX_K));
            h.fec_n = (uint8_t)(h.fec_k + rng_range(FALCON_FEC_MAX_N - h.fec_k + 1u));
            h.sub_idx = (uint8_t)rng_range(h.fec_n < 64 ? h.fec_n : 64);
            h.valid_len = (uint8_t)rng_range(FALCON_PAYLOAD_SIZE + 1);
        }
        falcon_rx_feed_subblock(&rx, &h, pay);
        if (sink.bad_cb) CHECK(0);
    }
    falcon_rx_feed_subblock(&rx, NULL, pay);
    falcon_rx_feed_subblock(&rx, &(falcon_sbi_hdr_t){0}, pay);
    falcon_rx_feed_subblock(NULL, &(falcon_sbi_hdr_t){0}, pay);
    falcon_rx_feed_subblock(&rx, &(falcon_sbi_hdr_t){0}, NULL);
    CHECK(sink.max_len <= FALCON_FEC_MAX_K * FALCON_PAYLOAD_SIZE);
    printf("[PASS] fuzz: 20000 synthetic headers into falcon_rx_feed_subblock\n");
}

static void test_malformed_tlm2(void)
{
    uint8_t wire[FALCON_PAYLOAD_SIZE];
    falcon_telemetry_t in;
    memset(&in, 0, sizeof in);
    in.magic = FALCON_TELEM_MAGIC;
    in.frame_type = FALCON_FRAME_TYPE_TELEMETRY;
    in.power_mode = FALCON_POWER_MODE_USB_BENCH;
    in.tx_power = 255;
    in.mcs = 255;
    in.bw_mhz = 255;
    in.channel = 255;
    in.stbc = 255;
    in.fec_k = 255;
    in.fec_n = 255;
    in.health_committed = 255;
    in.soc_temp_c_x10 = INT16_MIN;
    in.fps_x10 = UINT16_MAX;
    in.rf_state = 255;
    in.vbat_dv = 255;
    in.bitrate_kbps = UINT32_MAX;
    in.waybeam_drop_cnt = UINT32_MAX;
    in.uptime_s = UINT32_MAX;
    in.rollback_cnt = UINT32_MAX;
    falcon_telemetry_t out;
    memset(wire, 0xCC, sizeof wire);
    CHECK(falcon_telemetry_encode(&in, wire, sizeof wire) == 36);
    CHECK(falcon_telemetry_decode(wire, 36, &out) == 0);
    CHECK(memcmp(&in, &out, sizeof in) == 0);
    CHECK(out.soc_temp_c_x10 == INT16_MIN && out.bitrate_kbps == UINT32_MAX);
    in.soc_temp_c_x10 = INT16_MAX;
    CHECK(falcon_telemetry_encode(&in, wire, sizeof wire) == 36);
    CHECK(falcon_telemetry_decode(wire, 36, &out) == 0 && out.soc_temp_c_x10 == INT16_MAX);

    /* encode rejections */
    CHECK(falcon_telemetry_encode(NULL, wire, sizeof wire) == -1);
    CHECK(falcon_telemetry_encode(&in, NULL, sizeof wire) == -1);
    CHECK(falcon_telemetry_encode(&in, wire, 35) == -1);

    /* short / null / wrong magic / wrong frame_type */
    uint8_t good[36];
    CHECK(falcon_telemetry_encode(&in, good, sizeof good) == 36);
    CHECK(falcon_telemetry_decode(NULL, 36, &out) == -1);
    CHECK(falcon_telemetry_decode(good, 36, NULL) == -1);
    for (size_t len = 0; len < 36; len++) {
        uint8_t *prefix = (uint8_t *)malloc(len ? len : 1);
        CHECK(prefix != NULL);
        if (len) memcpy(prefix, good, len);
        CHECK(falcon_telemetry_decode(prefix, len, &out) == -1);
        free(prefix);
    }
    uint8_t bad[36];
    for (int i = 0; i < 4; i++) {
        memcpy(bad, good, sizeof bad);
        bad[i] ^= 0x01;
        CHECK(falcon_telemetry_decode(bad, sizeof bad, &out) == -1);
    }
    memcpy(bad, good, sizeof bad);
    bad[4] = FALCON_FRAME_TYPE_VIDEO;
    CHECK(falcon_telemetry_decode(bad, sizeof bad, &out) == -1);
    bad[4] = 0xFF;
    CHECK(falcon_telemetry_decode(bad, sizeof bad, &out) == -1);

    /* random buffers: never crash, never modify out on failure */
    for (int i = 0; i < 4000; i++) {
        uint8_t buf[96];
        size_t len = (size_t)rng_range(sizeof buf);
        for (size_t j = 0; j < len; j++) buf[j] = (uint8_t)rng_next();
        if (len >= 4 && (rng_next() & 1u)) {
            buf[0] = 0x54; buf[1] = 0x4C; buf[2] = 0x4D; buf[3] = 0x32;
            if (len >= 5) buf[4] = (uint8_t)(rng_next() & 1u);
        }
        uint8_t sentinel[sizeof out];
        memset(sentinel, 0xEE, sizeof sentinel);
        memcpy(&out, sentinel, sizeof out);
        int r = falcon_telemetry_decode(buf, len, &out);
        CHECK(r == 0 || r == -1);
        if (len < 36) CHECK(r == -1);
        if (r == -1) CHECK(memcmp(&out, sentinel, sizeof out) == 0);
    }
    printf("[PASS] fuzz: malformed TLM2 (short len, bad magic/type, extreme temps/bitrates)\n");
}

static void test_corrupt_flc_files(void)
{
    const char *path = "/tmp/falcon_fuzz_corrupt.flc";
    const char *missing = "/tmp/falcon_fuzz_does_not_exist.flc";
    CHECK(falcon_flc_replay_file(NULL, NULL, NULL) == -1);
    CHECK(falcon_flc_replay_file(missing, NULL, NULL) == -1);

    uint8_t payload[512];
    memset(payload, 0x77, sizeof payload);
    falcon_flc_writer_t *w = falcon_flc_writer_open(path);
    CHECK(w != NULL);
    CHECK(falcon_flc_writer_append(w, payload, sizeof payload, 1) == 0);
    CHECK(falcon_flc_writer_append(w, payload, 256, 2) == 0);
    CHECK(falcon_flc_writer_close(w) == 0);

    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *bytes = (uint8_t *)malloc((size_t)fsz);
    CHECK(bytes != NULL);
    CHECK(fread(bytes, 1, (size_t)fsz, f) == (size_t)fsz);
    fclose(f);

    /* every truncation: either a clean prefix count or -1, never a crash */
    for (long cut = 0; cut < fsz; cut++) {
        FILE *o = fopen(path, "wb");
        CHECK(o != NULL);
        if (cut) CHECK(fwrite(bytes, 1, (size_t)cut, o) == (size_t)cut);
        fclose(o);
        long r = falcon_flc_replay_file(path, NULL, NULL);
        CHECK(r == -1 || r == 0 || r == 1 || r == 2);
    }
    /* bad magic / version / zero length / oversize record length */
    for (int i = 0; i < 4; i++) bytes[i] = 'X';
    {
        FILE *o = fopen(path, "wb");
        fwrite(bytes, 1, (size_t)fsz, o);
        fclose(o);
        CHECK(falcon_flc_replay_file(path, NULL, NULL) == -1);
    }
    f = fopen(path, "rb");
    CHECK(fread(bytes, 1, (size_t)fsz, f) == (size_t)fsz);
    fclose(f);
    bytes[3] = '2';
    bytes[4] = 0; bytes[5] = 2;   /* version 2 */
    {
        FILE *o = fopen(path, "wb");
        fwrite(bytes, 1, (size_t)fsz, o);
        fclose(o);
        CHECK(falcon_flc_replay_file(path, NULL, NULL) == -1);
    }
    bytes[5] = 1;
    bytes[16] = 0; bytes[17] = 0; bytes[18] = 0; bytes[19] = 0;  /* first record len 0 */
    {
        FILE *o = fopen(path, "wb");
        fwrite(bytes, 1, (size_t)fsz, o);
        fclose(o);
        CHECK(falcon_flc_replay_file(path, NULL, NULL) == -1);
    }
    bytes[16] = 0x40; bytes[17] = 0; bytes[18] = 0; bytes[19] = 0;  /* 1 GiB record */
    {
        FILE *o = fopen(path, "wb");
        fwrite(bytes, 1, (size_t)fsz, o);
        fclose(o);
        CHECK(falcon_flc_replay_file(path, NULL, NULL) == -1);
    }
    free(bytes);
    remove(path);
    printf("[PASS] fuzz: corrupt .flc container truncations + bad headers\n");
}

int main(void)
{
    test_header_validation();
    test_truncated_packets();
    test_extreme_rs_params();
    test_random_bitflip_stress();
    test_direct_feed_hostile_headers();
    test_malformed_tlm2();
    test_corrupt_flc_files();
    printf("ALL falcon-link FUZZ TESTS PASSED\n");
    return 0;
}
