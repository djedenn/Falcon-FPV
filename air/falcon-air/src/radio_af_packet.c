#define _POSIX_C_SOURCE 200809L

#include "radio.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct falcon_radio {
    int fd;
    int ifindex;
    uint16_t seq;
    char ifname[16];
    uint8_t radiotap[13];
    uint8_t tx_buf[2048];
};

static int iface_exists(const char *ifname)
{
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/net/%s", ifname);
    return access(path, F_OK) == 0;
}

static void run_cmd_quiet(const char *cmd)
{
    int rc = system(cmd);
    (void)rc;
}

static void build_ht_radiotap(uint8_t rt[13], const falcon_radio_opts_t *opts)
{
    /* 13-byte radiotap: present = TX_FLAGS(bit15) | MCS(bit19) = 0x00088000 */
    memset(rt, 0, 13);
    rt[0] = 0x00;
    rt[1] = 0x00;
    rt[2] = 13;
    rt[3] = 0x00;
    rt[4] = 0x00;
    rt[5] = 0x80;
    rt[6] = 0x08;
    rt[7] = 0x00;
    /* TX_FLAGS (2B LE): NOACK (0x0008) */
    rt[8] = 0x08;
    rt[9] = 0x00;
    /* MCS field: known(0x3F), flags, mcs */
    uint8_t known = 0x3Fu;
    uint8_t flags = 0x00u; /* 20 MHz */
    if (opts->ldpc) {
        flags |= 0x10u;
    }
    if (opts->stbc) {
        flags |= 0x20u;
    }
    rt[10] = known;
    rt[11] = flags;
    rt[12] = opts->mcs;
}

falcon_radio_t *falcon_radio_open(const falcon_radio_opts_t *opts)
{
    if (!opts || !opts->ifname || opts->ifname[0] == '\0') {
        return NULL;
    }

    /* Load 88XXau kernel driver on demand so USB_SAFE_OFF keeps PA 100% unpowered */
    if (!iface_exists(opts->ifname)) {
        run_cmd_quiet("modprobe 88XXau MaxTxBufLen=32 2>/dev/null || insmod /lib/modules/*/extra/88XXau.ko MaxTxBufLen=32 2>/dev/null");
        for (int i = 0; i < 50 && !iface_exists(opts->ifname); i++) {
            struct timespec ts = {0, 100000000L};
            nanosleep(&ts, NULL);
        }
    }
    if (!iface_exists(opts->ifname)) {
        fprintf(stderr, "[radio_af_packet] interface %s not present after modprobe\n", opts->ifname);
        return NULL;
    }

    char cmd[256];
    snprintf(cmd, sizeof(cmd), "ifconfig %s mtu 1500 up", opts->ifname);
    run_cmd_quiet(cmd);
    /* Queue depth 8 bounds worst-case qdisc residency. A full 5-subblock air packet is
     * 13B radiotap + 24B 802.11 + 1280B SBI = 1317B (PSDU 1308B incl FCS). At 10 MHz HT-MF:
     *   MCS2 (QPSK 3/4, 78 bits/sym): 135 syms = 1.08 ms + 72 us preamble ~= 1.15 ms/packet.
     *   MCS3 (16-QAM 1/2, 104 bits/sym): 101 syms = 0.81 ms + 72 us ~= 0.90 ms/packet.
     *   MCS4 (16-QAM 3/4, 156 bits/sym): 68 syms = 0.54 ms + 72 us ~= 0.64 ms/packet.
     * 8 queued packets <= 7.2 ms worst case (MCS3) / 5.1 ms (MCS4), below the 15 ms devourer
     * TXDMA lifetime cap. Keep qlen 8; the socket send buffer + bounded retry in
     * falcon_radio_send() absorbs a full 8-packet IDR burst without clipping. */
    snprintf(cmd, sizeof(cmd),
             "ip link set dev %s txqueuelen 8 2>/dev/null || "
             "ifconfig %s txqueuelen 8 2>/dev/null || true",
             opts->ifname, opts->ifname);
    run_cmd_quiet(cmd);
    snprintf(cmd, sizeof(cmd), "iw %s set monitor none", opts->ifname);
    run_cmd_quiet(cmd);
    run_cmd_quiet("iw reg set 00");

    if (opts->bw_mhz == 10u) {
        unsigned freq = 5000u + (unsigned)opts->channel * 5u;
        snprintf(cmd, sizeof(cmd), "iw dev %s set freq %u 10MHz", opts->ifname, freq);
        if (system(cmd) != 0) {
            fprintf(stderr, "[radio_af_packet] WARNING: failed 10MHz tune (%s); falling back to HT20\n", cmd);
            snprintf(cmd, sizeof(cmd), "iw dev %s set channel %u HT20", opts->ifname, opts->channel);
            run_cmd_quiet(cmd);
        }
    } else {
        snprintf(cmd, sizeof(cmd), "iw dev %s set channel %u HT20", opts->ifname, opts->channel);
        run_cmd_quiet(cmd);
    }

    int mbm = -(int)(opts->tx_power ? opts->tx_power : 1u) * 100;
    snprintf(cmd, sizeof(cmd), "iw %s set txpower fixed %d", opts->ifname, mbm);
    run_cmd_quiet(cmd);

    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (fd < 0) {
        perror("[radio_af_packet] socket");
        return NULL;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", opts->ifname);
    if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
        perror("[radio_af_packet] SIOCGIFINDEX");
        close(fd);
        return NULL;
    }

    /* Socket skb accounting headroom for 10 queued 1317B frames (~2 KB truesize each); the
     * qdisc still limits air queue depth to 8 packets so latency stays < 15 ms. */
    int sndbuf = 32768;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    struct sockaddr_ll sll;
    memset(&sll, 0, sizeof(sll));
    sll.sll_family = AF_PACKET;
    sll.sll_ifindex = ifr.ifr_ifindex;
    sll.sll_protocol = htons(ETH_P_ALL);
    if (bind(fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
        perror("[radio_af_packet] bind");
        close(fd);
        return NULL;
    }

    falcon_radio_t *r = calloc(1, sizeof(*r));
    if (!r) {
        close(fd);
        return NULL;
    }
    r->fd = fd;
    r->ifindex = ifr.ifr_ifindex;
    snprintf(r->ifname, sizeof(r->ifname), "%s", opts->ifname);
    build_ht_radiotap(r->radiotap, opts);
    return r;
}

int falcon_radio_reconfigure(falcon_radio_t *r, const falcon_radio_opts_t *opts)
{
    if (!r || !opts || r->ifname[0] == '\0') {
        return -1;
    }
    char cmd[256];
    if (opts->bw_mhz == 10u) {
        unsigned freq = 5000u + (unsigned)opts->channel * 5u;
        snprintf(cmd, sizeof(cmd), "iw dev %s set freq %u 10MHz", r->ifname, freq);
        if (system(cmd) != 0) {
            snprintf(cmd, sizeof(cmd), "iw dev %s set channel %u HT20", r->ifname, opts->channel);
            run_cmd_quiet(cmd);
        }
    } else {
        snprintf(cmd, sizeof(cmd), "iw dev %s set channel %u HT20", r->ifname, opts->channel);
        run_cmd_quiet(cmd);
    }
    build_ht_radiotap(r->radiotap, opts);
    return falcon_radio_set_tx_power(r, opts->tx_power);
}

int falcon_radio_set_tx_power(falcon_radio_t *r, uint8_t tx_power)
{
    if (!r || r->ifname[0] == '\0') {
        return -1;
    }
    int pwr = tx_power ? (int)tx_power : 1;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "iw %s set txpower fixed %d", r->ifname, -pwr * 100);
    run_cmd_quiet(cmd);
    return 0;
}

