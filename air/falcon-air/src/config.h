#ifndef FALCON_CONFIG_H
#define FALCON_CONFIG_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FALCON_GIT_COMMIT
#define FALCON_GIT_COMMIT "unknown"
#endif
#ifndef FALCON_BUILD_TIME
#define FALCON_BUILD_TIME "unknown"
#endif
#ifndef FALCON_FW_VERSION
#define FALCON_FW_VERSION "1.0.0"
#endif
#ifndef FALCON_GIT_DIRTY
#define FALCON_GIT_DIRTY 0
#endif

#define FALCON_TX_PWR_BENCH        1u
#define FALCON_TX_PWR_MAX_1T1R    45u
#define FALCON_TX_PWR_MAX_2T2R    20u
#define FALCON_CONFIG_SCHEMA_VER   5u

/* MicroSD recovery return codes */
#define FALCON_SD_NONE       0
#define FALCON_SD_RESET      1
#define FALCON_SD_SAFE_MODE  2
#define FALCON_SD_IMPORTED   3
#define FALCON_SD_INVALID   -1

typedef struct {
    char     size[24];          /* e.g. 1280x720 */
    uint16_t fps;               /* 15..120 */
    uint32_t bitrate_kbps;      /* 500..25000 */
    uint8_t  slice_count;       /* 1..8 */
    char     resilience[24];    /* off | rescue | ... | ltr:N */
    uint8_t  roi_enabled;       /* 0 or 1 */
    int8_t   roi_qp;            /* -30..0 */
    double   gop_size;          /* 0.1..5.0 */
    int8_t   qp_delta;          /* Star6E I-frame vs P-frame QP delta, -30..0 (default -10) */
    uint8_t  min_qp;            /* Star6E CBR minQp (0 = driver default, else 10..51) */
    uint8_t  max_qp;            /* Star6E CBR maxQp (0 = driver default, else min_qp..51) */
    uint8_t  noise_level;       /* Star6E MI_VPE 3DNR fpv.noiseLevel (0..5) */
} falcon_waybeam_enc_t;

typedef struct {
    char     name[24];
    char     size[24];
    uint16_t fps;
    uint32_t bitrate_kbps;
    uint8_t  slice_count;
    char     resilience[24];
    uint8_t  roi_enabled;
    int8_t   roi_qp;
    double   gop_size;
    uint8_t  bw_mhz;
    uint8_t  mcs;
    uint8_t  ldpc;
    uint8_t  stbc;
    uint8_t  fec_k;
    uint8_t  fec_n;
    int8_t   qp_delta;          /* waybeam.json video0.qpDelta for this preset */
    uint8_t  txp;               /* safe default flight_tx_power (0 = keep current value) */
    uint8_t  min_qp;            /* waybeam.json video0.minQp (0 = driver default) */
    uint8_t  max_qp;            /* waybeam.json video0.maxQp (0 = driver default) */
    uint8_t  noise_level;       /* waybeam.json fpv.noiseLevel (0..5) */
} falcon_preset_spec_t;

typedef struct {
    uint8_t  channel;
    uint8_t  bw_mhz;            /* 10 or 20 */
    uint8_t  mcs;               /* 0..15 */
    uint8_t  ldpc;              /* 0 or 1 */
    uint8_t  stbc;              /* 0 or 1 */
    uint8_t  fec_k;             /* 1..56 */
    uint8_t  fec_n;             /* fec_k..64 */
    uint8_t  flight_tx_power;   /* 1..45 (stbc=0) or 1..20 (stbc=1) */
    uint16_t usb_vid;           /* default 0x0bda */
    uint16_t usb_pid;           /* default 0x881a */
    uint16_t http_port;         /* default 8080 */
    uint16_t waybeam_http_port; /* default 8081 */
    char     ifname[16];        /* AF_PACKET fallback iface, default wlan0 */
    char     shm_name[64];      /* frame-shm ring name, default venc_frames */
    char     preset[24];        /* racing | balanced | detail | long_range | g3_sdr | g3_sdr_1080 | g3_sdr_1080p100 | g3_sdr_1080p100_hq | g3_sdr_1080p90 | g3_sdr_race | g3_sdr_lr | custom */
    char     msp_uart[32];      /* e.g. /dev/ttyS1, empty disables */
    uint8_t  osd_enabled;       /* 0 or 1 */
    uint8_t  schema_ver;        /* migration stamp (0 = legacy unversioned) */
    uint32_t crc32;             /* IEEE 802.3 CRC32 over canonical fields */
} falcon_config_t;

