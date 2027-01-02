#include "radio/radio_rx.hpp"

#include <libusb.h>

#include "DeviceConfig.h"
#include "IRadio.h"
#include "IRtlRadio.h"
#include "RxPacket.h"
#include "SelectedChannel.h"
#include "UsbDeviceLock.h"
#include "UsbOpen.h"
#include "WiFiDriver.h"
#include "logger.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace falcon {

namespace {

constexpr uint16_t kRealtekVid = 0x0bda;
constexpr uint16_t kCandidatePids[] = {
    0x8812, 0x881a, 0x0811, 0xa811, 0xb811, 0x8813,
    0xb812, 0xb82c, 0xc812, 0xc82c, 0xa81a, 0xe822, 0xa82a
};

const std::vector<int>& sweep_channels_5g()
{
    static const std::vector<int> kCh = {
        36, 40, 44, 48, 52, 56, 60, 64,
        100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
        149, 153, 157, 161, 165
    };
    return kCh;
}

uint16_t chan_to_freq_mhz_5g(int ch)
{
    return static_cast<uint16_t>(5000 + ch * 5);
}

// Local RAII teardown matching devourer/examples/common/DeviceSession.h
struct UsbSession {
    std::unique_ptr<IRadio> dev;
    std::shared_ptr<devourer::UsbDeviceLock> lock;
    libusb_device_handle* handle = nullptr;
    libusb_context* ctx = nullptr;
    int iface = 0;

    ~UsbSession() { close(); }

    void close()
    {
        if (dev) {
            dev->Stop();
            dev.reset();
        }
        if (handle) {
            libusb_release_interface(handle, iface);
            libusb_close(handle);
            handle = nullptr;
        }
        if (ctx) {
            libusb_exit(ctx);
            ctx = nullptr;
        }
        lock.reset();
    }
};

} // namespace

RadioRx::RadioRx(AppState& state, RxPipeline& pipeline)
    : state_(state)
    , pipeline_(pipeline)
{
}

RadioRx::~RadioRx()
{
    stop();
}

bool RadioRx::start(int channel, int bw_mhz, uint16_t vid, uint16_t pid,
                    uint8_t bus, uint8_t port)
{
    stop();
    channel_ = channel;
    bw_mhz_ = (bw_mhz == 10) ? 10 : 20;
    target_vid_ = vid;
    target_pid_ = pid;
    target_bus_ = bus;
    target_port_ = port;
    running_.store(true);
    state_.rx_running.store(true);
    rx_thread_ = std::thread(&RadioRx::rx_thread_fn, this);
    return true;
}

void RadioRx::stop()
{
    if (!running_.exchange(false)) {
        state_.rx_running.store(false);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(ctrl_mu_);
        if (active_radio_) {
            active_radio_->StopRxLoop();
        }
    }
    if (rx_thread_.joinable()) {
        rx_thread_.join();
    }
    state_.rx_running.store(false);
}

bool RadioRx::set_channel_bw(int channel, int bw_mhz)
{
    channel_ = channel;
    bw_mhz_ = (bw_mhz == 10) ? 10 : 20;
    std::lock_guard<std::mutex> lk(ctrl_mu_);
    if (!active_radio_) return false;
    try {
        SelectedChannel sc{};
        sc.Channel = static_cast<uint8_t>(channel_);
        sc.ChannelOffset = 0;
        sc.ChannelWidth = (bw_mhz_ == 10) ? CHANNEL_WIDTH_10 : CHANNEL_WIDTH_20;
        sc.Band = 0;
        active_radio_->SetMonitorChannel(sc);
        state_.log.info("radio", "Retuned to ch=" + std::to_string(channel_) +
                                 " bw=" + std::to_string(bw_mhz_) + "MHz");
        return true;
    } catch (const std::exception& e) {
        state_.log.error("radio", std::string("SetMonitorChannel failed: ") + e.what());
        return false;
    }
}

