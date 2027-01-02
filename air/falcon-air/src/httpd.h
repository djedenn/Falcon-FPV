#ifndef FALCON_HTTPD_H
#define FALCON_HTTPD_H

#include "config.h"
#include "supervisor_logic.h"
#include "tx_worker.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct falcon_httpd falcon_httpd_t;

typedef struct {
    void (*get_status)(void *user,
                       falcon_config_t *cfg,
                       falcon_supervisor_state_t *sup,
                       falcon_sup_logic_t *logic,
                       falcon_tx_stats_t *tx,
                       falcon_waybeam_enc_t *enc,
                       uint32_t *pending_rem_s);
    int  (*apply_config_json)(void *user, const char *json_body, char *err_buf, size_t err_sz);
    int  (*apply_unified_json)(void *user, const char *json_body, char *resp_buf, size_t resp_sz);
    void (*get_unified_config_json)(void *user, char *resp_buf, size_t resp_sz);
    int  (*set_bench_rf_json)(void *user, const char *json_body, char *resp_buf, size_t resp_sz);
    int  (*prepare_flash)(void *user, char *resp_buf, size_t resp_sz);
    /* Streaming POST /api/v1/ota guards: FLASH_PREP must be active before upload/commit. */
    int  (*ota_ready)(void *user);
    int  (*ota_commit)(void *user,
                       const char *partition,
                       const char *dev,
                       const char *sha256,
                       const char *tmp_path,
                       int reboot,
                       const char *image_commit,
                       const char *image_build_time,
                       char *resp_buf,
                       size_t resp_sz);
    int  (*clear_safe_mode)(void *user, char *resp_buf, size_t resp_sz);
    void (*get_logs_json)(void *user, char *resp_buf, size_t resp_sz);
    /* Persistent last-OTA status JSON object (defaults to {} when NULL). */
    void (*get_ota_status_json)(void *user, char *resp_buf, size_t resp_sz);
    /* Called during long blocking OTA upload/flash so the HW watchdog stays fed. */
    void (*pet_watchdog)(void *user);
    const char *proc_mtd_path; /* optional override for host tests (NULL -> "/proc/mtd") */
    void *user;
    uint16_t port;
    uint16_t waybeam_port;
} falcon_httpd_opts_t;

falcon_httpd_t *falcon_httpd_start(const falcon_httpd_opts_t *opts);
uint16_t falcon_httpd_port(const falcon_httpd_t *h);

/* Non-blocking poll tick (timeout_ms up to caller). */
void falcon_httpd_poll(falcon_httpd_t *h, int timeout_ms);

void falcon_httpd_stop(falcon_httpd_t *h);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_HTTPD_H */
