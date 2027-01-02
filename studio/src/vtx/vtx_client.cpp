#include "vtx/vtx_client.hpp"
#include "vtx/ota_flasher.hpp"
#include "util/falcon_cfg.hpp"
#include "util/http_client.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <sstream>

namespace falcon {

static std::string preset_display_name(const std::string& id)
{
    if (const auto* p = find_unified_preset(id)) return p->label;
    return id.empty() ? "Custom" : id;
}

VtxStatusState parse_vtx_status_json(const std::string& body,
                                     const VtxStatusState& prev,
                                     bool* parsed_ok)
{
    if (parsed_ok) *parsed_ok = false;
    VtxStatusState next = prev;
    // Firmware / capability / OTA fields are re-read from every status response so a
    // downgrade to older firmware never leaves stale identity visible.
    next.fw_version.clear();
    next.fw_commit.clear();
    next.fw_build_time.clear();
    next.fw_dirty = false;
    next.manifest_commit.clear();
    next.manifest_build_time.clear();
    next.manifest_version.clear();
    next.manifest_found = false;
    next.supported_presets.clear();
    next.rollback_active = false;
    next.last_ota_state = "none";
    next.last_ota_ok = false;
    next.last_ota_boot_verified = false;
    next.last_ota_message.clear();
    next.last_ota_error.clear();
    next.last_ota_partition.clear();
    next.last_ota_image_commit.clear();
    try {
        auto j = nlohmann::json::parse(body);
        if (!j.value("ok", false) || !j.contains("data") || !j["data"].is_object()) {
            return next;
        }
        const auto& d = j["data"];
        next.power_mode                 = d.value("power_mode", "USB_BENCH");
        next.rf_state                   = d.value("rf_state", "USB_SAFE_OFF");
        next.bench_rf_enabled           = d.value("bench_rf_enabled", false);
        next.bench_high_power           = d.value("bench_high_power", false);
        next.thermal_tx_clamped         = d.value("thermal_tx_clamped", false);
        next.lipo_vbat_mv               = d.value("lipo_vbat_mv", 0u);
        next.safe_mode_fault            = d.value("safe_mode_fault", "");
        next.pending_commit_remaining_s = d.value("pending_commit_remaining_s", 0u);
        next.verify_remaining_s         = d.value("verify_remaining_s", next.pending_commit_remaining_s);
        next.preset                     = d.value("preset", "racing");
        next.active_preset              = d.value("active_preset", next.preset);
        next.config_revision            = d.value("config_revision", next.config_revision);
        next.apply_state                = d.value("apply_state", "IDLE");
        next.requires_reboot            = d.value("requires_reboot", false);
        next.vtx_last_error             = d.value("last_error", "");
        next.osd_enabled                = d.value("osd_enabled", true);
        next.active_tx_power            = static_cast<uint8_t>(d.value("tx_power", 1));
        next.rf_config.channel          = static_cast<uint8_t>(d.value("channel", static_cast<int>(next.rf_config.channel)));
        next.rf_config.bw_mhz           = static_cast<uint8_t>(d.value("bw_mhz", static_cast<int>(next.rf_config.bw_mhz)));
        next.rf_config.mcs              = static_cast<uint8_t>(d.value("mcs", static_cast<int>(next.rf_config.mcs)));
        next.rf_config.ldpc             = static_cast<uint8_t>(d.value("ldpc", static_cast<int>(next.rf_config.ldpc)));
        next.rf_config.stbc             = static_cast<uint8_t>(d.value("stbc", static_cast<int>(next.rf_config.stbc)));
        next.rf_config.fec_k            = static_cast<uint8_t>(d.value("fec_k", static_cast<int>(next.rf_config.fec_k)));
        next.rf_config.fec_n            = static_cast<uint8_t>(d.value("fec_n", static_cast<int>(next.rf_config.fec_n)));
        next.rf_config.preset           = next.active_preset;
        next.rf_config.osd_enabled      = next.osd_enabled ? 1 : 0;
        next.fw_version                 = d.value("fw_version", "");
        next.fw_commit                  = d.value("fw_commit", "");
        next.fw_build_time              = d.value("fw_build_time", "");
        next.fw_dirty                   = d.value("fw_dirty", false);
        next.manifest_commit            = d.value("manifest_commit", "");
        next.manifest_build_time        = d.value("manifest_build_time", "");
        next.manifest_version           = d.value("manifest_version", "");
        next.manifest_found             = d.value("manifest_found", false);
        if (d.contains("supported_presets") && d["supported_presets"].is_array()) {
            for (const auto& p : d["supported_presets"]) {
                if (p.is_string()) next.supported_presets.push_back(p.get<std::string>());
            }
        }
        if (d.contains("last_ota_status") && d["last_ota_status"].is_object()) {
            const auto& o = d["last_ota_status"];
            next.last_ota_state         = o.value("state", "none");
            next.last_ota_ok            = o.value("ok", false);
            next.last_ota_boot_verified = o.value("boot_verified", false);
            next.last_ota_message       = o.value("message", "");
            next.last_ota_error         = o.value("error", "");
            next.last_ota_partition     = o.value("partition", "");
            next.last_ota_image_commit  = o.value("image_commit", "");
        }
        if (d.contains("encoder") && d["encoder"].is_object()) {
            const auto& e = d["encoder"];
            next.waybeam.loaded       = true;
            next.waybeam.size         = e.value("size", next.waybeam.size);
            next.waybeam.fps          = e.value("fps", next.waybeam.fps);
            next.waybeam.bitrate      = e.value("bitrate_kbps", next.waybeam.bitrate);
            next.waybeam.slice_count  = e.value("slice_count", next.waybeam.slice_count);
            next.waybeam.resilience   = e.value("resilience", next.waybeam.resilience);
            next.waybeam.roi_enabled  = e.value("roi_enabled", next.waybeam.roi_enabled);
            next.waybeam.roi_qp       = e.value("roi_qp", next.waybeam.roi_qp);
            next.waybeam.gop_size     = e.value("gop_size", next.waybeam.gop_size);
            next.waybeam.noise_level  = e.value("noise_level", next.waybeam.noise_level);
        }
        next.soc_temp_c       = d.value("soc_temp_c", 0.0f);
        next.cpu_pct          = d.value("cpu_pct", 0.0f);
        next.air_fps          = d.value("fps", 0.0f);
        next.air_bitrate_kbps = d.value("bitrate_kbps", 0u);
        next.waybeam_drop_cnt = d.value("waybeam_drop_cnt", 0u);
        next.ring_attached    = d.value("ring_attached", false);
        next.radio_ready      = d.value("radio_ready", false);
        next.tx_frames        = d.value("tx_frames", uint64_t{0});
        next.tx_packets       = d.value("tx_packets", uint64_t{0});
        next.tx_errors        = d.value("tx_errors", uint64_t{0});
        next.uptime_s         = d.value("uptime_s", 0u);
        next.rollback_cnt     = d.value("rollback_cnt", d.value("rollback_count", 0u));
        next.rollback_active  = d.value("rollback_active", false);
        next.health_committed = d.value("health_committed", false);
        if (parsed_ok) *parsed_ok = true;
    } catch (...) {
        next.last_error = "Invalid /api/status JSON";
    }
    return next;
}

bool preset_supported_by_vtx(const std::string& preset_id,
                             const std::vector<std::string>& supported_presets)
{
    if (preset_id.empty() || preset_id == "custom") return true;
    if (supported_presets.empty()) {
        // Older firmware does not advertise capabilities; allow the request so the VTX
        // returns its own explicit error instead of blocking valid legacy presets.
        return true;
    }
    return std::find(supported_presets.begin(), supported_presets.end(), preset_id) !=
           supported_presets.end();
}

std::string format_vbat(uint32_t mv)
{
    if (mv == 0u) return "N/A (no FC)";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f V", static_cast<double>(mv) / 1000.0);
    return std::string(buf);
}

std::string format_running_fw(const VtxStatusState& vtx)
{
    if (!vtx.connected) return "Offline";
    if (vtx.fw_commit.empty()) return "unknown (old firmware)";
    std::string out = vtx.fw_commit;
    if (vtx.fw_dirty) out += " (dirty)";
    if (!vtx.fw_build_time.empty() && vtx.fw_build_time != "unknown") {
        out += " (" + vtx.fw_build_time + ")";
    }
    return out;
}

FirmwareCompareResult compare_running_vs_selected(const VtxStatusState& vtx,
                                                  const std::string& selected_commit,
                                                  const std::string& selected_build_time)
{
    FirmwareCompareResult r;
    if (!vtx.connected) {
        r.relation = FirmwareRelation::Unknown;
        r.label = "VTX offline";
        r.detail = "Connect the Air Unit to compare firmware";
        return r;
    }
    if (vtx.fw_commit.empty()) {
        r.relation = FirmwareRelation::Unknown;
        r.label = "Running commit unknown";
        r.detail = "Running firmware does not report fw_commit (flash newer firmware)";
        return r;
    }
    if (!vtx.manifest_commit.empty() && vtx.manifest_commit != vtx.fw_commit) {
        r.relation = FirmwareRelation::Mismatch;
        r.label = "Mismatch";
        r.detail = "Running binary " + vtx.fw_commit + " does not match on-image manifest " +
                   vtx.manifest_commit;
        return r;
    }
    if (selected_commit.empty()) {
        r.relation = FirmwareRelation::Unknown;
        r.label = "Selected image commit unknown";
        r.detail = "No falcon-release.json manifest next to selected image";
        return r;
    }
    const bool commit_same = (selected_commit == vtx.fw_commit);
    const bool build_same = selected_build_time.empty() || selected_build_time == "unknown" ||
                            selected_build_time == vtx.fw_build_time;
    if (commit_same && build_same) {
        r.relation = FirmwareRelation::UpToDate;
        r.label = "Up to date";
        r.detail = "Running VTX firmware matches selected image " + selected_commit;
        return r;
    }
    r.relation = FirmwareRelation::UpdateAvailable;
    r.label = "Update available";
    r.detail = "Selected image " + selected_commit +
               (selected_build_time.empty() ? "" : (" (" + selected_build_time + ")")) +
               " differs from running " + vtx.fw_commit;
    return r;
}

VtxSyncDecision evaluate_vtx_sync(bool prev_connected,
                                    bool now_connected,
                                    uint32_t prev_rev,
                                    uint32_t now_rev,
                                    const std::string& apply_state,
                                    const std::string& active_preset,
                                    const std::string& last_error,
                                    bool draft_dirty,
                                    bool apply_timed_out)
{
    VtxSyncDecision d;
    const std::string label = preset_display_name(active_preset);
    if (apply_timed_out) {
        d.overwrite_draft = true;
        d.sync_rx = true;
        d.toast = "Apply timed out — synced to " + label;
        d.toast_sev = ToastSeverity::Warn;
        return d;
    }
    if (!now_connected) {
        return d;
    }
    const bool rev_changed = (now_rev != 0 && now_rev != prev_rev);
    if (apply_state == "ROLLED_BACK" && rev_changed) {
        d.overwrite_draft = true;
        d.sync_rx = true;
        d.toast = "Rolled back to " + label + " — UI synced to Air Unit";
        if (!last_error.empty()) d.toast += " (" + last_error + ")";
        d.toast_sev = ToastSeverity::Err;
        return d;
    }
    if (!prev_connected) {
        d.overwrite_draft = true;
        d.sync_rx = true;
        return d;
    }
    if (rev_changed && !draft_dirty) {
        d.overwrite_draft = true;
        d.sync_rx = true;
        return d;
    }
    return d;
}

VtxClient::VtxClient(AppState& state)
    : state_(state)
{
}

VtxClient::~VtxClient()
{
    stop();
}

void VtxClient::start()
{
    shutdown_.store(false);
    if (running_.exchange(true)) return;
    worker_ = std::thread(&VtxClient::worker_loop, this);
}

void VtxClient::reap_finished_threads()
{
    std::vector<std::thread> to_join;
    {
        std::lock_guard<std::mutex> lk(async_mu_);
        for (size_t i = 0; i < async_tasks_.size();) {
            if (async_tasks_[i].done && async_tasks_[i].done->load(std::memory_order_acquire)) {
                to_join.push_back(std::move(async_tasks_[i].th));
                async_tasks_.erase(async_tasks_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }
    for (auto& t : to_join) {
        if (t.joinable()) t.join();
    }
}

void VtxClient::spawn_async_task(std::function<void()> fn)
{
    reap_finished_threads();
    std::lock_guard<std::mutex> lk(async_mu_);
    if (shutdown_.load()) return;
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread th([done, fn = std::move(fn)]() {
        fn();
        done->store(true, std::memory_order_release);
    });
    async_tasks_.push_back({std::move(th), std::move(done)});
}

void VtxClient::stop()
{
    shutdown_.store(true);
    running_.store(false);
    if (worker_.joinable()) {
        worker_.join();
    }
    std::vector<AsyncTask> to_join;
    {
        std::lock_guard<std::mutex> lk(async_mu_);
        to_join = std::move(async_tasks_);
        async_tasks_.clear();
    }
    for (auto& t : to_join) {
        if (t.th.joinable()) t.th.join();
    }
}

void VtxClient::set_endpoint(const std::string& host, uint16_t port)
{
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host_ = host;
        port_ = port;
    }
    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        state_.vtx.host = host;
        state_.vtx.port = port;
    }
    force_poll_.store(true);
}

void VtxClient::poll_now()
{
    force_poll_.store(true);
}

void VtxClient::worker_loop()
{
    auto last_poll = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    while (running_.load()) {
        const auto now = std::chrono::steady_clock::now();
        const int interval_ms = (apply_in_flight_.load() || watchdog_active_.load()) ? 250 : 900;
        const bool do_poll = force_poll_.exchange(false) ||
                             (now - last_poll >= std::chrono::milliseconds(interval_ms));
        if (do_poll) {
            poll_once();
            last_poll = std::chrono::steady_clock::now();
        }
        reap_finished_threads();

        if (apply_in_flight_.load()) {
            float elapsed = 0.0f;
            float timeout_s = 25.0f;
            {
                std::lock_guard<std::mutex> slk(sync_mu_);
                elapsed = std::chrono::duration<float>(
                    std::chrono::steady_clock::now() - watchdog_start_).count();
                timeout_s = apply_saw_rebooting_ ? 45.0f : 25.0f;
            }
            if (elapsed >= timeout_s) {
                apply_in_flight_.store(false);
                watchdog_active_.store(false);
                {
                    std::lock_guard<std::mutex> slk(sync_mu_);
                    apply_saw_rebooting_ = false;
                }
                poll_once();
                std::string label;
                {
                    std::lock_guard<std::mutex> lk(state_.vtx_mu);
                    state_.vtx.resync_seq++;
                    label = preset_display_name(state_.vtx.active_preset);
                    state_.watchdog.phase = WatchdogGuardPhase::FailedOrRolledBack;
                    state_.watchdog.remaining_s = 0.0f;
                    state_.watchdog.message = "Apply timed out — synced to current Air Unit settings";
                }
                state_.push_toast("Apply timed out — synced to " + label, ToastSeverity::Warn);
                state_.log.warn("vtx", "Apply timed out; re-synced UI to Air Unit");
            }
        } else if (watchdog_active_.load()) {
            float elapsed = 0.0f;
            {
                std::lock_guard<std::mutex> slk(sync_mu_);
                elapsed = std::chrono::duration<float>(
                    std::chrono::steady_clock::now() - watchdog_start_).count();
            }
            bool committed = false;
            bool connected = false;
            bool saw_uncommitted = false;
            {
                std::lock_guard<std::mutex> lk(state_.vtx_mu);
                connected = state_.vtx.connected;
                committed = state_.vtx.health_committed;
            }
            {
                std::lock_guard<std::mutex> slk(sync_mu_);
                if (!committed) watchdog_saw_uncommitted_ = true;
                saw_uncommitted = watchdog_saw_uncommitted_;
            }
            if (saw_uncommitted && committed && connected) {
                std::lock_guard<std::mutex> lk(state_.vtx_mu);
                state_.watchdog.phase = WatchdogGuardPhase::Committed;
                state_.watchdog.remaining_s = 0.0f;
                state_.watchdog.message = "Saved \xE2\x9C\x93";
                watchdog_active_.store(false);
            } else if (elapsed >= 22.0f) {
                std::lock_guard<std::mutex> lk(state_.vtx_mu);
                state_.watchdog.phase = WatchdogGuardPhase::FailedOrRolledBack;
                state_.watchdog.remaining_s = 0.0f;
                state_.watchdog.message = "Verify guard timed out — synced to Air Unit";
                watchdog_active_.store(false);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(80));
    }
}

void VtxClient::poll_once()
{
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }

    auto r_status = http_get(host, port, "/api/v1/status", 1200);
    if (!r_status.ok || r_status.status_code == 404) {
        r_status = http_get(host, port, "/api/status", 1200);
    }
    if (!r_status.ok || r_status.status_code != 200) {
        if ((poll_tick_ % 4) == 0) {
            const std::string discovered = discover_usb_vtx_host(host, port, 250);
            if (!discovered.empty() && discovered != host) {
                poll_tick_++;
                set_endpoint(discovered, port);
                return;
            }
        }
        poll_tick_++;
        const bool was_connected = prev_connected_;
        if (prev_connected_) {
            prev_connected_ = false;
            prev_rf_state_.clear();
        }
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        if (state_.vtx.connected || was_connected) {
            state_.vtx.disconnect_count++;
            state_.vtx.ever_connected = true;
        }
        state_.vtx.connected = false;
        state_.vtx.last_error = r_status.error.empty()
            ? ("HTTP " + std::to_string(r_status.status_code))
            : r_status.error;
        if (apply_in_flight_.load() && apply_saw_rebooting_) {
            state_.watchdog.phase = WatchdogGuardPhase::Rebooting;
            state_.watchdog.message = "Air Unit rebooting (~20s) — waiting to reconnect...";
        }
        return;
    }

    VtxStatusState prev;
    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        prev = state_.vtx;
    }
    bool status_parsed = false;
    VtxStatusState next = parse_vtx_status_json(r_status.body, prev, &status_parsed);
    next.host = host;
    next.port = port;
    next.connected = true;
    next.ever_connected = true;
    next.last_error.clear();
    if (!status_parsed) {
        next.last_error = "Invalid /api/status JSON";
    }

    const auto r_wb_cfg = http_get(host, port, "/api/v1/config", 1200);
    if (r_wb_cfg.ok && r_wb_cfg.status_code == 200) {
        try {
            auto j = nlohmann::json::parse(r_wb_cfg.body);
            if (j.value("ok", false)) {
                if (j.contains("rf") && j["rf"].is_object()) {
                    const auto& r = j["rf"];
                    next.rf_config.channel         = static_cast<uint8_t>(r.value("channel", static_cast<int>(next.rf_config.channel)));
                    next.rf_config.bw_mhz          = static_cast<uint8_t>(r.value("bw_mhz", static_cast<int>(next.rf_config.bw_mhz)));
                    next.rf_config.mcs             = static_cast<uint8_t>(r.value("mcs", static_cast<int>(next.rf_config.mcs)));
                    next.rf_config.ldpc            = static_cast<uint8_t>(r.value("ldpc", static_cast<int>(next.rf_config.ldpc)));
                    next.rf_config.stbc            = static_cast<uint8_t>(r.value("stbc", static_cast<int>(next.rf_config.stbc)));
                    next.rf_config.fec_k           = static_cast<uint8_t>(r.value("fec_k", static_cast<int>(next.rf_config.fec_k)));
                    next.rf_config.fec_n           = static_cast<uint8_t>(r.value("fec_n", static_cast<int>(next.rf_config.fec_n)));
                    next.rf_config.flight_tx_power = static_cast<uint8_t>(r.value("flight_tx_power", static_cast<int>(next.rf_config.flight_tx_power)));
                    next.rf_config.osd_enabled     = r.value("osd_enabled", next.osd_enabled) ? 1 : 0;
                    next.rf_config.preset          = r.value("preset", next.active_preset);
                }
                if (j.contains("data") && j["data"].contains("config")) {
                    const auto& c = j["data"]["config"];
                    next.waybeam.loaded = true;
                    if (c.contains("video0")) {
                        const auto& v = c["video0"];
                        next.waybeam.size        = v.value("size", next.waybeam.size);
                        next.waybeam.fps         = v.value("fps", next.waybeam.fps);
                        next.waybeam.bitrate     = v.value("bitrate", next.waybeam.bitrate);
                        next.waybeam.qp_delta    = v.value("qpDelta", next.waybeam.qp_delta);
                        next.waybeam.slice_count = v.value("sliceCount", next.waybeam.slice_count);
                        next.waybeam.resilience  = v.value("resilience", next.waybeam.resilience);
                        next.waybeam.gop_size    = v.value("gopSize", next.waybeam.gop_size);
                    }
                    if (c.contains("fpv")) {
                        const auto& f = c["fpv"];
                        next.waybeam.roi_enabled = f.value("roiEnabled", next.waybeam.roi_enabled);
                        next.waybeam.roi_qp      = f.value("roiQp", next.waybeam.roi_qp);
                        next.waybeam.roi_steps   = f.value("roiSteps", next.waybeam.roi_steps);
                        next.waybeam.roi_center  = f.value("roiCenter", next.waybeam.roi_center);
                        next.waybeam.noise_level = f.value("noiseLevel", next.waybeam.noise_level);
                    }
                    if (c.contains("isp")) {
                        const auto& isp = c["isp"];
                        next.waybeam.gain_max       = isp.value("gainMax", next.waybeam.gain_max);
                        next.waybeam.shutter_max_us = isp.value("shutterMaxUs", next.waybeam.shutter_max_us);
                        next.waybeam.awb_mode       = isp.value("awbMode", next.waybeam.awb_mode);
                        next.waybeam.awb_ct         = isp.value("awbCt", next.waybeam.awb_ct);
                    }
                }
            }
        } catch (...) {}
    } else {
        const auto r_cfg = http_get(host, port, "/api/config", 1200);
        if (r_cfg.ok && r_cfg.status_code == 200) {
            FalconAirConfig parsed;
            if (config_from_json(r_cfg.body, parsed, false, true)) {
                next.rf_config = parsed;
            }
        }
    }

    const auto r_wb_ver = http_get(host, port, "/api/v1/version", 1200);
    if (r_wb_ver.ok && r_wb_ver.status_code == 200) {
        try {
            auto j = nlohmann::json::parse(r_wb_ver.body);
            if (j.value("ok", false) && j.contains("data")) {
                next.waybeam.version = j["data"].value("app_version", "");
                next.waybeam.backend = j["data"].value("backend", "");
            }
        } catch (...) {}
    }

    const auto r_tr = http_get(host, port, "/api/v1/transport/status", 1200);
    if (r_tr.ok && r_tr.status_code == 200) {
        try {
            auto j = nlohmann::json::parse(r_tr.body);
            if (j.value("ok", false) && j.contains("data")) {
                const auto& d = j["data"];
                next.waybeam.transport       = d.value("transport", next.waybeam.transport);
                next.waybeam.frames_sent     = d.value("framesSent", next.waybeam.frames_sent);
                next.waybeam.transport_drops = d.value("transportDrops", next.waybeam.transport_drops);
            }
        } catch (...) {}
    }

    const auto r_ae = http_get(host, port, "/api/v1/ae", 1200);
    if (r_ae.ok && r_ae.status_code == 200) {
        try {
            auto j = nlohmann::json::parse(r_ae.body);
            if (j.value("ok", false) && j.contains("data")) {
                const auto& d = j["data"];
                next.waybeam.ae_exposure_us = d.value("exposure_us", next.waybeam.ae_exposure_us);
                next.waybeam.ae_again       = d.value("again", next.waybeam.ae_again);
                next.waybeam.ae_dgain       = d.value("dgain", next.waybeam.ae_dgain);
                next.waybeam.ae_luma        = d.value("luma", next.waybeam.ae_luma);
            }
        } catch (...) {}
    }

    if (next.sensor_modes.empty() || (poll_tick_ % 10) == 0) {
        const auto r_modes = http_get(host, port, "/api/v1/modes", 1200);
        if (r_modes.ok && r_modes.status_code == 200) {
            try {
                auto jm = nlohmann::json::parse(r_modes.body);
                if (jm.value("ok", false) && jm.contains("data")) {
                    const auto& dm = jm["data"];
                    next.sensor_name = dm.value("sensor", next.sensor_name);
                    if (dm.contains("modes") && dm["modes"].is_array()) {
                        next.sensor_modes.clear();
                        for (const auto& m : dm["modes"]) {
                            if (m.is_string()) {
                                next.sensor_modes.push_back(m.get<std::string>());
                            } else if (m.is_object()) {
                                next.sensor_modes.push_back(m.value("label", m.dump()));
                            }
                        }
                    }
                }
            } catch (...) {}
        }
    }

    if ((poll_tick_ % 2) == 0) {
        const auto r_logs = http_get(host, port, "/api/logs", 1200);
        if (r_logs.ok && r_logs.status_code == 200) {
            try {
                auto jl = nlohmann::json::parse(r_logs.body);
                if (jl.value("ok", false) && jl.contains("logs") && jl["logs"].is_array()) {
                    next.vtx_logs.clear();
                    for (const auto& l : jl["logs"]) {
                        if (l.is_string()) next.vtx_logs.push_back(l.get<std::string>());
                    }
                }
            } catch (...) {}
        }
    }
    poll_tick_++;

    const bool newly_connected = !prev_connected_;
    const bool rev_changed = (next.config_revision != 0 && next.config_revision != prev_config_rev_);
    if (newly_connected) {
        prev_connected_ = true;
    }
    prev_rf_state_ = next.rf_state;

    WatchdogGuardState wd_out;
    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        wd_out = state_.watchdog;
    }

