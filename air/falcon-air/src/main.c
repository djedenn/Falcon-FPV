#define _POSIX_C_SOURCE 200809L

#include "cJSON.h"
#include "config.h"
#include "falcon_link.h"
#include "httpd.h"
#include "msp_uart.h"
#include "ota.h"
#include "supervisor_logic.h"
#include "tx_worker.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/watchdog.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WATCHDOG_TIMEOUT_SEC 10
#define SUP_LOG_CAP          64
#define SUP_LOG_LINE_LEN     160

typedef struct {
    char            config_dir[256];
    char            sd_dir[256];
    char            waybeam_bin[256];
    char            waybeam_cfg[256];
    char            tmpcfg_so[256];
    char            eth0_carrier_file[256];
    char            heartbeat_file[256];
    int             use_watchdog;
    int             launch_waybeam;
    int             wdt_fd;

    pthread_mutex_t mu;
    pthread_mutex_t log_mu;
    falcon_config_t cfg;
    falcon_config_t last_good_cfg;
    falcon_waybeam_enc_t enc_cfg;
    falcon_waybeam_enc_t last_good_enc;
    falcon_supervisor_state_t sup;
    falcon_sup_logic_t logic;
    falcon_tx_worker_t *tx;
    falcon_httpd_t     *httpd;
    falcon_msp_uart_t  *msp;

    int             is_imx415;
    int             have_last_good;
    pid_t           waybeam_pid;
    uint64_t        waybeam_up_since_sec;
    uint64_t        pending_base_tx_frames;
    int             strikes_at_pending_start;
    uint8_t         last_eth0_up;
    uint64_t        boot_sec;
    int             reload_tx_requested;
    int             stop_subsystems_requested;
    int             tx_strike_reported;

    int             job_active; /* 0=idle, 1=wait_waybeam_stop, 2=finish_reconf */
    uint64_t        job_started_ms;
    int             job_restart_waybeam;
    int             job_reconf_rf;
    int             job_simulate_fail;
    falcon_config_t job_next_cfg;
    falcon_waybeam_enc_t job_next_enc;

    char            log_ring[SUP_LOG_CAP][SUP_LOG_LINE_LEN];
    size_t          log_head;
    size_t          log_count;
} supervisor_ctx_t;

static volatile sig_atomic_t g_quit = 0;

static void write_heartbeat(const char *path)
{
    if (!path || !path[0]) {
        return;
    }
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return;
    }
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "%lld %ld\n", (long long)time(NULL), (long)getpid());
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)write(fd, buf, (size_t)n);
    }
    close(fd);
    (void)rename(tmp, path);
}

static void on_sig(int sig)
{
    (void)sig;
    g_quit = 1;
}

static uint64_t mono_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sup_logf(supervisor_ctx_t *ctx, const char *fmt, ...)
{
    char line[SUP_LOG_LINE_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    fprintf(stderr, "%s\n", line);
    if (!ctx) return;

    pthread_mutex_lock(&ctx->log_mu);
    snprintf(ctx->log_ring[ctx->log_head], SUP_LOG_LINE_LEN, "%s", line);
    ctx->log_head = (ctx->log_head + 1u) % SUP_LOG_CAP;
    if (ctx->log_count < SUP_LOG_CAP) {
        ctx->log_count++;
    }
    pthread_mutex_unlock(&ctx->log_mu);
}

/* Corechip SR9900 USB-C Ethernet carrier detector:
 * Returns 1 if eth0 carrier is UP (USB-C attached), 0 if DOWN/absent (Flight LiPo). */
static int read_eth0_carrier(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return 0;
    }
    int c = 0;
    if (fscanf(f, "%d", &c) != 1) {
        c = 0;
    }
    fclose(f);
    return (c == 1) ? 1 : 0;
}

static uint32_t load_rollback_cnt(const char *config_dir)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/rollback_cnt", config_dir);
    FILE *f = fopen(path, "r");
    if (!f) {
        return 0;
    }
    unsigned long v = 0;
    if (fscanf(f, "%lu", &v) != 1) {
        v = 0;
    }
    fclose(f);
    return (uint32_t)v;
}

static void save_rollback_cnt(const char *config_dir, uint32_t cnt)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/rollback_cnt", config_dir);
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "%u\n", cnt);
        fclose(f);
    }
}

static void rollback_marker_path(const supervisor_ctx_t *ctx, char *out, size_t out_sz)
{
    snprintf(out, out_sz, "%s/rollback_active", ctx->config_dir);
}

static void rollback_marker_write(supervisor_ctx_t *ctx, const char *reason)
{
    char path[320];
    rollback_marker_path(ctx, path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) {
        return;
    }
    fprintf(f, "%s\n", (reason && reason[0]) ? reason : "rollback");
    fflush(f);
    (void)fsync(fileno(f));
    fclose(f);
}

static void rollback_marker_clear(supervisor_ctx_t *ctx)
{
    char path[320];
    rollback_marker_path(ctx, path, sizeof(path));
    (void)unlink(path);
}

static int rollback_marker_present(const supervisor_ctx_t *ctx)
{
    char path[320];
    rollback_marker_path(ctx, path, sizeof(path));
    return access(path, F_OK) == 0;
}

/* ---------------- Persistent OTA status (/etc/falcon/ota_status.json) ---------------- */

static void ota_status_path(const supervisor_ctx_t *ctx, char *out, size_t out_sz)
{
    snprintf(out, out_sz, "%s/ota_status.json", ctx->config_dir);
}

static cJSON *ota_status_load(const supervisor_ctx_t *ctx)
{
    char path[320];
    ota_status_path(ctx, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1u, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *root = cJSON_Parse(buf);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static int ota_status_save(supervisor_ctx_t *ctx, cJSON *root)
{
    if (!ctx || !root) {
        return -1;
    }
    char *printed = cJSON_PrintUnformatted(root);
    if (!printed) {
        return -1;
    }
    char path[320], tmp[352];
    ota_status_path(ctx, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        free(printed);
        return -1;
    }
    size_t len = strlen(printed);
    int ok = (fwrite(printed, 1, len, f) == len) && (fputc('\n', f) != EOF);
    if (ok && fflush(f) != 0) ok = 0;
    if (ok && fsync(fileno(f)) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    free(printed);
    if (!ok) {
        (void)unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    return 0;
}

static int ota_status_record(supervisor_ctx_t *ctx,
                             const char *state,
                             int ok,
                             const char *partition,
                             const char *dev,
                             const char *sha256,
                             const char *image_commit,
                             const char *image_build_time,
                             const char *message,
                             const char *error)
{
    cJSON *root = ota_status_load(ctx);
    if (!root) {
        root = cJSON_CreateObject();
    }
    if (!root) {
        return -1;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(root, "state");
    cJSON_AddStringToObject(root, "state", state ? state : "unknown");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "ok");
    cJSON_AddBoolToObject(root, "ok", ok ? 1 : 0);
    cJSON_DeleteItemFromObjectCaseSensitive(root, "partition");
    cJSON_AddStringToObject(root, "partition", partition ? partition : "");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "dev");
    cJSON_AddStringToObject(root, "dev", dev ? dev : "");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "sha256");
    cJSON_AddStringToObject(root, "sha256", sha256 ? sha256 : "");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "image_commit");
    cJSON_AddStringToObject(root, "image_commit", image_commit ? image_commit : "");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "image_build_time");
    cJSON_AddStringToObject(root, "image_build_time", image_build_time ? image_build_time : "");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "message");
    cJSON_AddStringToObject(root, "message", message ? message : "");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "error");
    cJSON_AddStringToObject(root, "error", error ? error : "");
    falcon_fw_info_t fw;
    falcon_fw_get_info(&fw);
    cJSON_DeleteItemFromObjectCaseSensitive(root, "running_commit");
    cJSON_AddStringToObject(root, "running_commit", fw.git_commit);
    cJSON_DeleteItemFromObjectCaseSensitive(root, "running_build_time");
    cJSON_AddStringToObject(root, "running_build_time", fw.build_time);
    cJSON_DeleteItemFromObjectCaseSensitive(root, "updated_at");
    cJSON_AddNumberToObject(root, "updated_at", (double)time(NULL));
    int rc = ota_status_save(ctx, root);
    cJSON_Delete(root);
    return rc;
}

static void ota_status_reconcile_boot(supervisor_ctx_t *ctx)
{
    cJSON *root = ota_status_load(ctx);
    if (!root) {
        return;
    }
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "state");
    const char *state = (st && cJSON_IsString(st) && st->valuestring) ? st->valuestring : "";
    falcon_fw_info_t fw;
    falcon_fw_get_info(&fw);
    int dirty = 0;
    if (strcmp(state, "flashed_pending_reboot") == 0 || strcmp(state, "writing") == 0) {
        const cJSON *ic = cJSON_GetObjectItemCaseSensitive(root, "image_commit");
        const char *want = (ic && cJSON_IsString(ic) && ic->valuestring) ? ic->valuestring : "";
        /* Legacy flasher compatibility: first flash from pre-fw_commit firmware cannot
         * send image_commit; the new rootfs /etc/falcon-release still identifies the image. */
        if (want[0] == '\0' && fw.manifest_commit[0] != '\0') {
            want = fw.manifest_commit;
        }
        int match = (want[0] != '\0' && strcmp(want, fw.git_commit) == 0);
        cJSON_DeleteItemFromObjectCaseSensitive(root, "state");
        cJSON_AddStringToObject(root, "state", match ? "applied_verified" : "flash_not_applied_rolled_back");
        cJSON_DeleteItemFromObjectCaseSensitive(root, "ok");
        cJSON_AddBoolToObject(root, "ok", match ? 1 : 0);
        cJSON_DeleteItemFromObjectCaseSensitive(root, "boot_verified");
        cJSON_AddBoolToObject(root, "boot_verified", match ? 1 : 0);
        cJSON_DeleteItemFromObjectCaseSensitive(root, "running_commit");
        cJSON_AddStringToObject(root, "running_commit", fw.git_commit);
        cJSON_DeleteItemFromObjectCaseSensitive(root, "running_build_time");
        cJSON_AddStringToObject(root, "running_build_time", fw.build_time);
        char msg[256], err[256];
        if (match) {
            snprintf(msg, sizeof(msg), "Booted flashed image %s (%s)", fw.git_commit, fw.build_time);
            err[0] = '\0';
        } else {
            snprintf(msg, sizeof(msg), "Flash not applied / rolled back");
            snprintf(err, sizeof(err), "expected %s, running %s",
                     want[0] ? want : "<unknown>", fw.git_commit);
        }
        cJSON_DeleteItemFromObjectCaseSensitive(root, "message");
        cJSON_AddStringToObject(root, "message", msg);
        cJSON_DeleteItemFromObjectCaseSensitive(root, "error");
        cJSON_AddStringToObject(root, "error", err);
        dirty = 1;
        sup_logf(ctx, "[sup] OTA boot check: %s (expected=%s running=%s build=%s)",
                 match ? "APPLIED/VERIFIED" : "NOT APPLIED/ROLLED BACK",
                 want[0] ? want : "<unknown>", fw.git_commit, fw.build_time);
    }
    if (dirty) {
        (void)ota_status_save(ctx, root);
    }
    cJSON_Delete(root);
}

