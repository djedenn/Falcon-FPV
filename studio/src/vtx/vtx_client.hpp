#pragma once

#include "app_state.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace falcon {

struct VtxSyncDecision {
    bool overwrite_draft = false;
    bool sync_rx = false;
    std::string toast;
    ToastSeverity toast_sev = ToastSeverity::Info;
};

enum class FirmwareRelation : uint8_t {
    Unknown = 0,
    UpToDate,
    UpdateAvailable,
    Mismatch,
};

struct FirmwareCompareResult {
    FirmwareRelation relation = FirmwareRelation::Unknown;
    std::string label;
    std::string detail;
};

// Pure helpers shared by the VTX poller, UI and unit tests.
VtxStatusState parse_vtx_status_json(const std::string& body,
                                     const VtxStatusState& prev,
                                     bool* parsed_ok = nullptr);
bool preset_supported_by_vtx(const std::string& preset_id,
                             const std::vector<std::string>& supported_presets);
std::string format_running_fw(const VtxStatusState& vtx);
/* Format FC battery voltage: 0 mV (no FC MSP telemetry) -> "N/A (no FC)", else e.g. "15.4 V". */
std::string format_vbat(uint32_t mv);
FirmwareCompareResult compare_running_vs_selected(const VtxStatusState& vtx,
                                                  const std::string& selected_commit,
                                                  const std::string& selected_build_time);

using VtxApplyCallback = std::function<void(bool ok, const std::string& message)>;

// Pure state-transition evaluator for unit-testing rollback/timeout/reconnect/revision sync
VtxSyncDecision evaluate_vtx_sync(bool prev_connected,
                                    bool now_connected,
                                    uint32_t prev_rev,
                                    uint32_t now_rev,
                                    const std::string& apply_state,
                                    const std::string& active_preset,
                                    const std::string& last_error,
                                    bool draft_dirty,
                                    bool apply_timed_out);

class VtxClient {
public:
    explicit VtxClient(AppState& state);
    ~VtxClient();

    void start();
    void stop();

    void set_endpoint(const std::string& host, uint16_t port);
    void poll_now();
    bool is_apply_in_flight() const { return apply_in_flight_.load(); }

    // Waybeam live & restart-required field setters
    bool set_waybeam_live_fields(const std::vector<std::pair<std::string, std::string>>& kvs,
                                 std::string& err_out);
    bool set_waybeam_field(const std::string& key, const std::string& val,
                           bool* reinit_pending = nullptr, std::string* err_out = nullptr);
    bool restart_waybeam(std::string& err_out);

    // Falcon-air RF config + 15-second Watchdog Guard
    void apply_rf_config_with_watchdog(const FalconAirConfig& cfg, VtxApplyCallback cb = {});

    // 5-Layer Anti-Brick & Unified Preset APIs (non-blocking POST /api/v1/apply)
    bool set_bench_rf(bool enable, bool lipo_confirmed, std::string& err_out,
                      bool bench_high_power = false);
    bool prepare_flash(std::string& mtd_json_out, std::string& err_out);
    bool clear_safe_mode(std::string& err_out);
    bool apply_unified_preset(const UnifiedPreset& preset,
                              uint8_t channel,
                              uint8_t flight_tx_power,
                              bool osd_enabled,
                              std::string& err_out,
                              bool override_preset_txp = false);

private:
    void worker_loop();
    void poll_once();
    void spawn_async_task(std::function<void()> fn);
    void reap_finished_threads();

    AppState& state_;
    std::atomic<bool> running_{false};
    std::atomic<bool> shutdown_{false};
    std::thread worker_;
    std::atomic<bool> force_poll_{false};

    struct AsyncTask {
        std::thread th;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex async_mu_;
    std::vector<AsyncTask> async_tasks_;

    std::mutex cmd_mu_;
    std::string host_ = "192.168.1.10";
    uint16_t port_ = 8080;

    std::atomic<bool> watchdog_active_{false};
    std::atomic<bool> apply_in_flight_{false};
    std::mutex sync_mu_;
    std::chrono::steady_clock::time_point watchdog_start_{};
    bool watchdog_saw_uncommitted_ = false;
    bool prev_connected_ = false;
    std::string prev_rf_state_;
    std::string apply_target_label_;
    bool apply_saw_rebooting_ = false;
    uint32_t apply_base_rev_ = 0;
    uint32_t prev_config_rev_ = 0;
    uint64_t poll_tick_ = 0;
};

} // namespace falcon
