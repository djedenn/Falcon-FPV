#define _POSIX_C_SOURCE 200809L

#include "config.h"
#include "cJSON.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

uint32_t falcon_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static int mkdir_p(const char *dir)
{
    char tmp[512];
    size_t len = strlen(dir);
    if (len == 0 || len >= sizeof(tmp)) {
        return -1;
    }
    memcpy(tmp, dir, len + 1u);
    if (tmp[len - 1] == '/' && len > 1) {
        tmp[len - 1] = '\0';
    }
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static int valid_ifname(const char *s)
{
    if (!s || s[0] == '\0') return 0;
    size_t len = 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) return 0;
        if (++len > 15u) return 0;
    }
    return len >= 1u && len <= 15u;
}

static int valid_wifi_channel(uint8_t ch)
{
    if (ch >= 1u && ch <= 14u) {
        return 1;
    }
    if (ch >= 32u && ch <= 177u) {
        return 1;
    }
    return 0;
}

static int valid_preset_name(const char *s)
{
    if (!s) return 0;
    return strcmp(s, "racing") == 0 ||
           strcmp(s, "balanced") == 0 ||
           strcmp(s, "detail") == 0 ||
           strcmp(s, "long_range") == 0 ||
           strcmp(s, "g3_sdr") == 0 ||
           strcmp(s, "g3_sdr_1080") == 0 ||
           strcmp(s, "g3_sdr_1080p100") == 0 ||
           strcmp(s, "g3_sdr_1080p100_hq") == 0 ||
           strcmp(s, "g3_sdr_1080p90") == 0 ||
           strcmp(s, "g3_sdr_race") == 0 ||
           strcmp(s, "g3_sdr_lr") == 0 ||
           strcmp(s, "custom") == 0;
}

/* Preset columns: name, size, fps, bitrate_kbps, slice_count, resilience, roi_enabled, roi_qp,
 * gop_size, bw_mhz, mcs, ldpc, stbc, fec_k, fec_n, qp_delta, txp (0 = keep current),
 * min_qp, max_qp, noise_level. */
static const falcon_preset_spec_t k_presets[] = {
    {"racing",      "1280x720",  120u, 8192u,  4u, "off", 1u, -12, 0.25, 20u, 2u, 1u, 0u, 8u, 10u, -10, 0u, 0u, 0u, 0u},
    {"balanced",    "1920x1080", 90u,  10240u, 4u, "off", 1u, -10, 0.25, 20u, 2u, 1u, 0u, 8u, 10u, -10, 0u, 0u, 0u, 0u},
    {"detail",      "2560x1440", 60u,  16384u, 4u, "off", 1u, -8,  0.5,  20u, 3u, 1u, 0u, 8u, 10u, -10, 0u, 0u, 0u, 0u},
    {"long_range",  "1280x720",  60u,  2200u,  4u, "off", 1u, -12, 0.25, 10u, 1u, 1u, 0u, 8u, 12u, -10, 0u, 0u, 0u, 0u},
    /* Native Goggles 3 Sparrow2 SDR profile: 10 MHz QPSK 3/4 (MCS2) LDPC (ldpc=1),
     * 1280x720@100 (1728x816 IMX415), 5200 kbps CBR, 1 slice, gopSize=0.5 (50 frames),
     * RS(30,35) interleaved (5-SB packet loss immunity),
     * roiQp=-5, qpDelta=-5, minQp=20, maxQp=42, noiseLevel=0 (3DNR off), flight txp=35. */
    {"g3_sdr",      "1280x720",  100u, 5200u,  1u, "off", 1u, -5,  0.5,  10u, 2u, 1u, 0u, 30u, 35u, -5, 35u, 20u, 42u, 0u},
    /* Native Goggles 3 fullscreen 1080p60 profile: 10 MHz MCS2 LDPC + RS(48,58) interleaved
     * (10 parity shards = survives any 2 full 5-SB packet losses per block; wire-airtime
     * paced TXDMA keeps every IDR burst under the 15 ms RTL8812AU lifetime cap),
     * 1920x1080@60 (native 1:1 on VIDEO0, 1 slice = immediate AU flush -16.7 ms),
     * 4800 kbps CBR with clean-CBR encoder defaults verified pulse-free on Star6E:
     * gopSize=1.0 (60 frames), ROI disabled (roiEnabled=0, roiQp=0), qpDelta=0,
     * driver QP bounds (minQp=0, maxQp=0), noiseLevel=0 (3DNR off), flight txp=35. */
    {"g3_sdr_1080", "1920x1080", 60u,  4800u,  1u, "off", 0u, 0,   1.0,  10u, 2u, 1u, 0u, 48u, 58u, 0,  35u, 0u,  0u,  0u},
    /* Goggles 3 native 100 Hz OLED lock: 1920x1080@100, 10 MHz MCS3 (16-QAM 1/2 LDPC), 6400 kbps
     * CBR (exact 8.00 5-SB bursts/frame = 800/s w/ RS(40,46), 6 parity shards), 1 slice,
     * GOP 0.5 s (50 frames), roiQp=-5, qpDelta=-6, minQp=20, maxQp=42, noiseLevel=0, txp=18. */
    {"g3_sdr_1080p100", "1920x1080", 100u, 6400u, 1u, "off", 1u, -5, 0.5, 10u, 3u, 1u, 0u, 40u, 46u, -6, 18u, 20u, 42u, 0u},
    /* 1080p100 HQ (close-range): 10 MHz MCS4 (16-QAM 3/4 LDPC), 7500 kbps CBR
     * (exact 9.00 5-SB bursts/frame = 900/s w/ RS(40,46)), 1 slice, GOP 0.5 s (50 frames),
     * roiQp=-5, qpDelta=-6, minQp=20, maxQp=42, noiseLevel=0, txp=15. */
    {"g3_sdr_1080p100_hq", "1920x1080", 100u, 7500u, 1u, "off", 1u, -5, 0.5, 10u, 4u, 1u, 0u, 40u, 46u, -6, 15u, 20u, 42u, 0u},
    /* 1080p90 fallback (thermal/range headroom below 100 fps): MCS3 LDPC 6200 kbps, 1 slice,
     * RS(40,46), GOP 0.5 s, roiQp=-5, qpDelta=-6, minQp=20, maxQp=42, noiseLevel=0, txp=18. */
    {"g3_sdr_1080p90", "1920x1080", 90u, 6200u, 1u, "off", 1u, -5, 0.5, 10u, 3u, 1u, 0u, 40u, 46u, -6, 18u, 20u, 42u, 0u},
    /* Sub-40 ms racing profile: 1280x720@100, 5200 kbps CBR, 10 MHz MCS2 LDPC + RS(30,35),
     * GOP 0.5 s = 50 frames, 1 slice, roiQp=-5, qpDelta=-5, minQp=20, maxQp=42, txp=35. */
    {"g3_sdr_race", "1280x720",  100u, 5200u,  1u, "off", 1u, -5,  0.5,  10u, 2u, 1u, 0u, 30u, 35u, -5, 35u, 20u, 42u, 0u},
    /* Ultra-long-range profile: 1280x720@60, 3200 kbps CBR, 1 slice, 10 MHz MCS1 (QPSK 1/2 LDPC),
     * RS(30,36) interleaved (6 parity shards), roiQp=-5, qpDelta=-6, minQp=20, maxQp=42,
     * noiseLevel=0 (3DNR off), flight txp=40. */
    {"g3_sdr_lr",   "1280x720",  60u,  3200u,  1u, "off", 1u, -5,  0.5,  10u, 1u, 1u, 0u, 30u, 36u, -6, 40u, 20u, 42u, 0u},
};

