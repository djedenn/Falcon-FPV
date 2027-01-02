#pragma once

#include "osd/msp_osd.hpp"
#include "util/falcon_cfg.hpp"
#include "util/ring_log.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

enum class AdapterBindState : uint8_t {
    None = 0,
    Ready,
    WinUsbRequired,
    UdevPermissionDenied,
    OpenError,
};

struct AdapterInfo {
    uint16_t vid = 0;
    uint16_t pid = 0;
    uint8_t bus = 0;
    uint8_t port = 0;
    std::string product_name;
    AdapterBindState bind_state = AdapterBindState::None;
    std::string detail;
};

struct SpectrumBin {
    uint8_t channel = 0;
    uint16_t freq_mhz = 0;
    float busy_pct = 0.0f;
    float noise_dbm = -95.0f;
    uint8_t igi = 0;
};

struct RxHudMetrics {
    bool link_active = false;
    bool sim_mode = false;
    bool rf_locked = false;

    float rssi_dbm = -99.0f;
    float snr_db = 0.0f;
    float fps = 0.0f;
    float decode_ms = 0.0f;
    float pipeline_ms = 0.0f;
    int video_width = 0;
    int video_height = 0;
    std::string decode_backend = "None";

    float sbi_salvaged_pct = 0.0f;
    float fec_recovered_pct = 0.0f;
    float fec_lost_pct = 0.0f;
    float bitrate_kbps = 0.0f;
    float rx_pps = 0.0f;

    uint64_t rx_packets = 0;
    uint64_t corrupted_pkts = 0;
    uint64_t sbi_valid = 0;
    uint64_t sbi_total_corrupted_pkt = 0;
    uint64_t sbi_salvaged_in_corrupted_pkt = 0;
    uint64_t blocks_completed = 0;
    uint64_t blocks_fec_recovered = 0;
    uint64_t blocks_dropped = 0;
    uint64_t frames_decoded = 0;
    uint64_t decode_errors = 0;
    uint64_t au_queue_drops = 0;

    // libsalvage stats
    uint64_t salvage_pics_in = 0;
    uint64_t salvage_pics_out = 0;
    uint64_t salvage_pics_damaged = 0;
    uint64_t salvage_first_slice_synth = 0;
    uint64_t salvage_truncated_fwd = 0;

    // MSP DisplayPort OSD
    uint64_t msp_frames_rx = 0;
};

struct AirTelemetrySnapshot {
    bool valid = false;
    uint64_t rx_count = 0;
    uint8_t power_mode = 1; // 1=USB_BENCH, 0=FLIGHT
    uint8_t rf_state = 1;   // FALCON_RF_STATE_*
    uint8_t vbat_dv = 0;
    uint8_t tx_power = 1;
    uint8_t mcs = 1;
    uint8_t bw_mhz = 20;
    uint8_t channel = 149;
    uint8_t stbc = 0;
    uint8_t fec_k = 8;
    uint8_t fec_n = 10;
    uint8_t health_committed = 0;
    float soc_temp_c = 0.0f;
    float fps = 0.0f;
    uint32_t bitrate_kbps = 0;
    uint32_t waybeam_drop_cnt = 0;
    uint32_t uptime_s = 0;
    uint32_t rollback_cnt = 0;
};

struct WaybeamConfigState {
    bool loaded = false;
    std::string version;
    std::string backend;

    // video0
    std::string size = "1280x720";
    int fps = 120;
    int bitrate = 8192;
    int qp_delta = -12;
    int slice_count = 4;
    std::string resilience = "racing";
    double gop_size = 2.0;

    // fpv
    bool roi_enabled = true;
    int roi_qp = -12;
    int roi_steps = 2;
    double roi_center = 0.4;
    int noise_level = 0;

    // isp
    int gain_max = 0;
    int shutter_max_us = 0;
    std::string awb_mode = "auto";
    int awb_ct = 5500;

    // runtime / AE / transport diagnostics
    std::string transport = "frame-shm";
    uint64_t frames_sent = 0;
    uint64_t transport_drops = 0;
    int ae_exposure_us = 0;
    int ae_again = 0;
    int ae_dgain = 0;
    int ae_luma = 0;
};

struct VtxStatusState {
    bool connected = false;
    bool ever_connected = false;
    int disconnect_count = 0;
    std::string host = "192.168.1.10";
    uint16_t port = 8080;
    std::string last_error;

    // Running firmware identity / capabilities reported by falcon-air status.
    std::string fw_version;
    std::string fw_commit;
    std::string fw_build_time;
    bool fw_dirty = false;
    std::string manifest_commit;
    std::string manifest_build_time;
    std::string manifest_version;
    bool manifest_found = false;
    std::vector<std::string> supported_presets;
    std::string last_ota_state = "none";
    bool last_ota_ok = false;
    bool last_ota_boot_verified = false;
    std::string last_ota_message;
    std::string last_ota_error;
    std::string last_ota_partition;
    std::string last_ota_image_commit;

