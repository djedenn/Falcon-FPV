#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/falcon_logo.hpp"
#include "ui/icons.hpp"
#include "ui/toasts.hpp"
#include "ui/widgets.hpp"
#include "radio/usb_probe.hpp"
#include "util/falcon_cfg.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace falcon::ui {

namespace {

constexpr int kChannels5G[] = {
    36, 40, 44, 48, 52, 56, 60, 64,
    100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
    149, 153, 157, 161, 165
};

const char* ScreenTitle(Screen s)
{
    switch (s) {
    case Screen::Home: return "Home";
    case Screen::AirUnit: return "Air Unit";
    case Screen::LiveMonitor: return "Live Monitor";
    case Screen::Advanced: return "Advanced";
    case Screen::Flash: return "Flash Firmware";
    case Screen::Settings: return "Settings";
    }
    return "Home";
}

std::string MakeDvrFilename(const std::string& ext)
{
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[96];
    std::snprintf(buf, sizeof(buf), "falcon_%04d%02d%02d_%02d%02d%02d.%s",
                  tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ext.c_str());
    return std::string(buf);
}

float Animated(ImGuiID key, float target, float speed)
{
    ImGuiStorage* st = ImGui::GetStateStorage();
    const float cur = st->GetFloat(key, target);
    const float val = ExpLerp(cur, target, speed, AnimDt());
    st->SetFloat(key, val);
    return val;
}

void DrawText(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 color, const char* text, float alpha = 1.0f)
{
    if (!text || !*text) return;
    if (f) dl->AddText(f, f->FontSize, pos, Col(color, alpha), text);
    else dl->AddText(pos, Col(color, alpha), text);
}

void DrawImageFit(ImDrawList* dl, SDL_Texture* tex, int tw, int th, ImVec2 box0, ImVec2 box1, ImU32 tint)
{
    if (!tex || tw <= 0 || th <= 0) return;
    const float bw = box1.x - box0.x;
    const float bh = box1.y - box0.y;
    const float s = std::min(bw / static_cast<float>(tw), bh / static_cast<float>(th));
    const float w = static_cast<float>(tw) * s;
    const float h = static_cast<float>(th) * s;
    const ImVec2 p0(box0.x + (bw - w) * 0.5f, box0.y + (bh - h) * 0.5f);
    dl->AddImage(reinterpret_cast<ImTextureID>(tex), p0, ImVec2(p0.x + w, p0.y + h),
                 ImVec2(0, 0), ImVec2(1, 1), tint);
}

} // namespace

UiShell::UiShell(StudioServices svc)
    : svc_(svc)
{
    BindWidgetFonts(svc_.fonts);
    if (svc_.renderer) {
        auto make_tex = [&](const LogoImage& img) -> SDL_Texture* {
            if (!img.ok()) return nullptr;
            SDL_Texture* t = SDL_CreateTexture(svc_.renderer, SDL_PIXELFORMAT_RGBA32,
                                               SDL_TEXTUREACCESS_STATIC, img.width, img.height);
            if (!t) return nullptr;
            SDL_UpdateTexture(t, nullptr, img.rgba.data(), img.width * 4);
            SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
            return t;
        };
        const LogoImage full = load_logo_image("falcon_logo.png");
        logo_tex_ = make_tex(full);
        if (logo_tex_) { logo_w_ = full.width; logo_h_ = full.height; }
        const LogoImage mark = load_logo_image("falcon_logo_mark.png");
        mark_tex_ = make_tex(mark);
        if (mark_tex_) { mark_w_ = mark.width; mark_h_ = mark.height; }
        if (!mark_tex_) {
            mark_tex_ = SDL_CreateTexture(svc_.renderer, SDL_PIXELFORMAT_RGBA32,
                                          SDL_TEXTUREACCESS_STATIC, kIconSize, kIconSize);
            if (mark_tex_) {
                SDL_UpdateTexture(mark_tex_, nullptr, kIconRgba, kIconSize * 4);
                SDL_SetTextureBlendMode(mark_tex_, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(mark_tex_, SDL_SCALEMODE_LINEAR);
                mark_w_ = kIconSize;
                mark_h_ = kIconSize;
            }
        }
    }
    poll_usb_devices(true);

    VtxStatusState vtx;
    WatchdogGuardState wd;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
        wd = svc_.state.watchdog;
    }
    prev_vtx_connected_ = vtx.connected;
    prev_rf_state_ = vtx.rf_state;
    prev_active_preset_ = vtx.active_preset;
    prev_wd_phase_ = wd.phase;
    state_tracking_ready_ = true;

    air_draft_preset_ = std::clamp(svc_.state.active_preset_idx.load(), 0,
                                   static_cast<int>(unified_presets().size()));
    air_draft_channel_ = svc_.state.rx_channel.load();
    air_draft_osd_ = svc_.state.osd_enabled.load();
    splash_.start(ImGui::GetTime());
}

UiShell::~UiShell()
{
    if (video_tex_) {
        SDL_DestroyTexture(video_tex_);
        video_tex_ = nullptr;
    }
    if (logo_tex_) {
        SDL_DestroyTexture(logo_tex_);
        logo_tex_ = nullptr;
    }
    if (mark_tex_) {
        SDL_DestroyTexture(mark_tex_);
        mark_tex_ = nullptr;
    }
}

void UiShell::navigate(Screen screen)
{
    if (screen == active_screen_) return;
    active_screen_ = screen;
    page_fade_ = 0.0f;
    reset_air_scroll_ = (screen == Screen::AirUnit);
}

void UiShell::tour_set_screen(Screen screen, int adv_tab)
{
    active_screen_ = screen;
    adv_subtab_ = std::clamp(adv_tab, 0, 2);
    page_fade_ = 1.0f;
    rail_indicator_y_ = -1.0f;
    live_drawer_open_ = false;
    splash_.stop();
    reset_air_scroll_ = true;
}

void UiShell::tour_begin_splash(float t)
{
    splash_.pose(ImGui::GetTime(), t);
}

