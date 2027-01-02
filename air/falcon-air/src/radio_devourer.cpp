#include "radio.h"

#include <libusb-1.0/libusb.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <vector>

#include "DeviceConfig.h"
#include "IRadio.h"
#include "RadiotapBuilder.h"
#include "SelectedChannel.h"
#include "TxMode.h"
#include "UsbDeviceLock.h"
#include "UsbOpen.h"
#include "WiFiDriver.h"
#include "logger.h"

struct falcon_radio {
    libusb_context *ctx = nullptr;
    libusb_device_handle *handle = nullptr;
    std::shared_ptr<devourer::UsbDeviceLock> lock;
    std::unique_ptr<IRadio> radio;
    std::vector<uint8_t> radiotap;
    std::vector<uint8_t> frame_buf;
    uint16_t seq = 0;
    uint8_t cur_channel = 0;
    uint8_t cur_bw_mhz = 20;
    uint8_t cur_mcs = 2;
    uint8_t cur_ldpc = 1;
    uint8_t cur_stbc = 0;
    uint8_t cur_tx_power = 1;
};

static void fill_dot11_hdr(uint8_t *hdr, uint16_t seq)
{
    /* 24-byte 802.11 Data frame (ToDS=0, FromDS=0, More Fragments=0, NoAck broadcast) */
    static const uint8_t k_bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t k_sa[6]    = {0x57, 0x42, 0x46, 0x41, 0x4C, 0x02};

    std::memset(hdr, 0, 24);
    hdr[0] = 0x08; /* Data */
    hdr[1] = 0x00; /* Flags: ToDS=0, FromDS=0, More Fragments=0 explicitly */
    hdr[1] &= static_cast<uint8_t>(~0x04u);
    std::memcpy(hdr + 4, k_bcast, 6);
    std::memcpy(hdr + 10, k_sa, 6);
    std::memcpy(hdr + 16, k_sa, 6);
    uint16_t seq_ctrl = static_cast<uint16_t>((seq & 0x0FFFu) << 4);
    hdr[22] = static_cast<uint8_t>(seq_ctrl & 0xFFu);
    hdr[23] = static_cast<uint8_t>((seq_ctrl >> 8) & 0xFFu);
}