    std::string power_mode = "USB_BENCH";
    std::string rf_state = "USB_SAFE_OFF";
    bool bench_rf_enabled = false;
    bool bench_high_power = false;
    bool thermal_tx_clamped = false;
    uint32_t lipo_vbat_mv = 0;
    std::string safe_mode_fault;
    uint32_t pending_commit_remaining_s = 0;
    std::string preset = "racing";
    std::string active_preset = "racing";
    uint32_t config_revision = 0;
    std::string apply_state = "IDLE";
    bool requires_reboot = false;
    uint32_t verify_remaining_s = 0;
    std::string vtx_last_error;
    uint64_t resync_seq = 0;
    bool osd_enabled = true;

    std::string sensor_name;
    std::vector<std::string> sensor_modes;
    std::vector<std::string> vtx_logs;

    uint8_t active_tx_power = 1;
    bool ring_attached = false;
    bool radio_ready = false;
    uint64_t tx_frames = 0;
    uint64_t tx_packets = 0;
    uint64_t tx_errors = 0;
    uint32_t uptime_s = 0;
    uint32_t rollback_cnt = 0;
    bool rollback_active = false;
    bool health_committed = false;
    float soc_temp_c = 0.0f;
    float cpu_pct = 0.0f;
    float air_fps = 0.0f;
    uint32_t air_bitrate_kbps = 0;
    uint32_t waybeam_drop_cnt = 0;

    FalconAirConfig rf_config{};
    WaybeamConfigState waybeam{};
};

enum class WatchdogGuardPhase : uint8_t {
    Idle = 0,
    Applying,
    RestartingEncoder,
    Rebooting,
    TestingCountdown,
    Committed,
    FailedOrRolledBack,
};

struct WatchdogGuardState {
    WatchdogGuardPhase phase = WatchdogGuardPhase::Idle;
    float remaining_s = 0.0f;
    std::string message;
};

struct DecodedVideoFrame {
    uint64_t frame_id = 0;
    int width = 0;
    int height = 0;
    bool is_nv12 = true; // true: Y + interleaved UV; false: Y + U + V (I420)
    int y_stride = 0;
    int uv_stride = 0;
    std::vector<uint8_t> y_plane;
    std::vector<uint8_t> u_plane; // holds interleaved UV when is_nv12 == true
    std::vector<uint8_t> v_plane;
};

enum class ToastSeverity : uint8_t {
    Info = 0,
    Ok,
    Warn,
    Err,
};

struct ToastNotification {
    std::string message;
    ToastSeverity severity = ToastSeverity::Info;
    std::chrono::steady_clock::time_point created_at{};
    float duration_s = 4.0f;
};

struct AppState {
    RingLog log{2048};

    // RX settings
    std::atomic<int> rx_channel{149};
    std::atomic<int> rx_bw_mhz{20};
    std::atomic<bool> rx_running{false};
    std::atomic<bool> sim_mode{false};
    std::atomic<bool> osd_enabled{true};
    std::atomic<int> active_preset_idx{0}; // 0=racing

    // MSP DisplayPort HD OSD
    MspOsdState osd;

    // Non-blocking toast queue
    std::mutex toast_mu;
    std::deque<ToastNotification> toasts;
    void push_toast(const std::string& msg, ToastSeverity sev = ToastSeverity::Info, float dur_s = 4.0f)
    {
        std::lock_guard<std::mutex> lk(toast_mu);
        if (toasts.size() >= 6) toasts.pop_front();
        toasts.push_back({msg, sev, std::chrono::steady_clock::now(), dur_s});
    }

    // DVR state
    std::atomic<bool> dvr_recording{false};
    std::mutex dvr_mu;
    std::string dvr_format = "ts"; // "ts" or "mp4"
    std::string dvr_path;
    uint64_t dvr_bytes = 0;
    double dvr_seconds = 0.0;

    // USB adapters
    std::mutex usb_mu;
    std::vector<AdapterInfo> adapters;
    int selected_adapter_idx = 0;

    // Spectrum sweep
    std::mutex sweep_mu;
    bool sweep_running = false;
    float sweep_progress = 0.0f;
    std::vector<SpectrumBin> spectrum_bins;

    // Metrics & telemetry
    std::mutex metrics_mu;
    RxHudMetrics hud;
    AirTelemetrySnapshot air_telem;
    std::deque<float> soc_temp_history;

    // VTX HTTP state
    std::mutex vtx_mu;
    VtxStatusState vtx;
    WatchdogGuardState watchdog;

    // Latest decoded video frame (single-slot overwrite, zero queue lag)
    std::mutex frame_mu;
    DecodedVideoFrame latest_frame;
    uint64_t last_uploaded_frame_id = 0;
};

} // namespace falcon