void UiShell::toggle_dvr_recording()
{
    if (svc_.dvr.is_recording()) {
        std::string path;
        {
            std::lock_guard<std::mutex> lk(svc_.state.dvr_mu);
            path = svc_.state.dvr_path;
        }
        svc_.dvr.stop();
        svc_.state.push_toast("DVR Saved: " + path, ToastSeverity::Info);
        return;
    }
    std::string folder = svc_.prefs.dvr_folder.empty() ? std::string(".") : svc_.prefs.dvr_folder;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const std::string fn = MakeDvrFilename("ts");
    const std::string full = (folder == ".") ? fn : (folder + "/" + fn);
    if (svc_.dvr.start(full, "ts")) {
        svc_.state.push_toast("DVR Recording Started (" + fn + ")", ToastSeverity::Ok);
    } else {
        svc_.state.push_toast("Failed to start DVR recording", ToastSeverity::Err);
    }
}

void UiShell::handle_shortcuts()
{
    if (splash_.active()) return;
    if (ImGui::GetIO().WantTextInput) return;
    const bool modal_open = lipo_modal_.visible || flash_modal_.visible ||
                            reset_modal_.visible || about_modal_.visible;
    if (modal_open) return;
    if (ImGui::IsKeyPressed(ImGuiKey_1, false)) navigate(Screen::Home);
    else if (ImGui::IsKeyPressed(ImGuiKey_2, false)) navigate(Screen::AirUnit);
    else if (ImGui::IsKeyPressed(ImGuiKey_3, false)) navigate(Screen::LiveMonitor);
    else if (ImGui::IsKeyPressed(ImGuiKey_4, false)) navigate(Screen::Advanced);
    if (ImGui::IsKeyPressed(ImGuiKey_F, false) && svc_.window) {
        const bool fs = (SDL_GetWindowFlags(svc_.window) & SDL_WINDOW_FULLSCREEN) != 0;
        SDL_SetWindowFullscreen(svc_.window, !fs);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) {
        toggle_dvr_recording();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (live_drawer_open_) {
            live_drawer_open_ = false;
        } else if (svc_.window && (SDL_GetWindowFlags(svc_.window) & SDL_WINDOW_FULLSCREEN)) {
            SDL_SetWindowFullscreen(svc_.window, false);
        }
    }
}

void UiShell::poll_usb_devices(bool force)
{
    if (svc_.state.rx_running.load() || svc_.state.sim_mode.load()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force && (now - last_usb_scan_) < std::chrono::seconds(3)) {
        return;
    }
    last_usb_scan_ = now;

    auto list = UsbProbe::scan();
    bool has_ready = false;
    std::string ready_name;
    for (const auto& a : list) {
        if (a.bind_state == AdapterBindState::Ready) {
            has_ready = true;
            ready_name = a.product_name;
            break;
        }
    }

    if (has_ready && !had_ready_adapter_ && !force) {
        svc_.state.push_toast("RTL8812AU Ready (" + ready_name + ")", ToastSeverity::Ok);
    }
    had_ready_adapter_ = has_ready;

    std::lock_guard<std::mutex> lk(svc_.state.usb_mu);
    svc_.state.adapters = std::move(list);
    if (svc_.state.selected_adapter_idx >= static_cast<int>(svc_.state.adapters.size())) {
        svc_.state.selected_adapter_idx = 0;
    }
}

void UiShell::poll_state_changes()
{
    VtxStatusState vtx;
    WatchdogGuardState wd;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
        wd = svc_.state.watchdog;
    }
    if (!state_tracking_ready_) {
        prev_vtx_connected_ = vtx.connected;
        prev_rf_state_ = vtx.rf_state;
        prev_active_preset_ = vtx.active_preset;
        prev_resync_seq_ = vtx.resync_seq;
        prev_wd_phase_ = wd.phase;
        state_tracking_ready_ = true;
        return;
    }
    if (!prev_vtx_connected_ && vtx.connected) {
        svc_.state.push_toast("Air Unit connected", ToastSeverity::Ok);
    } else if (prev_vtx_connected_ && !vtx.connected) {
        svc_.state.push_toast("Air Unit disconnected", ToastSeverity::Warn);
    }
    if (vtx.connected && vtx.rf_state != prev_rf_state_) {
        if (vtx.rf_state == "USB_SAFE_OFF") {
            svc_.state.push_toast("USB Safe Mode: RF transmitter disabled", ToastSeverity::Warn);
        } else if (vtx.rf_state == "SAFE_MODE") {
            svc_.state.push_toast("Air Unit entered Safe Mode", ToastSeverity::Err);
        } else if (vtx.rf_state == "USB_BENCH_ON") {
            svc_.state.push_toast("Bench RF enabled", ToastSeverity::Ok);
        } else if (!vtx.rf_state.empty()) {
            svc_.state.push_toast("Air Unit RF: " + vtx.rf_state, ToastSeverity::Info);
        }
    }
    const bool preset_changed = (vtx.active_preset != prev_active_preset_);
    if (vtx.connected && (vtx.resync_seq != prev_resync_seq_ || preset_changed)) {
        const int target_ch = (vtx.rf_config.channel > 0)
            ? static_cast<int>(vtx.rf_config.channel) : svc_.state.rx_channel.load();
        const bool narrowband_preset =
            (vtx.active_preset == "g3_sdr" || vtx.active_preset == "g3_sdr_1080" ||
             vtx.active_preset == "g3_sdr_1080p100" || vtx.active_preset == "g3_sdr_1080p100_hq" ||
             vtx.active_preset == "g3_sdr_1080p90" ||
             vtx.active_preset == "g3_sdr_race" || vtx.active_preset == "g3_sdr_lr" ||
             vtx.active_preset == "long_range");
        const int target_bw = narrowband_preset ? 10
            : ((vtx.rf_config.bw_mhz == 10) ? 10 : 20);
        if (target_ch > 0) {
            svc_.state.rx_channel.store(target_ch);
            svc_.state.rx_bw_mhz.store(target_bw);
            if (svc_.radio_rx.is_running()) {
                svc_.radio_rx.set_channel_bw(target_ch, target_bw);
            }
        }
    }
    prev_vtx_connected_ = vtx.connected;
    prev_rf_state_ = vtx.rf_state;
    prev_active_preset_ = vtx.active_preset;
    prev_resync_seq_ = vtx.resync_seq;
    prev_wd_phase_ = wd.phase;
}

