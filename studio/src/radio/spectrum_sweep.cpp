#include "radio/spectrum_sweep.hpp"

#include <chrono>
#include <cmath>
#include <vector>

namespace falcon {

SpectrumSweep::SpectrumSweep(AppState& state, RadioRx& radio)
    : state_(state)
    , radio_(radio)
{
}

SpectrumSweep::~SpectrumSweep()
{
    if (worker_.joinable()) {
        worker_.join();
    }
}

void SpectrumSweep::trigger_async()
{
    {
        std::lock_guard<std::mutex> lk(state_.sweep_mu);
        if (state_.sweep_running) return;
        state_.sweep_running = true;
        state_.sweep_progress = 0.0f;
    }

    if (worker_.joinable()) {
        worker_.join();
    }

    worker_ = std::thread([this]() {
        if (radio_.is_running() && !state_.sim_mode.load()) {
            if (!radio_.run_spectrum_sweep()) {
                std::lock_guard<std::mutex> lk(state_.sweep_mu);
                state_.sweep_running = false;
            }
        } else if (state_.sim_mode.load()) {
            run_sim_sweep();
        } else {
            state_.log.warn("sweep", "Start live RX adapter before running 5 GHz spectrum sweep");
            std::lock_guard<std::mutex> lk(state_.sweep_mu);
            state_.sweep_running = false;
        }
    });
}

void SpectrumSweep::run_sim_sweep()
{
    static constexpr int kCh[] = {
        36, 40, 44, 48, 52, 56, 60, 64,
        100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
        149, 153, 157, 161, 165
    };
    const int active_ch = state_.rx_channel.load();
    const size_t n = sizeof(kCh) / sizeof(kCh[0]);
    std::vector<SpectrumBin> bins;
    bins.reserve(n);

    for (size_t i = 0; i < n; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(18));
        const int ch = kCh[i];
        SpectrumBin b;
        b.channel = static_cast<uint8_t>(ch);
        b.freq_mhz = static_cast<uint16_t>(5000 + ch * 5);
        // Synthetic 5 GHz spectrum profile showing tuned carrier + typical UNII-1/3 occupancy
        float busy = 4.0f + 3.0f * std::sin(static_cast<float>(i) * 0.7f);
        if (ch == 36 || ch == 40) busy += 22.0f;
        if (ch == active_ch) busy = 78.0f;
        else if (std::abs(ch - active_ch) == 4) busy += 18.0f;
        b.busy_pct = std::max(1.0f, std::min(100.0f, busy));
        b.noise_dbm = -96.0f + b.busy_pct * 0.25f;
        b.igi = static_cast<uint8_t>(0x20 + static_cast<int>(b.busy_pct * 0.25f));
        bins.push_back(b);

        std::lock_guard<std::mutex> lk(state_.sweep_mu);
        state_.sweep_progress = static_cast<float>(i + 1) / static_cast<float>(n);
        state_.spectrum_bins = bins;
    }

    std::lock_guard<std::mutex> lk(state_.sweep_mu);
    state_.sweep_running = false;
    state_.sweep_progress = 1.0f;
}

} // namespace falcon