bool RadioRx::run_spectrum_sweep()
{
    std::lock_guard<std::mutex> lk(ctrl_mu_);
    if (!active_radio_) return false;
    auto* rtl = dynamic_cast<IRtlRadio*>(active_radio_);
    if (!rtl) {
        state_.log.warn("sweep", "Active adapter does not expose IRtlRadio energy counters");
        return false;
    }

    const auto& chans = sweep_channels_5g();
    {
        std::lock_guard<std::mutex> slk(state_.sweep_mu);
        state_.sweep_running = true;
        state_.sweep_progress = 0.0f;
        state_.spectrum_bins.clear();
    }

    const SelectedChannel orig = active_radio_->GetSelectedChannel();
    std::vector<SpectrumBin> results;
    results.reserve(chans.size());

    for (size_t i = 0; i < chans.size() && running_.load(); ++i) {
        const int ch = chans[i];
        try {
            active_radio_->FastRetune(static_cast<uint8_t>(ch));
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            (void)rtl->GetRxEnergy(false); // reset delta counters
            std::this_thread::sleep_for(std::chrono::milliseconds(35));
            const RxEnergy e = rtl->GetRxEnergy(true);

            SpectrumBin bin;
            bin.channel = static_cast<uint8_t>(ch);
            bin.freq_mhz = chan_to_freq_mhz_5g(ch);
            bin.igi = e.valid_igi ? e.igi : 0;
            if (e.valid_clm || e.valid_nhm) {
                bin.busy_pct = static_cast<float>(std::max(e.clm_ratio_pct, e.nhm_env_ratio_pct));
            } else if (e.valid_fa) {
                bin.busy_pct = std::min(100.0f, static_cast<float>(e.cca_ofdm + e.fa_ofdm) * 0.25f);
            }
            if (e.valid_noise_floor) {
                bin.noise_dbm = static_cast<float>(e.abs_noise_floor_dbm);
            } else if (e.valid_igi) {
                bin.noise_dbm = -110.0f + static_cast<float>(e.igi) * 0.5f;
            }
            results.push_back(bin);
        } catch (...) {
            // Skip failed channel bin
        }

        std::lock_guard<std::mutex> slk(state_.sweep_mu);
        state_.sweep_progress = static_cast<float>(i + 1) / static_cast<float>(chans.size());
        state_.spectrum_bins = results;
    }

    try {
        active_radio_->SetMonitorChannel(orig);
    } catch (...) {}

    {
        std::lock_guard<std::mutex> slk(state_.sweep_mu);
        state_.sweep_running = false;
        state_.sweep_progress = 1.0f;
    }
    state_.log.info("sweep", "5 GHz hardware spectrum sweep finished (" +
                             std::to_string(results.size()) + " bins)");
    return true;
}