static const char *const k_imx415_sizes[] = {
    "1728x816",
    "1920x1080",
    "2816x1584",
    "1728x816",
    "1728x816",
    "1920x1080",
    "1920x1080",
    "1920x1080",
    "1920x1080",
    "1280x720",
    "1280x720",
};

int falcon_preset_count(void)
{
    return (int)(sizeof(k_presets) / sizeof(k_presets[0]));
}

const char *falcon_preset_name_at(int index)
{
    if (index < 0 || index >= falcon_preset_count()) {
        return "";
    }
    return k_presets[index].name;
}

int falcon_preset_lookup(const char *name, int is_imx415, falcon_preset_spec_t *out)
{
    if (!name) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(k_presets) / sizeof(k_presets[0]); i++) {
        if (strcmp(k_presets[i].name, name) == 0) {
            if (out) {
                *out = k_presets[i];
                if (is_imx415) {
                    snprintf(out->size, sizeof(out->size), "%s", k_imx415_sizes[i]);
                }
            }
            return 0;
        }
    }
    return -1;
}

const char *falcon_config_compute_active_preset(const falcon_config_t *cfg,
                                                const falcon_waybeam_enc_t *enc)
{
    if (!cfg) {
        return "custom";
    }
    const char *first_match = NULL;
    for (size_t i = 0; i < sizeof(k_presets) / sizeof(k_presets[0]); i++) {
        const falcon_preset_spec_t *p = &k_presets[i];
        if (cfg->bw_mhz != p->bw_mhz || cfg->mcs != p->mcs ||
            cfg->ldpc != p->ldpc || cfg->stbc != p->stbc ||
            cfg->fec_k != p->fec_k || cfg->fec_n != p->fec_n) {
            continue;
        }
        if (enc) {
            int size_ok = (strcmp(enc->size, p->size) == 0 ||
                           strcmp(enc->size, k_imx415_sizes[i]) == 0);
            int br_ok = (enc->bitrate_kbps == p->bitrate_kbps ||
                         (i == 0 && enc->bitrate_kbps == 8200u));
            if (!size_ok || enc->fps != p->fps || !br_ok ||
                enc->slice_count != p->slice_count ||
                strcmp(enc->resilience, p->resilience) != 0 ||
                enc->qp_delta != p->qp_delta) {
                continue;
            }
        }
        /* Prefer the configured preset name when two presets share identical RF+enc fields
         * (e.g. g3_sdr and g3_sdr_race both use 720p100 MCS2 LDPC 5200 kbps RS(30,35)). */
        if (cfg->preset[0] && strcmp(cfg->preset, p->name) == 0) {
            return p->name;
        }
        if (!first_match) {
            first_match = p->name;
        }
    }
    return first_match ? first_match : "custom";
}

void falcon_config_defaults(falcon_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->channel = 149u;
    cfg->bw_mhz = 20u;
    cfg->mcs = 2u;
    cfg->ldpc = 1u;
    cfg->stbc = 0u;
    cfg->fec_k = 8u;
    cfg->fec_n = 10u;
    cfg->flight_tx_power = 25u;
    cfg->usb_vid = 0x0BDAu;
    cfg->usb_pid = 0x881Au;
    cfg->http_port = 8080u;
    cfg->waybeam_http_port = 8081u;
    snprintf(cfg->ifname, sizeof(cfg->ifname), "wlan0");
    snprintf(cfg->shm_name, sizeof(cfg->shm_name), "venc_frames");
    snprintf(cfg->preset, sizeof(cfg->preset), "racing");
    snprintf(cfg->msp_uart, sizeof(cfg->msp_uart), "/dev/ttyS2");
    cfg->osd_enabled = 1u;
    cfg->schema_ver = FALCON_CONFIG_SCHEMA_VER;
    cfg->crc32 = falcon_config_compute_crc32(cfg);
}

int falcon_config_apply_preset(falcon_config_t *cfg,
                               const char *preset_name,
                               falcon_preset_spec_t *out_enc)
{
    if (!preset_name) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(k_presets) / sizeof(k_presets[0]); i++) {
        if (strcmp(k_presets[i].name, preset_name) == 0) {
            if (cfg) {
                cfg->bw_mhz = k_presets[i].bw_mhz;
                cfg->mcs = k_presets[i].mcs;
                cfg->ldpc = k_presets[i].ldpc;
                cfg->stbc = k_presets[i].stbc;
                cfg->fec_k = k_presets[i].fec_k;
                cfg->fec_n = k_presets[i].fec_n;
                if (k_presets[i].txp != 0u) {
                    cfg->flight_tx_power =
                        falcon_clamp_flight_tx_power(k_presets[i].txp, cfg->stbc);
                } else {
                    cfg->flight_tx_power = falcon_clamp_flight_tx_power(cfg->flight_tx_power, cfg->stbc);
                }
                snprintf(cfg->preset, sizeof(cfg->preset), "%.23s", k_presets[i].name);
                cfg->crc32 = falcon_config_compute_crc32(cfg);
            }
            if (out_enc) {
                *out_enc = k_presets[i];
            }
            return 0;
        }
    }
    return -1;
}

uint32_t falcon_config_compute_crc32(const falcon_config_t *cfg)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
                     "v2|%u|%u|%u|%u|%u|%u|%u|%u|%04x:%04x|%u|%u|%s|%s",
                     cfg->channel, cfg->bw_mhz, cfg->mcs, cfg->ldpc, cfg->stbc,
                     cfg->fec_k, cfg->fec_n, cfg->flight_tx_power,
                     cfg->usb_vid, cfg->usb_pid,
                     cfg->http_port, cfg->waybeam_http_port,
                     cfg->ifname, cfg->shm_name);
    if (n < 0 || (size_t)n >= sizeof(buf)) {
        return 0;
    }
    return falcon_crc32(buf, (size_t)n);
}

uint8_t falcon_clamp_flight_tx_power(uint8_t requested, uint8_t stbc)
{
    uint8_t max_pwr = stbc ? FALCON_TX_PWR_MAX_2T2R : FALCON_TX_PWR_MAX_1T1R;
    if (requested < 1u) {
        return 1u;
    }
    if (requested > max_pwr) {
        return max_pwr;
    }
    return requested;
}

