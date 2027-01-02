#pragma once

#include "app_state.hpp"
#include "video/rx_pipeline.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class IRadio;
class IRtlRadio;

namespace falcon {

class RadioRx {
public:
    RadioRx(AppState& state, RxPipeline& pipeline);
    ~RadioRx();

    bool start(int channel, int bw_mhz, uint16_t vid = 0, uint16_t pid = 0,
               uint8_t bus = 0, uint8_t port = 0);
    void stop();
    bool is_running() const { return running_.load(); }

    bool set_channel_bw(int channel, int bw_mhz);

    // Spectrum sweep on the open radio (safe control-plane call)
    bool run_spectrum_sweep();

private:
    void rx_thread_fn();

    AppState& state_;
    RxPipeline& pipeline_;

    std::atomic<bool> running_{false};
    std::atomic<bool> sweep_requested_{false};
    std::thread rx_thread_;

    int channel_ = 149;
    int bw_mhz_ = 20;
    uint16_t target_vid_ = 0;
    uint16_t target_pid_ = 0;
    uint8_t target_bus_ = 0;
    uint8_t target_port_ = 0;

    // Control-plane mutex ONLY (never locked inside RX packet callback!)
    std::mutex ctrl_mu_;
    IRadio* active_radio_ = nullptr;
};

} // namespace falcon