void RadioRx::rx_thread_fn()
{
    UsbSession sess;
    if (libusb_init(&sess.ctx) != 0) {
        state_.log.error("radio", "libusb_init failed");
        running_.store(false);
        state_.rx_running.store(false);
        return;
    }

    uint16_t opened_pid = 0;
    if (target_vid_ != 0 && target_pid_ != 0 && target_bus_ != 0) {
        libusb_device** devs = nullptr;
        ssize_t cnt = libusb_get_device_list(sess.ctx, &devs);
        for (ssize_t i = 0; i < cnt; ++i) {
            libusb_device_descriptor desc{};
            if (libusb_get_device_descriptor(devs[i], &desc) == 0 &&
                desc.idVendor == target_vid_ && desc.idProduct == target_pid_ &&
                libusb_get_bus_number(devs[i]) == target_bus_ &&
                libusb_get_port_number(devs[i]) == target_port_) {
                if (libusb_open(devs[i], &sess.handle) == 0) {
                    opened_pid = target_pid_;
                }
                break;
            }
        }
        if (devs) libusb_free_device_list(devs, 1);
    }
    if (!sess.handle && target_vid_ != 0 && target_pid_ != 0) {
        sess.handle = libusb_open_device_with_vid_pid(sess.ctx, target_vid_, target_pid_);
        if (sess.handle) opened_pid = target_pid_;
    } else if (!sess.handle) {
        for (uint16_t pid : kCandidatePids) {
            sess.handle = libusb_open_device_with_vid_pid(sess.ctx, kRealtekVid, pid);
            if (sess.handle) {
                opened_pid = pid;
                break;
            }
        }
    }

    if (!sess.handle) {
        state_.log.error("radio", "No usable Realtek USB adapter found (check WinUSB/Zadig or udev rules)");
        running_.store(false);
        state_.rx_running.store(false);
        return;
    }

    auto logger = std::make_shared<Logger>();
    logger->set_level(Logger::Level::Error);

    sess.iface = devourer::find_wifi_interface(sess.handle);
    int rc = devourer::claim_interface_reset_reopen(sess.ctx, sess.handle, logger, true, sess.lock);
    if (rc != 0) {
        state_.log.error("radio", "claim_interface_reset_reopen failed (" + std::to_string(rc) + ")");
        running_.store(false);
        state_.rx_running.store(false);
        return;
    }
    sess.iface = devourer::find_wifi_interface(sess.handle);

    devourer::DeviceConfig cfg{};
    cfg.rx.keep_corrupted = true; // Mandatory per FALCON-SPEC for SBI sub-block salvage
    cfg.rx.drop_ctrl = true;
    cfg.rx.rx_mode = devourer::RxMode::SpscFat;
    cfg.rx.pool_spare = 16;
    cfg.rx.pool_exhaust = devourer::PoolExhaust::Drop;

    WiFiDriver driver(logger);
    sess.dev = driver.CreateRadio(sess.handle, sess.ctx, sess.lock, cfg);
    if (!sess.dev) {
        state_.log.error("radio", "WiFiDriver::CreateRadio failed");
        running_.store(false);
        state_.rx_running.store(false);
        return;
    }

    {
        std::lock_guard<std::mutex> lk(ctrl_mu_);
        active_radio_ = sess.dev.get();
    }

    char init_msg[128];
    std::snprintf(init_msg, sizeof(init_msg),
                  "Opened 0bda:%04x (keep_corrupted=ON) ch=%d bw=%dMHz",
                  opened_pid, channel_, bw_mhz_);
    state_.log.info("radio", init_msg);

    SelectedChannel ch{};
    ch.Channel = static_cast<uint8_t>(channel_);
    ch.ChannelOffset = 0;
    ch.ChannelWidth = (bw_mhz_ == 10) ? CHANNEL_WIDTH_10 : CHANNEL_WIDTH_20;
    ch.Band = 0;

    auto on_packet = [this](const Packet& pkt) {
        if (pkt.RxAtrib.pkt_rpt_type != RX_PACKET_TYPE::NORMAL_RX) {
            return;
        }
        // Strip 802.11 header (24B data, +2B if QoS) and trailing 4B FCS if present
        size_t hdr_len = pkt.RxAtrib.qos ? 26u : 24u;
        size_t tail_len = pkt.RxAtrib.fcs_present ? 4u : 0u;
        if (pkt.Data.size() <= hdr_len + tail_len) {
            return;
        }
        const uint8_t* payload = pkt.Data.data() + hdr_len;
        const size_t payload_len = pkt.Data.size() - hdr_len - tail_len;

        // Extract strongest per-chain RSSI / SNR
        int best_rssi = -99;
        float best_snr = 0.0f;
        for (int i = 0; i < 4; ++i) {
            if (pkt.RxAtrib.rssi[i] > 0) {
                int rssi_dbm = static_cast<int>(pkt.RxAtrib.rssi[i]) - 100;
                if (rssi_dbm > best_rssi) {
                    best_rssi = rssi_dbm;
                    best_snr = static_cast<float>(pkt.RxAtrib.snr[i]) * 0.25f;
                }
            }
        }

        pipeline_.feed_packet(payload, payload_len, pkt.RxAtrib.crc_err,
                              static_cast<float>(best_rssi), best_snr);
    };

    try {
        sess.dev->Init(on_packet, ch);
    } catch (const std::exception& e) {
        state_.log.error("radio", std::string("Radio RX loop error: ") + e.what());
    }

    {
        std::lock_guard<std::mutex> lk(ctrl_mu_);
        active_radio_ = nullptr;
    }
    sess.close();
    running_.store(false);
    state_.rx_running.store(false);
    state_.log.info("radio", "Radio RX stopped");
}

} // namespace falcon