static int open_watchdog(int enable)
{
    if (!enable) {
        return -1;
    }
    int fd = open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "[sup] /dev/watchdog unavailable (%s) -- continuing without HW WDT\n",
                strerror(errno));
        return -1;
    }
    int timeout = WATCHDOG_TIMEOUT_SEC;
    (void)ioctl(fd, WDIOC_SETTIMEOUT, &timeout);
    fprintf(stderr, "[sup] /dev/watchdog armed (%ds timeout)\n", WATCHDOG_TIMEOUT_SEC);
    return fd;
}

static void pet_watchdog(int wdt_fd)
{
    if (wdt_fd >= 0) {
        int dummy = 0;
        (void)ioctl(wdt_fd, WDIOC_KEEPALIVE, &dummy);
    }
}

static void disarm_watchdog(int wdt_fd)
{
    if (wdt_fd >= 0) {
        (void)write(wdt_fd, "V", 1);
        close(wdt_fd);
    }
}

static pid_t spawn_waybeam(const supervisor_ctx_t *ctx)
{
    if (!ctx->launch_waybeam || ctx->waybeam_bin[0] == '\0') {
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("[sup] fork waybeam");
        return -1;
    }
    if (pid == 0) {
        if (ctx->waybeam_cfg[0] != '\0' &&
            strcmp(ctx->waybeam_cfg, "/etc/waybeam.json") != 0 &&
            ctx->tmpcfg_so[0] != '\0' &&
            access(ctx->tmpcfg_so, R_OK) == 0) {
            setenv("FALCON_WAYBEAM_CFG", ctx->waybeam_cfg, 1);
            setenv("LD_PRELOAD", ctx->tmpcfg_so, 1);
        }
        char *argv[] = {(char *)ctx->waybeam_bin, NULL};
        execv(ctx->waybeam_bin, argv);
        perror("[sup] execv waybeam");
        _exit(127);
    }
    fprintf(stderr, "[sup] launched waybeam (pid=%d)\n", (int)pid);
    return pid;
}

static void stop_waybeam(supervisor_ctx_t *ctx)
{
    if (ctx->waybeam_pid > 0) {
        kill(ctx->waybeam_pid, SIGTERM);
        /* Wait up to 3s for confirmed exit before SIGKILL fallback. */
        for (int i = 0; i < 60; i++) {
            int status = 0;
            pid_t r = waitpid(ctx->waybeam_pid, &status, WNOHANG);
            if (r == ctx->waybeam_pid) {
                ctx->waybeam_pid = -1;
                return;
            }
            struct timespec ts = {0, 50000000L};
            nanosleep(&ts, NULL);
        }
        kill(ctx->waybeam_pid, SIGKILL);
        waitpid(ctx->waybeam_pid, NULL, 0);
        ctx->waybeam_pid = -1;
    }
}

static void on_msp_dp(const uint8_t *payload, size_t len, void *user)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    if (!ctx) return;
    pthread_mutex_lock(&ctx->mu);
    falcon_tx_worker_t *txw = ctx->tx;
    pthread_mutex_unlock(&ctx->mu);
    if (txw) {
        falcon_tx_worker_send_msp(txw, payload, len);
    }
}

static int detect_imx415_loaded(void)
{
    FILE *f = fopen("/proc/modules", "r");
    if (!f) {
        return 0;
    }
    char line[256];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "imx415") != NULL) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static void cb_get_status(void *user,
                          falcon_config_t *cfg,
                          falcon_supervisor_state_t *sup,
                          falcon_sup_logic_t *logic,
                          falcon_tx_stats_t *tx,
                          falcon_waybeam_enc_t *enc,
                          uint32_t *pending_rem_s)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    uint64_t now = mono_sec();
    pthread_mutex_lock(&ctx->mu);
    *cfg = ctx->cfg;
    *sup = ctx->sup;
    *logic = ctx->logic;
    if (enc) {
        *enc = ctx->enc_cfg;
    }
    if (ctx->logic.pending_active && !ctx->logic.health_committed) {
        uint64_t target = (ctx->logic.commit_target_sec > 0ULL)
            ? ctx->logic.commit_target_sec : FALCON_HEALTH_COMMIT_SEC;
        uint64_t start = (ctx->logic.early_healthy_since_sec > 0ULL)
            ? ctx->logic.early_healthy_since_sec : ctx->logic.healthy_since_sec;
        if (start == 0ULL) {
            *pending_rem_s = (uint32_t)target;
        } else {
            uint64_t el = (now >= start) ? (now - start) : 0ULL;
            *pending_rem_s = (el < target) ? (uint32_t)(target - el) : 0u;
        }
    } else {
        *pending_rem_s = 0u;
    }
    falcon_tx_worker_t *txw = ctx->tx;
    pthread_mutex_unlock(&ctx->mu);

    if (txw) {
        falcon_tx_worker_get_stats(txw, tx);
    } else {
        memset(tx, 0, sizeof(*tx));
        tx->soc_temp_c_x10 = falcon_read_soc_temp_x10();
    }
}

static uint16_t sample_cpu_pct_x10(void)
{
    static uint64_t prev_total = 0;
    static uint64_t prev_idle = 0;
    static int have_prev = 0;
    static uint16_t last_pct_x10 = 0;

    FILE *f = fopen("/proc/stat", "r");
    if (!f) {
        return last_pct_x10;
    }
    unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, irq = 0, sirq = 0, st = 0;
    int scanned = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                         &u, &n, &s, &id, &io, &irq, &sirq, &st);
    fclose(f);
    if (scanned < 4) {
        return last_pct_x10;
    }
    uint64_t idle_all = id + io;
    uint64_t total_all = u + n + s + idle_all + irq + sirq + st;
    if (have_prev && total_all > prev_total) {
        uint64_t dt = total_all - prev_total;
        uint64_t didle = (idle_all >= prev_idle) ? (idle_all - prev_idle) : 0ULL;
        uint64_t busy = (dt > didle) ? (dt - didle) : 0ULL;
        last_pct_x10 = (uint16_t)((busy * 1000ULL) / dt);
    }
    prev_total = total_all;
    prev_idle = idle_all;
    have_prev = 1;
    return last_pct_x10;
}

static void execute_hot_rollback(supervisor_ctx_t *ctx, const char *reason, uint8_t cur_want_pwr)
{
    pthread_mutex_lock(&ctx->mu);
    if (!ctx->have_last_good) {
        pthread_mutex_unlock(&ctx->mu);
        return;
    }
    int need_wb = (strcmp(ctx->enc_cfg.size, ctx->last_good_enc.size) != 0 ||
                   ctx->enc_cfg.fps != ctx->last_good_enc.fps ||
                   ctx->enc_cfg.bitrate_kbps != ctx->last_good_enc.bitrate_kbps ||
                   ctx->enc_cfg.slice_count != ctx->last_good_enc.slice_count ||
                   strcmp(ctx->enc_cfg.resilience, ctx->last_good_enc.resilience) != 0 ||
                   ctx->enc_cfg.roi_enabled != ctx->last_good_enc.roi_enabled ||
                   ctx->enc_cfg.roi_qp != ctx->last_good_enc.roi_qp ||
                   ctx->enc_cfg.min_qp != ctx->last_good_enc.min_qp ||
                   ctx->enc_cfg.max_qp != ctx->last_good_enc.max_qp ||
                   ctx->enc_cfg.noise_level != ctx->last_good_enc.noise_level ||
                   (ctx->enc_cfg.gop_size - ctx->last_good_enc.gop_size > 0.01) ||
                   (ctx->last_good_enc.gop_size - ctx->enc_cfg.gop_size > 0.01));
    ctx->cfg = ctx->last_good_cfg;
    ctx->enc_cfg = ctx->last_good_enc;
    falcon_config_t lg_cfg = ctx->last_good_cfg;
    falcon_waybeam_enc_t lg_enc = ctx->last_good_enc;
    falcon_sup_logic_t logic_snap = ctx->logic;
    int eth0_snap = ctx->last_eth0_up ? 1 : 0;
    falcon_sup_logic_mark_rolled_back(&ctx->logic, reason);
    ctx->sup.rollback_cnt = ctx->logic.rollback_cnt;
    ctx->sup.rollback_active = ctx->logic.rollback_active;
    ctx->sup.health_committed = 1u;
    uint32_t rb_cnt = ctx->logic.rollback_cnt;
    ctx->job_active = 0;
    ctx->job_simulate_fail = 0;
    falcon_tx_worker_t *txw = ctx->tx;
    pthread_mutex_unlock(&ctx->mu);

    char pending_path[300];
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", ctx->config_dir);
    (void)unlink(pending_path);
    save_rollback_cnt(ctx->config_dir, rb_cnt);
    rollback_marker_write(ctx, reason ? reason : "hot rollback");

    if (need_wb || ctx->waybeam_pid <= 0) {
        if (ctx->waybeam_cfg[0] != '\0') {
            (void)falcon_waybeam_patch_file(ctx->waybeam_cfg, &lg_enc);
        }
        stop_waybeam(ctx);
        (void)unlink("/dev/shm/venc_frames");
        if (ctx->launch_waybeam) {
            ctx->waybeam_pid = spawn_waybeam(ctx);
            if (ctx->waybeam_pid > 0) ctx->waybeam_up_since_sec = mono_sec();
        }
        if (txw) {
            falcon_tx_worker_reset_ring(txw);
        }
    }
    if (txw) {
        uint8_t restored_pwr = 0;
        falcon_sup_logic_resolve(&logic_snap, &lg_cfg, eth0_snap, NULL, NULL, NULL, &restored_pwr);
        uint8_t pwr = restored_pwr ? restored_pwr : (cur_want_pwr ? cur_want_pwr : lg_cfg.flight_tx_power);
        (void)falcon_tx_worker_reconfigure(txw, &lg_cfg, pwr);
    }
    sup_logf(ctx, "[sup] HOT ROLLBACK -> %s (%s)", lg_cfg.preset, reason ? reason : "verify failed");
}

