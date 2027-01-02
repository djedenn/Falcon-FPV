#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/widgets.hpp"
#include "util/falcon_cfg.hpp"
#include "vtx/vtx_client.hpp"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace falcon::ui {

namespace {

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

void DrawOsdOverlay(ImDrawList* dl, ImFont* mono_font, const ImVec2& r0, const ImVec2& r1,
                    const MspOsdState::Snapshot& osd)
{
    if (!osd.has_content) return;
    const float w = r1.x - r0.x;
    const float h = r1.y - r0.y;
    if (w < 200.0f || h < 120.0f) return;
    const float cell_w = w / static_cast<float>(MspOsdState::kCols);
    const float cell_h = h / static_cast<float>(MspOsdState::kRows);
    const float font_sz = std::clamp(cell_h * 0.78f, 12.0f, 24.0f);
    char ch_str[2] = {0, 0};
    for (int row = 0; row < MspOsdState::kRows; ++row) {
        for (int col = 0; col < MspOsdState::kCols; ++col) {
            const char c = osd.grid[static_cast<size_t>(row) * MspOsdState::kCols + static_cast<size_t>(col)];
            if (c == ' ' || c == '\0') continue;
            ch_str[0] = c;
            const ImVec2 pos(r0.x + col * cell_w, r0.y + row * cell_h);
            if (mono_font) {
                dl->AddText(mono_font, font_sz, ImVec2(pos.x + 1.5f, pos.y + 1.5f),
                            RawCol(ImVec4(0, 0, 0, 1), 0.82f), ch_str);
                dl->AddText(mono_font, font_sz, pos, RawCol(ImVec4(0.98f, 0.98f, 0.98f, 1), 0.96f), ch_str);
            } else {
                dl->AddText(ImVec2(pos.x + 1.5f, pos.y + 1.5f), IM_COL32(0, 0, 0, 210), ch_str);
                dl->AddText(pos, IM_COL32(245, 245, 245, 245), ch_str);
            }
        }
    }
}

std::string FormatClock(double seconds)
{
    const int s = std::max(0, static_cast<int>(seconds));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
    return buf;
}

bool PresetPicker(const char* id, int* selected, float width, float height,
                  int fallback_bw_mhz)
{
    const auto& presets = unified_presets();
    if (presets.empty()) return false;
    int sel = std::clamp(*selected, 0, static_cast<int>(presets.size()));
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImFont* body = UiFontBody();
    ImFont* mono = UiFontMono();
    const float pad_y = std::max(6.0f, (height - body->FontSize) * 0.5f - 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, pad_y));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, tokens::Input);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, tokens::CardHover);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, tokens::Input);
    ImGui::PushStyleColor(ImGuiCol_Border, tokens::Border);
    ImGui::SetNextItemWidth(width);
    const bool open = ImGui::BeginCombo("##live_preset_combo", "",
                                      ImGuiComboFlags_HeightLarge | ImGuiComboFlags_NoArrowButton);
    bool changed = false;
    if (open) {
        for (size_t i = 0; i < presets.size(); ++i) {
            char lbl[96];
            std::snprintf(lbl, sizeof(lbl), "%s   (%d MHz)##pv%zu",
                          presets[i].label.c_str(), static_cast<int>(presets[i].bw_mhz), i);
            if (ImGui::Selectable(lbl, static_cast<int>(i) == sel)) {
                *selected = static_cast<int>(i);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();

    const float h = ImGui::GetFrameHeight();
    const ImVec2 p1(p0.x + width, p0.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsMouseHoveringRect(p0, p1) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (hovered || open) {
        dl->AddRect(p0, p1, Col(open ? tokens::AccentBorder : tokens::BorderHover), tokens::RadiusInput, 0, 1.0f);
    }
    const float reserve = 36.0f;
    const bool is_custom = (sel >= static_cast<int>(presets.size()));
    const char* full_label = is_custom ? "Custom" : presets[static_cast<size_t>(sel)].label.c_str();
    const std::string lbl = FitTextEllipsis(full_label,
                                            std::max(24.0f, width - reserve - 12.0f - 50.0f), body);
    const ImVec2 ts = MeasureTxt(body, lbl.c_str());
    DrawTxt(dl, body, ImVec2(p0.x + 12.0f, p0.y + (h - ts.y) * 0.5f), tokens::Text, lbl.c_str());
    char bw[24];
    const int bw_mhz = is_custom ? fallback_bw_mhz
                                 : static_cast<int>(presets[static_cast<size_t>(sel)].bw_mhz);
    std::snprintf(bw, sizeof(bw), "%d MHz", bw_mhz);
    const ImVec2 bs = MeasureTxt(mono, bw);
    const float divider_x = p1.x - reserve;
    dl->AddLine(ImVec2(divider_x, p0.y + 8.0f), ImVec2(divider_x, p1.y - 8.0f), Col(tokens::Border), 1.0f);
    DrawTxt(dl, mono, ImVec2(divider_x - 12.0f - bs.x, p0.y + (h - bs.y) * 0.5f), tokens::TextMuted, bw);
    DrawIcon(dl, Icon::ChevronDown, ImVec2(divider_x + reserve * 0.5f, p0.y + h * 0.5f), 14.0f, Col(tokens::TextMuted), 1.6f);
    ImGui::PopID();
    return changed;
}

} // namespace

void UiShell::render_view_live_monitor()
{
    RxHudMetrics hud{};
    AirTelemetrySnapshot telem{};
    {
        std::lock_guard<std::mutex> lk(svc_.state.metrics_mu);
        hud = svc_.state.hud;
        telem = svc_.state.air_telem;
    }
    VtxStatusState vtx;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
    }
    std::string dvr_path;
    uint64_t dvr_bytes = 0;
    double dvr_seconds = 0.0;
    {
        std::lock_guard<std::mutex> lk(svc_.state.dvr_mu);
        dvr_path = svc_.state.dvr_path;
        dvr_bytes = svc_.state.dvr_bytes;
        dvr_seconds = svc_.state.dvr_seconds;
    }
    const bool rec = svc_.dvr.is_recording();
    const bool rx_running = svc_.state.rx_running.load();
    const bool sim = svc_.state.sim_mode.load();
    const bool osd_on = svc_.state.osd_enabled.load();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##live_canvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 sz = ImGui::GetWindowSize();
    const ImVec2 sz_max(origin.x + sz.x, origin.y + sz.y);
    dl->AddRectFilled(origin, sz_max, Col(ImVec4(0.016f, 0.016f, 0.020f, 1.0f)));

    ImVec2 draw_p0 = origin;
    ImVec2 draw_p1 = sz_max;
    const bool have_video = (video_tex_ != nullptr && tex_w_ > 0 && tex_h_ > 0);
    if (have_video) {
        const float src_ar = static_cast<float>(tex_w_) / static_cast<float>(tex_h_);
        const float dst_ar = sz.x / std::max(1.0f, sz.y);
        float dw = sz.x, dh = sz.y;
        if (dst_ar > src_ar) dw = sz.y * src_ar;
        else dh = sz.x / src_ar;
        draw_p0 = ImVec2(origin.x + (sz.x - dw) * 0.5f, origin.y + (sz.y - dh) * 0.5f);
        draw_p1 = ImVec2(draw_p0.x + dw, draw_p0.y + dh);
        dl->AddImage(reinterpret_cast<ImTextureID>(video_tex_), draw_p0, draw_p1);
        if (osd_on) {
            const auto osd_snap = svc_.state.osd.snapshot();
            DrawOsdOverlay(dl, UiFontMono(), draw_p0, draw_p1, osd_snap);
        }
    }

    auto start_receiver = [&]() {
        if (vtx.connected && vtx.rf_config.channel > 0) {
            svc_.state.rx_channel.store(static_cast<int>(vtx.rf_config.channel));
            svc_.state.rx_bw_mhz.store(vtx.rf_config.bw_mhz == 10 ? 10 : 20);
        }
        std::vector<AdapterInfo> adapters;
        int sel = 0;
        {
            std::lock_guard<std::mutex> lk(svc_.state.usb_mu);
            adapters = svc_.state.adapters;
            sel = svc_.state.selected_adapter_idx;
        }
        uint16_t vid = 0, pid = 0;
        uint8_t bus = 0, port = 0;
        if (!adapters.empty() && sel >= 0 && sel < static_cast<int>(adapters.size())) {
            vid = adapters[static_cast<size_t>(sel)].vid;
            pid = adapters[static_cast<size_t>(sel)].pid;
            bus = adapters[static_cast<size_t>(sel)].bus;
            port = adapters[static_cast<size_t>(sel)].port;
        }
        svc_.radio_rx.start(svc_.state.rx_channel.load(), svc_.state.rx_bw_mhz.load(), vid, pid, bus, port);
        svc_.state.push_toast("Starting receiver on Ch " + std::to_string(svc_.state.rx_channel.load()),
                              ToastSeverity::Info);
    };

    const float pill_h = 64.0f;
    const float margin = 16.0f;
    const float pill_y = origin.y + sz.y - margin - pill_h;

    if (!have_video) {
        ImFont* hf = UiFontHeading();
        ImFont* cf = UiFontCaption();
        ImFont* mf = UiFontMono();
        const float cx = origin.x + sz.x * 0.5f;
        const float cy = origin.y + (sz.y - pill_h - margin) * 0.44f;
        DrawIcon(dl, Icon::PlaySignal, ImVec2(cx, cy - 58.0f), 72.0f, Col(tokens::TextFaint), 1.6f);
        const bool usb_safe_off = (vtx.connected && vtx.rf_state == "USB_SAFE_OFF");
        const char* title = (rx_running || sim) ? "Waiting for video..." : "Receiver Idle";
        const char* sub = usb_safe_off
            ? "Air Unit RF is OFF (USB Safe Mode). Enable Bench RF with LiPo attached."
            : ((rx_running || sim) ? "Waiting for H.265 link lock."
                                   : "Start the receiver to view live video.");
        const ImVec2 tsz = MeasureTxt(hf, title);
        DrawTxt(dl, hf, ImVec2(cx - tsz.x * 0.5f, cy + 4.0f), tokens::Text, title);
        const ImVec2 ssz = MeasureTxt(cf, sub);
        DrawTxt(dl, cf, ImVec2(cx - ssz.x * 0.5f, cy + 30.0f),
                usb_safe_off ? tokens::Warn : tokens::TextMuted, sub);
        char chline[64];
        std::snprintf(chline, sizeof(chline), "CH %d  |  %d MHz  |  %s",
                      svc_.state.rx_channel.load(), svc_.state.rx_bw_mhz.load(),
                      svc_.state.osd_enabled.load() ? "OSD ON" : "OSD OFF");
        const ImVec2 csz = MeasureTxt(mf, chline);
        DrawTxt(dl, mf, ImVec2(cx - csz.x * 0.5f, cy + 56.0f), tokens::TextMuted, chline);

        if (!rx_running && !sim && usb_safe_off) {
            const float bw1 = ButtonWidth("Start Receiver", true);
            const float bw2 = ButtonWidth("Enable Bench RF (LiPo)", false);
            const float row_w = bw1 + 10.0f + bw2;
            const float bx0 = cx - row_w * 0.5f;
            if (DrawButtonAt("live_cta_start", "Start Receiver", ImVec2(bx0, cy + 90.0f), ImVec2(bw1, 42.0f),
                             ButtonVariant::Secondary, true, Icon::PlaySignal)) {
                start_receiver();
            }
            if (DrawButtonAt("live_cta_bench", "Enable Bench RF (LiPo)",
                             ImVec2(bx0 + bw1 + 10.0f, cy + 90.0f), ImVec2(bw2, 42.0f),
                             ButtonVariant::Primary, true)) {
                lipo_modal_.open_requested = true;
                lipo_check_ = false;
            }
        } else if (!rx_running && !sim) {
            const float bw = ButtonWidth("Start Receiver", true);
            const ImVec2 bpos(cx - bw * 0.5f, cy + 90.0f);
            if (DrawButtonAt("live_cta_start", "Start Receiver", bpos, ImVec2(bw, 42.0f),
                             ButtonVariant::Primary, true, Icon::PlaySignal)) {
                start_receiver();
            }
        }
    } else {
        ImFont* mf = UiFontMono();
        char left[224];
        if (hud.link_active || hud.frames_decoded > 0) {
            if (hud.video_width > 0 && hud.video_height > 0) {
                std::snprintf(left, sizeof(left),
                              "%dx%d  |  RSSI %.0fdBm  |  %.0f FPS  |  %.1f ms  |  %.1f Mbps",
                              hud.video_width, hud.video_height, hud.rssi_dbm, hud.fps,
                              hud.decode_ms, hud.bitrate_kbps / 1000.0f);
            } else {
                std::snprintf(left, sizeof(left), "RSSI %.0fdBm  |  %.0f FPS  |  %.1f ms  |  %.1f Mbps",
                              hud.rssi_dbm, hud.fps, hud.decode_ms, hud.bitrate_kbps / 1000.0f);
            }
        } else {
            std::snprintf(left, sizeof(left), "CH %d  |  %d MHz  |  %s",
                          svc_.state.rx_channel.load(), svc_.state.rx_bw_mhz.load(), hud.decode_backend.c_str());
        }
        const ImVec2 ls = MeasureTxt(mf, left);
        const ImVec2 l0(origin.x + 16.0f, origin.y + 16.0f);
        const ImVec2 l1(l0.x + ls.x + 24.0f, l0.y + ls.y + 14.0f);
        dl->AddRectFilled(l0, l1, RawCol(ImVec4(0.035f, 0.035f, 0.043f, 0.72f)), 6.0f);
        dl->AddRect(l0, l1, RawCol(ImVec4(0.133f, 0.133f, 0.157f, 0.60f)), 6.0f, 0, 1.0f);
        DrawTxt(dl, mf, ImVec2(l0.x + 12.0f, l0.y + 7.0f), tokens::Text, left);

        float temp_c = vtx.connected ? vtx.soc_temp_c : (telem.valid ? telem.soc_temp_c : 0.0f);
        const char* rf_label = vtx.connected ? vtx.rf_state.c_str()
                                             : (hud.sim_mode ? "SIM" : (hud.rf_locked ? "LOCKED" : "IDLE"));
        char right[96];
        if (temp_c > 0.1f) std::snprintf(right, sizeof(right), "VTX %.0fC  |  %s", temp_c, rf_label);
        else std::snprintf(right, sizeof(right), "%s", rf_label);
        std::string rec_str;
        if (rec) rec_str = "REC " + FormatClock(dvr_seconds);
        const ImVec2 rs = MeasureTxt(mf, right);
        const float rec_w = rec ? MeasureTxt(mf, rec_str.c_str()).x + 16.0f : 0.0f;
        const ImVec2 r1(origin.x + sz.x - 16.0f, origin.y + 16.0f + std::max(ls.y, rs.y) + 14.0f);
        const ImVec2 r0(r1.x - (rs.x + 24.0f + rec_w), origin.y + 16.0f);
        dl->AddRectFilled(r0, r1, RawCol(ImVec4(0.035f, 0.035f, 0.043f, 0.72f)), 6.0f);
        dl->AddRect(r0, r1, RawCol(ImVec4(0.133f, 0.133f, 0.157f, 0.60f)), 6.0f, 0, 1.0f);
        float tx = r0.x + 12.0f;
        if (rec) {
            dl->AddCircleFilled(ImVec2(tx + 3.0f, r0.y + (r1.y - r0.y) * 0.5f), 3.5f,
                                Col(tokens::Err, PulseAlpha()));
            DrawTxt(dl, mf, ImVec2(tx + 12.0f, r0.y + 7.0f), tokens::Err, rec_str.c_str());
            tx += rec_w;
        }
        DrawTxt(dl, mf, ImVec2(tx, r0.y + 7.0f), tokens::Text, right);
    }

    const float max_pill_w = std::max(320.0f, sz.x - 24.0f);
    const char* start_lbl = sim ? "Stop Sim" : (rx_running ? "Stop RX" : "Start RX");
    const Icon start_icon = (sim || rx_running) ? Icon::None : Icon::PlaySignal;
    const float start_w = ButtonWidth(start_lbl, start_icon != Icon::None);
    std::string dvr_lbl = rec ? ("Stop REC " + FormatClock(dvr_seconds)) : std::string("Record DVR");
    const float dvr_w = ButtonWidth(dvr_lbl.c_str(), true);
    const char* fs_lbl = "Fullscreen";
    const float fs_w = ButtonWidth(fs_lbl, false);
    const char* tele_lbl = live_drawer_open_ ? "Hide" : "Telemetry";
    const float tele_w = ButtonWidth(tele_lbl, true);
    const char* osd_lbl = "OSD";
    const float osd_txt_w = MeasureTxt(UiFontBody(), osd_lbl).x;
    const float osd_w = 44.0f + 8.0f + osd_txt_w;
    const float gap = 8.0f;
    float chan_w = 136.0f;
    float preset_w = 160.0f;
    const float pad_pill = 14.0f;
    float inner = chan_w + preset_w + start_w + dvr_w + osd_w + fs_w + tele_w + gap * 6.0f;
    if (inner + pad_pill * 2.0f > max_pill_w) {
        const float over = inner + pad_pill * 2.0f - max_pill_w;
        preset_w = std::max(114.0f, preset_w - over);
        inner = chan_w + preset_w + start_w + dvr_w + osd_w + fs_w + tele_w + gap * 6.0f;
        if (inner + pad_pill * 2.0f > max_pill_w) {
            chan_w = std::max(112.0f, chan_w - (inner + pad_pill * 2.0f - max_pill_w));
            inner = chan_w + preset_w + start_w + dvr_w + osd_w + fs_w + tele_w + gap * 6.0f;
        }
    }
    const float pill_w = std::min(max_pill_w, inner + pad_pill * 2.0f);
    const ImVec2 pill0(origin.x + (sz.x - pill_w) * 0.5f, pill_y);
    const ImVec2 pill1(pill0.x + pill_w, pill0.y + pill_h);
    dl->AddRectFilled(pill0, pill1, RawCol(ImVec4(0.047f, 0.047f, 0.059f, 0.90f)), 14.0f);
    dl->AddRect(pill0, pill1, RawCol(ImVec4(0.133f, 0.133f, 0.157f, 0.90f)), 14.0f, 0, 1.0f);

    const float row_y = pill0.y + (pill_h - 40.0f) * 0.5f;
    float x = pill0.x + pad_pill;

    ImGui::SetCursorScreenPos(ImVec2(x, row_y));
    int ch = svc_.state.rx_channel.load();
    if (ChannelPicker("live_channel", &ch, chan_w, 40.0f)) {
        svc_.state.rx_channel.store(ch);
        if (svc_.radio_rx.is_running()) {
            svc_.radio_rx.set_channel_bw(ch, svc_.state.rx_bw_mhz.load());
        }
        if (vtx.connected) {
            FalconAirConfig next_rf = vtx.rf_config;
            next_rf.channel = static_cast<uint8_t>(ch);
            svc_.vtx.apply_rf_config_with_watchdog(next_rf);
            svc_.state.push_toast("Channel " + std::to_string(ch) + " staged (15s gate)", ToastSeverity::Info);
        }
    }
    x += chan_w + gap;

    ImGui::SetCursorScreenPos(ImVec2(x, row_y));
    int p_idx = std::clamp(svc_.state.active_preset_idx.load(), 0, static_cast<int>(unified_presets().size()));
    const bool apply_busy = svc_.vtx.is_apply_in_flight();
    if (apply_busy) ImGui::BeginDisabled();
    if (PresetPicker("live_preset", &p_idx, preset_w, 40.0f, svc_.state.rx_bw_mhz.load())) {
        const auto& presets = unified_presets();
        const auto& p = presets[static_cast<size_t>(p_idx)];
        if (vtx.connected) {
            std::string err;
            if (!svc_.vtx.apply_unified_preset(p, static_cast<uint8_t>(vtx.rf_config.channel ? vtx.rf_config.channel : svc_.state.rx_channel.load()),
                                               vtx.rf_config.flight_tx_power, svc_.state.osd_enabled.load(), err)) {
                svc_.state.push_toast(err.empty() ? "Apply busy" : err, ToastSeverity::Err);
            } else {
                svc_.state.push_toast("Applying " + p.label + "...", ToastSeverity::Info);
            }
        } else {
            svc_.state.active_preset_idx.store(p_idx);
            svc_.state.rx_bw_mhz.store(p.bw_mhz);
            if (svc_.radio_rx.is_running()) {
                svc_.radio_rx.set_channel_bw(svc_.state.rx_channel.load(), p.bw_mhz);
            }
            svc_.state.push_toast("RX synced to " + p.label + " (" + std::to_string(p.bw_mhz) + " MHz)",
                                  ToastSeverity::Info);
        }
    }
    if (apply_busy) ImGui::EndDisabled();
    x += preset_w + gap;

    const ImVec2 start_pos(x, row_y + 1.0f);
    const ButtonVariant start_var = (sim || rx_running) ? ButtonVariant::Danger : ButtonVariant::Primary;
    if (DrawButtonAt("live_start_rx", start_lbl, start_pos, ImVec2(start_w, 38.0f), start_var, true, start_icon)) {
        if (sim) {
            svc_.sim.stop();
            svc_.state.sim_mode.store(false);
            svc_.state.push_toast("Sim loopback stopped", ToastSeverity::Info);
        } else if (rx_running) {
            svc_.radio_rx.stop();
            svc_.state.push_toast("Receiver stopped", ToastSeverity::Info);
        } else {
            start_receiver();
        }
    }
    x += start_w + gap;

    const ImVec2 dvr_pos(x, row_y + 1.0f);
    if (DrawButtonAt("live_dvr", dvr_lbl.c_str(), dvr_pos, ImVec2(dvr_w, 38.0f),
                     rec ? ButtonVariant::Danger : ButtonVariant::Secondary, true, Icon::Record)) {
        toggle_dvr_recording();
    }
    x += dvr_w + gap;

    {
        bool osd = osd_on;
        ImGui::SetCursorScreenPos(ImVec2(x, pill0.y + (pill_h - 24.0f) * 0.5f));
        if (ToggleSwitch("live_osd", &osd)) {
            svc_.state.osd_enabled.store(osd);
            if (vtx.connected) {
                FalconAirConfig next_rf = vtx.rf_config;
                next_rf.osd_enabled = osd ? 1 : 0;
                svc_.vtx.apply_rf_config_with_watchdog(next_rf);
            }
        }
        const ImVec2 ts = MeasureTxt(UiFontBody(), osd_lbl);
        DrawTxt(dl, UiFontBody(), ImVec2(x + 52.0f, pill0.y + (pill_h - ts.y) * 0.5f), tokens::Text, osd_lbl);
        x += osd_w + gap;
    }

    const ImVec2 fs_pos(x, row_y + 1.0f);
    if (DrawButtonAt("live_fullscreen", fs_lbl, fs_pos, ImVec2(fs_w, 38.0f),
                     ButtonVariant::Secondary, true)) {
        if (svc_.window) {
            const bool fs = (SDL_GetWindowFlags(svc_.window) & SDL_WINDOW_FULLSCREEN) != 0;
            SDL_SetWindowFullscreen(svc_.window, !fs);
        }
    }
    x += fs_w + gap;

    const ImVec2 tele_pos(x, row_y + 1.0f);
    if (DrawButtonAt("live_telemetry", tele_lbl, tele_pos, ImVec2(tele_w, 38.0f),
                     live_drawer_open_ ? ButtonVariant::Primary : ButtonVariant::Secondary,
                     true, Icon::Sliders)) {
        live_drawer_open_ = !live_drawer_open_;
    }

    if (live_drawer_open_) {
        const float drawer_w = 300.0f;
        const float drawer_h = std::max(180.0f, pill_y - 12.0f - (origin.y + 16.0f));
        const ImVec2 d0(origin.x + sz.x - 16.0f - drawer_w, origin.y + 16.0f);
        const ImVec2 d1(d0.x + drawer_w, d0.y + drawer_h);
        dl->AddRectFilled(d0, d1, RawCol(ImVec4(0.047f, 0.047f, 0.059f, 0.94f)), tokens::RadiusCard);
        dl->AddRect(d0, d1, RawCol(ImVec4(0.133f, 0.133f, 0.157f, 0.90f)), tokens::RadiusCard, 0, 1.0f);

        ImGui::SetCursorScreenPos(d0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(tokens::S20, tokens::S20));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##live_drawer", ImVec2(drawer_w, drawer_h),
                          ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_None);
        SectionHeader("Telemetry");
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        const char* link_lbl = hud.link_active ? "LOCKED" : (hud.sim_mode ? "SIM LOOPBACK" : (rx_running ? "SEARCHING" : "IDLE"));
        KeyValueRow("Link", link_lbl, hud.link_active || hud.sim_mode ? tokens::Ok : tokens::TextMuted);
        KeyValueRow("RSSI", (std::to_string(static_cast<int>(hud.rssi_dbm)) + " dBm").c_str());
        KeyValueRow("SNR", (std::to_string(static_cast<int>(hud.snr_db)) + " dB").c_str());
        const std::string res_lbl = (hud.video_width > 0 && hud.video_height > 0)
            ? (std::to_string(hud.video_width) + "x" + std::to_string(hud.video_height))
            : std::string("--");
        KeyValueRow("Resolution", res_lbl.c_str());
        KeyValueRow("FPS", (std::to_string(static_cast<int>(hud.fps))).c_str());
        KeyValueRow("Decode", (std::to_string(hud.decode_ms).substr(0, 4) + " ms").c_str());
        KeyValueRow("Pipeline", (std::to_string(hud.pipeline_ms).substr(0, 5) + " ms").c_str());
        KeyValueRow("Backend", hud.decode_backend.c_str());
        KeyValueRow("Bitrate", (std::to_string(static_cast<int>(hud.bitrate_kbps / 1000.0f)) + " Mbps").c_str());
        KeyValueRow("RX PPS", std::to_string(static_cast<uint64_t>(hud.rx_pps)).c_str());
        KeyValueRow("Frames", std::to_string(hud.frames_decoded).c_str());
        KeyValueRow("AU Drops", std::to_string(hud.au_queue_drops).c_str());
        KeyValueRow("FEC Recovered", (std::to_string(hud.fec_recovered_pct).substr(0, 4) + " %").c_str());
        KeyValueRow("FEC Lost", (std::to_string(hud.fec_lost_pct).substr(0, 4) + " %").c_str());
        KeyValueRow("SBI Salvaged", (std::to_string(hud.sbi_salvaged_pct).substr(0, 5) + " %").c_str());
        KeyValueRow("RX Packets", std::to_string(hud.rx_packets).c_str());
        KeyValueRow("Corrupted", std::to_string(hud.corrupted_pkts).c_str());
        KeyValueRow("MSP OSD", std::to_string(hud.msp_frames_rx).c_str());
        KeyValueRow("VTX Temp", (std::to_string(static_cast<int>(vtx.soc_temp_c)) + " C").c_str());
        KeyValueRow("Battery", format_vbat(vtx.lipo_vbat_mv).c_str());
        KeyValueRow("Rollback Fallback", vtx.rollback_active ? "Active" : "Inactive",
                    vtx.rollback_active ? tokens::Warn : tokens::Text);
        KeyValueRow("RF State", vtx.connected ? vtx.rf_state.c_str() : "Offline");
        {
            const auto g3st = svc_.g3_bridge.stats();
            const std::string mode_lbl = (g3st.mode == G3BridgeMode::UsbDirect) ? "USB Direct" : ("TCP " + g3st.endpoint);
            const std::string g3_lbl = !g3st.enabled ? std::string("Off")
                : (g3st.connected ? (mode_lbl + " (Live)")
                                  : (mode_lbl + " (Waiting)"));
            KeyValueRow("G3 Bridge", g3_lbl.c_str(), g3st.enabled && g3st.connected ? tokens::Ok : tokens::TextMuted);
            if (g3st.enabled) {
                KeyValueRow("G3 Frames", (std::to_string(g3st.frames_sent) + " sent, " +
                                          std::to_string(g3st.queued) + " queued, " +
                                          std::to_string(g3st.dropped) + " dropped").c_str());
            }
        }
        KeyValueRow("DVR", rec ? (FormatClock(dvr_seconds) + "  " + dvr_path).c_str() : "Idle");
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

    (void)dvr_bytes;
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

} // namespace falcon::ui