int falcon_config_validate(falcon_config_t *cfg, int clamp_tx)
{
    if (!cfg) {
        return -1;
    }
    if (!valid_wifi_channel(cfg->channel)) {
        return -1;
    }
    if (cfg->bw_mhz != 10u && cfg->bw_mhz != 20u) {
        return -1;
    }
    if (cfg->mcs > 15u) {
        return -1;
    }
    if (cfg->ldpc > 1u || cfg->stbc > 1u) {
        return -1;
    }
    if (cfg->fec_k < 1u || cfg->fec_k > 56u ||
        cfg->fec_n < cfg->fec_k || cfg->fec_n > 64u) {
        return -1;
    }
    uint8_t max_pwr = cfg->stbc ? FALCON_TX_PWR_MAX_2T2R : FALCON_TX_PWR_MAX_1T1R;
    if (clamp_tx) {
        cfg->flight_tx_power = falcon_clamp_flight_tx_power(cfg->flight_tx_power, cfg->stbc);
    } else if (cfg->flight_tx_power < 1u || cfg->flight_tx_power > max_pwr) {
        return -1;
    }
    if (cfg->http_port < 1024u || cfg->waybeam_http_port < 1024u ||
        cfg->http_port == cfg->waybeam_http_port) {
        return -1;
    }
    if (!valid_ifname(cfg->ifname) || cfg->shm_name[0] == '\0') {
        return -1;
    }
    if (!valid_preset_name(cfg->preset)) {
        return -1;
    }
    if (cfg->osd_enabled > 1u) {
        return -1;
    }
    return 0;
}

static int json_read_u32_hex_or_dec(const cJSON *obj, const char *key, uint32_t *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item) {
        return -1;
    }
    if (cJSON_IsNumber(item)) {
        if (item->valuedouble < 0.0 || item->valuedouble > 4294967295.0) {
            return -1;
        }
        *out = (uint32_t)item->valuedouble;
        return 0;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        char *end = NULL;
        unsigned long v = strtoul(item->valuestring, &end, 0);
        if (!end || *end != '\0' || v > 0xFFFFFFFFUL) {
            return -1;
        }
        *out = (uint32_t)v;
        return 0;
    }
    return -1;
}

static int json_read_int_bound(const cJSON *obj, const char *key, int min_v, int max_v, int def_v, int required, int *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item) {
        if (required) {
            return -1;
        }
        *out = def_v;
        return 0;
    }
    if (cJSON_IsBool(item)) {
        int v = cJSON_IsTrue(item) ? 1 : 0;
        if (v < min_v || v > max_v) {
            return -1;
        }
        *out = v;
        return 0;
    }
    if (!cJSON_IsNumber(item)) {
        return -1;
    }
    int v = item->valueint;
    if (v < min_v || v > max_v) {
        return -1;
    }
    *out = v;
    return 0;
}

int falcon_config_parse_json(const char *json_str,
                             falcon_config_t *cfg,
                             int require_crc,
                             int clamp_tx)
{
    if (!json_str || !cfg) {
        return -1;
    }
    cJSON *root = cJSON_Parse(json_str);
    if (!root || !cJSON_IsObject(root)) {
        if (root) {
            cJSON_Delete(root);
        }
        return -1;
    }

    falcon_config_t tmp;
    falcon_config_defaults(&tmp);

    int v = 0;
    if (json_read_int_bound(root, "channel", 1, 177, tmp.channel, 1, &v) != 0) goto fail;
    tmp.channel = (uint8_t)v;

    if (json_read_int_bound(root, "bw_mhz", 10, 20, tmp.bw_mhz, 1, &v) != 0) goto fail;
    tmp.bw_mhz = (uint8_t)v;

    if (json_read_int_bound(root, "mcs", 0, 15, tmp.mcs, 1, &v) != 0) goto fail;
    tmp.mcs = (uint8_t)v;

    if (json_read_int_bound(root, "ldpc", 0, 1, tmp.ldpc, 0, &v) != 0) goto fail;
    tmp.ldpc = (uint8_t)v;

    if (json_read_int_bound(root, "stbc", 0, 1, tmp.stbc, 0, &v) != 0) goto fail;
    tmp.stbc = (uint8_t)v;

    if (json_read_int_bound(root, "fec_k", 1, 56, tmp.fec_k, 1, &v) != 0) goto fail;
    tmp.fec_k = (uint8_t)v;

    if (json_read_int_bound(root, "fec_n", 1, 64, tmp.fec_n, 1, &v) != 0) goto fail;
    tmp.fec_n = (uint8_t)v;

    if (json_read_int_bound(root, "flight_tx_power", 1, 100, tmp.flight_tx_power, 1, &v) != 0) goto fail;
    tmp.flight_tx_power = (uint8_t)v;

    uint32_t u32 = 0;
    if (cJSON_GetObjectItemCaseSensitive(root, "usb_vid")) {
        if (json_read_u32_hex_or_dec(root, "usb_vid", &u32) != 0 || u32 > 0xFFFFu) goto fail;
        tmp.usb_vid = (uint16_t)u32;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "usb_pid")) {
        if (json_read_u32_hex_or_dec(root, "usb_pid", &u32) != 0 || u32 > 0xFFFFu) goto fail;
        tmp.usb_pid = (uint16_t)u32;
    }

    if (json_read_int_bound(root, "http_port", 1024, 65535, tmp.http_port, 0, &v) != 0) goto fail;
    tmp.http_port = (uint16_t)v;

    if (json_read_int_bound(root, "waybeam_http_port", 1024, 65535, tmp.waybeam_http_port, 0, &v) != 0) goto fail;
    tmp.waybeam_http_port = (uint16_t)v;

    const cJSON *ifn = cJSON_GetObjectItemCaseSensitive(root, "ifname");
    if (ifn) {
        if (!cJSON_IsString(ifn) || !ifn->valuestring || strlen(ifn->valuestring) >= sizeof(tmp.ifname)) {
            goto fail;
        }
        snprintf(tmp.ifname, sizeof(tmp.ifname), "%s", ifn->valuestring);
    }

    const cJSON *shmn = cJSON_GetObjectItemCaseSensitive(root, "shm_name");
    if (shmn) {
        if (!cJSON_IsString(shmn) || !shmn->valuestring || strlen(shmn->valuestring) >= sizeof(tmp.shm_name)) {
            goto fail;
        }
        snprintf(tmp.shm_name, sizeof(tmp.shm_name), "%s", shmn->valuestring);
    }

    const cJSON *pr = cJSON_GetObjectItemCaseSensitive(root, "preset");
    if (pr) {
        if (!cJSON_IsString(pr) || !pr->valuestring || strlen(pr->valuestring) >= sizeof(tmp.preset)) {
            goto fail;
        }
        snprintf(tmp.preset, sizeof(tmp.preset), "%s", pr->valuestring);
    }

    const cJSON *muart = cJSON_GetObjectItemCaseSensitive(root, "msp_uart");
    if (muart) {
        if (!cJSON_IsString(muart) || !muart->valuestring || strlen(muart->valuestring) >= sizeof(tmp.msp_uart)) {
            goto fail;
        }
        snprintf(tmp.msp_uart, sizeof(tmp.msp_uart), "%s", muart->valuestring);
    }

    if (json_read_int_bound(root, "osd_enabled", 0, 1, tmp.osd_enabled, 0, &v) != 0) goto fail;
    tmp.osd_enabled = (uint8_t)v;

    if (json_read_int_bound(root, "schema_ver", 0, 255, 0, 0, &v) != 0) goto fail;
    tmp.schema_ver = (uint8_t)v;

    if (falcon_config_validate(&tmp, clamp_tx) != 0) {
        goto fail;
    }

    uint32_t computed_crc = falcon_config_compute_crc32(&tmp);
    const cJSON *crc_item = cJSON_GetObjectItemCaseSensitive(root, "crc32");
    if (crc_item || require_crc) {
        uint32_t file_crc = 0;
        if (json_read_u32_hex_or_dec(root, "crc32", &file_crc) != 0 || file_crc != computed_crc) {
            goto fail;
        }
    }
    tmp.crc32 = computed_crc;

    cJSON_Delete(root);
    *cfg = tmp;
    return 0;

