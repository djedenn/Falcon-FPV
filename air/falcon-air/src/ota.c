#define _POSIX_C_SOURCE 200809L

#include "ota.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------------- SHA-256 ---------------- */

static const uint32_t k_sha256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(falcon_sha256_ctx_t *ctx, const uint8_t block[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k_sha256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void falcon_sha256_init(falcon_sha256_ctx_t *ctx)
{
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->datalen = 0;
}

void falcon_sha256_update(falcon_sha256_ctx_t *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        ctx->data[ctx->datalen++] = p[i];
        if (ctx->datalen == 64u) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512u;
            ctx->datalen = 0;
        }
    }
}

void falcon_sha256_final(falcon_sha256_ctx_t *ctx, uint8_t out[32])
{
    size_t i = ctx->datalen;
    if (i < 56u) {
        ctx->data[i++] = 0x80u;
        while (i < 56u) ctx->data[i++] = 0x00u;
    } else {
        ctx->data[i++] = 0x80u;
        while (i < 64u) ctx->data[i++] = 0x00u;
        sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56u);
    }
    ctx->bitlen += (uint64_t)ctx->datalen * 8u;
    for (int b = 0; b < 8; b++) {
        ctx->data[63 - b] = (uint8_t)((ctx->bitlen >> (b * 8)) & 0xFFu);
    }
    sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 8; j++) {
        out[j * 4 + 0] = (uint8_t)((ctx->state[j] >> 24) & 0xFFu);
        out[j * 4 + 1] = (uint8_t)((ctx->state[j] >> 16) & 0xFFu);
        out[j * 4 + 2] = (uint8_t)((ctx->state[j] >> 8) & 0xFFu);
        out[j * 4 + 3] = (uint8_t)(ctx->state[j] & 0xFFu);
    }
}

void falcon_sha256_hex(const uint8_t digest[32], char out_hex[65])
{
    static const char k_hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2] = k_hex[(digest[i] >> 4) & 0xFu];
        out_hex[i * 2 + 1] = k_hex[digest[i] & 0xFu];
    }
    out_hex[64] = '\0';
}

int falcon_ota_sha256_file(const char *path, char out_hex[65], uint64_t *size_out)
{
    if (!path || !out_hex) {
        return -1;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    falcon_sha256_ctx_t ctx;
    falcon_sha256_init(&ctx);
    uint8_t buf[4096];
    uint64_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) break;
        falcon_sha256_update(&ctx, buf, (size_t)n);
        total += (uint64_t)n;
    }
    close(fd);
    uint8_t digest[32];
    falcon_sha256_final(&ctx, digest);
    falcon_sha256_hex(digest, out_hex);
    if (size_out) *size_out = total;
    return 0;
}

/* ---------------- Query validation ---------------- */

