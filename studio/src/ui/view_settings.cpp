#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/prefs.hpp"
#include "ui/widgets.hpp"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

namespace falcon::ui {

namespace {

ImVec2 MeasureS(ImFont* f, const char* s)
{
    if (!f) return ImGui::CalcTextSize(s ? s : "");
    return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.0f, s ? s : "");
}

void DrawS(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 col, const char* s)
{
    if (!s || !*s) return;
    if (f) dl->AddText(f, f->FontSize, pos, Col(col), s);
    else dl->AddText(pos, Col(col), s);
}

void TitleBlock(ImDrawList* dl, const PageLayout& pg, const char* title, const char* subtitle)
{
    ImGui::SetCursorPosX(pg.x);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImFont* df = UiFontDisplay();
    ImFont* cf = UiFontCaption();
    const ImVec2 ts = MeasureS(df, title);
    DrawS(dl, df, p, tokens::Text, title);
    ImGui::Dummy(ImVec2(pg.width, ts.y));
    ImGui::SetCursorPosX(pg.x);
    const std::string sub = FitTextEllipsis(subtitle, pg.width, cf);
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    const ImVec2 ss = MeasureS(cf, sub.c_str());
    DrawS(dl, cf, sp, tokens::TextMuted, sub.c_str());
    ImGui::Dummy(ImVec2(pg.width, ss.y));
    ImGui::Dummy(ImVec2(0.0f, tokens::S16));
}

void CaptionText(const char* text)
{
    ImFont* cf = UiFontCaption();
    if (cf) ImGui::PushFont(cf);
    ImGui::TextColored(tokens::TextMuted, "%s", text);
    if (cf) ImGui::PopFont();
}

} // namespace