void UiShell::upload_latest_video_frame()
{
    bool have_new = false;
    {
        std::lock_guard<std::mutex> lk(svc_.state.frame_mu);
        if (svc_.state.latest_frame.frame_id != 0 &&
            svc_.state.latest_frame.frame_id != svc_.state.last_uploaded_frame_id &&
            svc_.state.latest_frame.width > 0 &&
            svc_.state.latest_frame.height > 0) {
            std::swap(ui_frame_, svc_.state.latest_frame);
            svc_.state.last_uploaded_frame_id = ui_frame_.frame_id;
            svc_.state.latest_frame.frame_id = 0;
            have_new = true;
        }
    }
    if (!have_new || !svc_.renderer) return;

    const auto& frame = ui_frame_;
    if (!video_tex_ || tex_w_ != frame.width || tex_h_ != frame.height || tex_nv12_ != frame.is_nv12) {
        if (video_tex_) {
            SDL_DestroyTexture(video_tex_);
            video_tex_ = nullptr;
        }
        const SDL_PixelFormat fmt = frame.is_nv12 ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_IYUV;
        video_tex_ = SDL_CreateTexture(svc_.renderer, fmt, SDL_TEXTUREACCESS_STREAMING,
                                       frame.width, frame.height);
        tex_w_ = frame.width;
        tex_h_ = frame.height;
        tex_nv12_ = frame.is_nv12;
    }
    if (!video_tex_) {
        tex_w_ = 0;
        tex_h_ = 0;
        return;
    }

    if (frame.is_nv12) {
        SDL_UpdateNVTexture(video_tex_, nullptr,
                            frame.y_plane.data(), frame.y_stride,
                            frame.u_plane.data(), frame.uv_stride);
    } else {
        SDL_UpdateYUVTexture(video_tex_, nullptr,
                             frame.y_plane.data(), frame.y_stride,
                             frame.u_plane.data(), frame.uv_stride,
                             frame.v_plane.data(), frame.uv_stride);
    }
}

