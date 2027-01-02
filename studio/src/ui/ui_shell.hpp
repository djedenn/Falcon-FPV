#pragma once

#include "app_state.hpp"
#include "radio/radio_rx.hpp"
#include "radio/spectrum_sweep.hpp"
#include "sim/sim_loopback.hpp"
#include "ui/modals.hpp"
#include "ui/prefs.hpp"
#include "ui/splash.hpp"
#include "ui/theme.hpp"
#include "video/dvr_recorder.hpp"
#include "video/g3_bridge.hpp"
#include "video/video_decoder.hpp"
#include "vtx/ota_flasher.hpp"
#include "vtx/vtx_client.hpp"

#include <SDL3/SDL.h>

#include <chrono>

namespace falcon::ui {

enum class Screen : int {
    Home = 0,
    AirUnit = 1,
    LiveMonitor = 2,
    Advanced = 3,
    Flash = 4,
    Settings = 5,
};

struct StudioServices {
    AppState& state;
    RadioRx& radio_rx;
    SpectrumSweep& sweep;
    DvrRecorder& dvr;
    SimLoopback& sim;
    VtxClient& vtx;
    VideoDecoder& decoder;
    G3BridgeForwarder& g3_bridge;
    SDL_Renderer* renderer = nullptr;
    SDL_Window* window = nullptr;
    Fonts fonts;
    StudioPrefs prefs;
};

void LaunchSafeFlashAsync(const OtaFlashRequest& req);
void PollSafeFlashResult(AppState& state);

class UiShell {
public:
    explicit UiShell(StudioServices svc);
    ~UiShell();

    void render();
    void tour_set_screen(Screen screen, int adv_tab = 0);
    void tour_begin_splash(float t);

private:
    void render_left_rail();
    void render_top_bar();
    void render_view_home();
    void render_view_air_unit();
    void render_view_live_monitor();
    void render_view_advanced();
    void render_view_flash();
    void render_view_settings();
    void render_about_modal();
    void render_modals();
    void render_toasts();

    void navigate(Screen screen);
    void toggle_dvr_recording();
    void handle_shortcuts();
    void poll_usb_devices(bool force = false);
    void upload_latest_video_frame();
    void poll_state_changes();

    StudioServices svc_;
    Screen active_screen_ = Screen::Home;
    int adv_subtab_ = 0;
    float page_fade_ = 1.0f;
    float rail_indicator_y_ = -1.0f;

    int air_draft_preset_ = 0;
    int air_draft_channel_ = 149;
    int air_draft_pwr_ = 1;
    bool air_draft_osd_ = true;
    bool air_synced_ = false;
    uint32_t air_synced_rev_ = 0;
    uint64_t air_seen_resync_seq_ = 0;

    ModalState lipo_modal_;
    bool lipo_check_ = false;
    bool lipo_high_power_check_ = false;
    ModalState flash_modal_;
    bool flash_check_ = false;
    OtaFlashRequest pending_flash_req_{};
    bool pending_flash_valid_ = false;
    ModalState reset_modal_;
    bool reset_check_ = false;
    ModalState about_modal_;
    bool live_drawer_open_ = false;

    bool state_tracking_ready_ = false;
    bool prev_vtx_connected_ = false;
    std::string prev_rf_state_;
    std::string prev_active_preset_;
    uint64_t prev_resync_seq_ = 0;
    WatchdogGuardPhase prev_wd_phase_ = WatchdogGuardPhase::Idle;

    SDL_Texture* video_tex_ = nullptr;
    SDL_Texture* logo_tex_ = nullptr;
    SDL_Texture* mark_tex_ = nullptr;
    int logo_w_ = 0;
    int logo_h_ = 0;
    int mark_w_ = 0;
    int mark_h_ = 0;
    SplashScreen splash_;
    bool reset_air_scroll_ = false;
    DecodedVideoFrame ui_frame_;
    int tex_w_ = 0;
    int tex_h_ = 0;
    bool tex_nv12_ = true;

    std::chrono::steady_clock::time_point last_usb_scan_{};
    bool had_ready_adapter_ = false;
};

} // namespace falcon::ui