static int enc_differs(const falcon_waybeam_enc_t *a, const falcon_waybeam_enc_t *b)
{
    return strcmp(a->size, b->size) != 0 ||
           a->fps != b->fps ||
           a->bitrate_kbps != b->bitrate_kbps ||
           a->slice_count != b->slice_count ||
           strcmp(a->resilience, b->resilience) != 0 ||
           a->roi_enabled != b->roi_enabled ||
           a->roi_qp != b->roi_qp ||
           (a->gop_size - b->gop_size > 0.01) ||
           (b->gop_size - a->gop_size > 0.01) ||
           a->qp_delta != b->qp_delta ||
           a->min_qp != b->min_qp ||
           a->max_qp != b->max_qp ||
           a->noise_level != b->noise_level;
}

static int rf_differs(const falcon_config_t *a, const falcon_config_t *b)
{
    return a->channel != b->channel ||
           a->bw_mhz != b->bw_mhz ||
           a->mcs != b->mcs ||
           a->ldpc != b->ldpc ||
           a->stbc != b->stbc ||
           a->fec_k != b->fec_k ||
           a->fec_n != b->fec_n ||
           a->flight_tx_power != b->flight_tx_power;
}

static void cb_get_unified_config_json(void *user, char *resp_buf, size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    falcon_config_t cfg;
    falcon_waybeam_enc_t enc;
    falcon_waybeam_isp_t isp;
    falcon_sup_logic_t logic;
    uint32_t rem = 0;
    falcon_supervisor_state_t sup;
    falcon_tx_stats_t tx;
    cb_get_status(ctx, &cfg, &sup, &logic, &tx, &enc, &rem);
    (void)falcon_waybeam_read_isp(ctx->waybeam_cfg, &isp);
    const char *active_preset = falcon_config_compute_active_preset(&cfg, &enc);

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"oom\"}");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(root, "active_preset", active_preset);
    cJSON_AddNumberToObject(root, "config_revision", (double)logic.config_revision);
    cJSON_AddStringToObject(root, "apply_state", falcon_apply_state_name(logic.apply_state));
    cJSON_AddBoolToObject(root, "requires_reboot", logic.requires_reboot ? 1 : 0);
    cJSON_AddNumberToObject(root, "verify_remaining_s", (double)rem);
    cJSON_AddNumberToObject(root, "rollback_count", (double)logic.rollback_cnt);
    cJSON_AddStringToObject(root, "last_error", logic.last_error);

    cJSON *rf = cJSON_AddObjectToObject(root, "rf");
    if (rf) {
        cJSON_AddNumberToObject(rf, "channel", cfg.channel);
        cJSON_AddNumberToObject(rf, "bw_mhz", cfg.bw_mhz);
        cJSON_AddNumberToObject(rf, "mcs", cfg.mcs);
        cJSON_AddNumberToObject(rf, "ldpc", cfg.ldpc);
        cJSON_AddNumberToObject(rf, "stbc", cfg.stbc);
        cJSON_AddNumberToObject(rf, "fec_k", cfg.fec_k);
        cJSON_AddNumberToObject(rf, "fec_n", cfg.fec_n);
        cJSON_AddNumberToObject(rf, "flight_tx_power", cfg.flight_tx_power);
        cJSON_AddBoolToObject(rf, "osd_enabled", cfg.osd_enabled ? 1 : 0);
        cJSON_AddStringToObject(rf, "preset", active_preset);
    }

    cJSON *enc_o = cJSON_AddObjectToObject(root, "encoder");
    if (enc_o) {
        cJSON_AddStringToObject(enc_o, "size", enc.size);
        cJSON_AddNumberToObject(enc_o, "fps", enc.fps);
        cJSON_AddNumberToObject(enc_o, "bitrate_kbps", enc.bitrate_kbps);
        cJSON_AddNumberToObject(enc_o, "slice_count", enc.slice_count);
        cJSON_AddStringToObject(enc_o, "resilience", enc.resilience);
        cJSON_AddBoolToObject(enc_o, "roi_enabled", enc.roi_enabled ? 1 : 0);
        cJSON_AddNumberToObject(enc_o, "roi_qp", (int)enc.roi_qp);
        cJSON_AddNumberToObject(enc_o, "gop_size", enc.gop_size);
        cJSON_AddNumberToObject(enc_o, "qp_delta", (int)enc.qp_delta);
        cJSON_AddNumberToObject(enc_o, "min_qp", enc.min_qp);
        cJSON_AddNumberToObject(enc_o, "max_qp", enc.max_qp);
        cJSON_AddNumberToObject(enc_o, "noise_level", enc.noise_level);
    }

    cJSON *data = cJSON_AddObjectToObject(root, "data");
    cJSON *dc = data ? cJSON_AddObjectToObject(data, "config") : NULL;
    if (dc) {
        cJSON *v0 = cJSON_AddObjectToObject(dc, "video0");
        if (v0) {
            cJSON_AddStringToObject(v0, "size", enc.size);
            cJSON_AddNumberToObject(v0, "fps", enc.fps);
            cJSON_AddNumberToObject(v0, "bitrate", enc.bitrate_kbps);
            cJSON_AddNumberToObject(v0, "sliceCount", enc.slice_count);
            cJSON_AddStringToObject(v0, "resilience", enc.resilience);
            cJSON_AddNumberToObject(v0, "gopSize", enc.gop_size);
            cJSON_AddNumberToObject(v0, "qpDelta", (int)enc.qp_delta);
            cJSON_AddNumberToObject(v0, "minQp", enc.min_qp);
            cJSON_AddNumberToObject(v0, "maxQp", enc.max_qp);
        }
        cJSON *fpv = cJSON_AddObjectToObject(dc, "fpv");
        if (fpv) {
            cJSON_AddBoolToObject(fpv, "roiEnabled", enc.roi_enabled ? 1 : 0);
            cJSON_AddNumberToObject(fpv, "roiQp", (int)enc.roi_qp);
            cJSON_AddNumberToObject(fpv, "roiSteps", isp.roi_steps);
            cJSON_AddNumberToObject(fpv, "roiCenter", isp.roi_center);
            cJSON_AddNumberToObject(fpv, "noiseLevel", enc.noise_level);
        }
        cJSON *isp_o = cJSON_AddObjectToObject(dc, "isp");
        if (isp_o) {
            cJSON_AddNumberToObject(isp_o, "gainMax", isp.gain_max);
            cJSON_AddNumberToObject(isp_o, "shutterMaxUs", isp.shutter_max_us);
            cJSON_AddStringToObject(isp_o, "awbMode", isp.awb_mode);
            cJSON_AddNumberToObject(isp_o, "awbCt", isp.awb_ct);
        }
    }

    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed) {
        snprintf(resp_buf, resp_sz, "%s", printed);
        free(printed);
    } else {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"oom\"}");
    }
}