void UiShell::render_left_rail()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, tokens::Rail);
    ImGui::BeginChild("##rail", ImVec2(tokens::RailWidth, 0.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float wh = ImGui::GetWindowHeight();
    const float width = std::max(1.0f, ImGui::GetWindowWidth());

    dl->AddRectFilled(wp, ImVec2(wp.x + width, wp.y + wh), Col(tokens::Rail));
    dl->AddLine(ImVec2(wp.x + width - 0.5f, wp.y), ImVec2(wp.x + width - 0.5f, wp.y + wh),
                Col(tokens::Border), 1.0f);

    if (mark_tex_) {
        DrawImageFit(dl, mark_tex_, mark_w_, mark_h_,
                     ImVec2(wp.x + 16.0f, wp.y + 20.0f), ImVec2(wp.x + 44.0f, wp.y + 48.0f),
                     RawCol(ImVec4(1, 1, 1, 1)));
    } else {
        DrawIcon(dl, Icon::Falcon, ImVec2(wp.x + 30.0f, wp.y + 34.0f), 28.0f, Col(tokens::Text), 2.0f);
    }
    ImFont* hf = UiFontHeading();
    DrawText(dl, hf, ImVec2(wp.x + 54.0f, wp.y + 16.0f), tokens::Text, "FALCON");
    ImFont* cf = UiFontCaption();
    DrawText(dl, cf, ImVec2(wp.x + 54.0f, wp.y + 38.0f), tokens::TextMuted, "v1.0");
    dl->AddLine(ImVec2(wp.x + 12.0f, wp.y + 72.0f), ImVec2(wp.x + width - 12.0f, wp.y + 72.0f),
                Col(tokens::Border), 1.0f);

    struct NavDef { Screen s; const char* id; const char* label; Icon icon; };
    const NavDef kMain[] = {
        {Screen::Home, "nav_home", "Home", Icon::Home},
        {Screen::AirUnit, "nav_air", "Air Unit", Icon::Chip},
        {Screen::LiveMonitor, "nav_live", "Live Monitor", Icon::PlaySignal},
        {Screen::Advanced, "nav_adv", "Advanced", Icon::Sliders},
        {Screen::Flash, "nav_flash", "Flash", Icon::Download},
    };
    const NavDef kBottom[] = {
        {Screen::Settings, "nav_settings", "Settings", Icon::Settings},
        {Screen::Settings, "nav_about", "About", Icon::Falcon},
    };

    const float item_h = 40.0f;
    const float gap = 4.0f;
    const float main_y = 88.0f;
    const float about_y = wh - 16.0f - item_h;
    const float settings_y = about_y - gap - item_h;
    dl->AddLine(ImVec2(wp.x + 12.0f, wp.y + settings_y - 12.0f),
                ImVec2(wp.x + width - 12.0f, wp.y + settings_y - 12.0f),
                Col(tokens::Border), 1.0f);

    auto target_y = [&](Screen s) -> float {
        for (int i = 0; i < 5; ++i) {
            if (kMain[i].s == s) return main_y + static_cast<float>(i) * (item_h + gap);
        }
        if (s == Screen::Settings) return settings_y;
        return main_y;
    };
    const float target = target_y(active_screen_);
    if (rail_indicator_y_ < 0.0f) rail_indicator_y_ = target;
    else rail_indicator_y_ = ExpLerp(rail_indicator_y_, target, 16.0f, AnimDt());

    const ImVec2 ind0(wp.x + 12.0f, wp.y + rail_indicator_y_);
    const ImVec2 ind1(ind0.x + tokens::RailWidth - 24.0f, ind0.y + item_h);
    dl->AddRectFilled(ind0, ind1, Col(tokens::AccentSoft), tokens::RadiusInput);
    dl->AddRect(ind0, ind1, Col(tokens::AccentBorder, 0.45f), tokens::RadiusInput, 0, 1.0f);
    dl->AddRectFilled(ImVec2(ind0.x, ind0.y + 9.0f), ImVec2(ind0.x + 3.0f, ind1.y - 9.0f),
                      Col(tokens::Accent), 1.5f);

    for (int i = 0; i < 5; ++i) {
        const float y = main_y + static_cast<float>(i) * (item_h + gap);
        ImGui::PushID(kMain[i].id);
        ImGui::SetCursorScreenPos(ImVec2(wp.x + 12.0f, wp.y + y));
        const bool clicked = ImGui::InvisibleButton("item", ImVec2(tokens::RailWidth - 24.0f, item_h));
        const bool hovered = ImGui::IsItemHovered();
        const float hov = Animated(ImGui::GetID("hov"), hovered ? 1.0f : 0.0f, 14.0f);
        ImGui::PopID();
        const bool active = active_screen_ == kMain[i].s;
        const ImVec2 r0(wp.x + 12.0f, wp.y + y);
        if (!active && hov > 0.01f) {
            dl->AddRectFilled(r0, ImVec2(r0.x + tokens::RailWidth - 24.0f, r0.y + item_h),
                              Col(tokens::Card, hov * 0.9f), tokens::RadiusInput);
        }
        ImVec4 fg = active ? tokens::Text : MixColor(tokens::TextMuted, tokens::Text, hov);
        DrawIcon(dl, kMain[i].icon, ImVec2(r0.x + 22.0f, r0.y + 20.0f), 18.0f, Col(fg), 1.7f);
        ImFont* bf = UiFontBody();
        const ImVec2 ts = bf ? bf->CalcTextSizeA(bf->FontSize, FLT_MAX, 0.0f, kMain[i].label) : ImGui::CalcTextSize(kMain[i].label);
        DrawText(dl, bf, ImVec2(r0.x + 42.0f, r0.y + (item_h - ts.y) * 0.5f), fg, kMain[i].label);
        if (clicked) navigate(kMain[i].s);
    }
    for (int i = 0; i < 2; ++i) {
        const float y = (i == 0) ? settings_y : about_y;
        ImGui::PushID(kBottom[i].id);
        ImGui::SetCursorScreenPos(ImVec2(wp.x + 12.0f, wp.y + y));
        const bool clicked = ImGui::InvisibleButton("item", ImVec2(tokens::RailWidth - 24.0f, item_h));
        const bool hovered = ImGui::IsItemHovered();
        const float hov = Animated(ImGui::GetID("hov"), hovered ? 1.0f : 0.0f, 14.0f);
        ImGui::PopID();
        const bool active = (i == 0) ? (active_screen_ == Screen::Settings)
                                     : (about_modal_.visible || about_modal_.anim > 0.05f);
        const ImVec2 r0(wp.x + 12.0f, wp.y + y);
        if (!active && hov > 0.01f) {
            dl->AddRectFilled(r0, ImVec2(r0.x + tokens::RailWidth - 24.0f, r0.y + item_h),
                              Col(tokens::Card, hov * 0.9f), tokens::RadiusInput);
        }
        if (active && i == 1) {
            dl->AddRectFilled(r0, ImVec2(r0.x + tokens::RailWidth - 24.0f, r0.y + item_h),
                              Col(tokens::AccentSoft), tokens::RadiusInput);
            dl->AddRectFilled(ImVec2(r0.x, r0.y + 9.0f), ImVec2(r0.x + 3.0f, r0.y + item_h - 9.0f),
                              Col(tokens::Accent), 1.5f);
        }
        ImVec4 fg = active ? tokens::Text : MixColor(tokens::TextMuted, tokens::Text, hov);
        if (i == 1 && mark_tex_) {
            DrawImageFit(dl, mark_tex_, mark_w_, mark_h_,
                         ImVec2(r0.x + 14.0f, r0.y + 12.0f), ImVec2(r0.x + 30.0f, r0.y + 28.0f),
                         RawCol(ImVec4(1, 1, 1, 1)));
        } else if (i == 1) {
            DrawIcon(dl, Icon::Falcon, ImVec2(r0.x + 22.0f, r0.y + 20.0f), 16.0f, Col(fg), 1.7f);
        } else {
            DrawIcon(dl, kBottom[i].icon, ImVec2(r0.x + 22.0f, r0.y + 20.0f), 18.0f, Col(fg), 1.7f);
        }
        ImFont* bf = UiFontBody();
        const ImVec2 ts = bf ? bf->CalcTextSizeA(bf->FontSize, FLT_MAX, 0.0f, kBottom[i].label) : ImGui::CalcTextSize(kBottom[i].label);
        DrawText(dl, bf, ImVec2(r0.x + 42.0f, r0.y + (item_h - ts.y) * 0.5f), fg, kBottom[i].label);
        if (clicked) {
            if (i == 0) navigate(Screen::Settings);
            else about_modal_.open_requested = true;
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void UiShell::render_top_bar()
{
    static char vtx_ip_buf[64] = "";
    static int vtx_port_val = 8080;
    static bool prefs_initialized = false;
    static bool endpoint_initialized = false;
    if (!prefs_initialized) {
        std::snprintf(vtx_ip_buf, sizeof(vtx_ip_buf), "%s", svc_.prefs.vtx_ip.c_str());
        vtx_port_val = svc_.prefs.vtx_port;
        prefs_initialized = true;
    }

    VtxStatusState vtx_snap;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx_snap = svc_.state.vtx;
    }
    std::vector<AdapterInfo> adapters;
    int sel_idx = 0;
    {
        std::lock_guard<std::mutex> lk(svc_.state.usb_mu);
        adapters = svc_.state.adapters;
        sel_idx = svc_.state.selected_adapter_idx;
        if (sel_idx >= static_cast<int>(adapters.size())) sel_idx = 0;
    }
    if (!endpoint_initialized && vtx_snap.connected) {
        std::snprintf(vtx_ip_buf, sizeof(vtx_ip_buf), "%s", vtx_snap.host.c_str());
        vtx_port_val = vtx_snap.port;
        endpoint_initialized = true;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, tokens::Rail);
    ImGui::BeginChild("##top_bar", ImVec2(0.0f, tokens::TopBarHeight), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const float ww = ImGui::GetWindowWidth();
    const float wh = tokens::TopBarHeight;
    dl->AddRectFilled(wp, ImVec2(wp.x + ww, wp.y + wh), Col(tokens::Rail));
    dl->AddLine(ImVec2(wp.x, wp.y + wh - 0.5f), ImVec2(wp.x + ww, wp.y + wh - 0.5f),
                Col(tokens::Border), 1.0f);

    ImFont* hf = UiFontHeading();
    const char* title = ScreenTitle(active_screen_);
    const ImVec2 ts = hf ? hf->CalcTextSizeA(hf->FontSize, FLT_MAX, 0.0f, title) : ImGui::CalcTextSize(title);
    DrawText(dl, hf, ImVec2(wp.x + 24.0f, wp.y + (wh - ts.y) * 0.5f), tokens::Text, title);

    char air_pill[80];
    ImVec4 air_dot = tokens::TextFaint;
    bool air_tint = false;
    bool air_pulse = false;
    if (vtx_snap.connected) {
        air_pulse = true;
        if (vtx_snap.rf_state == "SAFE_MODE") {
            std::snprintf(air_pill, sizeof(air_pill), "Air Unit: Safe Mode");
            air_dot = tokens::Err; air_tint = true;
        } else if (vtx_snap.rf_state == "USB_SAFE_OFF") {
            std::snprintf(air_pill, sizeof(air_pill), "Air Unit: USB Safe");
            air_dot = tokens::Warn; air_tint = true;
        } else if (vtx_snap.rf_state == "USB_BENCH_ON") {
            std::snprintf(air_pill, sizeof(air_pill), "Air Unit: Bench RF");
            air_dot = tokens::Ok; air_tint = true;
        } else {
            std::snprintf(air_pill, sizeof(air_pill), "Air Unit: %s",
                          vtx_snap.rf_state.empty() ? "Online" : vtx_snap.rf_state.c_str());
            air_dot = tokens::Ok; air_tint = true;
        }
    } else if (vtx_snap.ever_connected) {
        std::snprintf(air_pill, sizeof(air_pill), "Air Unit: Reconnecting...");
        air_dot = tokens::Warn; air_tint = true;
    } else {
        std::snprintf(air_pill, sizeof(air_pill), "Air Unit: Offline");
    }

    char rx_pill[80];
    ImVec4 rx_dot = tokens::TextFaint;
    bool rx_tint = false;
    bool rx_pulse = false;
    if (svc_.state.sim_mode.load()) {
        std::snprintf(rx_pill, sizeof(rx_pill), "Receiver: Sim Loopback");
        rx_dot = tokens::Warn; rx_tint = true; rx_pulse = true;
    } else if (adapters.empty()) {
        std::snprintf(rx_pill, sizeof(rx_pill), "Receiver: Not Found");
    } else {
        const auto& ad = adapters[static_cast<size_t>(sel_idx)];
        if (ad.bind_state == AdapterBindState::Ready) {
            std::snprintf(rx_pill, sizeof(rx_pill), "Receiver: Ready (%04x)", ad.pid);
            rx_dot = tokens::Ok; rx_tint = true; rx_pulse = true;
        } else if (ad.bind_state == AdapterBindState::WinUsbRequired) {
            std::snprintf(rx_pill, sizeof(rx_pill), "Receiver: WinUSB Needed");
            rx_dot = tokens::Warn; rx_tint = true;
        } else if (ad.bind_state == AdapterBindState::UdevPermissionDenied) {
            std::snprintf(rx_pill, sizeof(rx_pill), "Receiver: Permission Denied");
            rx_dot = tokens::Warn; rx_tint = true;
        } else {
            std::snprintf(rx_pill, sizeof(rx_pill), "Receiver: USB Error");
            rx_dot = tokens::Err; rx_tint = true;
        }
    }

    ImFont* bf = UiFontBody();
    const float pad_x = 14.0f;
    const float pill_h = 30.0f;
    auto pill_w = [&](const char* lbl) -> float {
        const ImVec2 p = bf ? bf->CalcTextSizeA(bf->FontSize, FLT_MAX, 0.0f, lbl) : ImGui::CalcTextSize(lbl);
        return pad_x * 2.0f + 12.0f + p.x;
    };
    const float rx_w = pill_w(rx_pill);
    const float air_w = pill_w(air_pill);
    const float right_x = wp.x + ww - 24.0f;
    const float rx_x = right_x - rx_w;
    const float air_x = rx_x - 8.0f - air_w;
    const float pill_y = wp.y + (wh - pill_h) * 0.5f;
    ImVec2 air_rect(air_x, pill_y);
    ImVec2 rx_rect(rx_x, pill_y);

    auto draw_pill = [&](const char* id, const char* lbl, ImVec2 pos, float width, ImVec4 dot,
                         bool tint, bool pulse, bool* out_clicked) {
        ImGui::PushID(id);
        ImGui::SetCursorScreenPos(pos);
        const bool clicked = ImGui::InvisibleButton("pill", ImVec2(width, pill_h));
        const bool hovered = ImGui::IsItemHovered();
        const float hov = Animated(ImGui::GetID("hov"), hovered ? 1.0f : 0.0f, 14.0f);
        ImGui::PopID();
        const ImVec2 p1(pos.x + width, pos.y + pill_h);
        const ImVec4 bg = tint
            ? ImVec4(dot.x, dot.y, dot.z, 0.10f + 0.12f * hov)
            : MixColor(tokens::Card, tokens::CardHover, hov);
        const ImVec4 bd = tint
            ? ImVec4(dot.x, dot.y, dot.z, 0.36f + 0.34f * hov)
            : MixColor(tokens::Border, tokens::BorderHover, hov);
        dl->AddRectFilled(pos, p1, Col(bg), pill_h * 0.5f);
        dl->AddRect(pos, p1, Col(bd), pill_h * 0.5f, 0, 1.0f);
        const ImVec2 dot_c(pos.x + pad_x + 3.5f, pos.y + pill_h * 0.5f);
        dl->AddCircleFilled(dot_c, 3.5f, Col(dot, pulse ? PulseAlpha() : 1.0f));
        const ImVec2 p = bf ? bf->CalcTextSizeA(bf->FontSize, FLT_MAX, 0.0f, lbl) : ImGui::CalcTextSize(lbl);
        DrawText(dl, bf, ImVec2(pos.x + pad_x + 12.0f, pos.y + (pill_h - p.y) * 0.5f), tokens::Text, lbl);
        if (out_clicked) *out_clicked = clicked;
    };
    // Running firmware identity in the main VTX header/status bar.
    {
        ImFont* cf = UiFontCaption();
        const std::string fw_line = "Running FW: " + format_running_fw(vtx_snap);
        const float tx0 = wp.x + 24.0f + ts.x + 18.0f;
        const float tmax = air_x - tx0 - 14.0f;
        if (tmax > 90.0f && cf) {
            const ImVec2 fs = cf->CalcTextSizeA(cf->FontSize, FLT_MAX, 0.0f, fw_line.c_str());
            DrawText(dl, cf, ImVec2(tx0, wp.y + (wh - fs.y) * 0.5f),
                     vtx_snap.connected ? tokens::TextMuted : tokens::Warn,
                     FitTextEllipsis(fw_line.c_str(), tmax, cf).c_str());
        }
    }
    bool air_clicked = false, rx_clicked = false;
    draw_pill("pill_air", air_pill, air_rect, air_w, air_dot, air_tint, air_pulse, &air_clicked);
    draw_pill("pill_rx", rx_pill, rx_rect, rx_w, rx_dot, rx_tint, rx_pulse, &rx_clicked);
    if (air_clicked) ImGui::OpenPopup("##air_popover");
    if (rx_clicked) ImGui::OpenPopup("##rx_popover");

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(tokens::S16, tokens::S16));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, tokens::RadiusCard);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, tokens::Card);
    ImGui::PushStyleColor(ImGuiCol_Border, tokens::BorderHover);

    ImGui::SetNextWindowSize(ImVec2(340.0f, 0.0f));
    ImGui::SetNextWindowPos(ImVec2(std::min(air_rect.x, wp.x + ww - 364.0f), wp.y + wh + 6.0f),
                            ImGuiCond_Appearing);
    if (ImGui::BeginPopup("##air_popover")) {
        ImGui::PushFont(hf);
        ImGui::TextUnformatted("Mario AIO Air Unit");
        ImGui::PopFont();
        const char* st_lbl = vtx_snap.connected ? (vtx_snap.rf_state.empty() ? "Online" : vtx_snap.rf_state.c_str()) : "Offline";
        StatusBadge(st_lbl, vtx_snap.connected ? tokens::Ok : tokens::TextFaint, true, vtx_snap.connected);
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        KeyValueRow("Endpoint", (std::string(vtx_snap.host) + ":" + std::to_string(vtx_snap.port)).c_str());
        KeyValueRow("Running FW", format_running_fw(vtx_snap).c_str());
        if (vtx_snap.connected) {
            KeyValueRow("SoC Temp", (std::to_string(static_cast<int>(vtx_snap.soc_temp_c)) + " C").c_str());
            KeyValueRow("Uptime", (std::to_string(vtx_snap.uptime_s) + " s").c_str());
            KeyValueRow("Rollbacks", std::to_string(vtx_snap.rollback_cnt).c_str());
        }
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        ImFont* cf = UiFontCaption();
        if (cf) ImGui::PushFont(cf);
        ImGui::TextColored(tokens::TextMuted, "VTX IP address");
        if (cf) ImGui::PopFont();
        ImGui::SetNextItemWidth(190.0f);
        ImGui::InputText("##pop_ip", vtx_ip_buf, sizeof(vtx_ip_buf));
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::SetNextItemWidth(84.0f);
        ImGui::InputInt("##pop_port", &vtx_port_val, 0, 0);
        vtx_port_val = std::clamp(vtx_port_val, 1024, 65535);
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        if (SecondaryButton("Connect / Poll", 34.0f, Icon::Refresh)) {
            svc_.vtx.set_endpoint(vtx_ip_buf, static_cast<uint16_t>(vtx_port_val));
            svc_.vtx.poll_now();
            svc_.state.push_toast(std::string("Polling Air Unit at ") + vtx_ip_buf, ToastSeverity::Info);
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowSize(ImVec2(380.0f, 0.0f));
    ImGui::SetNextWindowPos(ImVec2(std::max(wp.x + 12.0f, wp.x + ww - 404.0f), wp.y + wh + 6.0f),
                            ImGuiCond_Appearing);
    if (ImGui::BeginPopup("##rx_popover")) {
        ImGui::PushFont(hf);
        ImGui::TextUnformatted("RTL8812AU Receiver");
        ImGui::PopFont();
        if (adapters.empty()) {
            ImFont* cf = UiFontCaption();
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(tokens::TextMuted, "No compatible Realtek USB adapter detected. Plug in an RTL8812AU and rescan.");
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
        } else {
            for (size_t i = 0; i < adapters.size(); ++i) {
                const auto& a = adapters[i];
                char row[160];
                std::snprintf(row, sizeof(row), "%04x:%04x  %s  (Bus %u Port %u)##ad%zu",
                              a.vid, a.pid, a.product_name.c_str(), a.bus, a.port, i);
                if (ImGui::Selectable(row, static_cast<int>(i) == sel_idx)) {
                    std::lock_guard<std::mutex> lk(svc_.state.usb_mu);
                    svc_.state.selected_adapter_idx = static_cast<int>(i);
                }
            }
            const auto& sel = adapters[static_cast<size_t>(sel_idx)];
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            if (sel.bind_state == AdapterBindState::WinUsbRequired) {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImDrawList* wdl = ImGui::GetWindowDrawList();
                const float box_w = ImGui::GetContentRegionAvail().x;
                ImFont* cf = UiFontCaption();
                const float box_h = 94.0f;
                wdl->AddRectFilled(p, ImVec2(p.x + box_w, p.y + box_h),
                                   Col(ImVec4(tokens::Warn.x, tokens::Warn.y, tokens::Warn.z, 0.10f)), tokens::RadiusInput);
                wdl->AddRect(p, ImVec2(p.x + box_w, p.y + box_h),
                             Col(ImVec4(tokens::Warn.x, tokens::Warn.y, tokens::Warn.z, 0.38f)), tokens::RadiusInput, 0, 1.0f);
                DrawIcon(wdl, Icon::Warn, ImVec2(p.x + 20.0f, p.y + 20.0f), 16.0f, Col(tokens::Warn), 1.6f);
                if (cf) ImGui::PushFont(cf);
                char guide[420];
                std::snprintf(guide, sizeof(guide),
                              "WinUSB driver required (%04x:%04x)\n"
                              "1. Open Zadig -> Options -> List All Devices\n"
                              "2. Select %s\n"
                              "3. Target WinUSB -> Replace Driver, then Rescan",
                              sel.vid, sel.pid, sel.product_name.c_str());
                ImGui::SetCursorScreenPos(ImVec2(p.x + 36.0f, p.y + 10.0f));
                ImGui::PushTextWrapPos(p.x + box_w - 10.0f);
                ImGui::TextColored(tokens::Text, "%s", guide);
                ImGui::PopTextWrapPos();
                if (cf) ImGui::PopFont();
                ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + box_h + 8.0f));
            } else if (sel.bind_state == AdapterBindState::UdevPermissionDenied) {
                ImFont* cf = UiFontCaption();
                if (cf) ImGui::PushFont(cf);
                ImGui::TextColored(tokens::Warn, "Linux udev permission denied for %04x:%04x.", sel.vid, sel.pid);
                if (cf) ImGui::PopFont();
                if (SecondaryButton("Write 80-falcon.rules", 32.0f)) {
                    std::string err;
                    if (UsbProbe::generate_udev_rules("80-falcon.rules", err)) {
                        svc_.state.push_toast("Wrote 80-falcon.rules", ToastSeverity::Ok);
                    } else {
                        svc_.state.push_toast(err, ToastSeverity::Err);
                    }
                }
            } else if (sel.bind_state == AdapterBindState::OpenError) {
                ImFont* cf = UiFontCaption();
                if (cf) ImGui::PushFont(cf);
                ImGui::TextColored(tokens::Err, "USB open error: %s", sel.detail.empty() ? "unknown" : sel.detail.c_str());
                if (cf) ImGui::PopFont();
            }
        }
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        if (SecondaryButton("Rescan USB Adapters", 34.0f, Icon::Refresh)) {
            poll_usb_devices(true);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void UiShell::render_modals()
{
    if (BeginModal("##modal_lipo", lipo_modal_, "Enable Bench RF?",
                   "Bench RF transmits on USB-C power. Connect a LiPo battery alongside USB-C to prevent brownout bootloops.",
                   Icon::Warn, tokens::Warn, 470.0f)) {
        ImFont* bf = UiFontBody();
        ImFont* cf = UiFontCaption();
        if (bf) ImGui::PushFont(bf);
        ImGui::Checkbox("LiPo battery connected alongside USB-C", &lipo_check_);
        if (!lipo_check_) {
            lipo_high_power_check_ = false;
            ImGui::BeginDisabled();
        }
        ImGui::Checkbox("High-Power Bench (LiPo + Antennas + Fan required — resets on reboot)", &lipo_high_power_check_);
        if (!lipo_check_) {
            ImGui::EndDisabled();
        }
        if (bf) ImGui::PopFont();
        if (cf) ImGui::PushFont(cf);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(tokens::TextMuted, "Bench RF is volatile and resets to OFF on every reboot. High-Power Bench auto-clamps TX back to <=12 at SoC >=75 C.");
        ImGui::PopTextWrapPos();
        if (cf) ImGui::PopFont();
        const ModalResult r = EndModal(lipo_modal_, lipo_check_, "Enable Bench RF", false, "Cancel");
        if (r == ModalResult::Confirmed) {
            const bool hp = lipo_high_power_check_;
            std::thread([&vtx_cli = svc_.vtx, &st = svc_.state, hp]() {
                std::string err;
                if (vtx_cli.set_bench_rf(true, true, err, hp)) {
                    st.push_toast(hp ? "High-Power Bench RF enabled (75 C clamp armed)" : "Bench RF enabled",
                                  ToastSeverity::Ok);
                } else if (!err.empty()) {
                    st.push_toast(err, ToastSeverity::Err);
                }
            }).detach();
            lipo_check_ = false;
            lipo_high_power_check_ = false;
        } else if (r == ModalResult::Cancelled) {
            lipo_check_ = false;
            lipo_high_power_check_ = false;
        }
    }

    const bool flash_has_bundle = pending_flash_valid_ && !pending_flash_req_.kernel_path.empty();
    if (BeginModal("##modal_flash", flash_modal_, "Safe USB Firmware Flash",
                   flash_has_bundle
                       ? "Kernel + rootfs are written over the USB-C link after SHA-256 validation. Bootloader region 0x00000-0x50000 is hard-blocked."
                       : "Bootloader region 0x00000-0x50000 is hard-blocked. Only the selected partition is written after SHA-256 validation.",
                   Icon::Warn, tokens::Warn, 500.0f)) {
        if (pending_flash_valid_) {
            KeyValueRow("USB Target", (pending_flash_req_.ssh_user + "@" + pending_flash_req_.host +
                                       ":" + std::to_string(pending_flash_req_.ssh_port)).c_str());
            if (flash_has_bundle) {
                KeyValueRow("Kernel", pending_flash_req_.kernel_path.c_str());
                KeyValueRow("Rootfs", pending_flash_req_.image_path.c_str());
                KeyValueRow("Partitions", "kernel /dev/mtd2  +  rootfs /dev/mtd3");
                KeyValueRow("U-Boot Guard", "0x00000-0x50000 blocked");
            } else {
                KeyValueRow("Image", pending_flash_req_.image_path.c_str());
                const std::string part = pending_flash_req_.partition.name + " (" + pending_flash_req_.partition.mtd_dev + ")";
                KeyValueRow("Partition", part.c_str());
                KeyValueRow("Max Size", (std::to_string(pending_flash_req_.partition.max_size / 1024u) + " KiB").c_str());
                const std::string sha = pending_flash_req_.expected_sha256.empty()
                    ? "Auto-computed and verified before write"
                    : pending_flash_req_.expected_sha256;
                KeyValueRow("Expected SHA-256", sha.c_str());
                KeyValueRow("U-Boot Guard", "0x00000-0x50000 blocked");
            }
            KeyValueRow("Expected Commit", pending_flash_req_.expected_commit.empty()
                                               ? "MISSING manifest commit (verification will fail)"
                                               : pending_flash_req_.expected_commit.c_str());
            if (!pending_flash_req_.expected_build_time.empty()) {
                KeyValueRow("Expected Build", pending_flash_req_.expected_build_time.c_str());
            }
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
        }
        ImFont* bf = UiFontBody();
        ImFont* cf = UiFontCaption();
        if (bf) ImGui::PushFont(bf);
        ImGui::Checkbox("LiPo battery connected alongside USB-C", &flash_check_);
        if (bf) ImGui::PopFont();
        if (cf) ImGui::PushFont(cf);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(tokens::TextMuted, "Do not disconnect LiPo or USB-C during the write. Success is shown only after the Air Unit reboots and reports the expected running commit.");
        ImGui::PopTextWrapPos();
        if (cf) ImGui::PopFont();
        const ModalResult r = EndModal(flash_modal_, pending_flash_valid_ && flash_check_,
                                       flash_has_bundle ? "Flash via USB" : "Flash Partition", true, "Cancel");
        if (r == ModalResult::Confirmed) {
            pending_flash_req_.lipo_confirmed = true;
            LaunchSafeFlashAsync(pending_flash_req_);
            svc_.state.push_toast("Safe flash started", ToastSeverity::Info);
            pending_flash_valid_ = false;
            flash_check_ = false;
        } else if (r == ModalResult::Cancelled) {
            pending_flash_valid_ = false;
            flash_check_ = false;
        }
    }

    if (BeginModal("##modal_reset", reset_modal_, "Factory Reset",
                   "Restore default preset, channel, power and OSD settings on the Air Unit and studio. This cannot be undone.",
                   Icon::Warn, tokens::Err, 470.0f)) {
        ImFont* bf = UiFontBody();
        ImFont* cf = UiFontCaption();
        if (bf) ImGui::PushFont(bf);
        ImGui::Checkbox("Reset presets, channel and OSD to factory defaults", &reset_check_);
        if (bf) ImGui::PopFont();
        if (cf) ImGui::PushFont(cf);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(tokens::TextMuted, "The Air Unit stages defaults under the 15 second rollback guard.");
        ImGui::PopTextWrapPos();
        if (cf) ImGui::PopFont();
        const ModalResult r = EndModal(reset_modal_, reset_check_, "Factory Reset", true, "Cancel");
        if (r == ModalResult::Confirmed) {
            FalconAirConfig def{};
            svc_.vtx.apply_rf_config_with_watchdog(def);
            svc_.state.active_preset_idx.store(0);
            svc_.state.rx_channel.store(def.channel);
            svc_.state.rx_bw_mhz.store(def.bw_mhz);
            svc_.state.osd_enabled.store(def.osd_enabled != 0);
            if (svc_.radio_rx.is_running()) {
                svc_.radio_rx.set_channel_bw(def.channel, def.bw_mhz);
            }
            air_draft_preset_ = 0;
            air_draft_channel_ = def.channel;
            air_draft_pwr_ = 1;
            air_draft_osd_ = def.osd_enabled != 0;
            air_synced_ = true;
            svc_.state.push_toast("Factory Reset staged on Air Unit", ToastSeverity::Ok);
            reset_check_ = false;
        } else if (r == ModalResult::Cancelled) {
            reset_check_ = false;
        }
    }

    render_about_modal();
}

void UiShell::render_toasts()
{
    RenderToasts(svc_.state, svc_.fonts);
}

void UiShell::render()
{
    poll_state_changes();
    poll_usb_devices(false);
    upload_latest_video_frame();
    PollSafeFlashResult(svc_.state);
    handle_shortcuts();

    page_fade_ = ExpLerp(page_fade_, 1.0f, 22.0f, AnimDt());
    if (page_fade_ > 0.999f) page_fade_ = 1.0f;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const double now_t = ImGui::GetTime();
    if (splash_.active() && splash_.covering(now_t)) {
        ImDrawList* fdl = ImGui::GetForegroundDrawList();
        splash_.render(fdl, vp->WorkPos, vp->WorkSize, logo_tex_, logo_w_, logo_h_,
                       UiFontDisplay(), UiFontCaption(), UiFontMono(), now_t);
        return;
    }
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, tokens::Canvas);

    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    if (ImGui::Begin("##FalconRoot", nullptr, kRootFlags)) {
        render_left_rail();
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, tokens::Canvas);
        ImGui::BeginChild("##main_col", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
        render_top_bar();
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, page_fade_);
        ImGui::BeginChild("##content", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        switch (active_screen_) {
        case Screen::Home:        render_view_home(); break;
        case Screen::AirUnit:     render_view_air_unit(); break;
        case Screen::LiveMonitor: render_view_live_monitor(); break;
        case Screen::Advanced:    render_view_advanced(); break;
        case Screen::Flash:       render_view_flash(); break;
        case Screen::Settings:    render_view_settings(); break;
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    render_modals();
    render_toasts();
    if (splash_.active()) {
        ImDrawList* fdl = ImGui::GetForegroundDrawList();
        splash_.render(fdl, vp->WorkPos, vp->WorkSize, logo_tex_, logo_w_, logo_h_,
                       UiFontDisplay(), UiFontCaption(), UiFontMono(), ImGui::GetTime());
    }
}

} // namespace falcon::ui