fail:
    cJSON_Delete(root);
    return -1;
}

char *falcon_config_to_json(falcon_config_t *cfg)
{
    if (!cfg) {
        return NULL;
    }
    cfg->crc32 = falcon_config_compute_crc32(cfg);
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    char vid_str[8], pid_str[8], crc_str[16];
    snprintf(vid_str, sizeof(vid_str), "0x%04x", cfg->usb_vid);
    snprintf(pid_str, sizeof(pid_str), "0x%04x", cfg->usb_pid);
    snprintf(crc_str, sizeof(crc_str), "0x%08x", cfg->crc32);

    cJSON_AddNumberToObject(root, "channel", cfg->channel);
    cJSON_AddNumberToObject(root, "bw_mhz", cfg->bw_mhz);
    cJSON_AddNumberToObject(root, "mcs", cfg->mcs);
    cJSON_AddNumberToObject(root, "ldpc", cfg->ldpc);
    cJSON_AddNumberToObject(root, "stbc", cfg->stbc);
    cJSON_AddNumberToObject(root, "fec_k", cfg->fec_k);
    cJSON_AddNumberToObject(root, "fec_n", cfg->fec_n);
    cJSON_AddNumberToObject(root, "flight_tx_power", cfg->flight_tx_power);
    cJSON_AddStringToObject(root, "usb_vid", vid_str);
    cJSON_AddStringToObject(root, "usb_pid", pid_str);
    cJSON_AddNumberToObject(root, "http_port", cfg->http_port);
    cJSON_AddNumberToObject(root, "waybeam_http_port", cfg->waybeam_http_port);
    cJSON_AddStringToObject(root, "ifname", cfg->ifname);
    cJSON_AddStringToObject(root, "shm_name", cfg->shm_name);
    cJSON_AddStringToObject(root, "preset", cfg->preset[0] ? cfg->preset : "racing");
    cJSON_AddStringToObject(root, "msp_uart", cfg->msp_uart);
    cJSON_AddNumberToObject(root, "osd_enabled", cfg->osd_enabled ? 1 : 0);
    cJSON_AddNumberToObject(root, "schema_ver", cfg->schema_ver ? cfg->schema_ver : FALCON_CONFIG_SCHEMA_VER);
    cJSON_AddStringToObject(root, "crc32", crc_str);

    char *out = cJSON_Print(root);
    cJSON_Delete(root);
    return out;
}

static char *read_file_text(const char *path, size_t max_bytes)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz > max_bytes) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) {
        free(buf);
        return NULL;
    }
    buf[sz] = '\0';
    return buf;
}

static pthread_once_t g_fw_info_once = PTHREAD_ONCE_INIT;
static falcon_fw_info_t g_fw_info_cache;

static void fw_info_init_once(void)
{
    falcon_fw_info_t *out = &g_fw_info_cache;
    memset(out, 0, sizeof(*out));
    snprintf(out->fw_version, sizeof(out->fw_version), "%s", FALCON_FW_VERSION);
    snprintf(out->git_commit, sizeof(out->git_commit), "%s", FALCON_GIT_COMMIT);
    snprintf(out->build_time, sizeof(out->build_time), "%s", FALCON_BUILD_TIME);
    out->dirty = (FALCON_GIT_DIRTY != 0 || strstr(FALCON_GIT_COMMIT, "-dirty") != NULL) ? 1 : 0;

    static const char *const k_json_manifests[] = {
        "/etc/falcon-release",
        "/etc/falcon/falcon-release.json",
    };
    for (size_t i = 0; i < sizeof(k_json_manifests) / sizeof(k_json_manifests[0]); i++) {
        char *txt = read_file_text(k_json_manifests[i], 65536u);
        if (!txt) {
            continue;
        }
        cJSON *root = cJSON_Parse(txt);
        free(txt);
        if (!root || !cJSON_IsObject(root)) {
            if (root) cJSON_Delete(root);
            continue;
        }
        const cJSON *jc = cJSON_GetObjectItemCaseSensitive(root, "git_commit");
        if (!jc) jc = cJSON_GetObjectItemCaseSensitive(root, "commit");
        if (jc && cJSON_IsString(jc) && jc->valuestring) {
            snprintf(out->manifest_commit, sizeof(out->manifest_commit), "%s", jc->valuestring);
        }
        const cJSON *jt = cJSON_GetObjectItemCaseSensitive(root, "build_timestamp");
        if (!jt) jt = cJSON_GetObjectItemCaseSensitive(root, "build_time");
        if (jt && cJSON_IsString(jt) && jt->valuestring) {
            snprintf(out->manifest_build_time, sizeof(out->manifest_build_time), "%s", jt->valuestring);
        }
        const cJSON *jv = cJSON_GetObjectItemCaseSensitive(root, "fw_version");
        if (!jv) jv = cJSON_GetObjectItemCaseSensitive(root, "version");
        if (jv && cJSON_IsString(jv) && jv->valuestring) {
            snprintf(out->manifest_version, sizeof(out->manifest_version), "%s", jv->valuestring);
        }
        out->manifest_found = 1;
        cJSON_Delete(root);
        break;
    }
    if (out->manifest_commit[0] == '\0') {
        char *txt = read_file_text("/etc/falcon/firmware-commit", 512u);
        if (txt) {
            char *nl = strpbrk(txt, "\r\n");
            if (nl) *nl = '\0';
            if (txt[0]) {
                snprintf(out->manifest_commit, sizeof(out->manifest_commit), "%s", txt);
                out->manifest_found = 1;
            }
            free(txt);
        }
    }
}

void falcon_fw_get_info(falcon_fw_info_t *out)
{
    if (!out) {
        return;
    }
    (void)pthread_once(&g_fw_info_once, fw_info_init_once);
    *out = g_fw_info_cache;
}

int falcon_config_load_file(const char *path, falcon_config_t *cfg, int require_crc)
{
    char *txt = read_file_text(path, 65536u);
    if (!txt) {
        return -1;
    }
    int rc = falcon_config_parse_json(txt, cfg, require_crc, 0);
    free(txt);
    return rc;
}