static int cb_apply_unified_json(void *user,
                                 const char *json_body,
                                 char *resp_buf,
                                 size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    cJSON *root = cJSON_Parse(json_body ? json_body : "{}");
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"invalid JSON\"}");
        return -1;
    }

    pthread_mutex_lock(&ctx->mu);
    if (ctx->job_active || ctx->logic.safe_mode || ctx->logic.flash_prep) {
        uint32_t rev = ctx->logic.config_revision;
        const char *st = falcon_apply_state_name(ctx->logic.apply_state);
        pthread_mutex_unlock(&ctx->mu);
        cJSON_Delete(root);
        snprintf(resp_buf, resp_sz,
                 "{\"ok\":false,\"error\":\"apply busy or blocked\",\"config_revision\":%u,\"apply_state\":\"%s\"}",
                 rev, st);
        return -1;
    }
    falcon_config_t next_cfg = ctx->cfg;
    falcon_waybeam_enc_t next_enc = ctx->enc_cfg;
    falcon_config_t prev_cfg = ctx->cfg;
    falcon_waybeam_enc_t prev_enc = ctx->enc_cfg;
    int pending_already = ctx->logic.pending_active;
    int is_415 = ctx->is_imx415;
    pthread_mutex_unlock(&ctx->mu);

    const cJSON *preset_j = cJSON_GetObjectItemCaseSensitive(root, "preset");
    if (preset_j && cJSON_IsString(preset_j) && preset_j->valuestring &&
        strcmp(preset_j->valuestring, "custom") != 0) {
        falcon_preset_spec_t spec;
        if (falcon_preset_lookup(preset_j->valuestring, is_415, &spec) != 0) {
            char msg[384];
            snprintf(msg, sizeof(msg),
                     "unknown preset '%s'; supported by this firmware: racing, balanced, detail, "
                     "long_range, g3_sdr, g3_sdr_1080, g3_sdr_1080p100, g3_sdr_1080p100_hq, "
                     "g3_sdr_1080p90, g3_sdr_race, g3_sdr_lr (flash newer firmware "
                     "if a preset is missing)",
                     preset_j->valuestring);
            cJSON *er = cJSON_CreateObject();
            if (er) {
                cJSON_AddBoolToObject(er, "ok", 0);
                cJSON_AddStringToObject(er, "error", msg);
                char *ep = cJSON_PrintUnformatted(er);
                cJSON_Delete(er);
                if (ep) {
                    snprintf(resp_buf, resp_sz, "%s", ep);
                    free(ep);
                } else {
                    snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"unknown preset\"}");
                }
            } else {
                snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"unknown preset\"}");
            }
            cJSON_Delete(root);
            return -1;
        }
        next_cfg.bw_mhz = spec.bw_mhz;
        next_cfg.mcs = spec.mcs;
        next_cfg.ldpc = spec.ldpc;
        next_cfg.stbc = spec.stbc;
        next_cfg.fec_k = spec.fec_k;
        next_cfg.fec_n = spec.fec_n;
        snprintf(next_enc.size, sizeof(next_enc.size), "%s", spec.size);
        next_enc.fps = spec.fps;
        next_enc.bitrate_kbps = spec.bitrate_kbps;
        next_enc.slice_count = spec.slice_count;
        snprintf(next_enc.resilience, sizeof(next_enc.resilience), "%s", spec.resilience);
        next_enc.roi_enabled = spec.roi_enabled;
        next_enc.roi_qp = spec.roi_qp;
        next_enc.gop_size = spec.gop_size;
        next_enc.qp_delta = spec.qp_delta;
        next_enc.min_qp = spec.min_qp;
        next_enc.max_qp = spec.max_qp;
        next_enc.noise_level = spec.noise_level;
        if (spec.txp != 0u) {
            next_cfg.flight_tx_power = falcon_clamp_flight_tx_power(spec.txp, next_cfg.stbc);
        }
    }

    const cJSON *rf = cJSON_GetObjectItemCaseSensitive(root, "rf");
    const cJSON *rf_src = (rf && cJSON_IsObject(rf)) ? rf : root;
    const cJSON *it = NULL;
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "channel")) && cJSON_IsNumber(it)) {
        next_cfg.channel = (uint8_t)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "bw_mhz")) && cJSON_IsNumber(it)) {
        next_cfg.bw_mhz = (uint8_t)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "mcs")) && cJSON_IsNumber(it)) {
        next_cfg.mcs = (uint8_t)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "ldpc")) && (cJSON_IsNumber(it) || cJSON_IsBool(it))) {
        next_cfg.ldpc = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1u : 0u) : (it->valuedouble ? 1u : 0u);
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "stbc")) && (cJSON_IsNumber(it) || cJSON_IsBool(it))) {
        next_cfg.stbc = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1u : 0u) : (it->valuedouble ? 1u : 0u);
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "fec_k")) && cJSON_IsNumber(it)) {
        next_cfg.fec_k = (uint8_t)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "fec_n")) && cJSON_IsNumber(it)) {
        next_cfg.fec_n = (uint8_t)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "flight_tx_power")) && cJSON_IsNumber(it)) {
        next_cfg.flight_tx_power = (uint8_t)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(rf_src, "osd_enabled")) && (cJSON_IsNumber(it) || cJSON_IsBool(it))) {
        next_cfg.osd_enabled = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1u : 0u) : (it->valuedouble ? 1u : 0u);
    }

    const cJSON *enc_j = cJSON_GetObjectItemCaseSensitive(root, "encoder");
    if (enc_j && cJSON_IsObject(enc_j)) {
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "size")) && cJSON_IsString(it) && it->valuestring) {
            snprintf(next_enc.size, sizeof(next_enc.size), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "fps")) && cJSON_IsNumber(it)) {
            next_enc.fps = (uint16_t)it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "bitrate_kbps")) && cJSON_IsNumber(it)) {
            next_enc.bitrate_kbps = (uint32_t)it->valuedouble;
        } else if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "bitrate")) && cJSON_IsNumber(it)) {
            next_enc.bitrate_kbps = (uint32_t)it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "slice_count")) && cJSON_IsNumber(it)) {
            next_enc.slice_count = (uint8_t)it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "resilience")) && cJSON_IsString(it) && it->valuestring) {
            snprintf(next_enc.resilience, sizeof(next_enc.resilience), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "roi_enabled")) && (cJSON_IsNumber(it) || cJSON_IsBool(it))) {
            next_enc.roi_enabled = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1u : 0u) : (it->valuedouble ? 1u : 0u);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "roi_qp")) && cJSON_IsNumber(it)) {
            next_enc.roi_qp = (int8_t)it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "gop_size")) && cJSON_IsNumber(it)) {
            next_enc.gop_size = it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "min_qp")) && cJSON_IsNumber(it)) {
            next_enc.min_qp = (uint8_t)it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "max_qp")) && cJSON_IsNumber(it)) {
            next_enc.max_qp = (uint8_t)it->valuedouble;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(enc_j, "noise_level")) && cJSON_IsNumber(it)) {
            next_enc.noise_level = (uint8_t)it->valuedouble;
        }
    }

    const cJSON *sim_j = cJSON_GetObjectItemCaseSensitive(root, "simulate_failure");
    int simulate_fail = (sim_j && cJSON_IsTrue(sim_j)) ? 1 : 0;
    cJSON_Delete(root);

    snprintf(next_cfg.preset, sizeof(next_cfg.preset), "%s",
             falcon_config_compute_active_preset(&next_cfg, &next_enc));
    if (falcon_config_validate(&next_cfg, 1) != 0) {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"invalid RF bounds or schema\"}");
        return -1;
    }
    char enc_err[128] = {0};
    if (falcon_waybeam_validate_enc(&next_enc, enc_err, sizeof(enc_err)) != 0) {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"%s\"}", enc_err);
        return -1;
    }

    int need_wb_restart = enc_differs(&prev_enc, &next_enc);
    int need_rf_reconf = rf_differs(&prev_cfg, &next_cfg);

    if (falcon_config_save_pending(ctx->config_dir, &next_cfg) != 0) {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"failed to write pending_config.json\"}");
        return -1;
    }
    if (need_wb_restart && ctx->waybeam_cfg[0] != '\0') {
        if (falcon_waybeam_patch_file(ctx->waybeam_cfg, &next_enc) != 0) {
            snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"failed to patch waybeam.json\"}");
            return -1;
        }
    }

    uint64_t now = mono_sec();
    uint64_t now_m = mono_ms();
    pthread_mutex_lock(&ctx->mu);
    if (!pending_already && !ctx->have_last_good) {
        ctx->last_good_cfg = prev_cfg;
        ctx->last_good_enc = prev_enc;
        ctx->have_last_good = 1;
    } else if (!pending_already) {
        ctx->last_good_cfg = prev_cfg;
        ctx->last_good_enc = prev_enc;
    }
    falcon_sup_logic_begin_apply(&ctx->logic, now, need_wb_restart);
    ctx->sup.health_committed = 0u;
    ctx->job_next_cfg = next_cfg;
    ctx->job_next_enc = next_enc;
    ctx->job_restart_waybeam = need_wb_restart;
    ctx->job_reconf_rf = need_rf_reconf;
    ctx->job_simulate_fail = simulate_fail;
    ctx->job_started_ms = now_m;
    ctx->job_active = (need_wb_restart && ctx->launch_waybeam && ctx->waybeam_pid > 0) ? 1 : 2;
    uint32_t rev = ctx->logic.config_revision;
    const char *st_name = falcon_apply_state_name(ctx->logic.apply_state);
    pthread_mutex_unlock(&ctx->mu);

    if (need_wb_restart && ctx->launch_waybeam && ctx->waybeam_pid > 0) {
        kill(ctx->waybeam_pid, SIGTERM);
    }

    sup_logf(ctx, "[sup] hot-apply rev=%u preset=%s (wb=%d rf=%d sim=%d)",
             rev, next_cfg.preset, need_wb_restart, need_rf_reconf, simulate_fail);

    snprintf(resp_buf, resp_sz,
             "{\"ok\":true,\"active_preset\":\"%s\",\"config_revision\":%u,"
             "\"apply_state\":\"%s\",\"requires_reboot\":false,\"verify_remaining_s\":%u}",
             next_cfg.preset, rev, st_name, (unsigned)FALCON_HEALTH_COMMIT_SEC);
    return 0;
}

static int cb_apply_config_json(void *user,
                                  const char *json_body,
                                  char *err_buf,
                                  size_t err_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    falcon_config_t next_cfg;
    if (falcon_config_parse_json(json_body, &next_cfg, 0, 1) != 0) {
        snprintf(err_buf, err_sz, "invalid config schema or bounds");
        return -1;
    }
    if (next_cfg.schema_ver == 0u) {
        /* Older Studio clients omitted schema_ver; stamp it so the next boot
         * does not treat the saved config as a pre-migration overlay. */
        next_cfg.schema_ver = FALCON_CONFIG_SCHEMA_VER;
    }

    pthread_mutex_lock(&ctx->mu);
    if (ctx->job_active || ctx->logic.safe_mode || ctx->logic.flash_prep) {
        pthread_mutex_unlock(&ctx->mu);
        snprintf(err_buf, err_sz, "apply busy or blocked in current rf_state");
        return -1;
    }
    if (!ctx->logic.pending_active) {
        ctx->last_good_cfg = ctx->cfg;
        ctx->last_good_enc = ctx->enc_cfg;
        ctx->have_last_good = 1;
    }
    if (falcon_config_save_pending(ctx->config_dir, &next_cfg) != 0) {
        pthread_mutex_unlock(&ctx->mu);
        snprintf(err_buf, err_sz, "failed to write pending_config.json");
        return -1;
    }
    falcon_sup_logic_begin_apply(&ctx->logic, mono_sec(), 0);
    ctx->sup.health_committed = 0u;
    ctx->job_next_cfg = next_cfg;
    ctx->job_next_enc = ctx->enc_cfg;
    ctx->job_restart_waybeam = 0;
    ctx->job_reconf_rf = 1;
    ctx->job_simulate_fail = 0;
    ctx->job_active = 2;
    pthread_mutex_unlock(&ctx->mu);

    sup_logf(ctx, "[sup] staged pending_config.json (ch=%u bw=%u mcs=%u preset=%s) -- 15s health gate started",
             next_cfg.channel, next_cfg.bw_mhz, next_cfg.mcs, next_cfg.preset);
    return 0;
}

static int cb_set_bench_rf_json(void *user,
                                const char *json_body,
                                char *resp_buf,
                                size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    cJSON *root = cJSON_Parse(json_body ? json_body : "{}");
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"invalid JSON\"}");
        return -1;
    }
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(root, "enable");
    const cJSON *lipo = cJSON_GetObjectItemCaseSensitive(root, "lipo_confirmed");
    const cJSON *hp = cJSON_GetObjectItemCaseSensitive(root, "bench_high_power");
    int enable = (en && cJSON_IsTrue(en)) ? 1 : 0;
    int lipo_ok = (lipo && cJSON_IsTrue(lipo)) ? 1 : 0;
    int high_pwr = (hp && cJSON_IsTrue(hp)) ? 1 : 0;
    cJSON_Delete(root);

    pthread_mutex_lock(&ctx->mu);
    if (ctx->logic.safe_mode || ctx->logic.flash_prep) {
        pthread_mutex_unlock(&ctx->mu);
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"unavailable in current rf_state\"}");
        return -1;
    }
    if (falcon_sup_logic_set_bench_rf_ex(&ctx->logic, enable, lipo_ok, high_pwr) != 0) {
        pthread_mutex_unlock(&ctx->mu);
        snprintf(resp_buf, resp_sz,
                 "{\"ok\":false,\"error\":\"lipo_confirmed=true required to enable bench RF or bench_high_power\"}");
        return -1;
    }
    int therm_clamped = ctx->logic.thermal_tx_clamped ? 1 : 0;
    pthread_mutex_unlock(&ctx->mu);

    sup_logf(ctx, "[sup] volatile bench_rf=%s high_power=%s (RAM-only, resets on reboot)",
             enable ? "ON" : "OFF", (enable && high_pwr) ? "ON" : "OFF");
    snprintf(resp_buf, resp_sz,
             "{\"ok\":true,\"bench_rf_enabled\":%s,\"bench_high_power\":%s,\"thermal_tx_clamped\":%s}",
             enable ? "true" : "false",
             (enable && high_pwr) ? "true" : "false",
             therm_clamped ? "true" : "false");
    return 0;
}

