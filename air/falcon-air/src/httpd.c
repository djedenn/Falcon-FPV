#define _POSIX_C_SOURCE 200809L

#include "httpd.h"
#include "cJSON.h"
#include "falcon_link.h"
#include "ota.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct falcon_httpd {
    int listen_fd;
    falcon_httpd_opts_t opts;
};

static int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return -1;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void send_all_fd(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t w = send(fd, p + off, len - off, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (w == 0) return;
        off += (size_t)w;
    }
}

static int header_value_contains_ci(const char *start, const char *end, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0 || end <= start || (size_t)(end - start) < nlen) return 0;
    for (const char *q = start; q + nlen <= end; q++) {
        size_t i = 0;
        while (i < nlen && tolower((unsigned char)q[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return 1;
    }
    return 0;
}

static void send_http_json(int fd, int status, const char *status_text, const char *body)
{
    size_t blen = body ? strlen(body) : 0;
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.0 %d %s\r\n"
                        "Content-Type: application/json; charset=UTF-8\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n",
                        status, status_text, blen);
    if (hlen > 0) {
        send_all_fd(fd, hdr, (size_t)hlen);
    }
    if (blen > 0) {
        send_all_fd(fd, body, blen);
    }
}

static void send_http_error(int fd, int status, const char *status_text, const char *msg)
{
    char body[512];
    char esc[384];
    size_t j = 0;
    if (msg) {
        for (size_t i = 0; msg[i] && j + 2 < sizeof(esc); i++) {
            if (msg[i] == '"' || msg[i] == '\\') esc[j++] = '\\';
            if ((unsigned char)msg[i] >= 0x20u) esc[j++] = msg[i];
        }
    }
    esc[j] = '\0';
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", esc);
    send_http_json(fd, status, status_text, body);
}

/* Buffered socket reader that first drains bytes already read with headers. */
typedef struct {
    int fd;
    const uint8_t *pre;
    size_t pre_len;
    size_t pre_off;
    uint8_t buf[4096];
    size_t pos;
    size_t len;
    void (*pet)(void *user);
    void *pet_user;
} stream_reader_t;

static void sr_pet(stream_reader_t *r)
{
    if (r && r->pet) r->pet(r->pet_user);
}

static ssize_t sr_fill(stream_reader_t *r)
{
    sr_pet(r);
    if (r->pre_off < r->pre_len) {
        size_t avail = r->pre_len - r->pre_off;
        size_t take = avail < sizeof(r->buf) ? avail : sizeof(r->buf);
        memcpy(r->buf, r->pre + r->pre_off, take);
        r->pre_off += take;
        r->pos = 0;
        r->len = take;
        return (ssize_t)take;
    }
    for (;;) {
        ssize_t n = recv(r->fd, r->buf, sizeof(r->buf), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n;
        r->pos = 0;
        r->len = (size_t)n;
        return n;
    }
}

static int sr_read_exact(stream_reader_t *r, uint8_t *out, size_t want)
{
    size_t got = 0;
    while (got < want) {
        if (r->pos >= r->len) {
            if (sr_fill(r) <= 0) return -1;
        }
        size_t avail = r->len - r->pos;
        size_t take = (want - got < avail) ? (want - got) : avail;
        if (out) memcpy(out + got, r->buf + r->pos, take);
        r->pos += take;
        got += take;
    }
    return 0;
}

/* Reads one CRLF-terminated header line into out (without CRLF). */
static int sr_read_line(stream_reader_t *r, char *out, size_t cap)
{
    size_t n = 0;
    for (;;) {
        uint8_t c = 0;
        if (r->pos >= r->len) {
            if (sr_fill(r) <= 0) return -1;
        }
        c = r->buf[r->pos++];
        if (c == '\n') {
            if (n > 0 && out[n - 1] == '\r') n--;
            out[n < cap ? n : cap - 1] = '\0';
            return 0;
        }
        if (n + 1 < cap) out[n++] = (char)c;
    }
}

static int write_all_fd(int fd, const uint8_t *p, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static int ota_ingest_bytes(int file_fd, falcon_sha256_ctx_t *sha,
                            const uint8_t *data, size_t len,
                            uint64_t *total, uint64_t max_size)
{
    if (*total + (uint64_t)len > max_size) {
        return -2;
    }
    falcon_sha256_update(sha, data, len);
    if (write_all_fd(file_fd, data, len) != 0) {
        return -1;
    }
    *total += len;
    return 0;
}

static void handle_ota_upload(falcon_httpd_t *h, int cfd,
                              const char *req, size_t total,
                              const char *hdr_end, const char *method,
                              const char *target)
{
    struct timeval ota_tv = {30, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ota_tv, sizeof(ota_tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &ota_tv, sizeof(ota_tv));

    if (strcmp(method, "POST") != 0) {
        send_http_error(cfd, 405, "Method Not Allowed", "POST required");
        return;
    }
    falcon_ota_target_t tgt;
    char err[256] = {0};
    if (falcon_ota_parse_query(target, &tgt, err, sizeof(err)) != 0) {
        send_http_error(cfd, 400, "Bad Request", err);
        return;
    }
    if (!h->opts.ota_ready || !h->opts.ota_ready(h->opts.user)) {
        send_http_error(cfd, 409, "Conflict", "FLASH_PREP required before OTA upload");
        return;
    }

    /* Verify live /proc/mtd names/sizes before accepting any bytes. */
    const char *mtd_path = (h->opts.proc_mtd_path && h->opts.proc_mtd_path[0])
        ? h->opts.proc_mtd_path : "/proc/mtd";
    char mtd_text[4096];
    size_t mtd_len = 0;
    FILE *mf = fopen(mtd_path, "r");
    if (mf) {
        mtd_len = fread(mtd_text, 1, sizeof(mtd_text) - 1u, mf);
        fclose(mf);
    }
    mtd_text[mtd_len] = '\0';
    if (mtd_len == 0 || falcon_ota_validate_mtd_text(mtd_text, &tgt, err, sizeof(err)) != 0) {
        send_http_error(cfd, 409, "Conflict", err[0] ? err : "unexpected /proc/mtd layout");
        return;
    }

    int chunked = 0;
    int64_t content_len = -1;
    const char *hdrs_end = hdr_end + 4;
    const char *p = strstr(req, "\r\n");
    if (p && p < hdr_end) {
        p += 2;
        while (p < hdr_end) {
            const char *eol = strstr(p, "\r\n");
            if (!eol || eol > hdr_end) eol = hdr_end;
            if (strncasecmp(p, "Transfer-Encoding:", 18) == 0 &&
                header_value_contains_ci(p + 18, eol, "chunked")) {
                chunked = 1;
            } else if (strncasecmp(p, "Content-Length:", 15) == 0) {
                content_len = (int64_t)strtoll(p + 15, NULL, 10);
            }
            if (eol >= hdr_end) break;
            p = eol + 2;
        }
    }
    if (!chunked && content_len <= 0) {
        send_http_error(cfd, 411, "Length Required", "Content-Length or chunked body required");
        return;
    }
    if (content_len > (int64_t)tgt.max_size) {
        send_http_error(cfd, 413, "Payload Too Large", "image exceeds verified partition size");
        return;
    }

    const size_t hdr_bytes = (size_t)(hdrs_end - req);
    if (hdr_bytes > total) {
        send_http_error(cfd, 400, "Bad Request", "malformed request");
        return;
    }
    unlink(FALCON_OTA_TMP_PATH);
    int fd = open(FALCON_OTA_TMP_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        send_http_error(cfd, 500, "Internal Error", "cannot open /tmp/falcon_ota.bin");
        return;
    }

    stream_reader_t rd;
    memset(&rd, 0, sizeof(rd));
    rd.fd = cfd;
    rd.pre = (const uint8_t *)(req + hdr_bytes);
    rd.pre_len = total - hdr_bytes;
    rd.pet = h->opts.pet_watchdog;
    rd.pet_user = h->opts.user;

    falcon_sha256_ctx_t sha;
    falcon_sha256_init(&sha);
    uint64_t written = 0;
    int rc = 0;

    if (chunked) {
        char line[128];
        for (;;) {
            if (sr_read_line(&rd, line, sizeof(line)) != 0) { rc = -1; break; }
            char *endp = NULL;
            unsigned long long csz = strtoull(line, &endp, 16);
            if (endp == line) { rc = -1; break; }
            if (csz == 0) {
                /* Drain optional trailers up to blank line. */
                for (;;) {
                    if (sr_read_line(&rd, line, sizeof(line)) != 0) break;
                    if (line[0] == '\0') break;
                }
                break;
            }
            if (csz > tgt.max_size || written + (uint64_t)csz > tgt.max_size) {
                rc = -2;
                break;
            }
            uint8_t buf[4096];
            uint64_t rem = (uint64_t)csz;
            while (rem > 0) {
                size_t take = rem < sizeof(buf) ? (size_t)rem : sizeof(buf);
                if (sr_read_exact(&rd, buf, take) != 0) { rc = -1; break; }
                int ir = ota_ingest_bytes(fd, &sha, buf, take, &written, tgt.max_size);
                if (ir != 0) { rc = ir; break; }
                rem -= take;
            }
            if (rc != 0) break;
            uint8_t crlf[2];
            if (sr_read_exact(&rd, crlf, 2) != 0 || crlf[0] != '\r' || crlf[1] != '\n') {
                rc = -1;
                break;
            }
        }
    } else {
        uint64_t rem = (uint64_t)content_len;
        uint8_t buf[4096];
        while (rem > 0) {
            size_t take = rem < sizeof(buf) ? (size_t)rem : sizeof(buf);
            if (sr_read_exact(&rd, buf, take) != 0) { rc = -1; break; }
            int ir = ota_ingest_bytes(fd, &sha, buf, take, &written, tgt.max_size);
            if (ir != 0) { rc = ir; break; }
            rem -= take;
        }
    }

    if (rc == 0 && fsync(fd) != 0) rc = -1;
    close(fd);
    if (rc != 0) {
        unlink(FALCON_OTA_TMP_PATH);
        if (rc == -2) send_http_error(cfd, 413, "Payload Too Large", "image exceeds verified partition size");
        else send_http_error(cfd, 400, "Bad Request", "incomplete or malformed OTA stream");
        return;
    }

    uint8_t digest[32];
    char actual[65];
    falcon_sha256_final(&sha, digest);
    falcon_sha256_hex(digest, actual);
    if (strcmp(actual, tgt.sha256) != 0) {
        unlink(FALCON_OTA_TMP_PATH);
        send_http_error(cfd, 400, "Bad Request", "SHA-256 mismatch");
        return;
    }
    /* Re-check FLASH_PREP immediately before mtd/sysupgrade commit. */
    if (!h->opts.ota_commit || !h->opts.ota_ready(h->opts.user)) {
        unlink(FALCON_OTA_TMP_PATH);
        send_http_error(cfd, 409, "Conflict", "FLASH_PREP required before flashing");
        return;
    }
    char resp[512] = {0};
    if (h->opts.pet_watchdog) h->opts.pet_watchdog(h->opts.user);
    int crc = h->opts.ota_commit(h->opts.user, tgt.partition, tgt.dev, tgt.sha256,
                                 FALCON_OTA_TMP_PATH, tgt.reboot,
                                 tgt.image_commit, tgt.image_build_time,
                                 resp, sizeof(resp));
    if (h->opts.pet_watchdog) h->opts.pet_watchdog(h->opts.user);
    unlink(FALCON_OTA_TMP_PATH);
    if (crc == 0) {
        send_http_json(cfd, 200, "OK", resp[0] ? resp : "{\"ok\":true}");
    } else {
        send_http_json(cfd, 500, "Internal Error",
                       resp[0] ? resp : "{\"ok\":false,\"error\":\"OTA commit failed\"}");
    }
}

static uint64_t httpd_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void proxy_to_waybeam(falcon_httpd_t *h,
                             int client_fd,
                             uint16_t waybeam_port,
                             const char *req_buf,
                             size_t req_len)
{
    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) {
        send_http_json(client_fd, 502, "Bad Gateway",
                       "{\"ok\":false,\"error\":\"proxy socket failed\"}");
        return;
    }

    struct timeval tv = {2, 0};
    setsockopt(sfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(waybeam_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(sfd);
        send_http_json(client_fd, 502, "Bad Gateway",
                       "{\"ok\":false,\"error\":\"waybeam HTTP unreachable\"}");
        return;
    }

    size_t sent = 0;
    while (sent < req_len) {
        ssize_t w = send(sfd, req_buf + sent, req_len - sent, 0);
        if (w <= 0) {
            break;
        }
        sent += (size_t)w;
    }

    char buf[4096];
    ssize_t n;
    while ((n = recv(sfd, buf, sizeof(buf), 0)) > 0) {
        if (h && h->opts.pet_watchdog) h->opts.pet_watchdog(h->opts.user);
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = send(client_fd, buf + off, (size_t)(n - off), 0);
            if (w <= 0) {
                close(sfd);
                return;
            }
            off += w;
        }
    }
    close(sfd);
}

static void handle_client(falcon_httpd_t *h, int cfd)
{
    struct timeval tv = {1, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    const uint64_t deadline_ms = httpd_mono_ms() + 2000ULL;

    char req[8192];
    size_t total = 0;
    ssize_t n;
    char *hdr_end = NULL;

    while (total + 1 < sizeof(req)) {
        if (httpd_mono_ms() >= deadline_ms) {
            send_http_error(cfd, 408, "Request Timeout", "header read deadline exceeded");
            close(cfd);
            return;
        }
        if (h->opts.pet_watchdog) h->opts.pet_watchdog(h->opts.user);
        n = recv(cfd, req + total, sizeof(req) - 1u - total, 0);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
        req[total] = '\0';
        hdr_end = strstr(req, "\r\n\r\n");
        if (hdr_end) {
            break;
        }
    }
    if (total == 0) {
        close(cfd);
        return;
    }
    req[total] = '\0';

    char method[16] = {0};
    char target[256] = {0};
    if (sscanf(req, "%15s %255s", method, target) != 2) {
        send_http_json(cfd, 400, "Bad Request", "{\"ok\":false,\"error\":\"malformed request\"}");
        close(cfd);
        return;
    }

    /* Streaming OTA endpoint is handled straight from the socket before any
     * whole-body buffering: never holds the image in httpd heap. */
    if (strncmp(target, "/api/v1/ota", 11) == 0 &&
        (target[11] == '\0' || target[11] == '?')) {
        if (!hdr_end) {
            send_http_error(cfd, 400, "Bad Request", "incomplete headers");
        } else {
            handle_ota_upload(h, cfd, req, total, hdr_end, method, target);
        }
        close(cfd);
        return;
    }

    /* Check Content-Length for POST */
    size_t content_len = 0;
    if (hdr_end) {
        const char *cl = strstr(req, "Content-Length:");
        if (!cl) {
            cl = strstr(req, "content-length:");
        }
        if (cl && cl < hdr_end) {
            content_len = (size_t)strtoul(cl + 15, NULL, 10);
            if (content_len > sizeof(req) - 1u) {
                content_len = sizeof(req) - 1u;
            }
        }
        size_t hdr_bytes = (size_t)(hdr_end + 4 - req);
        while (total < hdr_bytes + content_len && total + 1 < sizeof(req)) {
            if (httpd_mono_ms() >= deadline_ms) {
                send_http_error(cfd, 408, "Request Timeout", "body read deadline exceeded");
                close(cfd);
                return;
            }
            if (h->opts.pet_watchdog) h->opts.pet_watchdog(h->opts.user);
            n = recv(cfd, req + total, sizeof(req) - 1u - total, 0);
            if (n <= 0) {
                break;
            }
            total += (size_t)n;
            req[total] = '\0';
        }
    }

    const char *body_ptr = hdr_end ? (hdr_end + 4) : "";

    /* Falcon-owned /api/v1 endpoints MUST run before waybeam proxy */
    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/v1/bench_rf") == 0) {
        char resp[512] = {0};
        if (h->opts.set_bench_rf_json &&
            h->opts.set_bench_rf_json(h->opts.user, body_ptr, resp, sizeof(resp)) == 0) {
            send_http_json(cfd, 200, "OK", resp[0] ? resp : "{\"ok\":true}");
        } else {
            send_http_json(cfd, 400, "Bad Request",
                           resp[0] ? resp : "{\"ok\":false,\"error\":\"lipo_confirmed required\"}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/v1/prepare_flash") == 0) {
        char resp[2048] = {0};
        if (h->opts.prepare_flash &&
            h->opts.prepare_flash(h->opts.user, resp, sizeof(resp)) == 0) {
            send_http_json(cfd, 200, "OK", resp);
        } else {
            send_http_json(cfd, 500, "Internal Error",
                           resp[0] ? resp : "{\"ok\":false,\"error\":\"prepare_flash failed\"}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/v1/safe_mode/clear") == 0) {
        char resp[512] = {0};
        if (h->opts.clear_safe_mode &&
            h->opts.clear_safe_mode(h->opts.user, resp, sizeof(resp)) == 0) {
            send_http_json(cfd, 200, "OK", resp[0] ? resp : "{\"ok\":true}");
        } else {
            send_http_json(cfd, 400, "Bad Request",
                           resp[0] ? resp : "{\"ok\":false,\"error\":\"clear_safe_mode failed\"}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/v1/apply") == 0) {
        char resp[1024] = {0};
        if (h->opts.apply_unified_json &&
            h->opts.apply_unified_json(h->opts.user, body_ptr, resp, sizeof(resp)) == 0) {
            send_http_json(cfd, 200, "OK", resp[0] ? resp : "{\"ok\":true}");
        } else {
            send_http_json(cfd, 400, "Bad Request",
                           resp[0] ? resp : "{\"ok\":false,\"error\":\"apply failed\"}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(target, "/api/v1/config") == 0) {
        if (h->opts.get_unified_config_json) {
            char resp[4096] = {0};
            h->opts.get_unified_config_json(h->opts.user, resp, sizeof(resp));
            send_http_json(cfd, 200, "OK", resp[0] ? resp : "{\"ok\":false}");
        } else {
            send_http_json(cfd, 500, "Internal Error", "{\"ok\":false}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "GET") == 0 &&
        (strcmp(target, "/api/status") == 0 || strcmp(target, "/api/v1/status") == 0)) {
        falcon_config_t cfg;
        falcon_supervisor_state_t sup;
        falcon_sup_logic_t logic;
        falcon_tx_stats_t tx;
        falcon_waybeam_enc_t enc;
        uint32_t pending_rem_s = 0;
        h->opts.get_status(h->opts.user, &cfg, &sup, &logic, &tx, &enc, &pending_rem_s);
        const char *active_preset = falcon_config_compute_active_preset(&cfg, &enc);
        falcon_fw_info_t fwinfo;
        falcon_fw_get_info(&fwinfo);

        cJSON *root = cJSON_CreateObject();
        if (!root) {
            send_http_json(cfd, 500, "Internal Error", "{\"ok\":false,\"error\":\"out of memory\"}");
            close(cfd);
            return;
        }
        cJSON_AddBoolToObject(root, "ok", 1);
        cJSON *data = cJSON_AddObjectToObject(root, "data");
        if (!data) {
            cJSON_Delete(root);
            send_http_json(cfd, 500, "Internal Error", "{\"ok\":false,\"error\":\"out of memory\"}");
            close(cfd);
            return;
        }
        cJSON_AddStringToObject(data, "power_mode",
                                sup.power_mode == FALCON_POWER_MODE_USB_BENCH ? "USB_BENCH" : "FLIGHT");
        cJSON_AddStringToObject(data, "rf_state", falcon_rf_state_name(sup.rf_state));
        cJSON_AddBoolToObject(data, "bench_rf_enabled", logic.bench_rf_enabled ? 1 : 0);
        cJSON_AddBoolToObject(data, "bench_high_power", logic.bench_high_power ? 1 : 0);
        cJSON_AddBoolToObject(data, "thermal_tx_clamped", logic.thermal_tx_clamped ? 1 : 0);
        cJSON_AddNumberToObject(data, "lipo_vbat_mv", (double)logic.lipo_vbat_mv);
        cJSON_AddStringToObject(data, "safe_mode_fault", logic.safe_mode_fault);
        cJSON_AddNumberToObject(data, "pending_commit_remaining_s", (double)pending_rem_s);
        cJSON_AddNumberToObject(data, "verify_remaining_s", (double)pending_rem_s);
        cJSON_AddStringToObject(data, "preset", active_preset);
        cJSON_AddStringToObject(data, "active_preset", active_preset);
        cJSON_AddNumberToObject(data, "config_revision", (double)logic.config_revision);
        cJSON_AddStringToObject(data, "apply_state", falcon_apply_state_name(logic.apply_state));
        cJSON_AddBoolToObject(data, "requires_reboot", logic.requires_reboot ? 1 : 0);
        cJSON_AddStringToObject(data, "last_error", logic.last_error);
        cJSON_AddBoolToObject(data, "osd_enabled", cfg.osd_enabled ? 1 : 0);
        cJSON_AddNumberToObject(data, "tx_power", (double)sup.active_tx_power);
        cJSON_AddNumberToObject(data, "channel", (double)cfg.channel);
        cJSON_AddNumberToObject(data, "bw_mhz", (double)cfg.bw_mhz);
        cJSON_AddNumberToObject(data, "mcs", (double)cfg.mcs);
        cJSON_AddNumberToObject(data, "ldpc", (double)cfg.ldpc);
        cJSON_AddNumberToObject(data, "stbc", (double)cfg.stbc);
        cJSON_AddNumberToObject(data, "fec_k", (double)cfg.fec_k);
        cJSON_AddNumberToObject(data, "fec_n", (double)cfg.fec_n);
        cJSON *e = cJSON_AddObjectToObject(data, "encoder");
        if (e) {
            cJSON_AddStringToObject(e, "size", enc.size);
            cJSON_AddNumberToObject(e, "fps", (double)enc.fps);
            cJSON_AddNumberToObject(e, "bitrate_kbps", (double)enc.bitrate_kbps);
            cJSON_AddNumberToObject(e, "slice_count", (double)enc.slice_count);
            cJSON_AddStringToObject(e, "resilience", enc.resilience);
            cJSON_AddBoolToObject(e, "roi_enabled", enc.roi_enabled ? 1 : 0);
            cJSON_AddNumberToObject(e, "roi_qp", (double)(int)enc.roi_qp);
            cJSON_AddNumberToObject(e, "gop_size", enc.gop_size);
            cJSON_AddNumberToObject(e, "min_qp", (double)enc.min_qp);
            cJSON_AddNumberToObject(e, "max_qp", (double)enc.max_qp);
            cJSON_AddNumberToObject(e, "noise_level", (double)enc.noise_level);
        }
        cJSON_AddNumberToObject(data, "soc_temp_c", (double)tx.soc_temp_c_x10 / 10.0);
        cJSON_AddNumberToObject(data, "cpu_pct", (double)sup.cpu_pct_x10 / 10.0);
        cJSON_AddNumberToObject(data, "fps", (double)tx.fps_x10 / 10.0);
        cJSON_AddNumberToObject(data, "bitrate_kbps", (double)tx.bitrate_kbps);
        cJSON_AddNumberToObject(data, "waybeam_drop_cnt", (double)tx.waybeam_drop_cnt);
        cJSON_AddBoolToObject(data, "ring_attached", tx.ring_attached ? 1 : 0);
        cJSON_AddBoolToObject(data, "radio_ready", tx.radio_ready ? 1 : 0);
        cJSON_AddNumberToObject(data, "tx_frames", (double)tx.tx_frames);
        cJSON_AddNumberToObject(data, "tx_packets", (double)tx.tx_packets);
        cJSON_AddNumberToObject(data, "tx_errors", (double)tx.tx_errors);
        cJSON_AddNumberToObject(data, "uptime_s", (double)sup.uptime_s);
        cJSON_AddNumberToObject(data, "rollback_cnt", (double)logic.rollback_cnt);
        cJSON_AddNumberToObject(data, "rollback_count", (double)logic.rollback_cnt);
        cJSON_AddBoolToObject(data, "rollback_active", logic.rollback_active ? 1 : 0);
        cJSON_AddBoolToObject(data, "health_committed", sup.health_committed ? 1 : 0);

        /* Firmware identity + presets actually compiled into this binary. */
        cJSON_AddStringToObject(data, "fw_version", fwinfo.fw_version);
        cJSON_AddStringToObject(data, "fw_commit", fwinfo.git_commit);
        cJSON_AddStringToObject(data, "fw_build_time", fwinfo.build_time);
        cJSON_AddBoolToObject(data, "fw_dirty", fwinfo.dirty ? 1 : 0);
        cJSON_AddStringToObject(data, "manifest_commit", fwinfo.manifest_commit);
        cJSON_AddStringToObject(data, "manifest_build_time", fwinfo.manifest_build_time);
        cJSON_AddStringToObject(data, "manifest_version", fwinfo.manifest_version);
        cJSON_AddBoolToObject(data, "manifest_found", fwinfo.manifest_found ? 1 : 0);
        cJSON *supported = cJSON_AddArrayToObject(data, "supported_presets");
        if (supported) {
            const int pcount = falcon_preset_count();
            for (int i = 0; i < pcount; i++) {
                const char *pn = falcon_preset_name_at(i);
                if (pn && pn[0]) {
                    cJSON_AddItemToArray(supported, cJSON_CreateString(pn));
                }
            }
        }
        cJSON *ota_st = NULL;
        if (h->opts.get_ota_status_json) {
            char ota_buf[2048] = {0};
            h->opts.get_ota_status_json(h->opts.user, ota_buf, sizeof(ota_buf));
            if (ota_buf[0]) {
                ota_st = cJSON_Parse(ota_buf);
            }
        }
        if (ota_st && cJSON_IsObject(ota_st)) {
            cJSON_AddItemToObject(data, "last_ota_status", ota_st);
        } else {
            if (ota_st) cJSON_Delete(ota_st);
            cJSON_AddObjectToObject(data, "last_ota_status");
        }

        char *printed = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (!printed) {
            send_http_json(cfd, 500, "Internal Error", "{\"ok\":false,\"error\":\"out of memory\"}");
        } else {
            send_http_json(cfd, 200, "OK", printed);
            free(printed);
        }
        close(cfd);
        return;
    }

    if (strncmp(target, "/api/v1", 7) == 0) {
        proxy_to_waybeam(h, cfd, h->opts.waybeam_port, req, total);
        close(cfd);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(target, "/api/logs") == 0) {
        char resp[8192];
        if (h->opts.get_logs_json) {
            h->opts.get_logs_json(h->opts.user, resp, sizeof(resp));
            send_http_json(cfd, 200, "OK", resp);
        } else {
            send_http_json(cfd, 200, "OK", "{\"ok\":true,\"logs\":[]}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(target, "/api/config") == 0) {
        falcon_config_t cfg;
        falcon_supervisor_state_t sup;
        falcon_sup_logic_t logic;
        falcon_tx_stats_t tx;
        falcon_waybeam_enc_t enc;
        uint32_t rem = 0;
        h->opts.get_status(h->opts.user, &cfg, &sup, &logic, &tx, &enc, &rem);
        char *json = falcon_config_to_json(&cfg);
        if (json) {
            send_http_json(cfd, 200, "OK", json);
            free(json);
        } else {
            send_http_json(cfd, 500, "Internal Error", "{\"ok\":false}");
        }
        close(cfd);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(target, "/api/config") == 0) {
        const char *body = hdr_end ? (hdr_end + 4) : "";
        char err[256] = {0};
        if (h->opts.apply_config_json(h->opts.user, body, err, sizeof(err)) == 0) {
            send_http_json(cfd, 200, "OK", "{\"ok\":true,\"committed\":false}");
        } else {
            char resp[384];
            snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s\"}",
                     err[0] ? err : "validation failed");
            send_http_json(cfd, 400, "Bad Request", resp);
        }
        close(cfd);
        return;
    }

    send_http_json(cfd, 404, "Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    close(cfd);
}

falcon_httpd_t *falcon_httpd_start(const falcon_httpd_opts_t *opts)
{
    if (!opts) {
        return NULL;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return NULL;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    (void)set_nonblock(fd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(opts->port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0) {
        close(fd);
        return NULL;
    }

    falcon_httpd_t *h = (falcon_httpd_t *)calloc(1, sizeof(*h));
    if (!h) {
        close(fd);
        return NULL;
    }
    h->listen_fd = fd;
    h->opts = *opts;
    return h;
}

uint16_t falcon_httpd_port(const falcon_httpd_t *h)
{
    if (!h || h->listen_fd < 0) return 0;
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    memset(&addr, 0, sizeof(addr));
    if (getsockname(h->listen_fd, (struct sockaddr *)&addr, &len) != 0) return 0;
    return ntohs(addr.sin_port);
}

void falcon_httpd_poll(falcon_httpd_t *h, int timeout_ms)
{
    if (!h || h->listen_fd < 0) {
        if (timeout_ms > 0) {
            struct timespec ts = {timeout_ms / 1000, (long)(timeout_ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }
        return;
    }

    struct pollfd pfd = { .fd = h->listen_fd, .events = POLLIN, .revents = 0 };
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc > 0 && (pfd.revents & POLLIN)) {
        for (;;) {
            int cfd = accept(h->listen_fd, NULL, NULL);
            if (cfd < 0) {
                break;
            }
            handle_client(h, cfd);
        }
    }
}

void falcon_httpd_stop(falcon_httpd_t *h)
{
    if (!h) {
        return;
    }
    if (h->listen_fd >= 0) {
        close(h->listen_fd);
        h->listen_fd = -1;
    }
    free(h);
}