static int write_text_atomic(const char *path, const char *txt, size_t len)
{
    if (!path || !txt) {
        return -1;
    }
    char dir_buf[512];
    snprintf(dir_buf, sizeof(dir_buf), "%s", path);
    char *d = dirname(dir_buf);
    if (mkdir_p(d) != 0) {
        return -1;
    }

    char tmp_path[520];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return -1;
    }

    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, txt + off, len - off);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) {
                continue;
            }
            close(fd);
            unlink(tmp_path);
            return -1;
        }
        off += (size_t)w;
    }
    if ((len == 0 || txt[len - 1] != '\n') && write(fd, "\n", 1) != 1) {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    close(fd);

    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

int falcon_config_save_file(const char *path, falcon_config_t *cfg)
{
    if (!path || !cfg) {
        return -1;
    }
    char *json = falcon_config_to_json(cfg);
    if (!json) {
        return -1;
    }
    int rc = write_text_atomic(path, json, strlen(json));
    free(json);
    return rc;
}

int falcon_config_save_pending(const char *config_dir, falcon_config_t *cfg)
{
    if (!config_dir || !cfg) {
        return -1;
    }
    char pending_path[512];
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", config_dir);
    return falcon_config_save_file(pending_path, cfg);
}

int falcon_config_commit_pending(const char *config_dir, falcon_config_t *cfg)
{
    if (!config_dir || !cfg) {
        return -1;
    }
    char cfg_path[512], lg_path[512], pending_path[512];
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", config_dir);
    snprintf(lg_path, sizeof(lg_path), "%s/last_good.json", config_dir);
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", config_dir);

    if (falcon_config_save_file(cfg_path, cfg) != 0) {
        return -1;
    }
    if (falcon_config_save_file(lg_path, cfg) != 0) {
        return -1;
    }
    (void)unlink(pending_path);
    return 0;
}

static void quarantine_file(const char *path)
{
    char q[520];
    snprintf(q, sizeof(q), "%s.corrupt", path);
    if (rename(path, q) != 0) {
        (void)unlink(q);
        (void)rename(path, q);
    }
}

int falcon_config_load_with_rollback(const char *config_dir,
                                     falcon_config_t *cfg,
                                     int *out_rolled_back)
{
    char cfg_path[512], lg_path[512], pending_path[512];
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", config_dir);
    snprintf(lg_path, sizeof(lg_path), "%s/last_good.json", config_dir);
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", config_dir);

    if (out_rolled_back) {
        *out_rolled_back = 0;
    }

    /* Layer 2: Uncommitted pending_config.json on boot means previous apply failed before 15s gate. */
    if (access(pending_path, F_OK) == 0) {
        (void)unlink(pending_path);
        if (out_rolled_back) {
            *out_rolled_back = 1;
        }
        if (falcon_config_load_file(lg_path, cfg, 1) == 0) {
            (void)falcon_config_save_file(cfg_path, cfg);
            return 0;
        }
        if (access(lg_path, F_OK) == 0) {
            quarantine_file(lg_path);
        }
        if (falcon_config_load_file(cfg_path, cfg, 1) == 0) {
            return 0;
        }
        if (access(cfg_path, F_OK) == 0) {
            quarantine_file(cfg_path);
        }
        falcon_config_defaults(cfg);
        return 0;
    }

    int cfg_corrupt = 0;
    if (falcon_config_load_file(cfg_path, cfg, 1) == 0) {
        return 0;
    }
    if (access(cfg_path, F_OK) == 0) {
        /* Quarantine the corrupt file so the same boot cannot increment rollback_cnt
         * on every reboot. */
        quarantine_file(cfg_path);
        cfg_corrupt = 1;
    }

    if (falcon_config_load_file(lg_path, cfg, 1) == 0) {
        if (cfg_corrupt) {
            /* One-time rollback event: repair config.json from last_good.json so the
             * next boot is a clean normal boot (zero additional flash writes). */
            (void)falcon_config_save_file(cfg_path, cfg);
            if (out_rolled_back) {
                *out_rolled_back = 1;
            }
        } else {
            /* config.json was missing (not corrupt): restore it from last_good without
             * counting another rollback event. */
            (void)falcon_config_save_file(cfg_path, cfg);
        }
        return 0;
    }

    int lg_corrupt = 0;
    if (access(lg_path, F_OK) == 0) {
        quarantine_file(lg_path);
        lg_corrupt = 1;
    }
    if (cfg_corrupt || lg_corrupt) {
        if (out_rolled_back) {
            *out_rolled_back = 1;
        }
    }

    /* Zero-wear: boot with compiled-in safe defaults in RAM without writing flash. */
    falcon_config_defaults(cfg);
    return 0;
}

int falcon_sd_recovery_check(const char *sd_dir,
                             const char *config_dir,
                             falcon_config_t *cfg)
{
    if (!sd_dir || !config_dir || !cfg) {
        return FALCON_SD_NONE;
    }

    char safe_path[512], reset_path[512], reset_txt_path[512], sd_cfg_path[512];
    char cfg_path[512], lg_path[512], pending_path[512];
    snprintf(safe_path, sizeof(safe_path), "%s/FALCON_SAFE_MODE", sd_dir);
    snprintf(reset_path, sizeof(reset_path), "%s/FALCON_RESET", sd_dir);
    snprintf(reset_txt_path, sizeof(reset_txt_path), "%s/FALCON_RESET.txt", sd_dir);
    snprintf(sd_cfg_path, sizeof(sd_cfg_path), "%s/falcon.json", sd_dir);
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", config_dir);
    snprintf(lg_path, sizeof(lg_path), "%s/last_good.json", config_dir);
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", config_dir);

    /* Layer 4.1: FALCON_SAFE_MODE checked BEFORE RF/encoder start */
    if (access(safe_path, F_OK) == 0) {
        return FALCON_SD_SAFE_MODE;
    }

    /* Layer 4.2: FALCON_RESET or FALCON_RESET.txt wipes /etc/falcon/ to defaults and
     * deletes the marker. Also restore /etc/waybeam.json from /rom when running on target. */
    if (access(reset_path, F_OK) == 0 || access(reset_txt_path, F_OK) == 0) {
        falcon_config_defaults(cfg);
        (void)falcon_config_save_file(cfg_path, cfg);
        (void)falcon_config_save_file(lg_path, cfg);
        (void)unlink(pending_path);
        if (strcmp(config_dir, "/etc/falcon") == 0) {
            (void)falcon_waybeam_restore_from_rom("/etc/waybeam.json");
        }
        (void)unlink(reset_path);
        (void)unlink(reset_txt_path);
        return FALCON_SD_RESET;
    }

    /* Layer 4.3: falcon.json validates bounds + imports cleanly */
    if (access(sd_cfg_path, F_OK) == 0) {
        char *txt = read_file_text(sd_cfg_path, 65536u);
        if (!txt) {
            return FALCON_SD_INVALID;
        }
        falcon_config_t imported;
        if (falcon_config_parse_json(txt, &imported, 0, 1) != 0) {
            free(txt);
            return FALCON_SD_INVALID;
        }
        free(txt);
        if (falcon_config_save_file(cfg_path, &imported) != 0) {
            return FALCON_SD_INVALID;
        }
        (void)falcon_config_save_file(lg_path, &imported);
        (void)unlink(pending_path);
        *cfg = imported;
        return FALCON_SD_IMPORTED;
    }

    return FALCON_SD_NONE;
}

int falcon_waybeam_validate_enc(const falcon_waybeam_enc_t *enc, char *err, size_t err_sz)
{
    if (!enc) {
        if (err && err_sz) snprintf(err, err_sz, "missing encoder config");
        return -1;
    }
    int w = 0, h = 0;
    if (sscanf(enc->size, "%dx%d", &w, &h) != 2 ||
        w < 320 || w > 3840 || h < 240 || h > 2160 || (w & 1) || (h & 1)) {
        if (err && err_sz) snprintf(err, err_sz, "invalid encoder resolution (%s)", enc->size);
        return -1;
    }
    if (enc->fps < 15u || enc->fps > 120u) {
        if (err && err_sz) snprintf(err, err_sz, "fps must be 15..120");
        return -1;
    }
    if (enc->bitrate_kbps < 500u || enc->bitrate_kbps > 25000u) {
        if (err && err_sz) snprintf(err, err_sz, "bitrate must be 500..25000 kbps");
        return -1;
    }
    if (enc->slice_count < 1u || enc->slice_count > 8u) {
        if (err && err_sz) snprintf(err, err_sz, "slice_count must be 1..8");
        return -1;
    }
    if (enc->gop_size < 0.1 || enc->gop_size > 5.0) {
        if (err && err_sz) snprintf(err, err_sz, "gop_size must be 0.1..5.0");
        return -1;
    }
    if (enc->qp_delta < -30 || enc->qp_delta > 0) {
        if (err && err_sz) snprintf(err, err_sz, "qp_delta must be -30..0");
        return -1;
    }
    if (enc->min_qp > 51u || enc->max_qp > 51u) {
        if (err && err_sz) snprintf(err, err_sz, "min_qp/max_qp must be 0..51");
        return -1;
    }
    if (enc->min_qp != 0u && enc->min_qp < 10u) {
        if (err && err_sz) snprintf(err, err_sz, "min_qp must be 0 or 10..51");
        return -1;
    }
    if (enc->min_qp != 0u && enc->max_qp != 0u && enc->min_qp > enc->max_qp) {
        if (err && err_sz) snprintf(err, err_sz, "min_qp must be <= max_qp");
        return -1;
    }
    if (enc->noise_level > 5u) {
        if (err && err_sz) snprintf(err, err_sz, "noise_level must be 0..5");
        return -1;
    }
    /* Actual Waybeam resilience preset names (Star6E/Maruko/CV610). Defaults stay "off";
     * opt-in via /api/v1/apply encoder.resilience is restart-only (see waybeam README). */
    static const char *const k_res_ok[] = {
        "off", "rescue", "quality", "sprint", "racing", "sweep",
        "endurance", "patrol", "rally", "range", "fpv", "ltr"
    };
    int res_ok = 0;
    for (size_t i = 0; i < sizeof(k_res_ok) / sizeof(k_res_ok[0]); i++) {
        if (strcmp(enc->resilience, k_res_ok[i]) == 0) { res_ok = 1; break; }
    }
    if (!res_ok && strncmp(enc->resilience, "ltr:", 4) == 0) {
        char *end = NULL;
        long n = strtol(enc->resilience + 4, &end, 10);
        if (end && *end == '\0' && n >= 1 && n <= 255) res_ok = 1;
    }
    if (!res_ok) {
        if (err && err_sz) {
            snprintf(err, err_sz,
                     "resilience must be off|rescue|quality|sprint|racing|sweep|endurance|patrol|rally|range|fpv|ltr[:1-255]");
        }
        return -1;
    }
    return 0;
}

int falcon_waybeam_read_enc(const char *waybeam_cfg_path, falcon_waybeam_enc_t *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->size, sizeof(out->size), "%s", k_presets[0].size);
    out->fps = k_presets[0].fps;
    out->bitrate_kbps = k_presets[0].bitrate_kbps;
    out->slice_count = k_presets[0].slice_count;
    snprintf(out->resilience, sizeof(out->resilience), "%s", k_presets[0].resilience);
    out->roi_enabled = k_presets[0].roi_enabled;
    out->roi_qp = k_presets[0].roi_qp;
    out->gop_size = k_presets[0].gop_size;
    out->qp_delta = k_presets[0].qp_delta;
    out->min_qp = k_presets[0].min_qp;
    out->max_qp = k_presets[0].max_qp;
    out->noise_level = k_presets[0].noise_level;

    if (!waybeam_cfg_path || !waybeam_cfg_path[0]) {
        return -1;
    }
    char *txt = read_file_text(waybeam_cfg_path, 262144u);
    if (!txt) {
        return -1;
    }
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return -1;
    }
    const cJSON *v0 = cJSON_GetObjectItemCaseSensitive(root, "video0");
    if (v0 && cJSON_IsObject(v0)) {
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(v0, "size");
        if (sz && cJSON_IsString(sz) && sz->valuestring && sz->valuestring[0]) {
            snprintf(out->size, sizeof(out->size), "%s", sz->valuestring);
        }
        const cJSON *fps = cJSON_GetObjectItemCaseSensitive(v0, "fps");
        if (fps && cJSON_IsNumber(fps) && fps->valuedouble >= 15.0 && fps->valuedouble <= 120.0) {
            out->fps = (uint16_t)fps->valuedouble;
        }
        const cJSON *br = cJSON_GetObjectItemCaseSensitive(v0, "bitrate");
        if (br && cJSON_IsNumber(br) && br->valuedouble >= 500.0 && br->valuedouble <= 25000.0) {
            out->bitrate_kbps = (uint32_t)br->valuedouble;
        }
        const cJSON *sc = cJSON_GetObjectItemCaseSensitive(v0, "sliceCount");
        if (sc && cJSON_IsNumber(sc) && sc->valuedouble >= 1.0 && sc->valuedouble <= 8.0) {
            out->slice_count = (uint8_t)sc->valuedouble;
        }
        const cJSON *res = cJSON_GetObjectItemCaseSensitive(v0, "resilience");
        if (res && cJSON_IsString(res) && res->valuestring && res->valuestring[0]) {
            snprintf(out->resilience, sizeof(out->resilience), "%s", res->valuestring);
        }
        const cJSON *gop = cJSON_GetObjectItemCaseSensitive(v0, "gopSize");
        if (gop && cJSON_IsNumber(gop) && gop->valuedouble >= 0.1 && gop->valuedouble <= 5.0) {
            out->gop_size = gop->valuedouble;
        }
        const cJSON *qpd = cJSON_GetObjectItemCaseSensitive(v0, "qpDelta");
        if (qpd && cJSON_IsNumber(qpd) && qpd->valuedouble >= -30.0 && qpd->valuedouble <= 0.0) {
            out->qp_delta = (int8_t)qpd->valuedouble;
        }
        const cJSON *minq = cJSON_GetObjectItemCaseSensitive(v0, "minQp");
        if (minq && cJSON_IsNumber(minq) && minq->valuedouble >= 0.0 && minq->valuedouble <= 51.0) {
            out->min_qp = (uint8_t)minq->valuedouble;
        }
        const cJSON *maxq = cJSON_GetObjectItemCaseSensitive(v0, "maxQp");
        if (maxq && cJSON_IsNumber(maxq) && maxq->valuedouble >= 0.0 && maxq->valuedouble <= 51.0) {
            out->max_qp = (uint8_t)maxq->valuedouble;
        }
    }
    const cJSON *fpv = cJSON_GetObjectItemCaseSensitive(root, "fpv");
    if (fpv && cJSON_IsObject(fpv)) {
        const cJSON *re = cJSON_GetObjectItemCaseSensitive(fpv, "roiEnabled");
        if (re) {
            out->roi_enabled = cJSON_IsTrue(re) ? 1u : 0u;
        }
        const cJSON *rq = cJSON_GetObjectItemCaseSensitive(fpv, "roiQp");
        if (rq && cJSON_IsNumber(rq) && rq->valuedouble >= -30.0 && rq->valuedouble <= 0.0) {
            out->roi_qp = (int8_t)rq->valuedouble;
        }
        const cJSON *nl = cJSON_GetObjectItemCaseSensitive(fpv, "noiseLevel");
        if (nl && cJSON_IsNumber(nl) && nl->valuedouble >= 0.0 && nl->valuedouble <= 5.0) {
            out->noise_level = (uint8_t)nl->valuedouble;
        }
    }
    cJSON_Delete(root);
    return 0;
}