static int cb_prepare_flash(void *user, char *resp_buf, size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    /* Synchronously stop RF + waybeam BEFORE returning 200 OK so callers can
     * never race ahead while the radio/encoder is still active. */
    falcon_tx_worker_t *txw = NULL;
    pthread_mutex_lock(&ctx->mu);
    falcon_sup_logic_enter_flash_prep(&ctx->logic);
    ctx->stop_subsystems_requested = 0;
    ctx->job_active = 0;
    ctx->job_simulate_fail = 0;
    ctx->sup.rf_state = FALCON_RF_STATE_FLASH_PREP;
    ctx->sup.active_tx_power = 0;
    ctx->logic.pending_active = 0u;
    ctx->logic.health_committed = 1u;
    ctx->logic.apply_state = FALCON_APPLY_IDLE;
    ctx->sup.health_committed = 1u;
    txw = ctx->tx;
    ctx->tx = NULL;
    pthread_mutex_unlock(&ctx->mu);

    char pending_path[300];
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", ctx->config_dir);
    (void)unlink(pending_path);

    uint64_t stop_t0 = mono_ms();
    if (txw) {
        falcon_tx_worker_stop(txw);
    }
    stop_waybeam(ctx);
    uint64_t stop_ms = mono_ms() - stop_t0;

    int tx_stopped = (ctx->tx == NULL);
    int waybeam_stopped = (ctx->waybeam_pid <= 0);
    if (!tx_stopped || !waybeam_stopped) {
        snprintf(resp_buf, resp_sz,
                 "{\"ok\":false,\"error\":\"failed to confirm RF/waybeam stopped\"}");
        return -1;
    }
    sup_logf(ctx, "[sup] FLASH_PREP: RF & waybeam stopped and confirmed (%llums, <1.5W safe flash state)",
             (unsigned long long)stop_ms);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(root, "rf_state", "FLASH_PREP");
    cJSON_AddBoolToObject(root, "tx_stopped", tx_stopped);
    cJSON_AddBoolToObject(root, "waybeam_stopped", waybeam_stopped);
    cJSON_AddNumberToObject(root, "stop_ms", (double)stop_ms);
    cJSON *arr = cJSON_AddArrayToObject(root, "mtd");
    FILE *f = fopen("/proc/mtd", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char dev[32] = {0}, name[64] = {0};
            unsigned long sz = 0, esz = 0;
            if (sscanf(line, "%31[^:]: %lx %lx \"%63[^\"]\"", dev, &sz, &esz, name) == 4) {
                cJSON *item = cJSON_CreateObject();
                cJSON_AddStringToObject(item, "dev", dev);
                cJSON_AddNumberToObject(item, "size", (double)sz);
                cJSON_AddNumberToObject(item, "erasesize", (double)esz);
                cJSON_AddStringToObject(item, "name", name);
                cJSON_AddItemToArray(arr, item);
            }
        }
        fclose(f);
    }
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed) {
        snprintf(resp_buf, resp_sz, "%s", printed);
        free(printed);
    } else {
        snprintf(resp_buf, resp_sz, "{\"ok\":true,\"rf_state\":\"FLASH_PREP\",\"mtd\":[]}");
    }
    return 0;
}

static void cb_pet_watchdog(void *user)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    if (ctx) {
        pet_watchdog(ctx->wdt_fd);
        write_heartbeat(ctx->heartbeat_file);
    }
}

static int cb_ota_ready(void *user)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    if (!ctx) {
        return 0;
    }
    pthread_mutex_lock(&ctx->mu);
    int ready = ctx->logic.flash_prep && ctx->tx == NULL && ctx->waybeam_pid <= 0;
    pthread_mutex_unlock(&ctx->mu);
    return ready;
}

static int cb_ota_commit(void *user,
                         const char *partition,
                         const char *dev,
                         const char *sha256,
                         const char *tmp_path,
                         int reboot,
                         const char *image_commit,
                         const char *image_build_time,
                         char *resp_buf,
                         size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    pthread_mutex_lock(&ctx->mu);
    int ready = ctx->logic.flash_prep && ctx->tx == NULL && ctx->waybeam_pid <= 0;
    pthread_mutex_unlock(&ctx->mu);
    if (!ready) {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"FLASH_PREP required\"}");
        return -1;
    }

    falcon_ota_target_t target;
    memset(&target, 0, sizeof(target));
    snprintf(target.partition, sizeof(target.partition), "%s", partition ? partition : "");
    snprintf(target.dev, sizeof(target.dev), "%s", dev ? dev : "");
    snprintf(target.sha256, sizeof(target.sha256), "%s", sha256 ? sha256 : "");
    snprintf(target.image_commit, sizeof(target.image_commit), "%s", image_commit ? image_commit : "");
    snprintf(target.image_build_time, sizeof(target.image_build_time), "%s",
             image_build_time ? image_build_time : "");
    if (strcmp(target.partition, "rootfs") == 0) {
        target.max_size = FALCON_OTA_MAX_ROOTFS_SIZE;
        target.offset = 0x00250000ULL;
    } else if (strcmp(target.partition, "kernel") == 0) {
        target.max_size = FALCON_OTA_MAX_KERNEL_SIZE;
        target.offset = 0x00050000ULL;
    } else {
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"invalid OTA partition\"}");
        return -1;
    }

    (void)ota_status_record(ctx, "writing", 0, target.partition, target.dev, target.sha256,
                            target.image_commit, target.image_build_time,
                            "Writing image to SPI NOR", "");
    char err[192] = {0};
    if (falcon_ota_flash_local_ex(&target, tmp_path, err, sizeof(err),
                                  cb_pet_watchdog, ctx) != 0) {
        const char *emsg = err[0] ? err : "flash failed";
        sup_logf(ctx, "[sup] OTA flash failed: %s", emsg);
        (void)ota_status_record(ctx, "failed", 0, target.partition, target.dev, target.sha256,
                                target.image_commit, target.image_build_time,
                                "Flash write failed", emsg);
        cJSON *er = cJSON_CreateObject();
        if (er) {
            cJSON_AddBoolToObject(er, "ok", 0);
            cJSON_AddStringToObject(er, "error", emsg);
            cJSON_AddStringToObject(er, "state", "failed");
            char *ep = cJSON_PrintUnformatted(er);
            cJSON_Delete(er);
            if (ep) {
                snprintf(resp_buf, resp_sz, "%s", ep);
                free(ep);
                return -1;
            }
        }
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"flash failed\",\"state\":\"failed\"}");
        return -1;
    }
    /* A successful OTA commit clears any previous fallback/rollback state so the
     * freshly flashed rootfs boots as the primary image without stale flags. */
    rollback_marker_clear(ctx);
    (void)unlink("/tmp/falcon-air.use_fallback");
    char pending_path[300];
    snprintf(pending_path, sizeof(pending_path), "%s/pending_config.json", ctx->config_dir);
    (void)unlink(pending_path);
    pthread_mutex_lock(&ctx->mu);
    falcon_sup_logic_set_rollback_active(&ctx->logic, 0);
    ctx->logic.pending_active = 0u;
    ctx->logic.health_committed = 1u;
    ctx->logic.apply_state = FALCON_APPLY_IDLE;
    ctx->sup.health_committed = 1u;
    ctx->sup.rollback_active = 0;
    pthread_mutex_unlock(&ctx->mu);

    int status_rc = ota_status_record(ctx, "flashed_pending_reboot", 1, target.partition,
                                      target.dev, target.sha256, target.image_commit,
                                      target.image_build_time,
                                      reboot ? "Flash written and synced; reboot scheduled"
                                             : "Flash written and synced; reboot not requested",
                                      "");
    sup_logf(ctx, "[sup] OTA flashed %s (%s, sha256=%s, commit=%s, status_saved=%d)",
             target.partition, target.dev, target.sha256,
             target.image_commit[0] ? target.image_commit : "<unknown>", status_rc == 0);
    cJSON *ok = cJSON_CreateObject();
    if (ok) {
        cJSON_AddBoolToObject(ok, "ok", 1);
        cJSON_AddStringToObject(ok, "state", "flashed_pending_reboot");
        cJSON_AddStringToObject(ok, "partition", target.partition);
        cJSON_AddStringToObject(ok, "dev", target.dev);
        cJSON_AddStringToObject(ok, "sha256", target.sha256);
        cJSON_AddStringToObject(ok, "image_commit", target.image_commit);
        cJSON_AddStringToObject(ok, "image_build_time", target.image_build_time);
        cJSON_AddBoolToObject(ok, "reboot", reboot ? 1 : 0);
        cJSON_AddBoolToObject(ok, "status_saved", status_rc == 0 ? 1 : 0);
        char *op = cJSON_PrintUnformatted(ok);
        cJSON_Delete(ok);
        if (op) {
            snprintf(resp_buf, resp_sz, "%s", op);
            free(op);
        } else {
            snprintf(resp_buf, resp_sz,
                     "{\"ok\":true,\"state\":\"flashed_pending_reboot\",\"partition\":\"%s\","
                     "\"dev\":\"%s\",\"sha256\":\"%s\",\"reboot\":%s}",
                     target.partition, target.dev, target.sha256, reboot ? "true" : "false");
        }
    }
    if (reboot) {
        pid_t pid = fork();
        if (pid == 0) {
            (void)setsid();
            sleep(1);
            execl("/bin/sh", "sh", "-c", "sync; reboot", (char *)NULL);
            _exit(0);
        }
    }
    return 0;
}

static int cb_clear_safe_mode(void *user, char *resp_buf, size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    pthread_mutex_lock(&ctx->mu);
    if (ctx->logic.flash_prep) {
        pthread_mutex_unlock(&ctx->mu);
        snprintf(resp_buf, resp_sz, "{\"ok\":false,\"error\":\"unavailable during FLASH_PREP\"}");
        return -1;
    }
    falcon_sup_logic_clear_safe_mode(&ctx->logic);
    ctx->tx_strike_reported = 0;
    pthread_mutex_unlock(&ctx->mu);
    sup_logf(ctx, "[sup] Safe Mode cleared via HTTP API");
    snprintf(resp_buf, resp_sz, "{\"ok\":true}");
    return 0;
}