int falcon_radio_send(falcon_radio_t *r, const uint8_t *payload, size_t len)
{
    if (!r || r->fd < 0 || !payload || len == 0 || 13u + 24u + len > sizeof(r->tx_buf)) {
        return -1;
    }
    /* Hard MTU guard: 24B 802.11 header + SBI payload <= 1500B */
    if (24u + len > 1500u) {
        return -1;
    }

    static const uint8_t k_bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t k_sa[6]    = {0x57, 0x42, 0x46, 0x41, 0x4C, 0x02};

    memcpy(r->tx_buf, r->radiotap, 13u);
    uint8_t *hdr = r->tx_buf + 13u;
    memset(hdr, 0, 24u);
    hdr[0] = 0x08; /* Data */
    hdr[1] = 0x00; /* ToDS=0, FromDS=0, More Fragments=0 explicitly */
    hdr[1] &= (uint8_t)~0x04u;
    memcpy(hdr + 4, k_bcast, 6);
    memcpy(hdr + 10, k_sa, 6);
    memcpy(hdr + 16, k_sa, 6);
    uint16_t seq_ctrl = (uint16_t)((r->seq++ & 0x0FFFu) << 4);
    hdr[22] = (uint8_t)(seq_ctrl & 0xFFu);
    hdr[23] = (uint8_t)((seq_ctrl >> 8) & 0xFFu);

    memcpy(r->tx_buf + 13u + 24u, payload, len);
    size_t total = 13u + 24u + len;
    /* Up to an 8-packet IDR burst fills the 8-slot qdisc. Earlier code retried only twice
     * (200 us) and silently dropped IDR packets on ENOBUFS. Micro-pace instead: wait for one
     * queue slot to drain, bounded to 10 ms so a dead radio cannot hang the TX thread;
     * worst-case queue latency stays <= 15 ms (MCS2 10.5 ms / MCS3 7.2 ms / MCS4 5.1 ms). */
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        ssize_t sent = send(r->fd, r->tx_buf, total, MSG_DONTWAIT);
        if (sent == (ssize_t)total) {
            return 0;
        }
        if (!(sent < 0 && (errno == ENOBUFS || errno == EAGAIN ||
                           errno == EWOULDBLOCK || errno == EINTR))) {
            return -1;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t elapsed_us = (int64_t)(now.tv_sec - start.tv_sec) * 1000000LL +
                             (now.tv_nsec - start.tv_nsec) / 1000LL;
        if (elapsed_us >= 10000) {
            return -1;
        }
        struct timespec ts = {0, 150000L}; /* 150 us pacing granularity */
        nanosleep(&ts, NULL);
    }
}

void falcon_radio_close(falcon_radio_t *r)
{
    if (!r) {
        return;
    }
    if (r->fd >= 0) {
        close(r->fd);
    }
    if (r->ifname[0] != '\0') {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "ifconfig %s down 2>/dev/null; rmmod 88XXau 2>/dev/null", r->ifname);
        run_cmd_quiet(cmd);
    }
    free(r);
}

const char *falcon_radio_backend_name(void)
{
    return "af-packet";
}
