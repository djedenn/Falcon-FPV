#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/widgets.hpp"
#include "util/falcon_cfg.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace falcon::ui {

namespace {

constexpr uint8_t kPowerSteps[] = {10, 25, 35, 40, 45};
const char* const kPowerLabels[] = {"10", "25", "35", "40", "45"};
constexpr int kPowerCount = 5;

ImVec2 MeasureTxt(ImFont* f, const char* s)
{
    if (!f) return ImGui::CalcTextSize(s ? s : "");
    return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.0f, s ? s : "");
}

void DrawTxt(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 col, const char* s, float alpha = 1.0f)
{
    if (!s || !*s) return;
    if (f) dl->AddText(f, f->FontSize, pos, Col(col, alpha), s);
    else dl->AddText(pos, Col(col, alpha), s);
}

int NearestPowerIndex(uint8_t pwr)
{
    int best = 1;
    int best_d = 999;
    for (int i = 0; i < kPowerCount; ++i) {
        const int d = std::abs(static_cast<int>(pwr) - static_cast<int>(kPowerSteps[i]));
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

} // namespace

void UiShell::render_view_air_unit()
{
    VtxStatusState vtx;
    WatchdogGuardState wd;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
        wd = svc_.state.watchdog;
    }

    const auto& presets = unified_presets();
    const std::string& vtx_preset_id = vtx.active_preset.empty() ? vtx.preset : vtx.active_preset;
    int base_preset = std::clamp(svc_.state.active_preset_idx.load(), 0, static_cast<int>(presets.size()));
    int base_channel = svc_.state.rx_channel.load();
    int base_pwr = 1;
    bool base_osd = svc_.state.osd_enabled.load();
    if (vtx.connected) {
        base_channel = static_cast<int>(vtx.rf_config.channel);
        base_osd = vtx.osd_enabled;
        base_preset = unified_preset_index(vtx_preset_id);
        base_pwr = NearestPowerIndex(vtx.rf_config.flight_tx_power);
    }

    const bool pre_dirty = air_synced_ && ((air_draft_preset_ != base_preset) ||
                                          (air_draft_channel_ != base_channel) ||
                                          (air_draft_pwr_ != base_pwr) ||
                                          (air_draft_osd_ != base_osd));
    const bool force_resync = (vtx.connected && vtx.resync_seq != air_seen_resync_seq_);
    const bool silent_rev_sync = (vtx.connected && !pre_dirty && vtx.config_revision != air_synced_rev_);
    if (vtx.connected && (!air_synced_ || force_resync || silent_rev_sync)) {
        air_draft_channel_ = base_channel;
        air_draft_osd_ = base_osd;
        air_draft_preset_ = base_preset;
        air_draft_pwr_ = base_pwr;
        air_synced_ = true;
        air_synced_rev_ = vtx.config_revision;
        air_seen_resync_seq_ = vtx.resync_seq;
    } else if (!vtx.connected) {
        air_synced_ = false;
    }
    if (air_draft_preset_ < 0 || air_draft_preset_ > static_cast<int>(presets.size())) air_draft_preset_ = 0;

    const bool dirty = (air_draft_preset_ != base_preset) ||
                       (air_draft_channel_ != base_channel) ||
                       (air_draft_pwr_ != base_pwr) ||
                       (air_draft_osd_ != base_osd);
    const bool is_custom_draft = (air_draft_preset_ == custom_preset_index());
    const UnifiedPreset custom_placeholder{
        "custom", "Custom", "Custom RF & encoder profile",
        vtx.waybeam.size, vtx.waybeam.size, vtx.waybeam.fps, vtx.waybeam.bitrate,
        vtx.waybeam.slice_count, vtx.waybeam.resilience, vtx.waybeam.roi_enabled,
        vtx.waybeam.roi_qp, vtx.waybeam.gop_size, vtx.rf_config.bw_mhz,
        vtx.rf_config.mcs, vtx.rf_config.ldpc, vtx.rf_config.stbc,
        vtx.rf_config.fec_k, vtx.rf_config.fec_n, vtx.waybeam.qp_delta, 0, 0, 0, 0
    };
    const UnifiedPreset& chosen_preset = is_custom_draft
        ? custom_placeholder
        : presets[static_cast<size_t>(std::clamp(air_draft_preset_, 0, static_cast<int>(presets.size()) - 1))];
    const bool chosen_supported = is_custom_draft || !vtx.connected ||
        preset_supported_by_vtx(chosen_preset.id, vtx.supported_presets);
    const bool apply_busy = svc_.vtx.is_apply_in_flight();
    const bool wd_active = apply_busy ||
                           (wd.phase == WatchdogGuardPhase::Applying) ||
                           (wd.phase == WatchdogGuardPhase::RestartingEncoder) ||
                           (wd.phase == WatchdogGuardPhase::Rebooting) ||
                           (wd.phase == WatchdogGuardPhase::TestingCountdown);

    const float bar_h = 76.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##air_root", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                      ImGuiWindowFlags_NoScrollWithMouse);
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float scroll_h = std::max(120.0f, avail_h - bar_h);
    ImGui::BeginChild("##air_scroll", ImVec2(0.0f, scroll_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);
    if (reset_air_scroll_) {
        ImGui::SetScrollY(0.0f);
        reset_air_scroll_ = false;
    }
    const PageLayout pg = BeginPage("##air_page");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* df = UiFontDisplay();
    ImFont* hf = UiFontHeading();
    ImFont* bf = UiFontBody();
    ImFont* cf = UiFontCaption();
    ImFont* mf = UiFontMono();

    ImGui::SetCursorPosX(pg.x);
    const ImVec2 hp = ImGui::GetCursorScreenPos();
    const ImVec2 ts = MeasureTxt(df, "Air Unit");
    DrawTxt(dl, df, hp, tokens::Text, "Air Unit");

    const char* st_lbl = "Not connected";
    ImVec4 st_col = tokens::TextMuted;
    bool st_pulse = false;
    if (vtx.connected) {
        st_pulse = true;
        if (vtx.rf_state == "SAFE_MODE") { st_lbl = "Safe Mode"; st_col = tokens::Err; }
        else if (vtx.rf_state == "USB_SAFE_OFF") { st_lbl = "USB Safe Mode"; st_col = tokens::Warn; }
        else if (vtx.rf_state == "USB_BENCH_ON") { st_lbl = "Bench RF Enabled"; st_col = tokens::Warn; }
        else { st_lbl = vtx.rf_state.empty() ? "Connected" : vtx.rf_state.c_str(); st_col = tokens::Ok; }
    }
    const float pill_h = 28.0f;
    const ImVec2 sts = MeasureTxt(bf, st_lbl);
    const float pill_w = 28.0f + 12.0f + sts.x;
    const ImVec2 pp0(hp.x + pg.width - pill_w, hp.y + (ts.y - pill_h) * 0.5f);
    const ImVec2 pp1(pp0.x + pill_w, pp0.y + pill_h);
    dl->AddRectFilled(pp0, pp1, Col(ImVec4(st_col.x, st_col.y, st_col.z, 0.12f)), pill_h * 0.5f);
    dl->AddRect(pp0, pp1, Col(ImVec4(st_col.x, st_col.y, st_col.z, 0.40f)), pill_h * 0.5f, 0, 1.0f);
    dl->AddCircleFilled(ImVec2(pp0.x + 14.0f + 3.5f, pp0.y + pill_h * 0.5f), 3.5f,
                        Col(st_col, st_pulse ? PulseAlpha() : 1.0f));
    DrawTxt(dl, bf, ImVec2(pp0.x + 14.0f + 12.0f, pp0.y + (pill_h - sts.y) * 0.5f), tokens::Text, st_lbl);

    ImGui::SetCursorPosX(pg.x);
    ImGui::Dummy(ImVec2(pg.width, std::max(ts.y, pill_h)));
    ImGui::SetCursorPosX(pg.x);
    {
        const std::string sub = "Presets, channel, power and OSD  |  Running FW: " + format_running_fw(vtx);
        const std::string sub_fit = FitTextEllipsis(sub.c_str(), pg.width, cf);
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        const ImVec2 ss = MeasureTxt(cf, sub_fit.c_str());
        DrawTxt(dl, cf, sp, vtx.connected ? tokens::TextMuted : tokens::Warn, sub_fit.c_str());
        ImGui::Dummy(ImVec2(pg.width, ss.y));
    }
    ImGui::Dummy(ImVec2(0.0f, tokens::S16));

    auto draw_banner = [&](const char* title, const char* desc, Icon icon, ImVec4 accent,
                           const char* btn_label, const char* btn_id, bool show_btn, bool primary) -> bool {
        ImGui::SetCursorPosX(pg.x);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + pg.width, p0.y + 96.0f);
        const bool muted = (accent.x == tokens::TextMuted.x && accent.y == tokens::TextMuted.y);
        const ImVec4 bg = muted ? tokens::Card : ImVec4(accent.x, accent.y, accent.z, 0.08f);
        const ImVec4 bd = muted ? tokens::Border : ImVec4(accent.x, accent.y, accent.z, 0.34f);
        dl->AddRectFilled(p0, p1, Col(bg), tokens::RadiusCard);
        dl->AddRect(p0, p1, Col(bd), tokens::RadiusCard, 0, 1.0f);

        const ImVec2 ir0(p0.x + 24.0f, p0.y + 28.0f);
        const ImVec2 ir1(ir0.x + 40.0f, ir0.y + 40.0f);
        dl->AddRectFilled(ir0, ir1, Col(tokens::Input), tokens::RadiusInput);
        dl->AddRect(ir0, ir1, Col(bd), tokens::RadiusInput, 0, 1.0f);
        DrawIcon(dl, icon, ImVec2(ir0.x + 20.0f, ir0.y + 20.0f), 20.0f, Col(accent), 1.8f);

        const float btn_w = show_btn ? ButtonWidth(btn_label, false) : 0.0f;
        const float bx = p0.x + 80.0f;
        const float max_text_w = std::max(60.0f, pg.width - 104.0f - (show_btn ? btn_w + 18.0f : 0.0f));
        const ImVec2 t_sz = MeasureTxt(hf, title);
        DrawTxt(dl, hf, ImVec2(bx, p0.y + 20.0f), tokens::Text, FitTextEllipsis(title, max_text_w, hf).c_str());
        DrawTxt(dl, cf, ImVec2(bx, p0.y + 20.0f + t_sz.y + 7.0f), tokens::TextMuted,
                FitTextEllipsis(desc, max_text_w, cf).c_str());

        bool clicked = false;
        if (show_btn) {
            const ImVec2 bpos(p1.x - 24.0f - btn_w, p0.y + (96.0f - 36.0f) * 0.5f);
            clicked = DrawButtonAt(btn_id, btn_label, bpos, ImVec2(btn_w, 36.0f),
                                   primary ? ButtonVariant::Primary : ButtonVariant::Secondary, true);
            if (clicked) {
                ImGui::SetCursorScreenPos(p0);
                ImGui::Dummy(ImVec2(pg.width, 96.0f));
            }
        }
        if (!clicked) {
            ImGui::SetCursorScreenPos(p0);
            ImGui::Dummy(ImVec2(pg.width, 96.0f));
        }
        return clicked;
    };

    if (!vtx.connected) {
        static ApipaUsbNic s_apipa{};
        static auto s_apipa_checked = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        const auto now = std::chrono::steady_clock::now();
        if (now - s_apipa_checked >= std::chrono::seconds(3)) {
            s_apipa_checked = now;
            s_apipa = detect_apipa_usb_nic();
        }
        if (s_apipa.found) {
            const std::string desc = "USB-C Ethernet has link-local IP (" + s_apipa.ip +
                                     ") on " + s_apipa.alias + ".";
            if (draw_banner("USB-C Ethernet needs 192.168.1.2", desc.c_str(),
                            Icon::Warn, tokens::Warn, "Fix USB IP (192.168.1.2)",
                            "air_fix_apipa", true, true)) {
                const std::string alias = s_apipa.alias;
                if (fix_apipa_usb_nic_elevated(alias)) {
                    svc_.state.push_toast("Applying 192.168.1.2 to " + alias + "...", ToastSeverity::Info);
                    s_apipa_checked = std::chrono::steady_clock::now() - std::chrono::seconds(2);
                    svc_.vtx.poll_now();
                } else {
                    svc_.state.push_toast("Run scripts/fix_usb_ethernet.ps1 as Administrator", ToastSeverity::Warn);
                }
            }
        } else if (draw_banner(vtx.ever_connected ? "Air Unit disconnected — reconnecting..."
                                                  : "Air Unit not connected",
                               vtx.ever_connected
                                   ? "Waiting for the Air Unit to return; firmware and settings resync automatically."
                                   : "Plug the Mario AIO in over USB-C or set the IP in the top bar.",
                               Icon::Usb, vtx.ever_connected ? tokens::Warn : tokens::TextMuted,
                               "Retry Connection", "air_retry", true, false)) {
            svc_.vtx.poll_now();
        }
        if (vtx.disconnect_count >= 2) {
            ImGui::SetCursorPosX(pg.x);
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(tokens::Warn,
                               "Repeated USB-only drops: connect a LiPo battery and cooling fan; PC USB ports "
                               "can brown out during RF or flashing.");
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, tokens::S8));
        }
    } else if (vtx.rf_state == "SAFE_MODE") {
        const std::string desc = vtx.safe_mode_fault.empty()
            ? "3-strike protection triggered. RF and encoder are stopped." : vtx.safe_mode_fault;
        if (draw_banner("Safe Mode Active - RF & Encoder Stopped", desc.c_str(),
                        Icon::Warn, tokens::Err, "Exit Safe Mode", "air_exit_safe", true, false)) {
            std::thread([&vtx_cli = svc_.vtx, &st = svc_.state]() {
                std::string err;
                if (!vtx_cli.clear_safe_mode(err)) {
                    if (!err.empty()) st.push_toast(err, ToastSeverity::Err);
                } else {
                    st.push_toast("Safe Mode cleared", ToastSeverity::Ok);
                }
            }).detach();
        }
    } else if (vtx.rf_state == "USB_SAFE_OFF") {
        if (draw_banner("USB Safe Mode",
                        "RF is disabled on USB power. Connect a LiPo to enable bench RF.",
                        Icon::Warn, tokens::Warn, "Enable Bench RF...", "air_enable_bench", true, false)) {
            lipo_modal_.open_requested = true;
            lipo_check_ = false;
            lipo_high_power_check_ = false;
        }
    } else if (vtx.rf_state == "USB_BENCH_ON") {
        char desc[256];
        if (vtx.thermal_tx_clamped) {
            std::snprintf(desc, sizeof(desc),
                          "Thermal clamp active (>=75 C): TX clamped to <=12 (active txp=%u). Cool VTX with fan.",
                          vtx.active_tx_power);
        } else if (vtx.bench_high_power) {
            std::snprintf(desc, sizeof(desc),
                          "High-Power Bench active (txp=%u, 75 C thermal clamp armed). Resets to OFF on reboot.",
                          vtx.active_tx_power);
        } else if (vtx.lipo_vbat_mv > 6000u) {
            std::snprintf(desc, sizeof(desc),
                          "Volatile bench TX active (txp=%u, MSP VBAT %.2fV detected). Resets to OFF on reboot.",
                          vtx.active_tx_power, static_cast<float>(vtx.lipo_vbat_mv) / 1000.0f);
        } else {
            std::snprintf(desc, sizeof(desc),
                          "Volatile bench TX active (txp=%u, clamped <=12). Resets to OFF on reboot.",
                          vtx.active_tx_power);
        }
        const char* btitle = vtx.thermal_tx_clamped ? "Bench RF Thermally Clamped"
                           : (vtx.bench_high_power ? "High-Power Bench RF Enabled" : "Bench RF Enabled");
        const ImVec4 bcol = vtx.thermal_tx_clamped ? tokens::Warn : tokens::Ok;
        const Icon bico = vtx.thermal_tx_clamped ? Icon::Warn : Icon::Check;
        if (draw_banner(btitle, desc, bico, bcol,
                        "Disable Bench RF", "air_disable_bench", true, false)) {
            std::thread([&vtx_cli = svc_.vtx, &st = svc_.state]() {
                std::string err;
                if (!vtx_cli.set_bench_rf(false, false, err, false)) {
                    if (!err.empty()) st.push_toast(err, ToastSeverity::Err);
                } else {
                    st.push_toast("Bench RF disabled", ToastSeverity::Info);
                }
            }).detach();
        }
    } else {
        char desc[192];
        std::snprintf(desc, sizeof(desc), "Active TX power %u  |  Channel %u  |  %u MHz",
                      vtx.active_tx_power, vtx.rf_config.channel, vtx.rf_config.bw_mhz);
        draw_banner("Air Unit Online", desc, Icon::Check, tokens::Ok, "", "", false, false);
    }

    ImGui::SetCursorPosX(pg.x);
    ImGui::Dummy(ImVec2(0.0f, tokens::S20));

    ImGui::SetCursorPosX(pg.x);
    SectionHeader("Flight Profiles");
    ImGui::Dummy(ImVec2(0.0f, tokens::S12));

    ImGui::SetCursorPosX(pg.x);
    const ImVec2 g0 = ImGui::GetCursorScreenPos();
    const int cols = (pg.width >= 900.0f) ? 5 : ((pg.width >= 760.0f) ? 3 : 2);
    const int rows = (static_cast<int>(presets.size()) + cols - 1) / cols;
    const float cgap = tokens::S16;
    const float pw = (pg.width - cgap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const bool is_imx415 = vtx.sensor_name.find("415") != std::string::npos;
    std::vector<PresetCardSpec> specs;
    specs.reserve(presets.size());
    float ph = 0.0f;
    for (size_t i = 0; i < presets.size(); ++i) {
        const auto& p = presets[i];
        PresetCardSpec spec;
        spec.title = p.label;
        if (i == 0) spec.tag = "Default";
        else if (p.id == "g3_sdr") spec.tag = "G3 10 MHz";
        else if (p.id == "g3_sdr_1080") spec.tag = "G3 1080p60";
        else if (p.id == "g3_sdr_1080p100") spec.tag = "G3 1080p100 MCS3";
        else if (p.id == "g3_sdr_1080p100_hq") spec.tag = "G3 1080p100 MCS4";
        else if (p.id == "g3_sdr_1080p90") spec.tag = "G3 1080p90 fallback";
        else if (p.id == "g3_sdr_race") spec.tag = "G3 720p100";
        else if (p.id == "g3_sdr_lr") spec.tag = "G3 MCS1 LR";
        else if (p.bw_mhz == 10) spec.tag = "10 MHz";
        if (vtx.connected && !preset_supported_by_vtx(p.id, vtx.supported_presets)) {
            spec.tag = "Needs newer FW";
        }
        spec.subtitle = p.subtitle;
        const std::string& disp_size = (is_imx415 && !p.imx415_size.empty()) ? p.imx415_size : p.size;
        char l1[80], l2[80], l3[96];
        std::snprintf(l1, sizeof(l1), "%s  @  %d fps", disp_size.c_str(), p.fps);
        std::snprintf(l2, sizeof(l2), "%.1f Mbps  /  %d slices", p.bitrate_kbps / 1000.0f, p.slice_count);
        std::snprintf(l3, sizeof(l3), "%u MHz  /  MCS %u  /  FEC %u/%u",
                      p.bw_mhz, p.mcs, p.fec_k, p.fec_n);
        spec.spec_line1 = l1;
        spec.spec_line2 = l2;
        spec.spec_line3 = l3;
        ph = std::max(ph, PresetCardHeight(spec));
        specs.push_back(std::move(spec));
    }
    for (size_t i = 0; i < specs.size(); ++i) {
        const int c = static_cast<int>(i) % cols;
        const int r = static_cast<int>(i) / cols;
        ImGui::SetCursorScreenPos(ImVec2(g0.x + static_cast<float>(c) * (pw + cgap),
                                         g0.y + static_cast<float>(r) * (ph + cgap)));
        char cid[32];
        std::snprintf(cid, sizeof(cid), "air_preset_%zu", i);
        if (PresetCard(cid, specs[i], !is_custom_draft && static_cast<int>(i) == air_draft_preset_, ImVec2(pw, ph))) {
            air_draft_preset_ = static_cast<int>(i);
        }
    }
    if (is_custom_draft) {
        ImGui::SetCursorScreenPos(ImVec2(g0.x, g0.y + static_cast<float>(rows) * (ph + cgap) - cgap + tokens::S8));
        if (cf) ImGui::PushFont(cf);
        ImGui::TextColored(tokens::Warn, "Custom profile active (configured in Advanced). Selecting a card switches back to a preset.");
        if (cf) ImGui::PopFont();
    }
    ImGui::SetCursorScreenPos(ImVec2(g0.x, g0.y + static_cast<float>(rows) * (ph + cgap) - cgap + tokens::S16));

    BeginCard("air_essentials", ImVec2(pg.width, 0.0f), tokens::S20, false);
    {
        SectionHeader("Essential Controls");
        ImGui::Dummy(ImVec2(0.0f, 14.0f));

        const float cw = ImGui::GetContentRegionAvail().x;
        const bool stacked = cw < 600.0f;
        const float label_w = stacked ? cw : 320.0f;
        const float ctrl_w = stacked ? cw : std::max(160.0f, cw - label_w);
        const float ctrl_x_off = stacked ? 0.0f : label_w;
        const float ctrl_y_off = stacked ? 46.0f : 0.0f;
        const float row_h = stacked ? 90.0f : 40.0f;
        const float row_gap = stacked ? 10.0f : 14.0f;

        auto draw_row_labels = [&](ImVec2 r, const char* title, const char* desc) {
            DrawTxt(ImGui::GetWindowDrawList(), bf, ImVec2(r.x, r.y + 2.0f), tokens::Text, title);
            DrawTxt(ImGui::GetWindowDrawList(), cf, ImVec2(r.x, r.y + 25.0f), tokens::TextMuted,
                    FitTextEllipsis(desc, label_w - 16.0f, cf).c_str());
        };
        auto finish_row = [&](ImVec2 r, int index) {
            ImGui::SetCursorScreenPos(ImVec2(r.x, r.y + row_h));
            ImGui::Dummy(ImVec2(cw, index < 2 ? row_gap : 0.0f));
        };

        {
            const ImVec2 r = ImGui::GetCursorScreenPos();
            draw_row_labels(r, "5 GHz Channel", "Pick a clean 5 GHz channel");
            ImGui::SetCursorScreenPos(ImVec2(r.x + ctrl_x_off, r.y + ctrl_y_off));
            const float pick_w = std::min(340.0f, ctrl_w);
            ChannelPicker("air_channel", &air_draft_channel_, pick_w, 40.0f);
            finish_row(r, 0);
        }
        {
            const ImVec2 r = ImGui::GetCursorScreenPos();
            draw_row_labels(r, "Flight Power", "10 / 25 / 35 / 40 / 45 on LiPo");
            ImGui::SetCursorScreenPos(ImVec2(r.x + ctrl_x_off, r.y + ctrl_y_off + 1.0f));
            const float seg_w = std::min(420.0f, ctrl_w);
            const int sel = SegmentedControl("air_power", kPowerLabels, kPowerCount, air_draft_pwr_, seg_w, 38.0f);
            if (sel != air_draft_pwr_) air_draft_pwr_ = sel;
            finish_row(r, 1);
        }
        {
            const ImVec2 r = ImGui::GetCursorScreenPos();
            draw_row_labels(r, "Passive OSD", "Overlay telemetry on video");
            const ImVec2 sw_pos(r.x + ctrl_x_off, r.y + ctrl_y_off + 7.0f);
            ImGui::SetCursorScreenPos(sw_pos);
            bool osd = air_draft_osd_;
            if (ToggleSwitch("air_osd", &osd)) air_draft_osd_ = osd;
            const char* osd_lbl = air_draft_osd_ ? "Enabled" : "Disabled";
            DrawTxt(ImGui::GetWindowDrawList(), bf, ImVec2(sw_pos.x + 56.0f, sw_pos.y + 3.0f),
                    air_draft_osd_ ? tokens::Text : tokens::TextMuted, osd_lbl);
            finish_row(r, 2);
        }
    }
    EndCard();
    ImGui::SetCursorPosX(pg.x);
    ImGui::Dummy(ImVec2(0.0f, tokens::S24));
    EndPage();
    ImGui::EndChild();

    ImGui::SetCursorPos(ImVec2(0.0f, scroll_h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, tokens::Rail);
    ImGui::BeginChild("##air_bar", ImVec2(0.0f, bar_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* bdl = ImGui::GetWindowDrawList();
    const ImVec2 bp = ImGui::GetWindowPos();
    const float bw = ImGui::GetWindowWidth();
    bdl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bar_h), Col(tokens::Rail));
    bdl->AddLine(ImVec2(bp.x, bp.y + 0.5f), ImVec2(bp.x + bw, bp.y + 0.5f), Col(tokens::Border), 1.0f);

    const float content_w = std::min(1040.0f, std::max(120.0f, bw - 64.0f));
    const float bx = bp.x + (bw - content_w) * 0.5f;
    const float right_edge = bx + content_w;
    const float mid_y = bp.y + bar_h * 0.5f;

    if (wd_active) {
        const bool is_reboot = (wd.phase == WatchdogGuardPhase::Rebooting);
        const float bar_w = std::min(340.0f, content_w * 0.42f);
        const float count_w = 64.0f;
        const float total_w = bar_w + 12.0f + count_w;
        const float start_x = right_edge - total_w;
        const char* hdr_lbl = is_reboot ? "AIR UNIT REBOOTING" :
                              (wd.phase == WatchdogGuardPhase::RestartingEncoder ? "HOT-APPLYING PROFILE" :
                               (wd.phase == WatchdogGuardPhase::Applying ? "APPLYING CONFIGURATION" : "VERIFYING HEALTH"));
        DrawTxt(bdl, cf, ImVec2(bx, bp.y + 16.0f), tokens::TextMuted, hdr_lbl);
        const std::string msg = FitTextEllipsis(
            wd.message.empty() ? "Testing new link configuration..." : wd.message.c_str(),
            std::max(60.0f, content_w - total_w - 24.0f), bf);
        DrawTxt(bdl, bf, ImVec2(bx, bp.y + 34.0f), tokens::Text, msg.c_str());

        const float denom = (wd.remaining_s > 4.0f) ? 15.0f : 3.0f;
        float frac = std::clamp(1.0f - wd.remaining_s / denom, 0.0f, 1.0f);
        if (wd.phase == WatchdogGuardPhase::Applying) frac = 0.25f;
        else if (wd.phase == WatchdogGuardPhase::RestartingEncoder) frac = 0.55f;
        else if (is_reboot) {
            frac = 0.25f + 0.55f * (0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.0f));
        }
        const ImVec2 t0(start_x, mid_y - 5.0f);
        const ImVec2 t1(start_x + bar_w, mid_y + 5.0f);
        bdl->AddRectFilled(t0, t1, Col(tokens::Input), 5.0f);
        bdl->AddRect(t0, t1, Col(tokens::Border), 5.0f, 0, 1.0f);
        if (frac > 0.005f) {
            bdl->AddRectFilled(t0, ImVec2(t0.x + bar_w * frac, t1.y),
                               Col(is_reboot ? tokens::Accent : tokens::Warn), 5.0f);
        }
        char sec[24];
        if (wd.phase == WatchdogGuardPhase::RestartingEncoder || wd.phase == WatchdogGuardPhase::Applying) {
            std::snprintf(sec, sizeof(sec), "~3s");
        } else if (is_reboot) {
            std::snprintf(sec, sizeof(sec), "~20s");
        } else {
            std::snprintf(sec, sizeof(sec), "~%.0fs", std::max(1.0f, wd.remaining_s));
        }
        ImFont* mf_big = UiFontMonoLarge();
        const ImVec2 ss = MeasureTxt(mf_big, sec);
        DrawTxt(bdl, mf_big, ImVec2(start_x + bar_w + 12.0f, mid_y - ss.y * 0.5f), tokens::Text, sec);
    } else {
        const char* l1 = "Synced";
        const char* l2 = "Air Unit running active configuration";
        std::string unsupported_msg;
        ImVec4 l1_col = tokens::Ok;
        if (!vtx.connected) {
            l1 = "Air Unit offline";
            l2 = "Connect USB-C Ethernet to sync";
            l1_col = tokens::TextMuted;
        } else if (dirty) {
            if (!chosen_supported) {
                l1 = "Selected preset unavailable";
                unsupported_msg = "Running FW does not support '" + chosen_preset.id +
                                  "' — flash newer firmware from the Flash view";
                l2 = unsupported_msg.c_str();
                l1_col = tokens::Err;
            } else {
                l1 = "Unsaved changes";
                l2 = "Review and apply to the Air Unit (no reboot)";
                l1_col = tokens::Text;
            }
        } else if (wd.phase == WatchdogGuardPhase::Committed) {
            l1 = "Saved \xE2\x9C\x93";
            l2 = "Configuration confirmed healthy";
            l1_col = tokens::Ok;
        } else if (wd.phase == WatchdogGuardPhase::FailedOrRolledBack) {
            l1 = wd.message.empty() ? "Rolled back" : wd.message.c_str();
            l2 = "UI synced to Air Unit";
            l1_col = tokens::Err;
        } else if (!vtx.health_committed && vtx.verify_remaining_s > 0) {
            l1 = "Verifying";
            l2 = "Confirming encoder and link health";
            l1_col = tokens::Warn;
        }
        DrawTxt(bdl, bf, ImVec2(bx, bp.y + 18.0f), l1_col,
                FitTextEllipsis(l1, content_w * 0.55f, bf).c_str());
        DrawTxt(bdl, cf, ImVec2(bx, bp.y + 38.0f), tokens::TextMuted,
                FitTextEllipsis(l2, content_w * 0.55f, cf).c_str());

        if (dirty) {
            const char* apply_lbl = "Apply to Air Unit";
            const char* discard_lbl = "Discard";
            const float apply_w = ButtonWidth(apply_lbl, true);
            const float discard_w = ButtonWidth(discard_lbl, false);
            const float by = bp.y + (bar_h - 38.0f) * 0.5f;
            const ImVec2 apply_pos(right_edge - apply_w, by);
            const ImVec2 discard_pos(apply_pos.x - 12.0f - discard_w, by);

            if (DrawButtonAt("air_discard", discard_lbl, discard_pos, ImVec2(discard_w, 38.0f),
                             ButtonVariant::Secondary, true)) {
                air_draft_preset_ = base_preset;
                air_draft_channel_ = base_channel;
                air_draft_pwr_ = base_pwr;
                air_draft_osd_ = base_osd;
                svc_.state.push_toast("Changes discarded", ToastSeverity::Info);
            }
            if (DrawButtonAt("air_apply", apply_lbl, apply_pos, ImVec2(apply_w, 38.0f),
                             ButtonVariant::Primary, !apply_busy && chosen_supported, Icon::Check)) {
                const auto& chosen = chosen_preset;
                const bool was_online = vtx.connected;
                const bool pwr_changed = (air_draft_pwr_ != base_pwr);
                const bool preset_changed = (air_draft_preset_ != base_preset);
                const uint8_t txp_to_send = (!pwr_changed && !preset_changed && vtx.connected)
                    ? vtx.rf_config.flight_tx_power
                    : kPowerSteps[std::clamp(air_draft_pwr_, 0, kPowerCount - 1)];
                const bool override_txp = pwr_changed || (!preset_changed && vtx.connected);
                std::string err;
                if (!svc_.vtx.apply_unified_preset(chosen, static_cast<uint8_t>(air_draft_channel_),
                                                   txp_to_send, air_draft_osd_, err, override_txp)) {
                    svc_.state.push_toast(err.empty() ? "Apply rejected" : err, ToastSeverity::Err);
                } else {
                    if (!was_online && svc_.radio_rx.is_running()) {
                        svc_.radio_rx.set_channel_bw(air_draft_channel_, chosen.bw_mhz);
                    }
                    if (!err.empty()) {
                        svc_.state.push_toast(err, ToastSeverity::Info);
                    }
                }
            }
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopStyleVar();

    (void)mf;
    (void)hf;
    (void)df;
}

} // namespace falcon::ui