    const std::string active_label = preset_display_name(next.active_preset);
    uint32_t base_rev_snap = 0;
    std::string target_lbl_snap;
    bool saw_reboot_snap = false;
    {
        std::lock_guard<std::mutex> slk(sync_mu_);
        base_rev_snap = apply_base_rev_;
        target_lbl_snap = apply_target_label_;
        saw_reboot_snap = apply_saw_rebooting_;
    }
    if (next.apply_state == "ROLLED_BACK" && (rev_changed || apply_in_flight_.load())) {
        apply_in_flight_.store(false);
        watchdog_active_.store(false);
        {
            std::lock_guard<std::mutex> slk(sync_mu_);
            apply_saw_rebooting_ = false;
        }
        next.resync_seq++;
        wd_out.phase = WatchdogGuardPhase::FailedOrRolledBack;
        wd_out.remaining_s = 0.0f;
        wd_out.message = "Rolled back to " + active_label + " — UI synced to Air Unit";
        state_.push_toast(wd_out.message, ToastSeverity::Err);
        state_.log.warn("vtx", wd_out.message + (next.vtx_last_error.empty() ? "" : (" (" + next.vtx_last_error + ")")));
    } else if (next.requires_reboot || next.apply_state == "REBOOTING") {
        {
            std::lock_guard<std::mutex> slk(sync_mu_);
            apply_saw_rebooting_ = true;
            saw_reboot_snap = true;
        }
        wd_out.phase = WatchdogGuardPhase::Rebooting;
        wd_out.remaining_s = 20.0f;
        wd_out.message = "Air Unit rebooting (~20s) — waiting to reconnect...";
    } else if (next.apply_state == "RESTARTING_ENCODER") {
        wd_out.phase = WatchdogGuardPhase::RestartingEncoder;
        wd_out.remaining_s = 1.0f;
        wd_out.message = "Applying\xE2\x80\xA6 (restarting encoder)";
    } else if (next.apply_state == "APPLYING") {
        wd_out.phase = WatchdogGuardPhase::Applying;
        wd_out.remaining_s = static_cast<float>(next.verify_remaining_s);
        wd_out.message = "Applying\xE2\x80\xA6 " + (target_lbl_snap.empty() ? active_label : target_lbl_snap);
    } else if (next.apply_state == "PENDING_VERIFY") {
        wd_out.phase = WatchdogGuardPhase::TestingCountdown;
        wd_out.remaining_s = static_cast<float>(next.verify_remaining_s);
        const uint32_t disp_s = (next.verify_remaining_s > 0u) ? next.verify_remaining_s : 1u;
        wd_out.message = "Verifying link (~" + std::to_string(disp_s) + " s)\xE2\x80\xA6";
    } else if (next.apply_state == "IDLE") {
        if (apply_in_flight_.load() && (next.config_revision >= base_rev_snap || next.health_committed)) {
            apply_in_flight_.store(false);
            watchdog_active_.store(false);
            {
                std::lock_guard<std::mutex> slk(sync_mu_);
                apply_saw_rebooting_ = false;
            }
            next.resync_seq++;
            wd_out.phase = WatchdogGuardPhase::Committed;
            wd_out.remaining_s = 0.0f;
            wd_out.message = "Saved \xE2\x9C\x93";
            state_.push_toast("Saved \xE2\x9C\x93: " + active_label, ToastSeverity::Ok);
        }
    }