static int err_set(char *err, size_t err_sz, const char *msg)
{
    if (err && err_sz) snprintf(err, err_sz, "%s", msg);
    return -1;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int url_decode_inplace(char *s)
{
    char *r = s, *w = s;
    while (*r) {
        if (*r == '%') {
            int hi = hex_val(r[1]);
            int lo = (hi >= 0) ? hex_val(r[2]) : -1;
            if (hi < 0 || lo < 0) return -1;
            *w++ = (char)((hi << 4) | lo);
            r += 3;
        } else if (*r == '+') {
            *w++ = ' ';
            r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
    return 0;
}

static int contains_forbidden_target(const char *q)
{
    char lower[512];
    size_t n = strlen(q);
    if (n >= sizeof(lower)) n = sizeof(lower) - 1u;
    for (size_t i = 0; i < n; i++) {
        lower[i] = (char)tolower((unsigned char)q[i]);
    }
    lower[n] = '\0';
    return strstr(lower, "mtd0") != NULL || strstr(lower, "mtd1") != NULL;
}

int falcon_ota_parse_query(const char *target, falcon_ota_target_t *out,
                           char *err, size_t err_sz)
{
    if (!target || !out) {
        return err_set(err, err_sz, "missing OTA target");
    }
    memset(out, 0, sizeof(*out));
    out->reboot = 1;

    const char *q = strchr(target, '?');
    if (!q) {
        if (target[0] == '/') {
            return err_set(err, err_sz, "missing query parameters");
        }
        q = target;
    } else {
        q++;
    }
    if (q[0] == '\0') {
        return err_set(err, err_sz, "empty query parameters");
    }
    if (contains_forbidden_target(q)) {
        return err_set(err, err_sz, "BLOCKED: protected U-Boot/env target refused");
    }

    char buf[512];
    if (strlen(q) >= sizeof(buf)) {
        return err_set(err, err_sz, "query too long");
    }
    snprintf(buf, sizeof(buf), "%s", q);

    char part[16] = {0};
    char sha[80] = {0};
    char commit[80] = {0};
    char build_time[48] = {0};
    int have_part = 0, have_sha = 0, have_offset = 0, have_reboot = 0;
    int have_commit = 0, have_build_time = 0;
    uint64_t offset = 0;

    char *save = NULL;
    for (char *tok = strtok_r(buf, "&", &save); tok; tok = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq) {
            return err_set(err, err_sz, "malformed query parameter");
        }
        *eq = '\0';
        char *key = tok;
        char *val = eq + 1;
        if (url_decode_inplace(val) != 0) {
            return err_set(err, err_sz, "invalid URL encoding");
        }
        if (strcmp(key, "partition") == 0) {
            if (have_part++) return err_set(err, err_sz, "duplicate partition");
            if (strlen(val) >= sizeof(part)) return err_set(err, err_sz, "partition too long");
            snprintf(part, sizeof(part), "%s", val);
        } else if (strcmp(key, "sha256") == 0) {
            if (have_sha++) return err_set(err, err_sz, "duplicate sha256");
            if (strlen(val) >= sizeof(sha)) return err_set(err, err_sz, "sha256 invalid");
            snprintf(sha, sizeof(sha), "%s", val);
        } else if (strcmp(key, "offset") == 0) {
            if (have_offset++) return err_set(err, err_sz, "duplicate offset");
            char *endp = NULL;
            errno = 0;
            unsigned long long v = strtoull(val, &endp, 0);
            if (errno != 0 || !endp || *endp != '\0' || val[0] == '\0') {
                return err_set(err, err_sz, "invalid offset");
            }
            offset = (uint64_t)v;
            if (offset < FALCON_OTA_UBOOT_END_OFFSET) {
                return err_set(err, err_sz, "BLOCKED: offset below 0x50000 overlaps U-Boot");
            }
        } else if (strcmp(key, "reboot") == 0) {
            if (have_reboot++) return err_set(err, err_sz, "duplicate reboot");
            if (strcmp(val, "0") == 0) out->reboot = 0;
            else if (strcmp(val, "1") == 0) out->reboot = 1;
            else return err_set(err, err_sz, "reboot must be 0 or 1");
        } else if (strcmp(key, "commit") == 0) {
            if (have_commit++) return err_set(err, err_sz, "duplicate commit");
            if (strlen(val) >= sizeof(commit) || val[0] == '\0') {
                return err_set(err, err_sz, "commit invalid");
            }
            for (size_t i = 0; val[i]; i++) {
                unsigned char c = (unsigned char)val[i];
                if (!isalnum(c) && c != '-' && c != '_' && c != '.') {
                    return err_set(err, err_sz, "commit invalid");
                }
            }
            snprintf(commit, sizeof(commit), "%s", val);
        } else if (strcmp(key, "build_time") == 0) {
            if (have_build_time++) return err_set(err, err_sz, "duplicate build_time");
            if (strlen(val) >= sizeof(build_time)) {
                return err_set(err, err_sz, "build_time invalid");
            }
            for (size_t i = 0; val[i]; i++) {
                unsigned char c = (unsigned char)val[i];
                if (c < 0x20u || c > 0x7eu || c == '"' || c == '\\') {
                    return err_set(err, err_sz, "build_time invalid");
                }
            }
            snprintf(build_time, sizeof(build_time), "%s", val);
        } else {
            return err_set(err, err_sz, "unknown query parameter");
        }
    }

    if (!have_part) return err_set(err, err_sz, "partition required");
    if (!have_sha) return err_set(err, err_sz, "sha256 required");

    if (strcmp(part, "rootfs") == 0) {
        snprintf(out->partition, sizeof(out->partition), "rootfs");
        snprintf(out->dev, sizeof(out->dev), "/dev/mtd3");
        out->offset = 0x00250000ULL;
        out->max_size = FALCON_OTA_MAX_ROOTFS_SIZE;
    } else if (strcmp(part, "kernel") == 0) {
        snprintf(out->partition, sizeof(out->partition), "kernel");
        snprintf(out->dev, sizeof(out->dev), "/dev/mtd2");
        out->offset = 0x00050000ULL;
        out->max_size = FALCON_OTA_MAX_KERNEL_SIZE;
    } else {
        return err_set(err, err_sz, "partition must be rootfs or kernel");
    }

    if (have_offset && offset != out->offset) {
        return err_set(err, err_sz, "offset does not match canonical partition layout");
    }

    if (strlen(sha) != 64u) {
        return err_set(err, err_sz, "sha256 must be 64 hex characters");
    }
    for (int i = 0; i < 64; i++) {
        if (hex_val(sha[i]) < 0) {
            return err_set(err, err_sz, "sha256 must be hex");
        }
        out->sha256[i] = (char)tolower((unsigned char)sha[i]);
    }
    out->sha256[64] = '\0';
    snprintf(out->image_commit, sizeof(out->image_commit), "%s", commit);
    snprintf(out->image_build_time, sizeof(out->image_build_time), "%s", build_time);
    return 0;
}

/* ---------------- Live /proc/mtd validation ---------------- */

int falcon_ota_validate_mtd_text(const char *mtd_text,
                                 falcon_ota_target_t *target,
                                 char *err,
                                 size_t err_sz)
{
    if (!mtd_text || !target) {
        return err_set(err, err_sz, "missing /proc/mtd data");
    }
    char name[16][64];
    unsigned long size[16];
    memset(name, 0, sizeof(name));
    memset(size, 0, sizeof(size));

    char copy[4096];
    snprintf(copy, sizeof(copy), "%s", mtd_text);
    int max_idx = -1;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        unsigned idx = 0;
        char dev[32] = {0}, nm[64] = {0};
        unsigned long sz = 0, esz = 0;
        if (sscanf(line, "%31[^:]: %lx %lx \"%63[^\"]\"", dev, &sz, &esz, nm) == 4) {
            /* dev is like mtd2 */
            if (strncmp(dev, "mtd", 3) != 0) continue;
            idx = (unsigned)strtoul(dev + 3, NULL, 10);
            if (idx < 16u) {
                snprintf(name[idx], sizeof(name[idx]), "%s", nm);
                size[idx] = sz;
                if ((int)idx > max_idx) max_idx = (int)idx;
            }
        }
    }
    if (max_idx < 3) {
        return err_set(err, err_sz, "unexpected /proc/mtd layout (missing mtd0-mtd3)");
    }
    if (strcmp(name[0], "boot") != 0 || size[0] != 0x00040000UL ||
        strcmp(name[1], "env") != 0 || size[1] != 0x00010000UL) {
        return err_set(err, err_sz, "unexpected U-Boot/env MTD layout (0x00000-0x50000 protected)");
    }
    if (strcmp(name[2], "kernel") != 0 || size[2] == 0 ||
        size[2] > FALCON_OTA_MAX_KERNEL_SIZE) {
        return err_set(err, err_sz, "unexpected kernel partition at mtd2");
    }
    if (strcmp(name[3], "rootfs") != 0 || size[3] == 0 ||
        size[3] > FALCON_OTA_MAX_ROOTFS_SIZE) {
        return err_set(err, err_sz, "unexpected rootfs partition at mtd3");
    }

    if (strcmp(target->partition, "rootfs") == 0 && strcmp(target->dev, "/dev/mtd3") == 0) {
        target->max_size = (uint32_t)size[3];
        target->offset = 0x00050000ULL + (uint64_t)size[2];
        return 0;
    }
    if (strcmp(target->partition, "kernel") == 0 && strcmp(target->dev, "/dev/mtd2") == 0) {
        target->max_size = (uint32_t)size[2];
        target->offset = 0x00050000ULL;
        return 0;
    }
    /* Any request touching boot/env or an unknown mtd0/mtd1 target is refused. */
    return err_set(err, err_sz, "BLOCKED: request touches protected U-Boot/env partition");
}

/* ---------------- Image container header validation ---------------- */

int falcon_ota_validate_image_header(const char *path,
                                     const char *partition,
                                     char *err,
                                     size_t err_sz)
{
    if (!path || !path[0] || !partition) {
        return err_set(err, err_sz, "missing image path or partition");
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return err_set(err, err_sz, "cannot open staged OTA image");
    }
    uint8_t magic[4] = {0};
    ssize_t n = read(fd, magic, sizeof(magic));
    close(fd);
    if (n != (ssize_t)sizeof(magic)) {
        return err_set(err, err_sz, "OTA image too short for container header");
    }
    if (strcmp(partition, "rootfs") == 0) {
        const int le_squash = (magic[0] == 'h' && magic[1] == 's' && magic[2] == 'q' && magic[3] == 's');
        const int be_squash = (magic[0] == 's' && magic[1] == 'q' && magic[2] == 's' && magic[3] == 'h');
        if (!le_squash && !be_squash) {
            return err_set(err, err_sz, "invalid rootfs image header (expected SquashFS magic 'hsqs')");
        }
        return 0;
    }
    if (strcmp(partition, "kernel") == 0) {
        const int uimage = (magic[0] == 0x27 && magic[1] == 0x05 && magic[2] == 0x19 && magic[3] == 0x56);
        const int fit = (magic[0] == 0xd0 && magic[1] == 0x0d && magic[2] == 0xfe && magic[3] == 0xed);
        if (!uimage && !fit) {
            return err_set(err, err_sz, "invalid kernel image header (expected uImage or FIT magic)");
        }
        return 0;
    }
    return err_set(err, err_sz, "unsupported OTA partition");
}

/* ---------------- On-device flash ---------------- */

static int run_writer(const char *prog, char *const argv[],
                      falcon_ota_keepalive_fn keepalive, void *keepalive_user)
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execvp(prog, argv);
        _exit(127);
    }
    int status = 0;
    for (;;) {
        if (keepalive) keepalive(keepalive_user);
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            break;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        struct timespec ts = {0, 200000000L};
        nanosleep(&ts, NULL);
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

int falcon_ota_flash_local(const falcon_ota_target_t *target,
                           const char *tmp_path,
                           char *err,
                           size_t err_sz)
{
    return falcon_ota_flash_local_ex(target, tmp_path, err, err_sz, NULL, NULL);
}

int falcon_ota_flash_local_ex(const falcon_ota_target_t *target,
                              const char *tmp_path,
                              char *err,
                              size_t err_sz,
                              falcon_ota_keepalive_fn keepalive,
                              void *keepalive_user)
{
    if (!target || !tmp_path || !tmp_path[0]) {
        return err_set(err, err_sz, "missing flash target");
    }
    const int is_rootfs = (strcmp(target->partition, "rootfs") == 0 &&
                           strcmp(target->dev, "/dev/mtd3") == 0);
    const int is_kernel = (strcmp(target->partition, "kernel") == 0 &&
                           strcmp(target->dev, "/dev/mtd2") == 0);
    if (!is_rootfs && !is_kernel) {
        return err_set(err, err_sz, "BLOCKED: protected or unknown partition refused");
    }
    const char *dev = is_rootfs ? "/dev/mtd3" : "/dev/mtd2";
    uint32_t max_size = is_rootfs ? FALCON_OTA_MAX_ROOTFS_SIZE : FALCON_OTA_MAX_KERNEL_SIZE;
    if (target->max_size > 0 && target->max_size < max_size) {
        max_size = target->max_size;
    }

    struct stat st;
    if (stat(tmp_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        return err_set(err, err_sz, "staged OTA image missing or empty");
    }
    if ((uint64_t)st.st_size > (uint64_t)max_size) {
        return err_set(err, err_sz, "OTA image exceeds verified partition size");
    }
    if (falcon_ota_validate_image_header(tmp_path, target->partition, err, err_sz) != 0) {
        return -1;
    }
    char actual[65];
    uint64_t fsz = 0;
    if (falcon_ota_sha256_file(tmp_path, actual, &fsz) != 0) {
        return err_set(err, err_sz, "on-device SHA-256 read failed");
    }
    if (fsz != (uint64_t)st.st_size || strcmp(actual, target->sha256) != 0) {
        return err_set(err, err_sz, "on-device SHA-256 mismatch");
    }

    if (keepalive) keepalive(keepalive_user);
    char *argv_mtd[] = {(char *)"mtd", (char *)"write", (char *)tmp_path, (char *)dev, NULL};
    if (run_writer("mtd", argv_mtd, keepalive, keepalive_user) == 0) {
        if (keepalive) keepalive(keepalive_user);
        sync();
        if (keepalive) keepalive(keepalive_user);
        return 0;
    }
    if (keepalive) keepalive(keepalive_user);
    char *argv_flashcp[] = {(char *)"flashcp", (char *)"-v", (char *)tmp_path, (char *)dev, NULL};
    if (run_writer("flashcp", argv_flashcp, keepalive, keepalive_user) == 0) {
        if (keepalive) keepalive(keepalive_user);
        sync();
        if (keepalive) keepalive(keepalive_user);
        return 0;
    }
    return err_set(err, err_sz, "mtd/flashcp write failed");
}