typedef struct {
    int      gain_max;          /* isp.gainMax (0 = auto) */
    int      shutter_max_us;    /* isp.shutterMaxUs */
    char     awb_mode[16];      /* isp.awbMode ("auto" | "manual") */
    int      awb_ct;            /* isp.awbCt */
    int      roi_steps;         /* fpv.roiSteps */
    double   roi_center;        /* fpv.roiCenter */
} falcon_waybeam_isp_t;

/* Compile-time + on-image firmware identity surfaced over HTTP status. */
typedef struct {
    char fw_version[40];
    char git_commit[80];
    char build_time[48];
    int  dirty;
    char manifest_version[40];
    char manifest_commit[80];
    char manifest_build_time[48];
    int  manifest_found;
} falcon_fw_info_t;

/* Presets compiled into this binary (used for status.supported_presets). */
int falcon_preset_count(void);
const char *falcon_preset_name_at(int index);

/* Compile-time identity (FALCON_GIT_COMMIT / FALCON_BUILD_TIME / FALCON_FW_VERSION)
 * plus the on-image manifest (/etc/falcon-release, fallback /etc/falcon/firmware-commit). */
void falcon_fw_get_info(falcon_fw_info_t *out);

/* Lookup canonical preset for active sensor (is_imx415=0 for IMX335/default, 1 for IMX415). */
int falcon_preset_lookup(const char *name, int is_imx415, falcon_preset_spec_t *out);

/* Compute active preset ("racing" | "balanced" | "detail" | "long_range" | "g3_sdr" | "g3_sdr_1080" | "g3_sdr_1080p100" | "g3_sdr_1080p100_hq" | "g3_sdr_1080p90" | "g3_sdr_race" | "g3_sdr_lr" | "custom") from RF+encoder. */
const char *falcon_config_compute_active_preset(const falcon_config_t *cfg,
                                                const falcon_waybeam_enc_t *enc);

/* Validate encoder parameters before writing waybeam.json. */
int falcon_waybeam_validate_enc(const falcon_waybeam_enc_t *enc, char *err, size_t err_sz);

/* Read/patch waybeam.json atomically (preserving sensor={index:-1,mode:-1} & all unrelated blocks). */
int falcon_waybeam_read_enc(const char *waybeam_cfg_path, falcon_waybeam_enc_t *out);
int falcon_waybeam_read_isp(const char *waybeam_cfg_path, falcon_waybeam_isp_t *out);
int falcon_waybeam_patch_file(const char *waybeam_cfg_path, const falcon_waybeam_enc_t *enc);
int falcon_waybeam_restore_from_rom(const char *waybeam_cfg_path);
int falcon_file_copy_atomic(const char *src_path, const char *dst_path);

/* Reconcile stale persisted fields for named presets (g3_sdr_1080, g3_sdr, g3_sdr_lr)
 * without touching "custom" or other presets. Returns bitmask: 1=RF updated, 2=enc updated. */
int falcon_config_reconcile_boot_preset(const char *config_dir,
                                        const char *waybeam_cfg_path,
                                        int is_imx415,
                                        falcon_config_t *cfg,
                                        falcon_waybeam_enc_t *enc);

uint32_t falcon_crc32(const void *data, size_t len);