extern "C" {

falcon_radio_t *falcon_radio_open(const falcon_radio_opts_t *opts)
{
    if (!opts) {
        return nullptr;
    }

    auto r = std::make_unique<falcon_radio>();
    if (libusb_init(&r->ctx) != 0) {
        std::fprintf(stderr, "[radio] libusb_init failed\n");
        return nullptr;
    }

    r->handle = libusb_open_device_with_vid_pid(r->ctx, opts->usb_vid, opts->usb_pid);
    if (!r->handle) {
        std::fprintf(stderr, "[radio] USB device %04x:%04x not found\n",
                     opts->usb_vid, opts->usb_pid);
        libusb_exit(r->ctx);
        return nullptr;
    }

    auto logger = std::make_shared<Logger>();
    logger->set_level(Logger::Level::Info);
    int rc = devourer::claim_interface_reset_reopen(r->ctx, r->handle, logger,
                                                    true, r->lock);
    if (rc != 0) {
        std::fprintf(stderr, "[radio] claim_interface_reset_reopen failed (%d)\n", rc);
        libusb_close(r->handle);
        libusb_exit(r->ctx);
        return nullptr;
    }

    WiFiDriver driver(logger);
    devourer::DeviceConfig cfg;
    cfg.tx.retry_limit = 0;          /* FEC provides reliability; zero MAC retries */
    cfg.tx.data_on_be = true;        /* Route DATA to BE so hardware packet lifetime applies */
    cfg.tx.be_fast_retry = true;     /* Clear 3 ms EDCA TXOP stall & CWmax doubling on BE */
    cfg.tx.ac_lifetime_us = 15000;   /* 15 ms HW TXDMA lifetime cap: drop stale frames in silicon */
    cfg.tuning.disable_cca = true;   /* Disable MAC CCA + EDCCA for broadcast FPV injection */
    r->radio = driver.CreateRadio(r->handle, r->ctx, r->lock, cfg);
    if (!r->radio) {
        std::fprintf(stderr, "[radio] CreateRadio failed for %04x:%04x\n",
                     opts->usb_vid, opts->usb_pid);
        r->lock.reset();
        libusb_close(r->handle);
        libusb_exit(r->ctx);
        return nullptr;
    }

    r->radio->SetTxPower(opts->tx_power);

    SelectedChannel ch{};
    ch.Channel = opts->channel;
    ch.ChannelOffset = 0;
    ch.ChannelWidth = (opts->bw_mhz == 10u) ? CHANNEL_WIDTH_10 : CHANNEL_WIDTH_20;
    ch.Band = 0;

    try {
        r->radio->InitWrite(ch);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[radio] InitWrite failed: %s\n", e.what());
        r->radio.reset();
        r->lock.reset();
        libusb_close(r->handle);
        libusb_exit(r->ctx);
        return nullptr;
    }

    r->radio->SetCcaMode(true);
    std::fprintf(stderr, "[radio] MAC carrier-sense DISABLED (CCA+EDCCA off)\n");

    const auto therm = r->radio->GetThermalStatus();
    if (therm.valid || therm.raw != 0u) {
        std::fprintf(stderr, "[radio] RF thermal: valid=%d raw=%u baseline=%u delta=%d\n",
                     therm.valid ? 1 : 0, (unsigned)therm.raw,
                     (unsigned)therm.baseline, (int)therm.delta);
    }

    const auto pwr_st = r->radio->GetTxPowerState();
    if (pwr_st.valid) {
        std::fprintf(stderr,
                     "[radio] TX power state: req=%u flat=%d ref_ofdm=%d ref_mcs7=%d "
                     "offset_qdb=%d sat_lo=%d sat_hi=%d hw_rb=%d\n",
                     opts->tx_power, (int)pwr_st.flat_index, (int)pwr_st.ofdm_index,
                     (int)pwr_st.mcs7_index, (int)pwr_st.offset_qdb,
                     pwr_st.saturated_low ? 1 : 0, pwr_st.saturated_high ? 1 : 0,
                     pwr_st.hw_readback ? 1 : 0);
    }

    /* Per devourer/docs/narrowband.md: radiotap stays 20 MHz even in 10 MHz baseband mode. */
    devourer::TxMode mode{};
    mode.mode = devourer::TxMode::Mode::HT;
    mode.ht_mcs = opts->mcs;
    mode.bw_mhz = 20;
    mode.sgi = false;
    mode.ldpc = (opts->ldpc != 0);
    mode.stbc = (opts->stbc != 0);

    r->radiotap = devourer::build_stream_radiotap(mode, true);
    r->frame_buf.reserve(r->radiotap.size() + 24u + 1536u);
    r->cur_channel = opts->channel;
    r->cur_bw_mhz = opts->bw_mhz;
    r->cur_mcs = opts->mcs;
    r->cur_ldpc = opts->ldpc;
    r->cur_stbc = opts->stbc;
    r->cur_tx_power = opts->tx_power;
    return r.release();
}

int falcon_radio_reconfigure(falcon_radio_t *r, const falcon_radio_opts_t *opts)
{
    if (!r || !r->radio || !opts) {
        return -1;
    }
    try {
        if (opts->channel != r->cur_channel || opts->bw_mhz != r->cur_bw_mhz) {
            SelectedChannel ch{};
            ch.Channel = opts->channel;
            ch.ChannelOffset = 0;
            ch.ChannelWidth = (opts->bw_mhz == 10u) ? CHANNEL_WIDTH_10 : CHANNEL_WIDTH_20;
            ch.Band = 0;
            r->radio->SetMonitorChannel(ch);
            r->radio->SetCcaMode(true);
            r->cur_channel = opts->channel;
            r->cur_bw_mhz = opts->bw_mhz;
        }
        if (opts->mcs != r->cur_mcs || opts->ldpc != r->cur_ldpc || opts->stbc != r->cur_stbc) {
            devourer::TxMode mode{};
            mode.mode = devourer::TxMode::Mode::HT;
            mode.ht_mcs = opts->mcs;
            mode.bw_mhz = 20;
            mode.sgi = false;
            mode.ldpc = (opts->ldpc != 0);
            mode.stbc = (opts->stbc != 0);
            r->radiotap = devourer::build_stream_radiotap(mode, true);
            r->cur_mcs = opts->mcs;
            r->cur_ldpc = opts->ldpc;
            r->cur_stbc = opts->stbc;
        }
        if (opts->tx_power != r->cur_tx_power) {
            r->radio->SetTxPower(opts->tx_power);
            r->cur_tx_power = opts->tx_power;
        }
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[radio] reconfigure failed: %s\n", e.what());
        return -1;
    }
}

int falcon_radio_set_tx_power(falcon_radio_t *r, uint8_t tx_power)
{
    if (!r || !r->radio) {
        return -1;
    }
    try {
        r->radio->SetTxPower(tx_power);
        r->cur_tx_power = tx_power;

        const auto therm = r->radio->GetThermalStatus();
        if (therm.valid || therm.raw != 0u) {
            std::fprintf(stderr, "[radio] RF thermal: valid=%d raw=%u baseline=%u delta=%d\n",
                         therm.valid ? 1 : 0, (unsigned)therm.raw,
                         (unsigned)therm.baseline, (int)therm.delta);
        }

        const auto pwr_st = r->radio->GetTxPowerState();
        if (pwr_st.valid) {
            std::fprintf(stderr,
                         "[radio] TX power updated: req=%u flat=%d ref_ofdm=%d ref_mcs7=%d "
                         "sat_lo=%d sat_hi=%d hw_rb=%d\n",
                         tx_power, (int)pwr_st.flat_index, (int)pwr_st.ofdm_index,
                         (int)pwr_st.mcs7_index, pwr_st.saturated_low ? 1 : 0,
                         pwr_st.saturated_high ? 1 : 0, pwr_st.hw_readback ? 1 : 0);
        }
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[radio] SetTxPower failed: %s\n", e.what());
        return -1;
    }
}

int falcon_radio_send(falcon_radio_t *r, const uint8_t *payload, size_t len)
{
    if (!r || !r->radio || !payload || len == 0) {
        return -1;
    }
    /* Hard MTU guard: 24B 802.11 header + SBI payload must never exceed 1500B */
    constexpr size_t kDot11HdrLen = 24u;
    constexpr size_t kMaxDot11Mtu = 1500u;
    if (len > kMaxDot11Mtu - kDot11HdrLen) {
        std::fprintf(stderr, "[radio] refusing oversized TX payload (%zu B > %zu B MTU)\n",
                     len, kMaxDot11Mtu - kDot11HdrLen);
        return -1;
    }
    const size_t rt_len = r->radiotap.size();
    r->frame_buf.resize(rt_len + 24u + len);
    std::memcpy(r->frame_buf.data(), r->radiotap.data(), rt_len);
    fill_dot11_hdr(r->frame_buf.data() + rt_len, r->seq++);
    std::memcpy(r->frame_buf.data() + rt_len + 24u, payload, len);

    bool ok = r->radio->send_packet(r->frame_buf.data(), r->frame_buf.size());
    return ok ? 0 : -1;
}

void falcon_radio_close(falcon_radio_t *r)
{
    if (!r) {
        return;
    }
    r->radio.reset();
    r->lock.reset();
    if (r->handle) {
        libusb_close(r->handle);
        r->handle = nullptr;
    }
    if (r->ctx) {
        libusb_exit(r->ctx);
        r->ctx = nullptr;
    }
    delete r;
}

const char *falcon_radio_backend_name(void)
{
    return "devourer-libusb";
}

} /* extern "C" */
