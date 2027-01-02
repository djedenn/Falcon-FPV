#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/widgets.hpp"
#include "util/falcon_cfg.hpp"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <string>
#include <vector>

namespace falcon::ui {

namespace {

ImVec2 MeasureText(ImFont* f, const char* s)
{
    if (!f) return ImGui::CalcTextSize(s ? s : "");
    return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.0f, s ? s : "");
}

void DrawLabel(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 col, const char* s)
{
    if (!s || !*s) return;
    if (f) dl->AddText(f, f->FontSize, pos, Col(col), s);
    else dl->AddText(pos, Col(col), s);
}

const char* BindStateLabel(AdapterBindState st)
{
    switch (st) {
    case AdapterBindState::Ready: return "Ready";
    case AdapterBindState::WinUsbRequired: return "WinUSB required";
    case AdapterBindState::UdevPermissionDenied: return "udev permission denied";
    case AdapterBindState::OpenError: return "Open error";
    default: return "Unknown";
    }
}

} // namespace

void UiShell::render_view_home()
{
    VtxStatusState vtx;
    WatchdogGuardState wd;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
        wd = svc_.state.watchdog;
    }
    std::vector<AdapterInfo> adapters;
    int sel_idx = 0;
    {
        std::lock_guard<std::mutex> lk(svc_.state.usb_mu);
        adapters = svc_.state.adapters;
        sel_idx = svc_.state.selected_adapter_idx;
        if (sel_idx >= static_cast<int>(adapters.size())) sel_idx = 0;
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
    const bool sim = svc_.state.sim_mode.load();
    const bool rx_running = svc_.state.rx_running.load();
    const bool dvr_rec = svc_.dvr.is_recording();

    bool any_ready = false;
    for (const auto& a : adapters) {
        if (a.bind_state == AdapterBindState::Ready) { any_ready = true; break; }
    }
    const bool air_flight_ready = vtx.connected && vtx.rf_state != "SAFE_MODE" &&
                                  vtx.rf_state != "USB_SAFE_OFF" && vtx.rf_state != "USB_BENCH_ON";
    const bool rx_ok = sim || rx_running || any_ready;

    const char* ready_label = "No Hardware Detected";
    ImVec4 ready_color = tokens::TextMuted;
    bool ready_pulse = false;
    if (air_flight_ready && rx_ok) {
        ready_label = "Ready to Fly";
        ready_color = tokens::Ok;
        ready_pulse = true;
    } else if (vtx.connected || !adapters.empty() || sim || rx_running) {
        ready_label = "Bench Mode";
        ready_color = tokens::Warn;
        ready_pulse = true;
    }

    const PageLayout pg = BeginPage("##home_page");
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::SetCursorPosX(pg.x);
    const ImVec2 hp = ImGui::GetCursorScreenPos();
    ImFont* df = UiFontDisplay();
    ImFont* bf = UiFontBody();
    ImFont* cf = UiFontCaption();

    const ImVec2 title_sz = MeasureText(df, "Falcon Studio");
    DrawLabel(dl, df, ImVec2(hp.x, hp.y), tokens::Text, "Falcon Studio");

    const float pill_h = 28.0f;
    const ImVec2 rts = MeasureText(bf, ready_label);
    const float pill_w = 14.0f * 2.0f + 12.0f + rts.x;
    const ImVec2 p0(hp.x + pg.width - pill_w, hp.y + (title_sz.y - pill_h) * 0.5f);
    const ImVec2 p1(p0.x + pill_w, p0.y + pill_h);
    dl->AddRectFilled(p0, p1, Col(ImVec4(ready_color.x, ready_color.y, ready_color.z, 0.12f)), pill_h * 0.5f);
    dl->AddRect(p0, p1, Col(ImVec4(ready_color.x, ready_color.y, ready_color.z, 0.40f)), pill_h * 0.5f, 0, 1.0f);
    dl->AddCircleFilled(ImVec2(p0.x + 14.0f + 3.5f, p0.y + pill_h * 0.5f), 3.5f,
                        Col(ready_color, ready_pulse ? PulseAlpha() : 1.0f));
    DrawLabel(dl, bf, ImVec2(p0.x + 14.0f + 12.0f, p0.y + (pill_h - rts.y) * 0.5f), tokens::Text, ready_label);

    const float header_h = std::max(title_sz.y, pill_h);
    ImGui::SetCursorPosX(pg.x);
    ImGui::Dummy(ImVec2(pg.width, header_h));
    ImGui::SetCursorPosX(pg.x);
    const std::string sub = "Air unit and receiver status.";
    const std::string sub_fit = FitTextEllipsis(sub.c_str(), pg.width, cf);
    {
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        const ImVec2 ss = MeasureText(cf, sub_fit.c_str());
        DrawLabel(dl, cf, sp, tokens::TextMuted, sub_fit.c_str());
        ImGui::Dummy(ImVec2(pg.width, ss.y));
    }
    ImGui::Dummy(ImVec2(0.0f, tokens::S16));

    ImGui::SetCursorPosX(pg.x);
    const ImVec2 row0 = ImGui::GetCursorScreenPos();
    const float gap = tokens::S16;
    const float card_w = (pg.width - gap) * 0.5f;

    const auto& presets = unified_presets();
    const std::string active_id = vtx.active_preset.empty() ? vtx.preset : vtx.active_preset;
    std::string preset_label = (active_id == "custom") ? "Custom" : "None";
    for (const auto& p : presets) {
        if (p.id == active_id) { preset_label = p.label; break; }
    }

    DeviceCardSpec air;
    air.title = "Mario AIO Air Unit";
    air.subtitle = vtx.sensor_name.empty() ? "Mario AIO SSC338Q" : ("Sensor: " + vtx.sensor_name);
    air.icon = Icon::Chip;
    if (!vtx.connected) {
        air.status_text = "Offline";
        air.status_color = tokens::TextMuted;
    } else if (vtx.rf_state == "SAFE_MODE") {
        air.status_text = "Safe Mode";
        air.status_color = tokens::Err;
        air.pulse_status = true;
    } else if (vtx.rf_state == "USB_SAFE_OFF") {
        air.status_text = "USB Safe";
        air.status_color = tokens::Warn;
        air.pulse_status = true;
    } else if (vtx.rf_state == "USB_BENCH_ON") {
        air.status_text = "Bench RF";
        air.status_color = tokens::Warn;
        air.pulse_status = true;
    } else {
        air.status_text = "Online";
        air.status_color = tokens::Ok;
        air.pulse_status = true;
    }
    if (vtx.connected && vtx.rf_state == "USB_SAFE_OFF") {
        air.badges.push_back({"USB Safe - RF Off", tokens::Warn});
    } else if (vtx.connected && vtx.rf_state == "SAFE_MODE") {
        air.badges.push_back({"Fault - RF Stopped", tokens::Err});
    } else if (vtx.connected && vtx.rf_state == "USB_BENCH_ON") {
        air.badges.push_back({"Bench RF Active", tokens::Warn});
    }
    air.rows.push_back({"Active Preset", vtx.connected ? preset_label : "Not connected"});
    if (vtx.connected) {
        char chv[64];
        std::snprintf(chv, sizeof(chv), "Ch %u  |  %u MHz", vtx.rf_config.channel,
                      static_cast<unsigned>(5000 + vtx.rf_config.channel * 5));
        air.rows.push_back({"Channel", chv});
        air.rows.push_back({"RF State", vtx.rf_state.empty() ? "Unknown" : vtx.rf_state});
    } else {
        air.rows.push_back({"Channel", "Not available"});
        air.rows.push_back({"RF State", "Offline"});
    }
    air.cta_label = "Configure Air Unit";
    air.primary_cta = true;
    air.cta_enabled = true;

    DeviceCardSpec rx;
    rx.title = "RTL8812AU Receiver";
    rx.icon = Icon::Antenna;
    const AdapterInfo* sel = adapters.empty() ? nullptr : &adapters[static_cast<size_t>(sel_idx)];
    rx.subtitle = sel ? sel->product_name : "RTL8812AU USB adapter";
    if (sim) {
        rx.status_text = "Sim Loopback";
        rx.status_color = tokens::Warn;
        rx.pulse_status = true;
    } else if (!sel) {
        rx.status_text = "Not Found";
        rx.status_color = tokens::TextMuted;
    } else if (sel->bind_state == AdapterBindState::Ready) {
        rx.status_text = rx_running ? "Locked" : "Ready";
        rx.status_color = tokens::Ok;
        rx.pulse_status = true;
    } else if (sel->bind_state == AdapterBindState::WinUsbRequired) {
        rx.status_text = "WinUSB Needed";
        rx.status_color = tokens::Warn;
    } else if (sel->bind_state == AdapterBindState::UdevPermissionDenied) {
        rx.status_text = "Permission Denied";
        rx.status_color = tokens::Warn;
    } else {
        rx.status_text = "USB Error";
        rx.status_color = tokens::Err;
    }
    if (sel && sel->bind_state == AdapterBindState::WinUsbRequired) {
        rx.badges.push_back({"WinUSB / Zadig Required", tokens::Warn});
    } else if (rx_running) {
        rx.badges.push_back({"RX Active", tokens::Ok});
    }
    if (sel) {
        char ad[96];
        std::snprintf(ad, sizeof(ad), "%04x:%04x  %s", sel->vid, sel->pid, sel->product_name.c_str());
        rx.rows.push_back({"Adapter", ad});
        rx.rows.push_back({"Binding", BindStateLabel(sel->bind_state)});
    } else {
        rx.rows.push_back({"Adapter", "No adapter detected"});
        rx.rows.push_back({"Binding", "Plug in RTL8812AU"});
    }
    {
        char chv[64];
        std::snprintf(chv, sizeof(chv), "Ch %d  |  %d MHz",
                      svc_.state.rx_channel.load(), svc_.state.rx_bw_mhz.load());
        rx.rows.push_back({"Channel", chv});
    }
    rx.cta_label = "Open Live Monitor";
    rx.primary_cta = false;
    rx.cta_enabled = true;

    const float card_h = std::max(DeviceCardHeight(air), DeviceCardHeight(rx));
    ImGui::SetCursorScreenPos(row0);
    const bool air_cta = DeviceCard("home_air", air, ImVec2(card_w, card_h));
    ImGui::SetCursorScreenPos(ImVec2(row0.x + card_w + gap, row0.y));
    const bool rx_cta = DeviceCard("home_rx", rx, ImVec2(card_w, card_h));
    ImGui::SetCursorScreenPos(ImVec2(row0.x, row0.y + card_h + tokens::S16));

    if (air_cta) navigate(Screen::AirUnit);
    if (rx_cta) navigate(Screen::LiveMonitor);

    ImGui::SetCursorPosX(pg.x);
    SectionHeader("Quick Actions");
    ImGui::Dummy(ImVec2(0.0f, tokens::S8));

    ImGui::SetCursorPosX(pg.x);
    const ImVec2 q0 = ImGui::GetCursorScreenPos();
    const float qgap = tokens::S16;
    const float qw = (pg.width - qgap * 2.0f) / 3.0f;
    const float qh = 116.0f;
    const bool q_setup = ActionCard("qa_setup", "Flight Setup", "Presets, channel and power", Icon::Sliders, ImVec2(qw, qh));
    ImGui::SetCursorScreenPos(ImVec2(q0.x + qw + qgap, q0.y));
    const bool q_live = ActionCard("qa_live", "Live Monitor & DVR", "Watch video and record DVR", Icon::PlaySignal, ImVec2(qw, qh));
    ImGui::SetCursorScreenPos(ImVec2(q0.x + (qw + qgap) * 2.0f, q0.y));
    const bool q_fw = ActionCard("qa_flash", "Flash Firmware", "One-click update and SD recovery", Icon::Download, ImVec2(qw, qh));
    ImGui::SetCursorScreenPos(ImVec2(q0.x, q0.y + qh + tokens::S16));

    if (q_setup) navigate(Screen::AirUnit);
    if (q_live) navigate(Screen::LiveMonitor);
    if (q_fw) navigate(Screen::Flash);

    ImGui::SetCursorPosX(pg.x);
    BeginCard("home_health", ImVec2(pg.width, 0.0f), tokens::S20, false);
    {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const ImVec2 cp = ImGui::GetCursorScreenPos();
        const float cw = ImGui::GetContentRegionAvail().x;
        const float col1 = cw * 0.28f;
        const float col2 = cw * 0.17f;
        const float col3 = cw - col1 - col2;

        std::string wd_val = "Idle";
        ImVec4 wd_col = tokens::Text;
        switch (wd.phase) {
        case WatchdogGuardPhase::Applying: wd_val = "Applying..."; wd_col = tokens::Warn; break;
        case WatchdogGuardPhase::TestingCountdown: {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "Testing  %.0fs", wd.remaining_s);
            wd_val = buf; wd_col = tokens::Warn; break;
        }
        case WatchdogGuardPhase::Committed: wd_val = "Committed"; wd_col = tokens::Ok; break;
        case WatchdogGuardPhase::FailedOrRolledBack: wd_val = wd.message.empty() ? "Rolled Back" : wd.message; wd_col = tokens::Err; break;
        default: break;
        }
        std::string rb_val = std::to_string(vtx.rollback_cnt);
        std::string dvr_val;
        ImVec4 dvr_col = tokens::TextMuted;
        if (dvr_rec) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Recording  %.0fs / %.1f MB", dvr_seconds,
                          static_cast<double>(dvr_bytes) / (1024.0 * 1024.0));
            dvr_val = buf;
            dvr_col = tokens::Ok;
        } else if (!dvr_path.empty()) {
            dvr_val = dvr_path;
        } else {
            dvr_val = "Not recording";
        }

        auto draw_col = [&](float x, float w, const char* lbl, const std::string& val, ImVec4 vcol, ImFont* vf) {
            const ImVec2 ls = MeasureText(cf, lbl);
            DrawLabel(cdl, cf, ImVec2(x, cp.y), tokens::TextMuted, lbl);
            const std::string fit = FitTextEllipsis(val.c_str(), std::max(20.0f, w - 10.0f), vf);
            const ImVec2 vs = MeasureText(vf, fit.c_str());
            DrawLabel(cdl, vf, ImVec2(x, cp.y + ls.y + 5.0f), vcol, fit.c_str());
            (void)vs;
        };
        draw_col(cp.x, col1, "WATCHDOG", wd_val, wd_col, bf);
        draw_col(cp.x + col1, col2, "ROLLBACKS", rb_val, tokens::Text, bf);
        draw_col(cp.x + col1 + col2, col3, "DVR", dvr_val, dvr_col, UiFontMono());
        cdl->AddLine(ImVec2(cp.x + col1 - 10.0f, cp.y + 4.0f),
                     ImVec2(cp.x + col1 - 10.0f, cp.y + 44.0f), Col(tokens::Border), 1.0f);
        cdl->AddLine(ImVec2(cp.x + col1 + col2 - 10.0f, cp.y + 4.0f),
                     ImVec2(cp.x + col1 + col2 - 10.0f, cp.y + 44.0f), Col(tokens::Border), 1.0f);
        ImGui::Dummy(ImVec2(cw, 42.0f));
    }
    EndCard();
    ImGui::SetCursorPosX(pg.x);
    (void)sub_fit;
    EndPage();
}

} // namespace falcon::ui