void UiShell::render_view_settings()
{
    const PageLayout pg = BeginPage("##settings_page");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    TitleBlock(dl, pg, "Settings", "Saved to studio_prefs.json.");
    ImFont* bf = UiFontBody();
    ImFont* cf = UiFontCaption();
    (void)bf;

    auto save_prefs = [&]() {
        if (SaveStudioPrefs(svc_.prefs)) {
            svc_.state.push_toast("Settings saved", ToastSeverity::Ok, 2.0f);
        } else {
            svc_.state.push_toast("Failed to save studio_prefs.json", ToastSeverity::Err);
        }
    };
    auto apply_g3_bridge = [&]() {
        svc_.prefs.g3_bridge_port = static_cast<uint16_t>(std::clamp(static_cast<int>(svc_.prefs.g3_bridge_port), 1, 65535));
        svc_.g3_bridge.set_endpoint(svc_.prefs.g3_bridge_host, svc_.prefs.g3_bridge_port);
        svc_.g3_bridge.set_mode(svc_.prefs.g3_bridge_mode == "tcp" ? G3BridgeMode::Tcp
                                                                   : G3BridgeMode::UsbDirect);
        svc_.g3_bridge.set_enabled(svc_.prefs.g3_bridge_enabled);
    };

    const float gap = tokens::S16;
    const float hw = (pg.width - gap) * 0.5f;
    ImGui::SetCursorPosX(pg.x);
    const ImVec2 row = ImGui::GetCursorScreenPos();

    BeginCard("settings_capture", ImVec2(hw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Capture & Video");
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        if (bf) ImGui::PushFont(bf);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 8.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 10.0f));

        CaptionText("DVR folder");
        char dvr_buf[256];
        std::snprintf(dvr_buf, sizeof(dvr_buf), "%s", svc_.prefs.dvr_folder.c_str());
        ImGui::SetNextItemWidth(-1.0f);
        const bool dvr_changed = ImGui::InputText("##dvr_folder", dvr_buf, sizeof(dvr_buf));
        if (dvr_changed) {
            svc_.prefs.dvr_folder = dvr_buf;
            SaveStudioPrefs(svc_.prefs);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            svc_.state.push_toast("Settings saved", ToastSeverity::Ok, 2.0f);
        }

        CaptionText("HW decoder");
        const char* dec_labels[] = {"Auto", "D3D11VA", "CUDA", "Software"};
        int dec_idx = 0;
        for (int i = 0; i < 4; ++i) if (svc_.prefs.hw_decoder == dec_labels[i]) dec_idx = i;
        const int new_dec = SegmentedControl("set_hw_decoder", dec_labels, 4, dec_idx,
                                              ImGui::GetContentRegionAvail().x, 38.0f);
        if (new_dec != dec_idx) {
            svc_.prefs.hw_decoder = dec_labels[new_dec];
            svc_.decoder.init(svc_.prefs.hw_decoder);
            save_prefs();
        }

        CaptionText("UI scale");
        const char* scale_labels[] = {"Auto", "100%", "125%"};
        int sc_idx = 0;
        for (int i = 0; i < 3; ++i) if (svc_.prefs.ui_scale == scale_labels[i]) sc_idx = i;
        const int new_sc = SegmentedControl("set_ui_scale", scale_labels, 3, sc_idx,
                                             std::min(300.0f, ImGui::GetContentRegionAvail().x), 38.0f);
        if (new_sc != sc_idx) {
            svc_.prefs.ui_scale = scale_labels[new_sc];
            save_prefs();
        }
        ImGui::PopStyleVar(2);
        if (bf) ImGui::PopFont();
    }
    EndCard();
    const float h_capture = LastCardHeight();

    ImGui::SetCursorScreenPos(ImVec2(row.x + hw + gap, row.y));
    BeginCard("settings_link", ImVec2(hw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Air Unit Link");
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        if (bf) ImGui::PushFont(bf);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 8.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 10.0f));

        char ip_buf[64];
        std::snprintf(ip_buf, sizeof(ip_buf), "%s", svc_.prefs.vtx_ip.c_str());
        CaptionText("Default VTX IP");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##set_vtx_ip", ip_buf, sizeof(ip_buf))) {
            svc_.prefs.vtx_ip = ip_buf;
            SaveStudioPrefs(svc_.prefs);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            svc_.state.push_toast("Settings saved", ToastSeverity::Ok, 2.0f);
        }
        CaptionText("HTTP port");
        int port = static_cast<int>(svc_.prefs.vtx_port);
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::InputInt("##set_vtx_port", &port, 0, 0)) {
            svc_.prefs.vtx_port = static_cast<uint16_t>(std::clamp(port, 1024, 65535));
            SaveStudioPrefs(svc_.prefs);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            svc_.state.push_toast("Settings saved", ToastSeverity::Ok, 2.0f);
        }
        ImGui::PopStyleVar(2);
        if (bf) ImGui::PopFont();

        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        if (SecondaryButton("Save Endpoint & Poll##set_ep", 36.0f, Icon::Refresh)) {
            svc_.prefs.vtx_port = static_cast<uint16_t>(std::clamp(static_cast<int>(svc_.prefs.vtx_port), 1024, 65535));
            SaveStudioPrefs(svc_.prefs);
            svc_.vtx.set_endpoint(svc_.prefs.vtx_ip, svc_.prefs.vtx_port);
            svc_.vtx.poll_now();
            svc_.state.push_toast("Polling Air Unit at " + svc_.prefs.vtx_ip, ToastSeverity::Info);
        }

        ImGui::Dummy(ImVec2(0.0f, 12.0f));
        SectionHeader("Goggles 3 Bridge");
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        {
            bool g3_on = svc_.prefs.g3_bridge_enabled;
            const bool toggled = ToggleSwitch("set_g3_enabled", &g3_on);
            ImGui::SameLine();
            ImGui::TextUnformatted("Forward SBI frames to Goggles 3");
            if (toggled) {
                svc_.prefs.g3_bridge_enabled = g3_on;
                apply_g3_bridge();
                SaveStudioPrefs(svc_.prefs);
                const std::string target = (svc_.prefs.g3_bridge_mode == "tcp")
                    ? FormatG3Endpoint(svc_.prefs.g3_bridge_host, svc_.prefs.g3_bridge_port)
                    : std::string("USB Direct (2ca3:0020)");
                svc_.state.push_toast(
                    g3_on ? ("Goggles 3 bridge on -> " + target) : std::string("Goggles 3 bridge off"),
                    g3_on ? ToastSeverity::Ok : ToastSeverity::Info, 2.5f);
            }
        }
        CaptionText("Transport mode");
        {
            const char* mode_labels[] = {"USB Direct", "TCP"};
            const int cur_mode = (svc_.prefs.g3_bridge_mode == "tcp") ? 1 : 0;
            const int new_mode = SegmentedControl("set_g3_mode", mode_labels, 2, cur_mode,
                                                  std::min(260.0f, ImGui::GetContentRegionAvail().x), 36.0f);
            if (new_mode != cur_mode) {
                svc_.prefs.g3_bridge_mode = (new_mode == 1) ? "tcp" : "usb";
                apply_g3_bridge();
                save_prefs();
            }
        }
        if (svc_.prefs.g3_bridge_mode == "tcp") {
            CaptionText("Goggles 3 host");
            char g3_host_buf[64];
            std::snprintf(g3_host_buf, sizeof(g3_host_buf), "%s", svc_.prefs.g3_bridge_host.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##set_g3_host", g3_host_buf, sizeof(g3_host_buf))) {
                svc_.prefs.g3_bridge_host = g3_host_buf;
                SaveStudioPrefs(svc_.prefs);
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                apply_g3_bridge();
                svc_.state.push_toast("Settings saved", ToastSeverity::Ok, 2.0f);
            }
            CaptionText("Goggles 3 port (falcon_rx tcp_bridge, default 47800)");
            int g3_port = static_cast<int>(svc_.prefs.g3_bridge_port);
            ImGui::SetNextItemWidth(140.0f);
            if (ImGui::InputInt("##set_g3_port", &g3_port, 0, 0)) {
                svc_.prefs.g3_bridge_port = static_cast<uint16_t>(std::clamp(g3_port, 1, 65535));
                SaveStudioPrefs(svc_.prefs);
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                apply_g3_bridge();
                svc_.state.push_toast("Settings saved", ToastSeverity::Ok, 2.0f);
            }
        } else {
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(tokens::TextMuted,
                               "Direct Tinkerglass USB links-v1 (2ca3:0020, ff/54/01) -- zero adb.");
            const auto gs = svc_.g3_bridge.stats();
            if (gs.enabled) {
                ImGui::TextColored(gs.connected ? tokens::Ok : tokens::TextMuted,
                                   "%s", gs.connected ? "Connected (stream 'falcon')" :
                                   (gs.last_error.empty() ? "Waiting for Goggles 3..." : gs.last_error.c_str()));
            }
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
        }
        if (cf) ImGui::PushFont(cf);
        ImGui::Dummy(ImVec2(0.0f, 2.0f));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(tokens::TextMuted, "Decoder and UI scale apply on next launch.");
        ImGui::PopTextWrapPos();
        if (cf) ImGui::PopFont();
    }
    EndCard();
    const float h_link = LastCardHeight();
    const float row_h = std::max(h_capture, h_link);

    ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + row_h + gap));
    BeginCard("settings_shortcuts", ImVec2(hw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Keyboard Shortcuts");
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        struct KeyRow { const char* key; const char* desc; };
        const KeyRow rows[] = {
            {"1 - 4", "Home, Air Unit, Live Monitor, Advanced"},
            {"F", "Toggle fullscreen"},
            {"R", "Start or stop DVR recording"},
            {"Esc", "Close modal, drawer or fullscreen"},
        };
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        ImFont* mf = UiFontMono();
        for (size_t ri = 0; ri < std::size(rows); ++ri) {
            const auto& kr = rows[ri];
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float aw = ImGui::GetContentRegionAvail().x;
            const ImVec2 ks = MeasureS(mf, kr.key);
            const float pill_w = ks.x + 18.0f;
            const float pill_h = 24.0f;
            const ImVec2 p1(p.x + pill_w, p.y + pill_h);
            cdl->AddRectFilled(p, p1, Col(tokens::Input), 6.0f);
            cdl->AddRect(p, p1, Col(tokens::Border), 6.0f, 0, 1.0f);
            DrawS(cdl, mf, ImVec2(p.x + 9.0f, p.y + (pill_h - ks.y) * 0.5f), tokens::Text, kr.key);
            const std::string desc_fit = FitTextEllipsis(kr.desc, std::max(40.0f, aw - pill_w - 14.0f), bf);
            const ImVec2 ds = MeasureS(bf, desc_fit.c_str());
            DrawS(cdl, bf, ImVec2(p.x + pill_w + 12.0f, p.y + (pill_h - ds.y) * 0.5f),
                  tokens::TextMuted, desc_fit.c_str());
            ImGui::Dummy(ImVec2(aw, pill_h + (ri + 1 < std::size(rows) ? 10.0f : 0.0f)));
        }
    }
    EndCard();
    const float h_shortcuts = LastCardHeight();

    ImGui::SetCursorScreenPos(ImVec2(row.x + hw + gap, row.y + row_h + gap));
    BeginCard("settings_maint", ImVec2(hw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Maintenance");
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        if (cf) ImGui::PushFont(cf);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(tokens::TextMuted,
                           "Factory Reset restores the default racing preset, channel 149, 20 MHz, medium power and passive OSD.");
        ImGui::PopTextWrapPos();
        if (cf) ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        if (SecondaryButton("About...##maint", 36.0f, Icon::Falcon)) {
            about_modal_.open_requested = true;
        }
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        if (DangerButton("Factory Reset...##maint", 36.0f, Icon::Warn)) {
            reset_modal_.open_requested = true;
            reset_check_ = false;
        }
    }
    EndCard();
    const float h_maint = LastCardHeight();
    ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + row_h + gap + std::max(h_shortcuts, h_maint) + tokens::S16));

    ImGui::SetCursorPosX(pg.x);
    EndPage();
}