int falcon_waybeam_read_isp(const char *waybeam_cfg_path, falcon_waybeam_isp_t *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->gain_max = 0;
    out->shutter_max_us = 10000;
    snprintf(out->awb_mode, sizeof(out->awb_mode), "auto");
    out->awb_ct = 5500;
    out->roi_steps = 2;
    out->roi_center = 0.4;

    if (!waybeam_cfg_path || !waybeam_cfg_path[0]) {
        return -1;
    }
    char *txt = read_file_text(waybeam_cfg_path, 262144u);
    if (!txt) {
        return -1;
    }
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return -1;
    }
    const cJSON *isp = cJSON_GetObjectItemCaseSensitive(root, "isp");
    if (isp && cJSON_IsObject(isp)) {
        const cJSON *gm = cJSON_GetObjectItemCaseSensitive(isp, "gainMax");
        if (gm && cJSON_IsNumber(gm)) out->gain_max = gm->valueint;
        const cJSON *sm = cJSON_GetObjectItemCaseSensitive(isp, "shutterMaxUs");
        if (sm && cJSON_IsNumber(sm)) out->shutter_max_us = sm->valueint;
        const cJSON *am = cJSON_GetObjectItemCaseSensitive(isp, "awbMode");
        if (am && cJSON_IsString(am) && am->valuestring && am->valuestring[0]) {
            snprintf(out->awb_mode, sizeof(out->awb_mode), "%s", am->valuestring);
        }
        const cJSON *ac = cJSON_GetObjectItemCaseSensitive(isp, "awbCt");
        if (ac && cJSON_IsNumber(ac)) out->awb_ct = ac->valueint;
    }
    const cJSON *fpv = cJSON_GetObjectItemCaseSensitive(root, "fpv");
    if (fpv && cJSON_IsObject(fpv)) {
        const cJSON *rs = cJSON_GetObjectItemCaseSensitive(fpv, "roiSteps");
        if (rs && cJSON_IsNumber(rs)) out->roi_steps = rs->valueint;
        const cJSON *rc = cJSON_GetObjectItemCaseSensitive(fpv, "roiCenter");
        if (rc && cJSON_IsNumber(rc)) out->roi_center = rc->valuedouble;
    }
    cJSON_Delete(root);
    return 0;
}