    if (newly_connected) {
        next.resync_seq++;
        if (saw_reboot_snap && next.apply_state == "IDLE") {
            apply_in_flight_.store(false);
            watchdog_active_.store(false);
            {
                std::lock_guard<std::mutex> slk(sync_mu_);
                apply_saw_rebooting_ = false;
            }
            wd_out.phase = WatchdogGuardPhase::Committed;
            wd_out.remaining_s = 0.0f;
            wd_out.message = "Saved \xE2\x9C\x93 — reconnected to " + active_label;
            state_.push_toast(wd_out.message, ToastSeverity::Ok);
        }
    }
    prev_config_rev_ = next.config_revision;

    if (newly_connected || rev_changed || next.resync_seq != prev.resync_seq) {
        if (next.rf_config.channel > 0) {
            state_.rx_channel.store(static_cast<int>(next.rf_config.channel));
            const bool narrowband_preset =
                (next.active_preset == "g3_sdr" || next.active_preset == "g3_sdr_1080" ||
                 next.active_preset == "g3_sdr_1080p100" ||
                 next.active_preset == "g3_sdr_1080p100_hq" ||
                 next.active_preset == "g3_sdr_1080p90" ||
                 next.active_preset == "g3_sdr_race" || next.active_preset == "g3_sdr_lr" ||
                 next.active_preset == "long_range");
            const int bw = narrowband_preset ? 10
                         : (next.rf_config.bw_mhz == 10 ? 10 : 20);
            state_.rx_bw_mhz.store(bw);
        }
        state_.osd_enabled.store(next.osd_enabled);
        state_.active_preset_idx.store(unified_preset_index(next.active_preset));
    }

    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        state_.vtx = std::move(next);
        state_.watchdog = wd_out;
    }
    if (next.soc_temp_c > 0.0f) {
        std::lock_guard<std::mutex> lk(state_.metrics_mu);
        state_.soc_temp_history.push_back(next.soc_temp_c);
        if (state_.soc_temp_history.size() > 90) {
            state_.soc_temp_history.pop_front();
        }
    }
}