static void cb_get_logs_json(void *user, char *resp_buf, size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON *arr = cJSON_AddArrayToObject(root, "logs");

    pthread_mutex_lock(&ctx->log_mu);
    size_t start = (ctx->log_count == SUP_LOG_CAP) ? ctx->log_head : 0u;
    for (size_t i = 0; i < ctx->log_count; i++) {
        size_t idx = (start + i) % SUP_LOG_CAP;
        cJSON_AddItemToArray(arr, cJSON_CreateString(ctx->log_ring[idx]));
    }
    pthread_mutex_unlock(&ctx->log_mu);

    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed) {
        snprintf(resp_buf, resp_sz, "%s", printed);
        free(printed);
    } else {
        snprintf(resp_buf, resp_sz, "{\"ok\":true,\"logs\":[]}");
    }
}

static void cb_get_ota_status_json(void *user, char *resp_buf, size_t resp_sz)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)user;
    cJSON *root = ota_status_load(ctx);
    if (!root) {
        snprintf(resp_buf, resp_sz, "{\"state\":\"none\",\"ok\":false}");
        return;
    }
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (printed) {
        snprintf(resp_buf, resp_sz, "%s", printed);
        free(printed);
    } else {
        snprintf(resp_buf, resp_sz, "{\"state\":\"none\",\"ok\":false}");
    }
}

static int dir_has_recovery_marker(const char *dir)
{
    static const char *const kMarkers[] = {
        "FALCON_SAFE_MODE", "FALCON_RESET", "FALCON_RESET.txt", "falcon.json"
    };
    if (!dir || !dir[0]) {
        return 0;
    }
    for (size_t i = 0; i < sizeof(kMarkers) / sizeof(kMarkers[0]); i++) {
        char p[512];
        snprintf(p, sizeof(p), "%s/%s", dir, kMarkers[i]);
        if (access(p, F_OK) == 0) {
            return 1;
        }
    }
    return 0;
}

static int dir_mounted_in_proc(const char *dir)
{
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) {
        return 0;
    }
    char line[512], dev[128], mp[256];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%127s %255s", dev, mp) == 2 && strcmp(mp, dir) == 0) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --config-dir <dir>         Config directory (default /etc/falcon)\n"
            "  --sd-dir <dir>             MicroSD recovery dir (default /mnt/mmcblk0; probes mmcblk0p1 too)\n"
            "  --waybeam-bin <path>       Path to waybeam binary (default /usr/bin/waybeam)\n"
            "  --waybeam-cfg <path>       Path to waybeam.json (default /etc/waybeam.json)\n"
            "  --tmpcfg-so <path>         Path to libfalcon_tmpcfg.so shim\n"
            "  --eth0-carrier-file <path> Override /sys/class/net/eth0/carrier\n"
            "  --heartbeat-file <path>    Override /tmp/falcon-air.heartbeat\n"
            "  --no-watchdog              Do not open /dev/watchdog\n"
            "  --no-waybeam               Do not spawn/supervise waybeam\n",
            prog);
}

