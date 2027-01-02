#ifndef FALCON_MSP_UART_H
#define FALCON_MSP_UART_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*falcon_msp_dp_cb)(const uint8_t *payload, size_t len, void *user);

typedef struct falcon_msp_uart falcon_msp_uart_t;

/* Non-blocking open of FC UART (115200 8N1). Returns NULL quietly if absent/unavailable. */
falcon_msp_uart_t *falcon_msp_uart_open(const char *dev_path,
                                        falcon_msp_dp_cb on_dp,
                                        void *user);

/* Create an in-memory MSP parser instance (no UART fd) for unit tests. */
falcon_msp_uart_t *falcon_msp_uart_new_mem(falcon_msp_dp_cb on_dp, void *user);

/* Feed raw bytes directly into the MSP parser state machine. */
void falcon_msp_uart_feed_bytes(falcon_msp_uart_t *m,
                                const uint8_t *data,
                                size_t len,
                                uint64_t now_ms);

void falcon_msp_uart_close(falcon_msp_uart_t *m);

/* Non-blocking poll; returns number of bytes read (>=0). */
int falcon_msp_uart_poll(falcon_msp_uart_t *m, uint64_t now_ms);

/* Returns latest FC VBAT in millivolts (0 if stale > 3000ms or never received). */
uint32_t falcon_msp_uart_vbat_mv(const falcon_msp_uart_t *m, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_MSP_UART_H */