bool VtxClient::set_waybeam_live_fields(const std::vector<std::pair<std::string, std::string>>& kvs,
                                        std::string& err_out)
{
    if (kvs.empty()) return true;
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }

    std::ostringstream path;
    path << "/api/v1/set?";
    for (size_t i = 0; i < kvs.size(); ++i) {
        if (i > 0) path << "&";
        path << kvs[i].first << "=" << url_encode(kvs[i].second);
    }
    const auto r = http_get(host, port, path.str(), 2500);
    if (!r.ok) {
        err_out = r.error;
        state_.log.error("waybeam", "SET failed: " + err_out);
        return false;
    }
    if (r.status_code != 200) {
        if (kvs.size() > 1 && r.body.find("multi-set") != std::string::npos) {
            bool all_ok = true;
            bool need_restart = false;
            std::string last_err;
            for (const auto& kv : kvs) {
                bool reinit = false;
                std::string one_err;
                if (!set_waybeam_field(kv.first, kv.second, &reinit, &one_err)) {
                    all_ok = false;
                    last_err = one_err;
                }
                if (reinit) need_restart = true;
            }
            if (need_restart) {
                std::string r_err;
                (void)restart_waybeam(r_err);
            }
            if (!all_ok) {
                err_out = last_err;
                return false;
            }
            force_poll_.store(true);
            return true;
        }
        err_out = "HTTP " + std::to_string(r.status_code) + ": " + r.body;
        state_.log.warn("waybeam", err_out);
        return false;
    }
    state_.log.info("waybeam", "Applied live config: " + path.str());
    force_poll_.store(true);
    return true;
}