int main(int argc, char **argv)
{
    supervisor_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    pthread_mutex_init(&ctx.mu, NULL);
    pthread_mutex_init(&ctx.log_mu, NULL);
    snprintf(ctx.config_dir, sizeof(ctx.config_dir), "/etc/falcon");
    snprintf(ctx.sd_dir, sizeof(ctx.sd_dir), "/mnt/mmcblk0");
    snprintf(ctx.waybeam_bin, sizeof(ctx.waybeam_bin), "/usr/bin/waybeam");
    snprintf(ctx.waybeam_cfg, sizeof(ctx.waybeam_cfg), "/etc/waybeam.json");
    snprintf(ctx.eth0_carrier_file, sizeof(ctx.eth0_carrier_file), "/sys/class/net/eth0/carrier");
    {
        const char *env_hb = getenv("FALCON_HEARTBEAT_FILE");
        snprintf(ctx.heartbeat_file, sizeof(ctx.heartbeat_file), "%s",
                 (env_hb && env_hb[0]) ? env_hb : "/tmp/falcon-air.heartbeat");
    }
    ctx.use_watchdog = 1;
    ctx.launch_waybeam = 1;
    ctx.waybeam_pid = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config-dir") == 0 && i + 1 < argc) {
            snprintf(ctx.config_dir, sizeof(ctx.config_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--sd-dir") == 0 && i + 1 < argc) {
            snprintf(ctx.sd_dir, sizeof(ctx.sd_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--waybeam-bin") == 0 && i + 1 < argc) {
            snprintf(ctx.waybeam_bin, sizeof(ctx.waybeam_bin), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--waybeam-cfg") == 0 && i + 1 < argc) {
            snprintf(ctx.waybeam_cfg, sizeof(ctx.waybeam_cfg), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--tmpcfg-so") == 0 && i + 1 < argc) {
            snprintf(ctx.tmpcfg_so, sizeof(ctx.tmpcfg_so), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--eth0-carrier-file") == 0 && i + 1 < argc) {
            snprintf(ctx.eth0_carrier_file, sizeof(ctx.eth0_carrier_file), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--heartbeat-file") == 0 && i + 1 < argc) {
            snprintf(ctx.heartbeat_file, sizeof(ctx.heartbeat_file), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--no-watchdog") == 0) {
            ctx.use_watchdog = 0;
        } else if (strcmp(argv[i], "--no-waybeam") == 0) {
            ctx.launch_waybeam = 0;
        } else {
            print_usage(argv[0]);
            return 1;
        }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    /* Layer 4: Boot-time MicroSD recovery check BEFORE starting RF or encoder.
     * Probe the configured dir, then /mnt/mmcblk0 (superfloppy auto-mount) and
     * /mnt/mmcblk0p1 (partition mount); camera leaves the SD mounted at one of them. */
    int sd_rc = FALCON_SD_NONE;
    const char *sd_used = NULL;
    {
        const char *cands[3];
        int ncand = 0;
        cands[ncand++] = ctx.sd_dir;
        if (strcmp(ctx.sd_dir, "/mnt/mmcblk0") != 0) cands[ncand++] = "/mnt/mmcblk0";
        if (strcmp(ctx.sd_dir, "/mnt/mmcblk0p1") != 0) cands[ncand++] = "/mnt/mmcblk0p1";
        for (int i = 0; i < ncand; i++) {
            const char *cand = cands[i];
            if (!cand || !cand[0]) continue;
            struct stat st;
            if (stat(cand, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            int mounted = dir_mounted_in_proc(cand);
            if (!mounted && !dir_has_recovery_marker(cand)) continue;
            sd_used = cand;
            sd_rc = falcon_sd_recovery_check(cand, ctx.config_dir, &ctx.cfg);
            if (sd_rc != FALCON_SD_NONE) break;
        }
    }
    int sd_safe_mode = (sd_rc == FALCON_SD_SAFE_MODE);
    if (sd_rc == FALCON_SD_SAFE_MODE) {
        sup_logf(&ctx, "[sup] MicroSD FALCON_SAFE_MODE detected (%s) -> entering Safe Mode (RF OFF)",
                 sd_used ? sd_used : ctx.sd_dir);
    } else if (sd_rc == FALCON_SD_RESET) {
        (void)falcon_waybeam_restore_from_rom(ctx.waybeam_cfg);
        sup_logf(&ctx, "[sup] MicroSD FALCON_RESET/FALCON_RESET.txt applied (%s) -> restored defaults",
                 sd_used ? sd_used : ctx.sd_dir);
    } else if (sd_rc == FALCON_SD_IMPORTED) {
        sup_logf(&ctx, "[sup] MicroSD falcon.json imported (%s)", sd_used ? sd_used : ctx.sd_dir);
    } else if (sd_rc == FALCON_SD_INVALID) {
        sup_logf(&ctx, "[sup] ignored invalid %s/falcon.json", sd_used ? sd_used : ctx.sd_dir);
    }

    /* Layer 2: Zero-wear load with automatic rollback if pending_config was uncommitted */
    int rolled_back = 0;
    falcon_config_load_with_rollback(ctx.config_dir, &ctx.cfg, &rolled_back);
    uint32_t rollback_cnt = load_rollback_cnt(ctx.config_dir);
    if (rolled_back) {
        rollback_cnt++;
        save_rollback_cnt(ctx.config_dir, rollback_cnt);
        rollback_marker_write(&ctx, "boot auto-rollback to last_good");
        sup_logf(&ctx, "[sup] uncommitted/corrupt config -> rolled back to last_good (count=%u)",
                 rollback_cnt);
    }

    falcon_sup_logic_init(&ctx.logic, rollback_cnt, sd_safe_mode);
    if (rolled_back || rollback_marker_present(&ctx)) {
        falcon_sup_logic_set_rollback_active(&ctx.logic, 1);
    }
    ctx.sup.rollback_active = ctx.logic.rollback_active;
    (void)falcon_waybeam_read_enc(ctx.waybeam_cfg, &ctx.enc_cfg);
    ctx.is_imx415 = detect_imx415_loaded();
    /* Reconcile stale RF/FEC/encoder fields on named presets (g3_sdr_1080, g3_sdr, g3_sdr_lr)
     * from older firmware (one-time via schema_ver stamp); skip completely in SAFE_MODE. */
    if (!ctx.logic.safe_mode) {
        int rec = falcon_config_reconcile_boot_preset(ctx.config_dir, ctx.waybeam_cfg,
                                                      ctx.is_imx415, &ctx.cfg, &ctx.enc_cfg);
        if (rec != 0) {
            sup_logf(&ctx, "[sup] reconciled preset=%s (mask=%d) -> stbc=%u tx=%u RS(%u,%u) %s@%u %ukbps gop=%.2f qp=%u/%u nr=%u",
                     ctx.cfg.preset, rec, ctx.cfg.stbc, ctx.cfg.flight_tx_power,
                     ctx.cfg.fec_k, ctx.cfg.fec_n, ctx.enc_cfg.size, ctx.enc_cfg.fps,
                     ctx.enc_cfg.bitrate_kbps, ctx.enc_cfg.gop_size,
                     ctx.enc_cfg.min_qp, ctx.enc_cfg.max_qp, ctx.enc_cfg.noise_level);
        }
    }
    sup_logf(&ctx, "[sup] loaded preset=%s bw=%uMHz mcs=%u stbc=%u tx=%u RS(%u,%u) enc=%s@%u %ukbps gop=%.2f qp=%u/%u nr=%u",
             ctx.cfg.preset, ctx.cfg.bw_mhz, ctx.cfg.mcs, ctx.cfg.stbc, ctx.cfg.flight_tx_power,
             ctx.cfg.fec_k, ctx.cfg.fec_n, ctx.enc_cfg.size, ctx.enc_cfg.fps,
             ctx.enc_cfg.bitrate_kbps, ctx.enc_cfg.gop_size,
             ctx.enc_cfg.min_qp, ctx.enc_cfg.max_qp, ctx.enc_cfg.noise_level);
    ctx.last_good_cfg = ctx.cfg;
    ctx.last_good_enc = ctx.enc_cfg;
    ctx.have_last_good = 1;
    {
        falcon_fw_info_t fw;
        falcon_fw_get_info(&fw);
        char preset_list[256] = {0};
        for (int i = 0; i < falcon_preset_count(); i++) {
            const char *pn = falcon_preset_name_at(i);
            if (i > 0) strncat(preset_list, ",", sizeof(preset_list) - strlen(preset_list) - 1u);
            strncat(preset_list, pn, sizeof(preset_list) - strlen(preset_list) - 1u);
        }
        sup_logf(&ctx, "[sup] firmware version=%s commit=%s build=%s dirty=%d manifest_commit=%s manifest_build_time=%s",
                 fw.fw_version, fw.git_commit, fw.build_time, fw.dirty,
                 fw.manifest_commit[0] ? fw.manifest_commit : "<none>",
                 fw.manifest_build_time[0] ? fw.manifest_build_time : "<none>");
        sup_logf(&ctx, "[sup] supported_presets=%s", preset_list);
        ota_status_reconcile_boot(&ctx);
    }

    int wdt_fd = open_watchdog(ctx.use_watchdog);
    ctx.wdt_fd = wdt_fd;
    ctx.boot_sec = mono_sec();
    ctx.sup.rollback_cnt = rollback_cnt;
    ctx.sup.rollback_active = ctx.logic.rollback_active;
    ctx.sup.health_committed = ctx.logic.health_committed;

    /* Open FC MSP UART non-blocking (quiet no-op if no FC connected) */
    ctx.msp = falcon_msp_uart_open(ctx.cfg.msp_uart, on_msp_dp, &ctx);
    if (ctx.msp) {
        sup_logf(&ctx, "[sup] MSP UART active on %s", ctx.cfg.msp_uart);
    }

    uint64_t last_wdt_pet = 0;
    uint64_t last_hb_sec = 0;
    uint64_t last_cpu_sample = 0;
    uint64_t last_waybeam_restart = 0;
    uint64_t eth0_down_since = 0;
    int prev_eth0_up = 0;
    uint8_t prev_power_mode_log = 255u;
    uint8_t prev_rf_state_log = 255u;
    int prev_eth0_log = -1;
    int prev_bench_log = -1;

    write_heartbeat(ctx.heartbeat_file);

    while (!g_quit) {
        uint64_t now = mono_sec();
        uint64_t now_ms_val = mono_ms();
        ctx.sup.uptime_s = (uint32_t)(now - ctx.boot_sec);

        if (now != last_hb_sec) {
            write_heartbeat(ctx.heartbeat_file);
            last_hb_sec = now;
        }
        if (now - last_wdt_pet >= 2ULL) {
            pet_watchdog(wdt_fd);
            last_wdt_pet = now;
        }
        if (now != last_cpu_sample) {
            ctx.sup.cpu_pct_x10 = sample_cpu_pct_x10();
            last_cpu_sample = now;
        }

        if (ctx.msp) {
            (void)falcon_msp_uart_poll(ctx.msp, now_ms_val);
        }
        uint32_t vbat_mv = ctx.msp ? falcon_msp_uart_vbat_mv(ctx.msp, now_ms_val) : 0u;
        int raw_eth0_up = read_eth0_carrier(ctx.eth0_carrier_file);
        int eth0_up = raw_eth0_up;
        if (raw_eth0_up) {
            eth0_down_since = 0;
            prev_eth0_up = 1;
        } else if (prev_eth0_up) {
            /* Debounce 2s drop in case S40network/udhcpc briefly bounces eth0 link */
            if (eth0_down_since == 0) {
                eth0_down_since = now;
            }
            if ((now - eth0_down_since) < 2ULL) {
                eth0_up = 1;
            } else {
                prev_eth0_up = 0;
            }
        }

        int16_t cur_temp_x10 = falcon_read_soc_temp_x10();
        pthread_mutex_lock(&ctx.mu);
        uint8_t prev_therm_clamp = ctx.logic.thermal_tx_clamped;
        falcon_sup_logic_update_thermal(&ctx.logic, cur_temp_x10);
        uint8_t now_therm_clamp = ctx.logic.thermal_tx_clamped;
        ctx.logic.lipo_vbat_mv = vbat_mv;
        ctx.last_eth0_up = eth0_up ? 1u : 0u;
        if (eth0_up) {
            /* Keep boot_settling cleared once USB-C is confirmed UP; eth0_up stays USB_SAFE_OFF */
            ctx.logic.boot_settling = 0u;
            ctx.logic.usb_seen = 1u;
        } else if (ctx.logic.boot_settling && ctx.sup.uptime_s >= FALCON_BOOT_SETTLE_SEC) {
            ctx.logic.boot_settling = 0u;
        }
        int do_reload = ctx.reload_tx_requested;
        int do_stop_sub = ctx.stop_subsystems_requested;
        ctx.reload_tx_requested = 0;
        ctx.stop_subsystems_requested = 0;

        uint8_t want_rf_state = 0;
        int want_tx = 0;
        int want_wb = 0;
        uint8_t want_pwr = 0;
        falcon_sup_logic_resolve(&ctx.logic, &ctx.cfg, eth0_up,
                                 &want_rf_state, &want_tx, &want_wb, &want_pwr);
        falcon_config_t cfg_snap = ctx.cfg;
        uint8_t power_mode_now = eth0_up ? FALCON_POWER_MODE_USB_BENCH : FALCON_POWER_MODE_FLIGHT;
        int bench_snap = ctx.logic.bench_rf_enabled ? 1 : 0;
        int usb_seen_snap = ctx.logic.usb_seen ? 1 : 0;
        pthread_mutex_unlock(&ctx.mu);

        if (now_therm_clamp != prev_therm_clamp) {
            if (now_therm_clamp) {
                sup_logf(&ctx, "[sup] THERMAL TX CLAMP: SoC %.1f C >= 75.0 C -> bench TX clamped to <= 12",
                         cur_temp_x10 / 10.0);
            } else {
                sup_logf(&ctx, "[sup] THERMAL TX CLAMP released: SoC %.1f C < 70.0 C",
                         cur_temp_x10 / 10.0);
            }
        }

        if (power_mode_now != prev_power_mode_log || want_rf_state != prev_rf_state_log ||
            eth0_up != prev_eth0_log || bench_snap != prev_bench_log) {
            sup_logf(&ctx, "[sup] power=%s eth0=%s usb_seen=%d vbat=%umV bench_rf=%d rf_state=%s tx=%s pwr=%u",
                     power_mode_now == FALCON_POWER_MODE_USB_BENCH ? "USB_BENCH" : "FLIGHT",
                     eth0_up ? "UP" : "DOWN", usb_seen_snap, vbat_mv, bench_snap,
                     falcon_rf_state_name(want_rf_state),
                     want_tx ? "ON" : "OFF", want_pwr);
            prev_power_mode_log = power_mode_now;
            prev_rf_state_log = want_rf_state;
            prev_eth0_log = eth0_up;
            prev_bench_log = bench_snap;
        }

        if (do_stop_sub) {
            if (ctx.tx) {
                falcon_tx_worker_stop(ctx.tx);
                pthread_mutex_lock(&ctx.mu);
                ctx.tx = NULL;
                pthread_mutex_unlock(&ctx.mu);
            }
            stop_waybeam(&ctx);
        }

        /* Layer 1: Manage HTTP server (ON when boot_settling, eth0 UP, Safe Mode, or Flash Prep) */
        int want_http = eth0_up || ctx.logic.boot_settling ||
                        want_rf_state == FALCON_RF_STATE_SAFE_MODE ||
                        want_rf_state == FALCON_RF_STATE_FLASH_PREP;
        if (want_http && !ctx.httpd) {
            falcon_httpd_opts_t hopts = {
                .get_status = cb_get_status,
                .apply_config_json = cb_apply_config_json,
                .apply_unified_json = cb_apply_unified_json,
                .get_unified_config_json = cb_get_unified_config_json,
                .set_bench_rf_json = cb_set_bench_rf_json,
                .prepare_flash = cb_prepare_flash,
                .ota_ready = cb_ota_ready,
                .ota_commit = cb_ota_commit,
                .clear_safe_mode = cb_clear_safe_mode,
                .get_logs_json = cb_get_logs_json,
                .get_ota_status_json = cb_get_ota_status_json,
                .pet_watchdog = cb_pet_watchdog,
                .user = &ctx,
                .port = cfg_snap.http_port,
                .waybeam_port = cfg_snap.waybeam_http_port
            };
            ctx.httpd = falcon_httpd_start(&hopts);
            if (ctx.httpd) {
                sup_logf(&ctx, "[sup] HTTP :%u UP (rf_state=%s)",
                         cfg_snap.http_port, falcon_rf_state_name(want_rf_state));
            }
        } else if (!want_http && ctx.httpd) {
            sup_logf(&ctx, "[sup] eth0 DOWN -> Flight Mode (HTTP OFF)");
            falcon_httpd_stop(ctx.httpd);
            ctx.httpd = NULL;
        }

        /* Non-blocking hot-apply state machine (never drops HTTP :8080, zero Linux reboot) */
        if (ctx.job_active == 1) {
            int done = 0;
            if (ctx.waybeam_pid <= 0) {
                done = 1;
            } else {
                int st = 0;
                pid_t r = waitpid(ctx.waybeam_pid, &st, WNOHANG);
                if (r == ctx.waybeam_pid) {
                    ctx.waybeam_pid = -1;
                    done = 1;
                } else if (now_ms_val - ctx.job_started_ms >= 1500ULL) {
                    kill(ctx.waybeam_pid, SIGKILL);
                    waitpid(ctx.waybeam_pid, NULL, 0);
                    ctx.waybeam_pid = -1;
                    done = 1;
                }
            }
            if (done) {
                (void)unlink("/dev/shm/venc_frames");
                ctx.waybeam_pid = spawn_waybeam(&ctx);
                if (ctx.waybeam_pid > 0) ctx.waybeam_up_since_sec = now;
                else ctx.waybeam_up_since_sec = 0;
                if (ctx.tx) {
                    falcon_tx_worker_reset_ring(ctx.tx);
                }
                last_waybeam_restart = now;
                ctx.job_active = 2;
            }
        } else if (ctx.job_active == 2) {
            pthread_mutex_lock(&ctx.mu);
            ctx.cfg = ctx.job_next_cfg;
            ctx.enc_cfg = ctx.job_next_enc;
            int sim_fail = ctx.job_simulate_fail;
            int need_rf = ctx.job_reconf_rf;
            falcon_config_t apply_cfg = ctx.cfg;
            falcon_tx_worker_t *txw_now = ctx.tx;
            ctx.job_active = 0;
            ctx.job_simulate_fail = 0;
            pthread_mutex_unlock(&ctx.mu);

            if (sim_fail) {
                execute_hot_rollback(&ctx, "Simulated apply verification failure", want_pwr);
            } else {
                int rf_rc = 0;
                if (txw_now) {
                    falcon_tx_worker_set_osd_enabled(txw_now, apply_cfg.osd_enabled);
                }
                if (need_rf && txw_now) {
                    rf_rc = falcon_tx_worker_reconfigure(txw_now, &apply_cfg, want_pwr);
                }
                if (rf_rc != 0) {
                    execute_hot_rollback(&ctx, "RTL8812AU live reconfigure failed", want_pwr);
                } else {
                    falcon_tx_stats_t txs_base;
                    memset(&txs_base, 0, sizeof(txs_base));
                    if (txw_now) falcon_tx_worker_get_stats(txw_now, &txs_base);
                    pthread_mutex_lock(&ctx.mu);
                    ctx.pending_base_tx_frames = txs_base.tx_frames;
                    ctx.strikes_at_pending_start = ctx.logic.strike_count;
                    falcon_sup_logic_enter_pending_verify(&ctx.logic, now);
                    cfg_snap = ctx.cfg;
                    pthread_mutex_unlock(&ctx.mu);
                }
            }
        }

        /* Manage waybeam encoder process */
        int waybeam_ok = 1;
        if (!want_wb) {
            stop_waybeam(&ctx);
            ctx.waybeam_up_since_sec = 0;
        } else if (ctx.launch_waybeam && ctx.job_active == 0) {
            if (ctx.waybeam_pid > 0) {
                int st = 0;
                pid_t r = waitpid(ctx.waybeam_pid, &st, WNOHANG);
                if (r == ctx.waybeam_pid) {
                    sup_logf(&ctx, "[sup] waybeam exited (status=%d)", st);
                    ctx.waybeam_pid = -1;
                    ctx.waybeam_up_since_sec = 0;
                    waybeam_ok = 0;
                    if (ctx.logic.pending_active &&
                        ctx.logic.apply_state == FALCON_APPLY_PENDING_VERIFY) {
                        execute_hot_rollback(&ctx, "waybeam exited under new config", want_pwr);
                    } else {
                        pthread_mutex_lock(&ctx.mu);
                        int tripped = falcon_sup_logic_record_strike(&ctx.logic, now, "waybeam encoder crash loop");
                        pthread_mutex_unlock(&ctx.mu);
                        if (tripped) {
                            sup_logf(&ctx, "[sup] 3 strikes in 30s -> SAFE_MODE (RF + encoder stopped)");
                        }
                    }
                }
            } else {
                waybeam_ok = 0;
                if (now - last_waybeam_restart >= 2ULL) {
                    ctx.waybeam_pid = spawn_waybeam(&ctx);
                    if (ctx.waybeam_pid > 0) ctx.waybeam_up_since_sec = now;
                    last_waybeam_restart = now;
                }
            }
        }

        /* Layer 1: Manage RF TX worker (NEVER started when USB_SAFE_OFF / SAFE_MODE / FLASH_PREP) */
        if (!want_tx) {
            if (ctx.tx) {
                sup_logf(&ctx, "[sup] stopping RF TX worker (%s)",
                         falcon_rf_state_name(want_rf_state));
                falcon_tx_worker_stop(ctx.tx);
                pthread_mutex_lock(&ctx.mu);
                ctx.tx = NULL;
                pthread_mutex_unlock(&ctx.mu);
            }
        } else if (!ctx.tx) {
            falcon_tx_worker_t *new_tx = falcon_tx_worker_start(&cfg_snap);
            pthread_mutex_lock(&ctx.mu);
            ctx.tx = new_tx;
            ctx.tx_strike_reported = 0;
            pthread_mutex_unlock(&ctx.mu);
            sup_logf(&ctx, "[sup] started RF TX (%s, ch=%u bw=%u mcs=%u tx=%u)",
                     falcon_rf_state_name(want_rf_state),
                     cfg_snap.channel, cfg_snap.bw_mhz, cfg_snap.mcs, want_pwr);
        } else if (do_reload) {
            if (falcon_tx_worker_reconfigure(ctx.tx, &cfg_snap, want_pwr) != 0) {
                falcon_tx_worker_stop(ctx.tx);
                falcon_tx_worker_t *new_tx = falcon_tx_worker_start(&cfg_snap);
                pthread_mutex_lock(&ctx.mu);
                ctx.tx = new_tx;
                ctx.tx_strike_reported = 0;
                pthread_mutex_unlock(&ctx.mu);
            }
        }

        falcon_tx_stats_t txs;
        memset(&txs, 0, sizeof(txs));
        if (ctx.tx) {
            falcon_tx_worker_get_stats(ctx.tx, &txs);
            if (txs.radio_failed && !ctx.tx_strike_reported) {
                ctx.tx_strike_reported = 1;
                if (ctx.logic.pending_active &&
                    ctx.logic.apply_state == FALCON_APPLY_PENDING_VERIFY) {
                    execute_hot_rollback(&ctx, "RTL8812AU failed under pending config", want_pwr);
                } else {
                    pthread_mutex_lock(&ctx.mu);
                    int tripped = falcon_sup_logic_record_strike(&ctx.logic, now, "RTL8812AU radio failure");
                    pthread_mutex_unlock(&ctx.mu);
                    if (tripped) {
                        sup_logf(&ctx, "[sup] radio 3-strike Safe Mode engaged");
                    }
                }
            }
        }

        pthread_mutex_lock(&ctx.mu);
        ctx.sup.rf_state = want_rf_state;
        ctx.sup.power_mode = eth0_up ? FALCON_POWER_MODE_USB_BENCH : FALCON_POWER_MODE_FLIGHT;
        ctx.sup.active_tx_power = want_pwr;
        ctx.sup.vbat_dv = (uint8_t)(vbat_mv / 100u);

        int healthy = !ctx.logic.safe_mode && !ctx.logic.flash_prep && waybeam_ok &&
                      (!want_wb || !ctx.launch_waybeam || !want_tx || txs.ring_attached) &&
                      (!want_tx || txs.radio_ready);
        int early_proven = 0;
        uint64_t early_commit_sec = FALCON_HEALTH_COMMIT_SEC;
        if (healthy && ctx.logic.strike_count == ctx.strikes_at_pending_start) {
            if (want_rf_state == FALCON_RF_STATE_USB_SAFE_OFF) {
                int wb_ok = (!want_wb || !ctx.launch_waybeam || ctx.waybeam_pid > 0);
                if (ctx.httpd != NULL && wb_ok) {
                    early_proven = 1;
                    early_commit_sec = FALCON_EARLY_COMMIT_IDLE_SEC;
                }
            } else if (want_tx) {
                int wb_ready = !ctx.launch_waybeam ||
                               (ctx.waybeam_pid > 0 && ctx.waybeam_up_since_sec > 0ULL &&
                                (now - ctx.waybeam_up_since_sec) >= FALCON_EARLY_COMMIT_ACTIVE_SEC);
                int frames_flowing = (txs.fps_x10 > 50u) ||
                                     (txs.tx_frames > ctx.pending_base_tx_frames + 10u);
                int tx_ok = (ctx.tx != NULL && txs.radio_ready && !txs.radio_failed);
                if (wb_ready && frames_flowing && tx_ok) {
                    early_proven = 1;
                    early_commit_sec = FALCON_EARLY_COMMIT_ACTIVE_SEC;
                }
            }
        }
        int verify_timed_out = falcon_sup_logic_check_verify_timeout(&ctx.logic, now, healthy, 5ULL);
        int committed_now = 0;
        if (!verify_timed_out && ctx.job_active == 0) {
            committed_now = falcon_sup_logic_health_tick_ex(&ctx.logic, now, healthy,
                                                            early_proven, early_commit_sec,
                                                            ctx.config_dir, &ctx.cfg);
        }
        if (committed_now) {
            ctx.last_good_cfg = ctx.cfg;
            ctx.last_good_enc = ctx.enc_cfg;
            ctx.have_last_good = 1;
            if (ctx.logic.rollback_active || rollback_marker_present(&ctx)) {
                falcon_sup_logic_set_rollback_active(&ctx.logic, 0);
                rollback_marker_clear(&ctx);
            }
            ctx.sup.rollback_active = ctx.logic.rollback_active;
        }
        ctx.sup.health_committed = ctx.logic.health_committed;
        falcon_supervisor_state_t sup_snap = ctx.sup;
        int poll_ms = (ctx.job_active != 0) ? 20 : 100;
        pthread_mutex_unlock(&ctx.mu);

        if (verify_timed_out) {
            execute_hot_rollback(&ctx, "Encoder or radio did not settle in 5s", want_pwr);
        } else if (committed_now) {
            sup_logf(&ctx, "[sup] health gate PASSED (early=%d) -> committed last_good.json", early_proven);
        }

        if (ctx.tx) {
            falcon_tx_worker_set_sup_state(ctx.tx, &sup_snap);
        }

        falcon_httpd_poll(ctx.httpd, poll_ms);
    }

    fprintf(stderr, "[sup] shutting down...\n");
    if (ctx.httpd) {
        falcon_httpd_stop(ctx.httpd);
    }
    if (ctx.tx) {
        falcon_tx_worker_stop(ctx.tx);
    }
    stop_waybeam(&ctx);
    if (ctx.msp) {
        falcon_msp_uart_close(ctx.msp);
    }
    disarm_watchdog(wdt_fd);
    pthread_mutex_destroy(&ctx.log_mu);
    pthread_mutex_destroy(&ctx.mu);
    return 0;
}