void UiShell::render_about_modal()
{
    if (!BeginModal("##modal_about", about_modal_, "About Falcon Studio",
                    "Version 1.0  |  MIT License", Icon::None, tokens::Text, 540.0f)) {
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float aw = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (logo_tex_ && logo_w_ > 0 && logo_h_ > 0) {
        const float lw = std::min(aw, 280.0f);
        const float lh = lw * static_cast<float>(logo_h_) / static_cast<float>(logo_w_);
        const ImVec2 r0(p.x + (aw - lw) * 0.5f, p.y);
        const ImVec2 r1(r0.x + lw, r0.y + lh);
        dl->AddRectFilled(ImVec2(r0.x + lw * 0.15f, r0.y - 12.0f), ImVec2(r1.x - lw * 0.15f, r1.y + 12.0f),
                          Col(tokens::AccentSoft), 30.0f);
        dl->AddImage(reinterpret_cast<ImTextureID>(logo_tex_), r0, r1);
        ImGui::Dummy(ImVec2(aw, lh));
    } else {
        const float box = 72.0f;
        const ImVec2 r0(p.x + (aw - box) * 0.5f, p.y);
        const ImVec2 r1(r0.x + box, r0.y + box);
        dl->AddRectFilled(r0, r1, Col(tokens::Input), tokens::RadiusCard);
        dl->AddRect(r0, r1, Col(tokens::BorderHover), tokens::RadiusCard, 0, 1.0f);
        DrawIcon(dl, Icon::Falcon, ImVec2(r0.x + 36.0f, r0.y + 36.0f), 34.0f, Col(tokens::Text), 2.1f);
        ImGui::Dummy(ImVec2(aw, box));
    }
    ImGui::Dummy(ImVec2(0.0f, 12.0f));
    ImFont* cf = UiFontCaption();
    KeyValueRow("Air Unit", "waybeam + falcon-air");
    KeyValueRow("Ground Radio", "devourer (RTL8812AU)");
    KeyValueRow("Video", "falcon-link + libsalvage + FFmpeg");
    KeyValueRow("Framework", "SDL3 + Dear ImGui");
    KeyValueRow("Fonts", "Barlow + JetBrains Mono");
    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    if (cf) ImGui::PushFont(cf);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(tokens::TextMuted,
                       "Credits: waybeam, devourer, libsalvage, SDL3, Dear ImGui, FFmpeg, nlohmann/json, libusb.");
    ImGui::PopTextWrapPos();
    if (cf) ImGui::PopFont();
    EndModal(about_modal_, true, "Close", false, "");
}

} // namespace falcon::ui
