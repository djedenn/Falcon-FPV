#pragma once

#include "app_state.hpp"
#include "video/rx_pipeline.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace falcon {

struct SimHeadlessReport {
    bool ok = false;
    uint64_t frames_streamed = 0;
    uint64_t frames_decoded = 0;
    uint64_t packets_sent = 0;
    uint64_t packets_dropped = 0;
    uint64_t packets_corrupted = 0;
    uint64_t telemetry_rx_count = 0;
    uint64_t msp_osd_frames = 0;
    double sbi_salvaged_pct = 0.0;
    double fec_recovered_pct = 0.0;
    double fec_lost_pct = 0.0;
    uint64_t first_slice_synthesised = 0;
    double avg_decode_ms = 0.0;
    std::string decode_backend;
    std::string error;
};

class SimLoopback {
public:
    SimLoopback(AppState& state, RxPipeline& pipeline);
    ~SimLoopback();

    bool start();
    void stop();
    bool is_running() const { return running_.load(); }

    // Synchronous headless verification for `--sim-headless N` and CTest
    SimHeadlessReport run_headless(int num_frames, const std::string& h265_path = "");

    static std::string find_default_bitstream();

private:
    void worker_loop();
    bool load_bitstream(const std::string& path);

    struct SimSlice {
        std::vector<uint8_t> annexb;
        bool is_idr = false;
    };
    struct SimFrame {
        std::vector<SimSlice> slices;
    };

    AppState& state_;
    RxPipeline& pipeline_;

    std::atomic<bool> running_{false};
    std::thread worker_;
    std::vector<SimFrame> frames_;
};

} // namespace falcon
