#ifndef FALCON_OTA_H
#define FALCON_OTA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FALCON_OTA_UBOOT_END_OFFSET 0x00050000u
#define FALCON_OTA_MAX_KERNEL_SIZE  0x00200000u
#define FALCON_OTA_MAX_ROOTFS_SIZE  0x00800000u
#define FALCON_OTA_TMP_PATH         "/tmp/falcon_ota.bin"

typedef struct {
    char     partition[16];
    char     dev[32];
    char     sha256[65];
    /* Optional identity of the image being flashed (passed by Studio from falcon-release). */
    char     image_commit[80];
    char     image_build_time[48];
    uint64_t offset;
    uint32_t max_size;
    int      reboot;
} falcon_ota_target_t;

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} falcon_sha256_ctx_t;

void falcon_sha256_init(falcon_sha256_ctx_t *ctx);
void falcon_sha256_update(falcon_sha256_ctx_t *ctx, const void *data, size_t len);
void falcon_sha256_final(falcon_sha256_ctx_t *ctx, uint8_t out[32]);
void falcon_sha256_hex(const uint8_t digest[32], char out_hex[65]);

/* Validate /api/v1/ota query params: partition=rootfs|kernel, sha256=<64 hex>,
 * optional offset (must be >= 0x50000 and match partition), optional reboot=0|1.
 * Hard-rejects mtd0/mtd1/boot/env and any offset < 0x50000. */
int falcon_ota_parse_query(const char *target,
                           falcon_ota_target_t *out,
                           char *err,
                           size_t err_sz);

/* Validate live /proc/mtd text against the Mario AIO SPI NOR layout:
 * mtd0 boot 0x40000, mtd1 env 0x10000 (protected 0x00000-0x50000),
 * mtd2 kernel <= 0x200000, mtd3 rootfs <= 0x800000. */
int falcon_ota_validate_mtd_text(const char *mtd_text,
                                 falcon_ota_target_t *target,
                                 char *err,
                                 size_t err_sz);

int falcon_ota_sha256_file(const char *path,
                           char out_hex[65],
                           uint64_t *size_out);

/* Verify the image container magic before any flash write:
 * rootfs must start with SquashFS "hsqs"/"sqsh"; kernel must start with a legacy
 * uImage magic (0x27051956) or FIT/FDT magic (0xd00dfeed). */
int falcon_ota_validate_image_header(const char *path,
                                     const char *partition,
                                     char *err,
                                     size_t err_sz);

/* Optional keepalive callback invoked while a blocking flash write is running,
 * so the supervisor hardware watchdog is petted during multi-second mtd writes. */
typedef void (*falcon_ota_keepalive_fn)(void *user);

/* Re-verify size + SHA-256, refuse non-rootfs/kernel or mtd0/1/boot/env, then
 * write the verified image with mtd (fallback flashcp) and sync. */
int falcon_ota_flash_local(const falcon_ota_target_t *target,
                           const char *tmp_path,
                           char *err,
                           size_t err_sz);

int falcon_ota_flash_local_ex(const falcon_ota_target_t *target,
                              const char *tmp_path,
                              char *err,
                              size_t err_sz,
                              falcon_ota_keepalive_fn keepalive,
                              void *keepalive_user);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_OTA_H */