int falcon_waybeam_restore_from_rom(const char *waybeam_cfg_path)
{
    if (!waybeam_cfg_path || !waybeam_cfg_path[0]) {
        return -1;
    }
    if (access("/rom/etc/waybeam.json", R_OK) == 0) {
        return falcon_file_copy_atomic("/rom/etc/waybeam.json", waybeam_cfg_path);
    }
    if (access(waybeam_cfg_path, F_OK) == 0) {
        return unlink(waybeam_cfg_path);
    }
    return 0;
}

static void json_set_number(cJSON *obj, const char *key, double val)
{
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddNumberToObject(obj, key, val);
}

static void json_set_string(cJSON *obj, const char *key, const char *val)
{
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddStringToObject(obj, key, val ? val : "");
}

static void json_set_bool(cJSON *obj, const char *key, int val)
{
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddBoolToObject(obj, key, val ? 1 : 0);
}

int falcon_waybeam_patch_file(const char *waybeam_cfg_path, const falcon_waybeam_enc_t *enc)
{
    if (!waybeam_cfg_path || !enc) {
        return -1;
    }
    cJSON *root = NULL;
    char *orig_txt = read_file_text(waybeam_cfg_path, 262144u);
    if (orig_txt) {
        root = cJSON_Parse(orig_txt);
    }
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        root = cJSON_CreateObject();
    }
    if (!root) {
        return -1;
    }

    cJSON *sensor = cJSON_GetObjectItemCaseSensitive(root, "sensor");
    if (!sensor || !cJSON_IsObject(sensor)) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "sensor");
        sensor = cJSON_AddObjectToObject(root, "sensor");
    }
    if (!cJSON_GetObjectItemCaseSensitive(sensor, "index")) {
        cJSON_AddNumberToObject(sensor, "index", -1);
    }
    if (!cJSON_GetObjectItemCaseSensitive(sensor, "mode")) {
        cJSON_AddNumberToObject(sensor, "mode", -1);
    }

    cJSON *v0 = cJSON_GetObjectItemCaseSensitive(root, "video0");
    if (!v0 || !cJSON_IsObject(v0)) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "video0");
        v0 = cJSON_AddObjectToObject(root, "video0");
    }
    json_set_string(v0, "rcMode", "cbr");
    json_set_string(v0, "size", enc->size);
    json_set_number(v0, "fps", (double)enc->fps);
    json_set_number(v0, "bitrate", (double)enc->bitrate_kbps);
    json_set_number(v0, "sliceCount", (double)enc->slice_count);
    json_set_string(v0, "resilience", enc->resilience);
    json_set_number(v0, "gopSize", enc->gop_size);
    /* qpDelta is the Star6E IDR-cost lever: negative raises I QP -> smaller IDRs at constant
     * rate (waybeam README measured 1280x720@60 CBR: IRAP 65 KB @0, 7.7 KB @-8, 3.6 KB @-12,
     * and ~4.8 KB / 4-slice IDR AU in golden_g3_sdr at -10). Presets carry their own value:
     * legacy/balanced profiles keep -10; 16-QAM 1080p100 presets use -7/-6 so the IDR keeps
     * enough quality to avoid blocky keyframes while still staying below ~2 P-frames. */
    json_set_number(v0, "qpDelta", (double)enc->qp_delta);
    json_set_number(v0, "minQp", (double)enc->min_qp);
    json_set_number(v0, "maxQp", (double)enc->max_qp);
    /* lowLatency is a CV610-only SDK feature on Star6E (waybeam venc_api.c marks it
     * unsupported: SigmaStar has no reader) - do not write inert CV610-only keys. */
    cJSON_DeleteItemFromObjectCaseSensitive(v0, "lowLatency");
    /* Adaptive frame gate: close at >=3 ring slots (reopen <=1, 20 ms debounce), escape after
     * 200 ms. Inert unless the consumer stalls; protects egress latency instead of adding it. */
    json_set_number(v0, "frameGateCloseSlots", 3.0);
    json_set_number(v0, "frameGateMaxClosedMs", 200.0);

    cJSON *isp = cJSON_GetObjectItemCaseSensitive(root, "isp");
    if (!isp || !cJSON_IsObject(isp)) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "isp");
        isp = cJSON_AddObjectToObject(root, "isp");
    }
    const cJSON *sr180 = cJSON_GetObjectItemCaseSensitive(isp, "shutterRule180");
    const cJSON *smax = cJSON_GetObjectItemCaseSensitive(isp, "shutterMaxUs");
    if (!(sr180 && cJSON_IsTrue(sr180)) && (!smax || !cJSON_IsNumber(smax) || smax->valuedouble <= 0.0)) {
        json_set_number(isp, "shutterMaxUs", 10000.0);
    }

    cJSON *fpv = cJSON_GetObjectItemCaseSensitive(root, "fpv");
    if (!fpv || !cJSON_IsObject(fpv)) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "fpv");
        fpv = cJSON_AddObjectToObject(root, "fpv");
    }
    json_set_bool(fpv, "roiEnabled", enc->roi_enabled ? 1 : 0);
    json_set_number(fpv, "roiQp", (double)enc->roi_qp);
    json_set_number(fpv, "noiseLevel", (double)enc->noise_level);
    if (!cJSON_GetObjectItemCaseSensitive(fpv, "roiSteps")) {
        json_set_number(fpv, "roiSteps", 2.0);
    }
    if (!cJSON_GetObjectItemCaseSensitive(fpv, "roiCenter")) {
        json_set_number(fpv, "roiCenter", 0.4);
    }

    char *out = cJSON_Print(root);
    cJSON_Delete(root);
    if (!out) {
        free(orig_txt);
        return -1;
    }
    size_t out_len = strlen(out);
    int unchanged = 0;
    if (orig_txt) {
        size_t orig_len = strlen(orig_txt);
        if (orig_len == out_len && memcmp(orig_txt, out, out_len) == 0) {
            unchanged = 1;
        } else if (orig_len == out_len + 1u && orig_txt[out_len] == '\n' &&
                   memcmp(orig_txt, out, out_len) == 0) {
            unchanged = 1;
        }
        free(orig_txt);
    }
    if (unchanged) {
        free(out);
        return 0;
    }
    int rc = write_text_atomic(waybeam_cfg_path, out, out_len);
    free(out);
    return rc;
}