bool VtxClient::set_waybeam_field(const std::string& key, const std::string& val,
                                  bool* reinit_pending, std::string* err_out)
{
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }
    const std::string path = "/api/v1/set?" + key + "=" + url_encode(val);
    const auto r = http_get(host, port, path, 3000);
    if (!r.ok || r.status_code != 200) {
        const std::string msg = r.ok ? ("HTTP " + std::to_string(r.status_code) + ": " + r.body) : r.error;
        if (err_out) *err_out = msg;
        state_.log.warn("waybeam", "Set " + key + "=" + val + " failed: " + msg);
        return false;
    }
    if (reinit_pending) {
        *reinit_pending = (r.body.find("\"reinit_pending\":true") != std::string::npos ||
                           r.body.find("\"reinit_pending\": true") != std::string::npos);
    }
    state_.log.info("waybeam", "Applied " + key + "=" + val);
    force_poll_.store(true);
    return true;
}

bool VtxClient::restart_waybeam(std::string& err_out)
{
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }
    const auto r = http_get(host, port, "/api/v1/restart", 3000);
    if (!r.ok || r.status_code != 200) {
        err_out = r.ok ? ("HTTP " + std::to_string(r.status_code)) : r.error;
        return false;
    }
    state_.log.info("waybeam", "Triggered pipeline restart (/api/v1/restart)");
    force_poll_.store(true);
    return true;
}

