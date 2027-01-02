#pragma once

#include "app_state.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AVCodecContext;
struct AVCodecParserContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace falcon {

enum class HwDecoderMode : uint8_t {
    Auto = 0,
    D3D11VA,
    CUDA,
    Software,
};

struct DecoderDiagStats {
    uint64_t frames_decoded = 0;
    uint64_t decode_errors = 0;
    double first_frame_ms = -1.0;
    double mean_decode_ms = 0.0;
    double p95_decode_ms = 0.0;
    double p50_interval_ms = 0.0;
    double p95_interval_ms = 0.0;
    double max_interval_ms = 0.0;
};

class VideoDecoder {
public:
    explicit VideoDecoder(AppState& state);
    ~VideoDecoder();

    bool init(bool allow_hw = true);
    bool init(HwDecoderMode mode);
    bool init(const std::string& mode_name);
    void shutdown();

    void start_async();
    void stop_async();
    bool is_async() const { return async_running_.load(std::memory_order_acquire); }

    // Enqueue one Annex-B H.265 access unit for latest-wins async decoding
    void enqueue_au(const uint8_t* annexb, size_t len);

    // Feed one Annex-B H.265 access unit (or partial/repaired picture from libsalvage).
    // enqueue_ns is the steady-clock arrival time used for pipeline latency (0 = now).
    bool decode_au(const uint8_t* annexb, size_t len, int64_t enqueue_ns = 0);

    std::string active_backend() const;
    uint64_t decoded_frames() const { return decoded_count_.load(); }
    uint64_t decode_errors() const { return decode_errors_.load(); }
    void reset_diagnostics();
    DecoderDiagStats diag_stats() const;

private:
    bool init_internal(HwDecoderMode mode);
    void worker_loop();
    void publish_frame(const AVFrame* f, double decode_ms, double pipeline_ms);

    AppState& state_;
    mutable std::mutex mu_;

    AVCodecContext* ctx_ = nullptr;
    AVBufferRef* hw_ctx_ = nullptr;
    int hw_pix_fmt_ = -1; // AVPixelFormat
    AVFrame* frame_ = nullptr;
    AVFrame* sw_frame_ = nullptr;
    AVPacket* pkt_ = nullptr;
    SwsContext* sws_ = nullptr;

    std::string backend_name_ = "None";
    bool using_hw_ = false;
    bool hw_fallback_attempted_ = false;
    bool waiting_for_keyframe_ = true;
    std::atomic<uint64_t> decoded_count_{0};
    std::atomic<uint64_t> decode_errors_{0};

    // Diagnostic latency & jitter samples
    mutable std::mutex diag_mu_;
    int64_t diag_start_ns_ = 0;
    int64_t first_frame_ns_ = 0;
    int64_t prev_frame_ns_ = 0;
    std::vector<double> decode_ms_samples_;
    std::vector<double> interval_ms_samples_;

    struct QueuedAu {
        std::vector<uint8_t> data;
        bool is_key = false;
        int64_t enqueue_ns = 0;
    };

    std::thread worker_;
    std::mutex au_mu_;
    std::condition_variable au_cv_;
    std::atomic<bool> async_running_{false};
    // Single latest-wins handoff slot: never queue more than one pending frame.
    QueuedAu au_pending_;
    bool au_pending_valid_ = false;
    std::atomic<uint64_t> au_queue_drops_{0};

    DecodedVideoFrame staging_frame_;

    // Rolling FPS & decode latency
    uint64_t fps_window_frames_ = 0;
    double decode_ms_ema_ = 0.0;
    double pipeline_ms_ema_ = 0.0;
    int64_t fps_window_start_ns_ = 0;
};

} // namespace falcon
