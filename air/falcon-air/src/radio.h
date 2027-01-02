#ifndef FALCON_RADIO_H
#define FALCON_RADIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct falcon_radio falcon_radio_t;

typedef struct {
    uint16_t usb_vid;
    uint16_t usb_pid;
    uint8_t  channel;
    uint8_t  bw_mhz;     /* 10 or 20 */
    uint8_t  mcs;        /* 0..15 */
    uint8_t  ldpc;       /* 0 or 1 */
    uint8_t  stbc;       /* 0 or 1 */
    uint8_t  tx_power;   /* initial TX power (bench-clamped 1 at startup) */
    const char *ifname;  /* used only when FALCON_TX_AF_PACKET=1 */
} falcon_radio_opts_t;

falcon_radio_t *falcon_radio_open(const falcon_radio_opts_t *opts);

int falcon_radio_reconfigure(falcon_radio_t *r, const falcon_radio_opts_t *opts);

int falcon_radio_set_tx_power(falcon_radio_t *r, uint8_t tx_power);

int falcon_radio_send(falcon_radio_t *r, const uint8_t *payload, size_t len);

void falcon_radio_close(falcon_radio_t *r);

const char *falcon_radio_backend_name(void);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_RADIO_H */