void VtxClient::apply_rf_config_with_watchdog(const FalconAirConfig& cfg_in, VtxApplyCallback cb)
{
    FalconAirConfig cfg = cfg_in;
    std::string verr;
    if (!validate_config(cfg, true, &verr)) {
        const std::string msg = "Validation error: " + verr;
        {
            std::lock_guard<std::mutex> lk(state_.vtx_mu);
            state_.watchdog.phase = WatchdogGuardPhase::FailedOrRolledBack;
            state_.watchdog.message = msg;
        }
        if (cb) cb(false, msg);
        return;
    }

    const std::string json_body = config_to_json(cfg);
    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        state_.watchdog.phase = WatchdogGuardPhase::Applying;
        state_.watchdog.remaining_s = 15.0f;
        state_.watchdog.message = "Sending CRC32-signed RF config to falcon-air...";
    }

    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }

    spawn_async_task([this, host, port, json_body, cb]() {
        const auto resp = http_post(host, port, "/api/config", "application/json", json_body, 3000);
        if (shutdown_.load()) return;
        if (!resp.ok || resp.status_code != 200) {
            std::string msg = resp.ok
                ? ("Rejected (" + std::to_string(resp.status_code) + "): " + resp.body)
                : ("Unreachable: " + resp.error);
            {
                std::lock_guard<std::mutex> lk(state_.vtx_mu);
                state_.watchdog.phase = WatchdogGuardPhase::FailedOrRolledBack;
                state_.watchdog.remaining_s = 0.0f;
                state_.watchdog.message = msg;
                state_.log.error("vtx", msg);
            }
            force_poll_.store(true);
            if (cb) cb(false, msg);
            return;
        }
        {
            std::lock_guard<std::mutex> slk(sync_mu_);
            watchdog_saw_uncommitted_ = true;
            watchdog_start_ = std::chrono::steady_clock::now();
        }
        watchdog_active_.store(true);
        state_.log.info("vtx", "Config accepted (HTTP 200); health gate started");
        force_poll_.store(true);
        if (cb) cb(true, "RF settings accepted by Air Unit; verifying link (~3 s)...");
    });
}