void falcon_config_defaults(falcon_config_t *cfg);

/* Apply one of the unified presets ("racing", "balanced", "detail", "long_range", "g3_sdr", "g3_sdr_1080", "g3_sdr_1080p100", "g3_sdr_1080p100_hq", "g3_sdr_1080p90", "g3_sdr_race", "g3_sdr_lr")
 * to cfg's RF fields and optionally return the matching encoder spec.
 * Returns 0 on success, -1 if preset_name is unknown. */
int falcon_config_apply_preset(falcon_config_t *cfg,
                               const char *preset_name,
                               falcon_preset_spec_t *out_enc);

/* Compute canonical IEEE 802.3 CRC32 of config fields (excluding cfg->crc32). */
uint32_t falcon_config_compute_crc32(const falcon_config_t *cfg);

/* Clamp flight_tx_power to hardware/thermal bounds:
 * stbc == 0 -> [1, 45], stbc == 1 -> [1, 20]. */
uint8_t falcon_clamp_flight_tx_power(uint8_t requested, uint8_t stbc);

/* Validate all fields (returns 0 if valid, -1 if invalid).
 * Clamps flight_tx_power if clamp_tx != 0; otherwise rejects out-of-range TX power. */
int falcon_config_validate(falcon_config_t *cfg, int clamp_tx);

/* Parse JSON string into cfg. If require_crc != 0, enforces valid hex "crc32" field.
 * Returns 0 on success, -1 on syntax/schema/CRC error. */
int falcon_config_parse_json(const char *json_str,
                             falcon_config_t *cfg,
                             int require_crc,
                             int clamp_tx);

/* Format cfg (with updated cfg->crc32) into newly allocated JSON string (caller frees). */
char *falcon_config_to_json(falcon_config_t *cfg);

/* Load CRC32-validated config file; returns 0 on success, -1 on error. */
int falcon_config_load_file(const char *path, falcon_config_t *cfg, int require_crc);

/* Atomically write config file (updates cfg->crc32, writes .tmp + fsync + rename). */
int falcon_config_save_file(const char *path, falcon_config_t *cfg);

/* Layer 2: Write pending_config.json without touching config.json or last_good.json. */
int falcon_config_save_pending(const char *config_dir, falcon_config_t *cfg);

/* Layer 2: Atomically commit pending config -> config.json + last_good.json and unlink pending. */
int falcon_config_commit_pending(const char *config_dir, falcon_config_t *cfg);

/* Load config with zero-wear normal boot & automatic rollback to last_good.json
 * (or compiled-in safe defaults if neither is valid).
 * If pending_config.json is present on boot, rolls back to last_good.json and sets *out_rolled_back=1.
 * Corrupt config files are quarantined to *.corrupt and config.json is repaired from last_good.json
 * so rollback_cnt increments once rather than on every reboot. */
int falcon_config_load_with_rollback(const char *config_dir,
                                     falcon_config_t *cfg,
                                     int *out_rolled_back);

/* Boot-time MicroSD recovery check (checked BEFORE RF/encoder start):
 * 1. If <sd_dir>/FALCON_SAFE_MODE exists: returns FALCON_SD_SAFE_MODE.
 * 2. Else if <sd_dir>/FALCON_RESET or <sd_dir>/FALCON_RESET.txt exists (or the marker
 *    was already consumed by falcon-sd-rescue.sh): resets config.json & last_good.json to
 *    defaults, removes pending_config.json and both markers, returns FALCON_SD_RESET.
 * 3. Else if <sd_dir>/falcon.json exists and validates: imports to config.json & last_good.json,
 *    returns FALCON_SD_IMPORTED.
 * Returns FALCON_SD_NONE if no markers, FALCON_SD_INVALID on corrupt falcon.json. */
int falcon_sd_recovery_check(const char *sd_dir,
                             const char *config_dir,
                             falcon_config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_CONFIG_H */
