#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/widgets.hpp"
#include "util/falcon_cfg.hpp"
#include "vtx/vtx_client.hpp"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace falcon::ui {

namespace {

ImVec2 MeasureB(ImFont* f, const char* s)
{
    if (!f) return ImGui::CalcTextSize(s ? s : "");
    return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.0f, s ? s : "");
}

void DrawB(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 col, const char* s)
{
    if (!s || !*s) return;
    if (f) dl->AddText(f, f->FontSize, pos, Col(col), s);
    else dl->AddText(pos, Col(col), s);
}

void FieldCap(const char* text)
{
    ImFont* cf = UiFontCaption();
    if (cf) ImGui::PushFont(cf);
    ImGui::TextColored(tokens::TextMuted, "%s", text);
    if (cf) ImGui::PopFont();
}

} // namespace

void UiShell::render_view_advanced()
{
    VtxStatusState vtx;
    RxHudMetrics hud{};
    AirTelemetrySnapshot telem{};
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
    }
    {
        std::lock_guard<std::mutex> lk(svc_.state.metrics_mu);
        hud = svc_.state.hud;
        telem = svc_.state.air_telem;
    }

    const PageLayout pg = BeginPage("##adv_page");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* bf = UiFontBody();
    ImFont* cf = UiFontCaption();
    ImFont* hf = UiFontHeading();
    ImFont* mf = UiFontMono();
    (void)dl;
    (void)mf;

    const char* kSubTabs[] = {"RF & Encoder", "Spectrum", "Diagnostics"};
    ImGui::SetCursorPosX(pg.x);
    int tab = SegmentedControl("adv_subtabs", kSubTabs, 3, adv_subtab_, pg.width, 42.0f);
    if (tab != adv_subtab_) adv_subtab_ = tab;
    ImGui::Dummy(ImVec2(0.0f, tokens::S20));

    const float gap = tokens::S16;
    const float cw = (pg.width - gap) * 0.5f;

    if (adv_subtab_ == 0) {
        static FalconAirConfig rf_draft{};
        static int wb_bitrate = 8192;
        static int wb_fps = 120;
        static int wb_slice = 4;
        static int wb_res_idx = 0;
        static int wb_resil_idx = 0;
        static float wb_gop_s = 0.5f;
        static WaybeamEncoderDraft wb_base{};
        static bool wb_roi = true;
        static int wb_roi_qp = -12;
        static int wb_roi_steps = 2;
        static int wb_gain_max = 0;
        static int wb_shutter_max = 0;
        static int wb_awb_idx = 0;
        static int wb_awb_ct = 5500;
        static bool synced = false;
        static bool last_connected = false;
        static std::string last_preset;
        static std::string msg;
        static std::atomic<bool> wb_busy{false};
        static std::mutex wb_msg_mu;
        static std::string wb_async_msg;

        {
            std::lock_guard<std::mutex> lk(wb_msg_mu);
            if (!wb_async_msg.empty()) {
                msg = std::move(wb_async_msg);
                wb_async_msg.clear();
            }
        }

        const char* res_opts[] = {"1280x720", "1728x816", "1920x1080", "2560x1440", "2816x1584"};
        const char* resil_opts[] = {"off", "sprint", "racing", "quality", "endurance"};

        if (!synced || (vtx.connected && !last_connected) ||
            (vtx.connected && vtx.preset != last_preset)) {
            rf_draft = vtx.rf_config;
            if (vtx.waybeam.loaded) {
                wb_bitrate = vtx.waybeam.bitrate;
                wb_fps = vtx.waybeam.fps;
                wb_slice = vtx.waybeam.slice_count;
                wb_roi = vtx.waybeam.roi_enabled;
                wb_roi_qp = vtx.waybeam.roi_qp;
                wb_roi_steps = vtx.waybeam.roi_steps;
                wb_gain_max = vtx.waybeam.gain_max;
                wb_shutter_max = vtx.waybeam.shutter_max_us;
                wb_awb_idx = (vtx.waybeam.awb_mode == "manual") ? 1 : 0;
                wb_awb_ct = vtx.waybeam.awb_ct;
                wb_gop_s = std::clamp(static_cast<float>(vtx.waybeam.gop_size), 0.1f, 5.0f);
                for (int i = 0; i < 5; ++i) {
                    if (vtx.waybeam.size == res_opts[i]) wb_res_idx = i;
                    if (vtx.waybeam.resilience == resil_opts[i]) wb_resil_idx = i;
                }
                wb_base.size = res_opts[wb_res_idx];
                wb_base.fps = wb_fps;
                wb_base.bitrate = wb_bitrate;
                wb_base.slice_count = wb_slice;
                wb_base.resilience = resil_opts[wb_resil_idx];
                wb_base.gop_size = wb_gop_s;
                wb_base.roi_enabled = wb_roi;
                wb_base.roi_qp = wb_roi_qp;
                wb_base.roi_steps = wb_roi_steps;
                wb_base.gain_max = wb_gain_max;
                wb_base.shutter_max_us = wb_shutter_max;
                wb_base.awb_mode = (wb_awb_idx == 1) ? "manual" : "auto";
                wb_base.awb_ct = wb_awb_ct;
            }
            synced = true;
            last_connected = vtx.connected;
            last_preset = vtx.preset;
        }
        if (!vtx.connected) last_connected = false;

        ImGui::SetCursorPosX(pg.x);
        const ImVec2 row = ImGui::GetCursorScreenPos();

        BeginCard("adv_rf_radio", ImVec2(cw, 0.0f), tokens::S20, false);
        {
            SectionHeader("Radio & FEC");
            ImGui::Dummy(ImVec2(0.0f, 12.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 6.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 8.0f));
            if (bf) ImGui::PushFont(bf);

            FieldCap("Channel");
            int chv = rf_draft.channel;
            if (ChannelPicker("rf_ch", &chv, ImGui::GetContentRegionAvail().x, 36.0f)) {
                rf_draft.channel = static_cast<uint8_t>(chv);
            }
            FieldCap("Bandwidth");
            int bw_idx = (rf_draft.bw_mhz == 10) ? 1 : 0;
            const char* bw_opts[] = {"20 MHz", "10 MHz narrowband"};
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##rf_bw", &bw_idx, bw_opts, 2)) rf_draft.bw_mhz = (bw_idx == 1) ? 10 : 20;
            int mcs = rf_draft.mcs;
            if (FalconSliderInt("rf_mcs", "MCS index", &mcs, 0, 7, 1, "", true)) {
                rf_draft.mcs = static_cast<uint8_t>(mcs);
            }
            ImGui::Dummy(ImVec2(0.0f, 2.0f));
            bool ldpc = rf_draft.ldpc != 0;
            if (ImGui::Checkbox("LDPC##rf", &ldpc)) rf_draft.ldpc = ldpc ? 1 : 0;
            ImGui::SameLine(0.0f, 20.0f);
            bool stbc = rf_draft.stbc != 0;
            if (ImGui::Checkbox("STBC (2T2R)##rf", &stbc)) rf_draft.stbc = stbc ? 1 : 0;
            ImGui::Dummy(ImVec2(0.0f, 2.0f));
            const int max_pwr = rf_draft.stbc ? 20 : 45;
            int pwr = std::min<int>(rf_draft.flight_tx_power, max_pwr);
            if (FalconSliderInt("rf_pwr", "Flight TX power", &pwr, 1, max_pwr, 1, "")) {
                rf_draft.flight_tx_power = static_cast<uint8_t>(pwr);
            }
            int fk = rf_draft.fec_k;
            int fn = rf_draft.fec_n;
            if (FalconSliderInt("rf_fk", "FEC k", &fk, 1, 56, 1, "", true)) {
                rf_draft.fec_k = static_cast<uint8_t>(fk);
            }
            const int fn_min = std::max(1, static_cast<int>(rf_draft.fec_k));
            if (fn < fn_min) { fn = fn_min; rf_draft.fec_n = static_cast<uint8_t>(fn); }
            if (FalconSliderInt("rf_fn", "FEC n", &fn, fn_min, 64, 1, "", true)) {
                rf_draft.fec_n = static_cast<uint8_t>(fn);
            }
            if (bf) ImGui::PopFont();
            ImGui::PopStyleVar(2);

            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            const float aw = ImGui::GetContentRegionAvail().x;
            const ImVec2 bp = ImGui::GetCursorScreenPos();
            if (DrawButtonAt("adv_rf_apply", "Apply RF Settings", bp, ImVec2(aw, 38.0f),
                             ButtonVariant::Primary, true, Icon::Check)) {
                rf_draft.preset = "custom";
                msg = "Sending RF settings to Air Unit...";
                const FalconAirConfig sent_cfg = rf_draft;
                svc_.state.push_toast("Sending RF settings to Air Unit...", ToastSeverity::Info);
                svc_.vtx.apply_rf_config_with_watchdog(
                    rf_draft,
                    [&st = svc_.state, &rx = svc_.radio_rx, sent_cfg](bool ok, const std::string& m) {
                        if (ok) {
                            st.active_preset_idx.store(custom_preset_index());
                            st.rx_channel.store(sent_cfg.channel);
                            st.rx_bw_mhz.store(sent_cfg.bw_mhz);
                            if (rx.is_running()) {
                                rx.set_channel_bw(sent_cfg.channel, sent_cfg.bw_mhz);
                            }
                        }
                        {
                            std::lock_guard<std::mutex> lk(wb_msg_mu);
                            wb_async_msg = m;
                        }
                        st.push_toast(m, ok ? ToastSeverity::Info : ToastSeverity::Err, 6.0f);
                    });
            }
            ImGui::Dummy(ImVec2(aw, 38.0f));
            if (!msg.empty()) {
                ImGui::Dummy(ImVec2(0.0f, 4.0f));
                if (cf) ImGui::PushFont(cf);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(tokens::TextMuted, "%s", msg.c_str());
                ImGui::PopTextWrapPos();
                if (cf) ImGui::PopFont();
            }
        }
        EndCard();
        const float h_radio = LastCardHeight();

        ImGui::SetCursorScreenPos(ImVec2(row.x + cw + gap, row.y));
        BeginCard("adv_rf_encoder", ImVec2(cw, 0.0f), tokens::S20, false);
        {
            SectionHeader("Video Encoder & ISP");
            ImGui::Dummy(ImVec2(0.0f, 12.0f));
            const float inner_w = ImGui::GetContentRegionAvail().x;
            const float col_gap = tokens::S12;
            const float col_w = (inner_w - col_gap) * 0.5f;
            const ImVec2 cols0 = ImGui::GetCursorScreenPos();

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 6.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 8.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));

            ImGui::BeginChild("##wb_col_left", ImVec2(col_w, 0.0f), ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            if (bf) ImGui::PushFont(bf);
            FieldCap("Resolution");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##wb_res", &wb_res_idx, res_opts, 5);
            FalconSliderInt("wb_fps", "FPS", &wb_fps, 30, 144, 1, " fps");
            float bitrate_mbps = static_cast<float>(wb_bitrate) / 1000.0f;
            if (FalconSliderFloat("wb_bitrate", "Bitrate", &bitrate_mbps, 1.5f, 24.0f, 0.1f, " Mbps")) {
                wb_bitrate = static_cast<int>(std::lround(bitrate_mbps * 1000.0f));
            }
            FalconSliderInt("wb_slices", "Slices per frame", &wb_slice, 1, 8, 1, "", true);
            FieldCap("Resilience");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##wb_resil", &wb_resil_idx, resil_opts, 5);
            FalconSliderFloat("wb_gop", "GOP interval (s)", &wb_gop_s, 0.1f, 5.0f, 0.05f, " s", true);
            if (bf) ImGui::PopFont();
            const float col_h_left = ImGui::GetWindowSize().y;
            ImGui::EndChild();

            ImGui::SetCursorScreenPos(ImVec2(cols0.x + col_w + col_gap, cols0.y));
            ImGui::BeginChild("##wb_col_right", ImVec2(col_w, 0.0f), ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            if (bf) ImGui::PushFont(bf);
            ImGui::Checkbox("ROI center sharpness##wb", &wb_roi);
            FalconSliderInt("wb_roi_qp", "ROI QP delta", &wb_roi_qp, -20, 0, 1, "", true);
            FalconSliderInt("wb_roi_steps", "ROI steps", &wb_roi_steps, 0, 4, 1, "", true);
            FieldCap("Max gain (0 = auto)");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputInt("##wb_gain", &wb_gain_max);
            FieldCap("Max shutter (us)");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputInt("##wb_shutter", &wb_shutter_max);
            FieldCap("AWB mode");
            const char* awb_opts[] = {"auto", "manual"};
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##wb_awb", &wb_awb_idx, awb_opts, 2);
            if (wb_awb_idx == 1) {
                FalconSliderInt("wb_ct", "Color temperature", &wb_awb_ct, 2500, 8000, 100, " K");
            }
            if (bf) ImGui::PopFont();
            const float col_h_right = ImGui::GetWindowSize().y;
            ImGui::EndChild();

            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);

            ImGui::SetCursorScreenPos(ImVec2(cols0.x, cols0.y + std::max(col_h_left, col_h_right) + tokens::S8));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 8.0f));
            ImGui::BeginDisabled(wb_busy.load());
            if (PrimaryButton("Apply Encoder", 36.0f)) {
                WaybeamEncoderDraft cur;
                cur.size = res_opts[wb_res_idx];
                cur.fps = wb_fps;
                cur.bitrate = wb_bitrate;
                cur.slice_count = wb_slice;
                cur.resilience = resil_opts[wb_resil_idx];
                cur.gop_size = wb_gop_s;
                cur.roi_enabled = wb_roi;
                cur.roi_qp = wb_roi_qp;
                cur.roi_steps = wb_roi_steps;
                cur.gain_max = wb_gain_max;
                cur.shutter_max_us = wb_shutter_max;
                cur.awb_mode = awb_opts[wb_awb_idx];
                cur.awb_ct = wb_awb_ct;
                auto kvs = diff_waybeam_encoder_fields(wb_base, cur);
                if (kvs.empty()) {
                    msg = "No encoder changes to apply";
                    svc_.state.push_toast(msg, ToastSeverity::Info, 3.0f);
                } else {
                    wb_base = cur;
                    svc_.state.active_preset_idx.store(custom_preset_index());
                    wb_busy.store(true);
                    std::thread([&vtx_cli = svc_.vtx, &st = svc_.state, kvs = std::move(kvs)]() {
                        std::string err;
                        const bool ok = vtx_cli.set_waybeam_live_fields(kvs, err);
                        const std::string res_m = ok ? "Encoder settings updated on Air Unit"
                                                     : (err.empty() ? "Encoder update failed" : err);
                        {
                            std::lock_guard<std::mutex> lk(wb_msg_mu);
                            wb_async_msg = res_m;
                        }
                        st.push_toast(res_m, ok ? ToastSeverity::Ok : ToastSeverity::Err, 5.0f);
                        wb_busy.store(false);
                    }).detach();
                }
            }
            ImGui::SameLine(0.0f, 10.0f);
            if (SecondaryButton("Restart Encoder", 36.0f)) {
                wb_busy.store(true);
                std::thread([&vtx_cli = svc_.vtx, &st = svc_.state]() {
                    std::string err;
                    const bool ok = vtx_cli.restart_waybeam(err);
                    const std::string res_m = ok ? "Encoder restart requested" : (err.empty() ? "Restart failed" : err);
                    {
                        std::lock_guard<std::mutex> lk(wb_msg_mu);
                        wb_async_msg = res_m;
                    }
                    st.push_toast(res_m, ok ? ToastSeverity::Info : ToastSeverity::Err, 5.0f);
                    wb_busy.store(false);
                }).detach();
            }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 10.0f);
            if (SecondaryButton("Reload from Air Unit", 36.0f, Icon::Refresh)) {
                synced = false;
                svc_.vtx.poll_now();
                msg = "Reloaded from Air Unit";
            }
            ImGui::PopStyleVar();
            if (!msg.empty()) {
                ImGui::Dummy(ImVec2(0.0f, 4.0f));
                if (cf) ImGui::PushFont(cf);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(tokens::TextMuted, "%s", msg.c_str());
                ImGui::PopTextWrapPos();
                if (cf) ImGui::PopFont();
            }
        }
        EndCard();
        const float h_encoder = LastCardHeight();
        ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + std::max(h_radio, h_encoder) + tokens::S16));
    } else if (adv_subtab_ == 1) {
        std::vector<SpectrumBin> bins;
        bool sweeping = false;
        float progress = 0.0f;
        {
            std::lock_guard<std::mutex> lk(svc_.state.sweep_mu);
            bins = svc_.state.spectrum_bins;
            sweeping = svc_.state.sweep_running;
            progress = svc_.state.sweep_progress;
        }
        ImGui::SetCursorPosX(pg.x);
        BeginCard("adv_spectrum_card", ImVec2(pg.width, 0.0f), tokens::S20, false);
        {
            SectionHeader("5 GHz Spectrum");
            ImGui::Dummy(ImVec2(0.0f, 12.0f));

            ImGui::BeginDisabled(sweeping || !svc_.radio_rx.is_running());
            const bool run_clicked = SecondaryButton("Run Sweep", 36.0f, Icon::PlaySignal);
            ImGui::EndDisabled();
            if (run_clicked) svc_.sweep.trigger_async();
            ImGui::SameLine(0.0f, 12.0f);
            if (!svc_.radio_rx.is_running()) {
                if (cf) ImGui::PushFont(cf);
                ImGui::TextColored(tokens::TextMuted, "Start the receiver in Live Monitor to scan");
                if (cf) ImGui::PopFont();
            } else if (sweeping) {
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, tokens::Accent);
                ImGui::ProgressBar(progress, ImVec2(std::max(120.0f, ImGui::GetContentRegionAvail().x * 0.32f), 22.0f), "");
                ImGui::PopStyleColor();
            }

            ImGui::Dummy(ImVec2(0.0f, 10.0f));
            int best_ch = -1;
            if (!bins.empty()) {
                float best_score = 1e9f;
                for (const auto& b : bins) {
                    const float sc = b.busy_pct * 1.5f + (b.noise_dbm + 110.0f);
                    if (sc < best_score) { best_score = sc; best_ch = b.channel; }
                }
                char lbl[96];
                std::snprintf(lbl, sizeof(lbl), "Cleanest channel: Ch %d  (%d MHz)", best_ch, 5000 + best_ch * 5);
                if (bf) ImGui::PushFont(bf);
                ImGui::TextColored(tokens::Ok, "%s", lbl);
                if (bf) ImGui::PopFont();
                ImGui::SameLine(0.0f, 16.0f);
                if (PrimaryButton("Use Cleanest Channel", 34.0f, Icon::Check)) {
                    svc_.state.rx_channel.store(best_ch);
                    svc_.radio_rx.set_channel_bw(best_ch, svc_.state.rx_bw_mhz.load());
                    svc_.state.push_toast("RX tuned to Ch " + std::to_string(best_ch), ToastSeverity::Ok);
                }
            } else {
                if (cf) ImGui::PushFont(cf);
                ImGui::TextColored(tokens::TextMuted, "No sweep data yet.");
                if (cf) ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(0.0f, 12.0f));
            const float avail_w = ImGui::GetContentRegionAvail().x;
            const float chart_h = 310.0f;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + avail_w, p0.y + chart_h);
            ImDrawList* cdl = ImGui::GetWindowDrawList();
            cdl->AddRectFilled(p0, p1, Col(tokens::Input), tokens::RadiusInput);
            cdl->AddRect(p0, p1, Col(tokens::Border), tokens::RadiusInput, 0, 1.0f);

            const float plot_x = p0.x + 46.0f;
            const float plot_y = p0.y + 16.0f;
            const float plot_w = std::max(40.0f, avail_w - 46.0f - 16.0f);
            const float plot_h = chart_h - 16.0f - 30.0f;
            const float base_y = plot_y + plot_h;
            for (int i = 0; i <= 4; ++i) {
                const float frac = static_cast<float>(i) / 4.0f;
                const float gy = plot_y + plot_h * (1.0f - frac);
                cdl->AddLine(ImVec2(plot_x, gy), ImVec2(plot_x + plot_w, gy),
                             Col(tokens::Border, i == 0 ? 0.9f : 0.45f), 1.0f);
                char gl[8];
                std::snprintf(gl, sizeof(gl), "%d%%", i * 25);
                DrawB(cdl, cf, ImVec2(p0.x + 10.0f, gy - 7.0f), tokens::TextFaint, gl);
            }
            if (!bins.empty()) {
                const float col_w = plot_w / static_cast<float>(bins.size());
                const float bar_w = std::max(4.0f, col_w - 7.0f);
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                const bool hover_chart = mouse.x >= plot_x && mouse.x <= plot_x + plot_w &&
                                         mouse.y >= plot_y && mouse.y <= base_y;
                int hover_idx = -1;
                if (hover_chart && col_w > 0.0f) {
                    hover_idx = std::clamp(static_cast<int>((mouse.x - plot_x) / col_w), 0, static_cast<int>(bins.size()) - 1);
                }
                for (size_t i = 0; i < bins.size(); ++i) {
                    const auto& b = bins[i];
                    const float norm = std::clamp(b.busy_pct / 100.0f, 0.04f, 1.0f);
                    const float bh = norm * plot_h;
                    const float bx0 = plot_x + static_cast<float>(i) * col_w + (col_w - bar_w) * 0.5f;
                    const float bx1 = bx0 + bar_w;
                    const float by0 = base_y - bh;
                    const ImVec4 col = (b.busy_pct < 20.0f) ? tokens::Ok
                                     : (b.busy_pct < 55.0f) ? tokens::Warn : tokens::Err;
                    cdl->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx1, base_y), Col(col, 0.85f), 3.0f);
                    if (static_cast<int>(i) == hover_idx) {
                        cdl->AddRect(ImVec2(bx0 - 1.0f, by0 - 1.0f), ImVec2(bx1 + 1.0f, base_y + 1.0f),
                                     Col(tokens::Text), 3.0f, 0, 1.5f);
                    }
                    if (col_w >= 24.0f || (i % 2) == 0) {
                        char cl[8];
                        std::snprintf(cl, sizeof(cl), "%u", b.channel);
                        const ImVec2 cs = MeasureB(cf, cl);
                        DrawB(cdl, cf, ImVec2(bx0 + (bar_w - cs.x) * 0.5f, base_y + 6.0f),
                              tokens::TextMuted, cl);
                    }
                }
                if (hover_idx >= 0) {
                    const auto& hb = bins[static_cast<size_t>(hover_idx)];
                    ImGui::SetTooltip("Ch %u   %u MHz\nBusy: %.0f%%\nNoise: %.0f dBm",
                                      hb.channel, hb.freq_mhz, hb.busy_pct, hb.noise_dbm);
                }
            } else {
                const char* ph = "No spectrum data. Run a sweep while the receiver is active.";
                const ImVec2 ps = MeasureB(cf, ph);
                DrawB(cdl, cf, ImVec2(p0.x + (avail_w - ps.x) * 0.5f, p0.y + chart_h * 0.5f - ps.y * 0.5f),
                      tokens::TextMuted, ph);
            }
            ImGui::Dummy(ImVec2(avail_w, chart_h));
        }
        EndCard();
        ImGui::SetCursorPosX(pg.x);
    } else {
        ImGui::SetCursorPosX(pg.x);
        const ImVec2 row = ImGui::GetCursorScreenPos();

        BeginCard("adv_diag_air", ImVec2(cw, 0.0f), tokens::S20, false);
        {
            SectionHeader("Air Unit");
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            KeyValueRow("Sensor", vtx.sensor_name.empty() ? "Auto" : vtx.sensor_name.c_str());
            const std::string enc = std::to_string(static_cast<int>(vtx.air_fps)) + " fps  |  " +
                                    std::to_string(vtx.air_bitrate_kbps) + " kbps  |  drops " +
                                    std::to_string(vtx.waybeam_drop_cnt);
            KeyValueRow("Encoder", enc.c_str());
            KeyValueRow("Radio 0bda:881a", vtx.radio_ready ? "Ready" : "Off");
            char temp_s[64];
            std::snprintf(temp_s, sizeof(temp_s), "%.1f C", vtx.connected ? vtx.soc_temp_c : telem.soc_temp_c);
            KeyValueRow("SoC temp", temp_s);
            KeyValueRow("Watchdog rollbacks", std::to_string(vtx.rollback_cnt).c_str(),
                        (vtx.rollback_cnt > 0 || vtx.rollback_active) ? tokens::Warn : tokens::Text);
            KeyValueRow("Rollback fallback", vtx.rollback_active ? "Active (last_good/known-good)" : "Inactive",
                        vtx.rollback_active ? tokens::Warn : tokens::Text);
            KeyValueRow("RF state", vtx.connected ? (vtx.rf_state.empty() ? "Unknown" : vtx.rf_state.c_str()) : "Offline",
                        vtx.rf_state == "SAFE_MODE" ? tokens::Err : tokens::Text);
            KeyValueRow("Safe fault", vtx.safe_mode_fault.empty() ? "None" : vtx.safe_mode_fault.c_str());
            KeyValueRow("Health committed", vtx.health_committed ? "Yes" : "Pending");
            KeyValueRow("Ring", vtx.ring_attached ? "Attached" : "Detached");
            KeyValueRow("Battery", format_vbat(vtx.lipo_vbat_mv).c_str());
        }
        EndCard();
        const float h_air = LastCardHeight();

        ImGui::SetCursorScreenPos(ImVec2(row.x + cw + gap, row.y));
        BeginCard("adv_diag_rx", ImVec2(cw, 0.0f), tokens::S20, false);
        {
            SectionHeader("Receiver");
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            KeyValueRow("Decoder", hud.decode_backend.c_str());
            char dms[40];
            std::snprintf(dms, sizeof(dms), "%.2f ms", hud.decode_ms);
            KeyValueRow("Decode time", dms);
            KeyValueRow("Frames decoded", std::to_string(hud.frames_decoded).c_str());
            KeyValueRow("AU queue drops", std::to_string(hud.au_queue_drops).c_str());
            char sbi[64];
            std::snprintf(sbi, sizeof(sbi), "%.1f %%", hud.sbi_salvaged_pct);
            KeyValueRow("SBI salvaged", sbi);
            char fecr[64];
            std::snprintf(fecr, sizeof(fecr), "%.2f %%  /  lost %.2f %%", hud.fec_recovered_pct, hud.fec_lost_pct);
            KeyValueRow("RS FEC", fecr);
            const std::string salv = "in " + std::to_string(hud.salvage_pics_in) +
                                     "  out " + std::to_string(hud.salvage_pics_out) +
                                     "  synth " + std::to_string(hud.salvage_first_slice_synth);
            KeyValueRow("libsalvage", salv.c_str());
            KeyValueRow("MSP OSD frames", std::to_string(hud.msp_frames_rx).c_str());
            KeyValueRow("RX packets", std::to_string(hud.rx_packets).c_str());
            KeyValueRow("Corrupted", std::to_string(hud.corrupted_pkts).c_str());
        }
        EndCard();
        const float h_rx = LastCardHeight();

        ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + std::max(h_air, h_rx) + tokens::S16));
        BeginCard("adv_diag_logs", ImVec2(pg.width, 0.0f), tokens::S20, false);
        {
            ImDrawList* ld = ImGui::GetWindowDrawList();
            const ImVec2 hp = ImGui::GetCursorScreenPos();
            const float aw = ImGui::GetContentRegionAvail().x;
            DrawB(ld, hf, hp, tokens::Text, "Ring Log");
            const float copy_w = ButtonWidth("Copy", false);
            const float clear_w = ButtonWidth("Clear", false);
            const float clear_x = hp.x + aw - clear_w;
            const float copy_x = clear_x - 8.0f - copy_w;
            const bool copy_clicked = DrawButtonAt("log_copy", "Copy", ImVec2(copy_x, hp.y - 4.0f),
                                                    ImVec2(copy_w, 30.0f), ButtonVariant::Secondary);
            const bool clear_clicked = DrawButtonAt("log_clear", "Clear", ImVec2(clear_x, hp.y - 4.0f),
                                                     ImVec2(clear_w, 30.0f), ButtonVariant::Secondary);
            ImGui::Dummy(ImVec2(aw, 34.0f));

            std::vector<LogEntry> studio_logs = svc_.state.log.snapshot();
            if (copy_clicked) {
                std::string text;
                for (const auto& line : vtx.vtx_logs) text += "[AIR] " + line + "\n";
                for (const auto& e : studio_logs) text += "[" + e.tag + "] " + e.message + "\n";
                ImGui::SetClipboardText(text.c_str());
                svc_.state.push_toast("Logs copied", ToastSeverity::Ok);
            }
            if (clear_clicked) {
                svc_.state.log.clear();
                {
                    std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
                    svc_.state.vtx.vtx_logs.clear();
                }
                svc_.state.push_toast("Log cleared", ToastSeverity::Info);
            }

            ImGui::PushStyleColor(ImGuiCol_ChildBg, tokens::Input);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(tokens::S20, tokens::S16));
            ImGui::BeginChild("##log_scroll", ImVec2(0.0f, 200.0f), ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_HorizontalScrollbar);
            if (mf) ImGui::PushFont(mf);
            for (const auto& line : vtx.vtx_logs) {
                ImGui::TextColored(tokens::Warn, "[AIR] %s", line.c_str());
            }
            const size_t start = studio_logs.size() > 400 ? studio_logs.size() - 400 : 0;
            for (size_t i = start; i < studio_logs.size(); ++i) {
                const auto& e = studio_logs[i];
                ImVec4 col = tokens::TextMuted;
                if (e.level == LogLevel::Warn) col = tokens::Warn;
                else if (e.level == LogLevel::Error) col = tokens::Err;
                ImGui::TextColored(col, "[%s] %s", e.tag.c_str(), e.message.c_str());
            }
            if (mf) ImGui::PopFont();
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
        EndCard();
        ImGui::SetCursorPosX(pg.x);
    }

    EndPage();
}

} // namespace falcon::ui