bool VtxClient::set_bench_rf(bool enable, bool lipo_confirmed, std::string& err_out,
                             bool bench_high_power)
{
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }
    nlohmann::json body = {
        {"enable", enable},
        {"lipo_confirmed", lipo_confirmed},
        {"bench_high_power", enable && lipo_confirmed && bench_high_power}
    };
    const auto r = http_post(host, port, "/api/v1/bench_rf", "application/json", body.dump(), 2500);
    if (!r.ok || r.status_code != 200) {
        err_out = r.ok ? ("HTTP " + std::to_string(r.status_code) + ": " + r.body) : r.error;
        return false;
    }
    force_poll_.store(true);
    return true;
}

bool VtxClient::prepare_flash(std::string& mtd_json_out, std::string& err_out)
{
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }
    const auto r = http_post(host, port, "/api/v1/prepare_flash", "application/json", "{}", 3000);
    if (!r.ok || r.status_code != 200) {
        err_out = r.ok ? ("HTTP " + std::to_string(r.status_code) + ": " + r.body) : r.error;
        return false;
    }
    mtd_json_out = r.body;
    force_poll_.store(true);
    return true;
}

bool VtxClient::clear_safe_mode(std::string& err_out)
{
    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }
    const auto r = http_post(host, port, "/api/v1/safe_mode/clear", "application/json", "{}", 2500);
    if (!r.ok || r.status_code != 200) {
        err_out = r.ok ? ("HTTP " + std::to_string(r.status_code) + ": " + r.body) : r.error;
        return false;
    }
    force_poll_.store(true);
    return true;
}