int falcon_file_copy_atomic(const char *src_path, const char *dst_path)
{
    if (!src_path || !dst_path) {
        return -1;
    }
    char *txt = read_file_text(src_path, 262144u);
    if (!txt) {
        return -1;
    }
    int rc = write_text_atomic(dst_path, txt, strlen(txt));
    free(txt);
    return rc;
}

int falcon_config_reconcile_boot_preset(const char *config_dir,
                                        const char *waybeam_cfg_path,
                                        int is_imx415,
                                        falcon_config_t *cfg,
                                        falcon_waybeam_enc_t *enc)
{
    if (!cfg || !enc) {
        return 0;
    }
    /* One-time migration gate: once stamped with current schema_ver, preserve
     * intentional user edits (txp, gop, roi, noise, etc.) across every reboot. */
    if (cfg->schema_ver >= FALCON_CONFIG_SCHEMA_VER) {
        return 0;
    }
    /* Reconcile only the named G3 SDR presets; leave "custom" and other presets untouched. */
    int changed = 0;
    int named = (strcmp(cfg->preset, "g3_sdr_1080") == 0 ||
                 strcmp(cfg->preset, "g3_sdr") == 0 ||
                 strcmp(cfg->preset, "g3_sdr_lr") == 0 ||
                 strcmp(cfg->preset, "g3_sdr_1080p100") == 0 ||
                 strcmp(cfg->preset, "g3_sdr_1080p100_hq") == 0 ||
                 strcmp(cfg->preset, "g3_sdr_1080p90") == 0 ||
                 strcmp(cfg->preset, "g3_sdr_race") == 0);
    falcon_preset_spec_t sp;
    if (named && falcon_preset_lookup(cfg->preset, is_imx415, &sp) == 0) {
        /* Schema < 5 covers pre-LDPC BCC overlays (incl. schema 0..4).
         * Reconcile the full named preset once to 10 MHz + LDPC=1, then stamp
         * schema_ver=5 so every later user HTTP edit (txp/ldpc/gop/roi/noise/etc.)
         * survives all subsequent reboots. */
        uint8_t want_txp = sp.txp ? falcon_clamp_flight_tx_power(sp.txp, sp.stbc)
                                  : falcon_clamp_flight_tx_power(cfg->flight_tx_power, sp.stbc);
        if (cfg->bw_mhz != sp.bw_mhz || cfg->mcs != sp.mcs ||
            cfg->ldpc != sp.ldpc || cfg->stbc != sp.stbc ||
            cfg->fec_k != sp.fec_k || cfg->fec_n != sp.fec_n ||
            cfg->flight_tx_power != want_txp) {
            cfg->bw_mhz = sp.bw_mhz;
            cfg->mcs = sp.mcs;
            cfg->ldpc = sp.ldpc;
            cfg->stbc = sp.stbc;
            cfg->fec_k = sp.fec_k;
            cfg->fec_n = sp.fec_n;
            cfg->flight_tx_power = want_txp;
            changed |= 1;
        }

        double dgop = enc->gop_size - sp.gop_size;
        if (dgop < 0.0) dgop = -dgop;
        if (strcmp(enc->size, sp.size) != 0 || enc->fps != sp.fps ||
            enc->bitrate_kbps != sp.bitrate_kbps || enc->slice_count != sp.slice_count ||
            strcmp(enc->resilience, sp.resilience) != 0 ||
            enc->roi_enabled != sp.roi_enabled || enc->roi_qp != sp.roi_qp ||
            dgop > 0.01 || enc->qp_delta != sp.qp_delta ||
            enc->min_qp != sp.min_qp || enc->max_qp != sp.max_qp ||
            enc->noise_level != sp.noise_level) {
            snprintf(enc->size, sizeof(enc->size), "%s", sp.size);
            enc->fps = sp.fps;
            enc->bitrate_kbps = sp.bitrate_kbps;
            enc->slice_count = sp.slice_count;
            snprintf(enc->resilience, sizeof(enc->resilience), "%s", sp.resilience);
            enc->roi_enabled = sp.roi_enabled;
            enc->roi_qp = sp.roi_qp;
            enc->gop_size = sp.gop_size;
            enc->qp_delta = sp.qp_delta;
            enc->min_qp = sp.min_qp;
            enc->max_qp = sp.max_qp;
            enc->noise_level = sp.noise_level;
            if (waybeam_cfg_path && waybeam_cfg_path[0]) {
                (void)falcon_waybeam_patch_file(waybeam_cfg_path, enc);
            }
            changed |= 2;
        }
    }

    cfg->schema_ver = FALCON_CONFIG_SCHEMA_VER;
    cfg->crc32 = falcon_config_compute_crc32(cfg);
    /* Persist the migration stamp once so future user edits are never reconciled again. */
    if (config_dir && config_dir[0]) {
        char cfg_path[320], lg_path[320];
        snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", config_dir);
        snprintf(lg_path, sizeof(lg_path), "%s/last_good.json", config_dir);
        (void)falcon_config_save_file(cfg_path, cfg);
        (void)falcon_config_save_file(lg_path, cfg);
    }
    return changed;
}
