#define _POSIX_C_SOURCE 200809L

#include "msp_uart.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define MSP_CMD_ANALOG        110u
#define MSP_CMD_BATTERY_STATE 130u
#define MSP_CMD_DISPLAYPORT   182u
#define MSP_MAX_PAYLOAD       240u

typedef enum {
    MSP_ST_IDLE = 0,
    MSP_ST_M,
    MSP_ST_DIR,
    MSP_ST_LEN,
    MSP_ST_CMD,
    MSP_ST_PAYLOAD,
    MSP_ST_CRC
} msp_parse_state_t;

struct falcon_msp_uart {
    int               fd;
    falcon_msp_dp_cb  on_dp;
    void             *user;
    msp_parse_state_t st;
    uint8_t           len;
    uint8_t           cmd;
    uint8_t           idx;
    uint8_t           crc;
    uint8_t           payload[MSP_MAX_PAYLOAD];
    uint32_t          vbat_mv;
    uint64_t          vbat_ms;
};

static void dispatch_msp_frame(falcon_msp_uart_t *m, uint64_t now_ms)
{
    if (m->cmd == MSP_CMD_ANALOG && m->len >= 1u) {
        m->vbat_mv = (uint32_t)m->payload[0] * 100u;
        m->vbat_ms = now_ms;
    } else if (m->cmd == MSP_CMD_BATTERY_STATE && m->len >= 2u) {
        uint32_t mv = (uint32_t)m->payload[1] * 100u;
        if (m->len >= 11u) {
            uint16_t fine = (uint16_t)m->payload[9] | ((uint16_t)m->payload[10] << 8);
            if (fine > 0u) {
                mv = (uint32_t)fine * 10u;
            }
        }
        m->vbat_mv = mv;
        m->vbat_ms = now_ms;
    } else if (m->cmd == MSP_CMD_DISPLAYPORT && m->len > 0u && m->on_dp) {
        m->on_dp(m->payload, m->len, m->user);
    }
}

static void feed_byte(falcon_msp_uart_t *m, uint8_t b, uint64_t now_ms)
{
    switch (m->st) {
    case MSP_ST_IDLE:
        if (b == '$') m->st = MSP_ST_M;
        break;
    case MSP_ST_M:
        m->st = (b == 'M') ? MSP_ST_DIR : MSP_ST_IDLE;
        break;
    case MSP_ST_DIR:
        m->st = (b == '<' || b == '>') ? MSP_ST_LEN : MSP_ST_IDLE;
        break;
    case MSP_ST_LEN:
        if (b > MSP_MAX_PAYLOAD) {
            m->st = MSP_ST_IDLE;
        } else {
            m->len = b;
            m->crc = b;
            m->idx = 0;
            m->st = MSP_ST_CMD;
        }
        break;
    case MSP_ST_CMD:
        m->cmd = b;
        m->crc ^= b;
        m->st = (m->len == 0u) ? MSP_ST_CRC : MSP_ST_PAYLOAD;
        break;
    case MSP_ST_PAYLOAD:
        m->payload[m->idx++] = b;
        m->crc ^= b;
        if (m->idx >= m->len) {
            m->st = MSP_ST_CRC;
        }
        break;
    case MSP_ST_CRC:
        if (b == m->crc) {
            dispatch_msp_frame(m, now_ms);
        }
        m->st = MSP_ST_IDLE;
        break;
    }
}

falcon_msp_uart_t *falcon_msp_uart_open(const char *dev_path,
                                        falcon_msp_dp_cb on_dp,
                                        void *user)
{
    if (!dev_path || dev_path[0] == '\0') {
        return NULL;
    }
    int fd = open(dev_path, O_RDONLY | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return NULL;
    }

    struct termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        cfsetispeed(&tio, B115200);
        cfsetospeed(&tio, B115200);
        tio.c_cflag |= (CLOCAL | CREAD);
        tio.c_cc[VMIN] = 0;
        tio.c_cc[VTIME] = 0;
        (void)tcsetattr(fd, TCSANOW, &tio);
    }

    falcon_msp_uart_t *m = (falcon_msp_uart_t *)calloc(1, sizeof(*m));
    if (!m) {
        close(fd);
        return NULL;
    }
    m->fd = fd;
    m->on_dp = on_dp;
    m->user = user;
    m->st = MSP_ST_IDLE;
    return m;
}

falcon_msp_uart_t *falcon_msp_uart_new_mem(falcon_msp_dp_cb on_dp, void *user)
{
    falcon_msp_uart_t *m = (falcon_msp_uart_t *)calloc(1, sizeof(*m));
    if (!m) {
        return NULL;
    }
    m->fd = -1;
    m->on_dp = on_dp;
    m->user = user;
    m->st = MSP_ST_IDLE;
    return m;
}

void falcon_msp_uart_feed_bytes(falcon_msp_uart_t *m,
                                const uint8_t *data,
                                size_t len,
                                uint64_t now_ms)
{
    if (!m || !data) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        feed_byte(m, data[i], now_ms);
    }
}

void falcon_msp_uart_close(falcon_msp_uart_t *m)
{
    if (!m) {
        return;
    }
    if (m->fd >= 0) {
        close(m->fd);
    }
    free(m);
}

int falcon_msp_uart_poll(falcon_msp_uart_t *m, uint64_t now_ms)
{
    if (!m || m->fd < 0) {
        return 0;
    }
    uint8_t buf[256];
    int total = 0;
    for (int pass = 0; pass < 4; pass++) {
        ssize_t n = read(m->fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        falcon_msp_uart_feed_bytes(m, buf, (size_t)n, now_ms);
        total += (int)n;
        if ((size_t)n < sizeof(buf)) {
            break;
        }
    }
    return total;
}

uint32_t falcon_msp_uart_vbat_mv(const falcon_msp_uart_t *m, uint64_t now_ms)
{
    if (!m || m->vbat_mv == 0u) {
        return 0u;
    }
    if (now_ms > m->vbat_ms && (now_ms - m->vbat_ms) > 3000ULL) {
        return 0u;
    }
    return m->vbat_mv;
}