bool VtxClient::apply_unified_preset(const UnifiedPreset& preset,
                                     uint8_t channel,
                                     uint8_t flight_tx_power,
                                     bool osd_enabled,
                                     std::string& err_out,
                                     bool override_preset_txp)
{
    bool vtx_connected = false;
    uint32_t cur_rev = 0;
    std::vector<std::string> supported;
    std::string running_fw;
    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        vtx_connected = state_.vtx.connected;
        cur_rev = state_.vtx.config_revision;
        supported = state_.vtx.supported_presets;
        running_fw = state_.vtx.fw_commit;
    }

    if (!vtx_connected) {
        state_.rx_channel.store(channel);
        state_.rx_bw_mhz.store(preset.bw_mhz);
        state_.osd_enabled.store(osd_enabled);
        state_.active_preset_idx.store(unified_preset_index(preset.id));
        err_out = "Ground RX synced to " + preset.label + " (VTX offline)";
        return true;
    }

    if (!preset_supported_by_vtx(preset.id, supported)) {
        err_out = "Preset '" + preset.id + "' is not supported by running Air Unit firmware" +
                  (running_fw.empty() ? std::string() : (" " + running_fw)) +
                  ". Flash newer firmware from the Flash view first.";
        state_.log.error("vtx", err_out);
        state_.push_toast(err_out, ToastSeverity::Err, 6.0f);
        return false;
    }

    if (apply_in_flight_.exchange(true)) {
        err_out = "An apply is already in progress";
        return false;
    }

    std::string host;
    uint16_t port = 8080;
    {
        std::lock_guard<std::mutex> lk(cmd_mu_);
        host = host_;
        port = port_;
    }

    {
        std::lock_guard<std::mutex> slk(sync_mu_);
        apply_base_rev_ = cur_rev + 1u;
        apply_target_label_ = preset.label;
        apply_saw_rebooting_ = false;
        watchdog_saw_uncommitted_ = true;
        watchdog_start_ = std::chrono::steady_clock::now();
    }
    watchdog_active_.store(true);
    {
        std::lock_guard<std::mutex> lk(state_.vtx_mu);
        state_.watchdog.phase = WatchdogGuardPhase::Applying;
        state_.watchdog.remaining_s = 3.0f;
        state_.watchdog.message = "Applying\xE2\x80\xA6 " + preset.label;
    }

    const bool is_custom = (preset.id == "custom");
    const uint8_t effective_tx_power = (override_preset_txp || preset.txp == 0 || is_custom)
        ? flight_tx_power : preset.txp;
    nlohmann::json body = {
        {"preset", preset.id},
        {"rf", {
            {"channel", channel},
            {"flight_tx_power", clamp_flight_tx_power(effective_tx_power, preset.stbc)},
            {"osd_enabled", osd_enabled}
        }}
    };
    if (!is_custom) {
        body["encoder"] = {
            {"min_qp", preset.min_qp},
            {"max_qp", preset.max_qp},
            {"noise_level", preset.noise_level}
        };
    }
    const std::string payload = body.dump();

    spawn_async_task([this, host, port, payload]() {
        const auto r = http_post(host, port, "/api/v1/apply", "application/json", payload, 3500);
        if (shutdown_.load()) return;
        if (!r.ok || r.status_code != 200) {
            std::string err = r.ok ? ("Apply rejected (" + std::to_string(r.status_code) + ")")
                                   : ("Apply request failed: " + r.error);
            if (r.ok && !r.body.empty()) {
                try {
                    auto j = nlohmann::json::parse(r.body);
                    if (j.contains("error") && j["error"].is_string()) {
                        err = j["error"].get<std::string>();
                    }
                } catch (...) {}
            }
            apply_in_flight_.store(false);
            watchdog_active_.store(false);
            force_poll_.store(true);
            std::string active_label;
            {
                std::lock_guard<std::mutex> lk(state_.vtx_mu);
                state_.vtx.resync_seq++;
                active_label = preset_display_name(state_.vtx.active_preset);
                state_.watchdog.phase = WatchdogGuardPhase::FailedOrRolledBack;
                state_.watchdog.remaining_s = 0.0f;
                state_.watchdog.message = err + " — synced to " + active_label;
            }
            state_.push_toast(err + " — syncing UI to live Air Unit state...", ToastSeverity::Err, 6.0f);
            state_.log.error("vtx", err);
            return;
        }
        try {
            auto j = nlohmann::json::parse(r.body);
            const uint32_t new_rev = j.value("config_revision", uint32_t{0});
            const std::string st = j.value("apply_state", "RESTARTING_ENCODER");
            const bool req_rb = j.value("requires_reboot", false);
            {
                std::lock_guard<std::mutex> slk(sync_mu_);
                if (new_rev > 0) apply_base_rev_ = new_rev;
                if (req_rb || st == "REBOOTING") apply_saw_rebooting_ = true;
            }
            std::lock_guard<std::mutex> lk(state_.vtx_mu);
            if (req_rb || st == "REBOOTING") {
                state_.watchdog.phase = WatchdogGuardPhase::Rebooting;
                state_.watchdog.message = "Air Unit rebooting (~20s) — waiting to reconnect...";
            } else if (st == "RESTARTING_ENCODER") {
                state_.watchdog.phase = WatchdogGuardPhase::RestartingEncoder;
                state_.watchdog.message = "Verifying link (~3 s)\xE2\x80\xA6";
            }
        } catch (...) {}
        force_poll_.store(true);
    });
    return true;
}

} // namespace falcon
