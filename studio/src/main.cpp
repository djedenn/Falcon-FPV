#include "app_state.hpp"
#include "falcon_link.h"
#include "radio/radio_rx.hpp"
#include "radio/spectrum_sweep.hpp"
#include "sim/sim_loopback.hpp"
#include "ui/falcon_logo.hpp"
#include "ui/prefs.hpp"
#include "ui/splash.hpp"
#include "ui/theme.hpp"
#include "ui/ui_shell.hpp"
#include "video/dvr_recorder.hpp"
#include "video/g3_bridge.hpp"
#include "video/rx_pipeline.hpp"
#include "video/salvage_bridge.hpp"
#include "video/video_decoder.hpp"
#include "vtx/vtx_client.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

static void print_usage(const char* prog)
{
    std::printf(
        "Usage: %s [options]\n"
        "  --sim                      Stream synthetic multi-slice H.265 through falcon-link -> libsalvage -> FFmpeg\n"
        "  --sim-headless <N>         Run N simulated frames headlessly and print verification metrics\n"
        "  --rf-diag <seconds>        Run live over-the-air RTL8812AU RX + HW H.265 decode soak and print metrics\n"
        "  --enable-bench-rf          Enable volatile VTX bench_rf (lipo_confirmed=true) during --rf-diag\n"
        "  --sim-drop-pct <pct>       Inject controlled packet drops (0..95%%) during --rf-diag\n"
        "  --capture-rf <path.flc> <seconds>  Record raw received falcon-link SBI blocks to .flc\n"
        "  --replay-flc <path.flc>    Replay a captured .flc offline through SBI/RS/libsalvage/FFmpeg\n"
        "  --g3-bridge <usb|host:port> Forward SBI records to Goggles 3 (USB links-v1 or TCP)\n"
        "  --screenshot-tour <dir>    Capture 1280x720 UI screenshots with simulated video data\n"
        "  --vtx-ip <ip>              Override default VTX IP (default 192.168.1.10)\n"
        "  --vtx-port <port>          Override default VTX HTTP port (default 8080)\n"
        "  --channel <ch>             Initial 5 GHz channel (default 149)\n"
        "  --bw <10|20>               Initial bandwidth in MHz (default 20)\n"
        "  --help                     Show this help\n",
        prog);
}

namespace {

uint32_t PngCrc32(const uint8_t* data, size_t len)
{
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

uint32_t PngAdler32(const uint8_t* data, size_t len)
{
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void PutU32BE(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(v & 0xff));
}

void PutPngChunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data)
{
    PutU32BE(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    const uint32_t crc = PngCrc32(out.data() + start, out.size() - start);
    PutU32BE(out, crc);
}

bool SavePngRGBA(const std::string& path, const uint8_t* rgba, int w, int h, int pitch)
{
    if (!rgba || w <= 0 || h <= 0) return false;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (1 + static_cast<size_t>(w) * 4));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        const uint8_t* row = rgba + static_cast<size_t>(y) * static_cast<size_t>(pitch);
        raw.insert(raw.end(), row, row + static_cast<size_t>(w) * 4);
    }
    std::vector<uint8_t> z;
    z.reserve(raw.size() + raw.size() / 65535 * 5 + 16);
    z.push_back(0x78);
    z.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        const bool final = (pos + n >= raw.size());
        z.push_back(final ? 0x01 : 0x00);
        const uint16_t len = static_cast<uint16_t>(n);
        const uint16_t nlen = static_cast<uint16_t>(~len);
        z.push_back(static_cast<uint8_t>(len & 0xff));
        z.push_back(static_cast<uint8_t>(len >> 8));
        z.push_back(static_cast<uint8_t>(nlen & 0xff));
        z.push_back(static_cast<uint8_t>(nlen >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                 raw.begin() + static_cast<std::ptrdiff_t>(pos + n));
        pos += n;
    }
    const uint32_t ad = PngAdler32(raw.data(), raw.size());
    z.push_back(static_cast<uint8_t>((ad >> 24) & 0xff));
    z.push_back(static_cast<uint8_t>((ad >> 16) & 0xff));
    z.push_back(static_cast<uint8_t>((ad >> 8) & 0xff));
    z.push_back(static_cast<uint8_t>(ad & 0xff));

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    std::vector<uint8_t> ihdr;
    PutU32BE(ihdr, static_cast<uint32_t>(w));
    PutU32BE(ihdr, static_cast<uint32_t>(h));
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    PutPngChunk(png, "IHDR", ihdr);
    PutPngChunk(png, "IDAT", z);
    PutPngChunk(png, "IEND", {});

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(out);
}

bool CaptureScreenshot(SDL_Renderer* renderer, const std::string& path)
{
    SDL_Surface* surf = SDL_RenderReadPixels(renderer, nullptr);
    if (!surf) return false;
    SDL_Surface* conv = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
    SDL_Surface* use = conv ? conv : surf;
    bool ok = false;
    if (use && use->pixels && use->w > 0 && use->h > 0) {
        ok = SavePngRGBA(path, static_cast<const uint8_t*>(use->pixels), use->w, use->h, use->pitch);
    }
    if (conv) SDL_DestroySurface(conv);
    SDL_DestroySurface(surf);
    return ok;
}

void RenderFrame(SDL_Renderer* renderer, falcon::ui::UiShell& shell)
{
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    shell.render();
    ImGui::Render();
    SDL_SetRenderDrawColor(renderer, 9, 9, 11, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
}

struct FlcReplayCtx {
    falcon::RxPipeline* pipeline = nullptr;
    uint64_t records = 0;
    uint64_t bytes = 0;
};

void OnFlcReplayRecord(const uint8_t* payload, size_t len, uint32_t ts_ms, void* user)
{
    auto* ctx = static_cast<FlcReplayCtx*>(user);
    if (!ctx || !ctx->pipeline || !payload || len == 0) return;
    ctx->records++;
    ctx->bytes += len;
    ctx->pipeline->feed_replay_record(payload, len, ts_ms);
}

} // namespace

int main(int argc, char** argv)
{
    bool sim_mode = false;
    int sim_headless_frames = 0;
    int rf_diag_sec = 0;
    bool enable_bench_rf = false;
    float sim_drop_pct = 0.0f;
    std::string vtx_ip = "192.168.1.10";
    uint16_t vtx_port = 8080;
    int channel = 149;
    int bw_mhz = 20;
    std::string tour_dir;
    std::string capture_path;
    int capture_sec = 0;
    std::string replay_path;
    std::string g3_bridge_arg;
    bool g3_bridge_cli = false;
    bool vtx_ip_set = false;
    bool vtx_port_set = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--sim") == 0) {
            sim_mode = true;
        } else if (std::strcmp(argv[i], "--sim-headless") == 0 && i + 1 < argc) {
            sim_headless_frames = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--rf-diag") == 0 && i + 1 < argc) {
            rf_diag_sec = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--enable-bench-rf") == 0) {
            enable_bench_rf = true;
        } else if (std::strcmp(argv[i], "--sim-drop-pct") == 0 && i + 1 < argc) {
            sim_drop_pct = static_cast<float>(std::atof(argv[++i]));
        } else if (std::strcmp(argv[i], "--capture-rf") == 0 && i + 2 < argc) {
            capture_path = argv[++i];
            capture_sec = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--replay-flc") == 0 && i + 1 < argc) {
            replay_path = argv[++i];
        } else if (std::strcmp(argv[i], "--g3-bridge") == 0 && i + 1 < argc) {
            g3_bridge_arg = argv[++i];
            g3_bridge_cli = true;
        } else if (std::strcmp(argv[i], "--screenshot-tour") == 0 && i + 1 < argc) {
            tour_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--vtx-ip") == 0 && i + 1 < argc) {
            vtx_ip = argv[++i];
            vtx_ip_set = true;
        } else if (std::strcmp(argv[i], "--vtx-port") == 0 && i + 1 < argc) {
            vtx_port = static_cast<uint16_t>(std::atoi(argv[++i]));
            vtx_port_set = true;
        } else if (std::strcmp(argv[i], "--channel") == 0 && i + 1 < argc) {
            channel = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--bw") == 0 && i + 1 < argc) {
            bw_mhz = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    falcon::ui::StudioPrefs prefs = falcon::ui::LoadStudioPrefs();
    if (!vtx_ip_set && !prefs.vtx_ip.empty()) vtx_ip = prefs.vtx_ip;
    if (!vtx_port_set) vtx_port = prefs.vtx_port;
    prefs.vtx_ip = vtx_ip;
    prefs.vtx_port = vtx_port;
    if (g3_bridge_cli) {
        falcon::G3BridgeMode gm = falcon::G3BridgeMode::UsbDirect;
        std::string gh = prefs.g3_bridge_host;
        uint16_t gp = prefs.g3_bridge_port;
        if (!falcon::ParseG3Target(g3_bridge_arg, gm, gh, gp)) {
            std::fprintf(stderr, "Invalid --g3-bridge target '%s' (expected 'usb' or host:port)\n",
                         g3_bridge_arg.c_str());
            return 1;
        }
        prefs.g3_bridge_enabled = true;
        prefs.g3_bridge_mode = (gm == falcon::G3BridgeMode::UsbDirect) ? "usb" : "tcp";
        if (gm == falcon::G3BridgeMode::Tcp) {
            prefs.g3_bridge_host = gh;
            prefs.g3_bridge_port = gp;
        }
    } else {
        std::string gh;
        uint16_t gp = 0;
        if (!falcon::ParseG3Endpoint(falcon::FormatG3Endpoint(prefs.g3_bridge_host, prefs.g3_bridge_port), gh, gp)) {
            prefs.g3_bridge_host = "127.0.0.1";
            prefs.g3_bridge_port = 47800;
        }
    }

    falcon::AppState state;
    state.rx_channel.store(channel);
    state.rx_bw_mhz.store(bw_mhz == 10 ? 10 : 20);

    falcon::VideoDecoder decoder(state);
    if (!decoder.init(prefs.hw_decoder)) {
        std::fprintf(stderr, "Failed to initialize FFmpeg HEVC decoder\n");
        return 1;
    }

    falcon::DvrRecorder dvr(state);
    falcon::SalvageBridge bridge(state, decoder, dvr);
    falcon::RxPipeline rx_pipeline(state, bridge);
    falcon::G3BridgeForwarder g3_bridge;
    g3_bridge.set_endpoint(prefs.g3_bridge_host, prefs.g3_bridge_port);
    g3_bridge.set_mode(prefs.g3_bridge_mode == "tcp" ? falcon::G3BridgeMode::Tcp
                                                     : falcon::G3BridgeMode::UsbDirect);
    g3_bridge.set_enabled(prefs.g3_bridge_enabled);
    g3_bridge.start();
    rx_pipeline.set_g3_bridge(&g3_bridge);
    falcon::RadioRx radio_rx(state, rx_pipeline);
    falcon::SpectrumSweep sweep(state, radio_rx);
    falcon::SimLoopback sim(state, rx_pipeline);
    falcon::VtxClient vtx_client(state);
    vtx_client.set_endpoint(vtx_ip, vtx_port);

    if (sim_headless_frames > 0) {
        const auto rep = sim.run_headless(sim_headless_frames);
        std::printf(
            "SIM_HEADLESS_REPORT ok=%d streamed=%llu decoded=%llu backend=\"%s\" "
            "avg_decode_ms=%.3f pkts_sent=%llu pkts_drop=%llu pkts_corrupt=%llu "
            "sbi_salvaged_pct=%.2f fec_rec_pct=%.2f fec_lost_pct=%.2f "
            "first_slice_synth=%llu telem_rx=%llu msp_osd_rx=%llu\n",
            rep.ok ? 1 : 0,
            static_cast<unsigned long long>(rep.frames_streamed),
            static_cast<unsigned long long>(rep.frames_decoded),
            rep.decode_backend.c_str(),
            rep.avg_decode_ms,
            static_cast<unsigned long long>(rep.packets_sent),
            static_cast<unsigned long long>(rep.packets_dropped),
            static_cast<unsigned long long>(rep.packets_corrupted),
            rep.sbi_salvaged_pct,
            rep.fec_recovered_pct,
            rep.fec_lost_pct,
            static_cast<unsigned long long>(rep.first_slice_synthesised),
            static_cast<unsigned long long>(rep.telemetry_rx_count),
            static_cast<unsigned long long>(rep.msp_osd_frames));
        if (!rep.ok && !rep.error.empty()) {
            std::fprintf(stderr, "Headless error: %s\n", rep.error.c_str());
        }
        return rep.ok ? 0 : 2;
    }

    if (!replay_path.empty()) {
        rx_pipeline.reset();
        decoder.reset_diagnostics();
        decoder.start_async();
        FlcReplayCtx rctx;
        rctx.pipeline = &rx_pipeline;
        const long nrec = falcon_flc_replay_file(replay_path.c_str(), OnFlcReplayRecord, &rctx);
        if (nrec < 0) {
            std::fprintf(stderr, "[flc-replay] Invalid or unreadable .flc: %s\n", replay_path.c_str());
            decoder.stop_async();
            return 2;
        }
        rx_pipeline.flush();
        for (int i = 0; i < 40; ++i) {
            if (decoder.decoded_frames() > 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        bool g3_flushed = true;
        if (g3_bridge.enabled()) {
            g3_flushed = g3_bridge.flush(8000);
            const auto gs = g3_bridge.stats();
            g3_flushed = g3_flushed && gs.dropped == 0 && gs.frames_sent == gs.frames_queued;
            g3_bridge.stop();
        }
        const auto g3st = g3_bridge.stats();
        decoder.stop_async();
        const auto dstat = decoder.diag_stats();
        falcon::RxHudMetrics hud{};
        falcon::AirTelemetrySnapshot telem{};
        {
            std::lock_guard<std::mutex> lk(state.metrics_mu);
            hud = state.hud;
            telem = state.air_telem;
        }
        const bool ok = (nrec > 0 && dstat.frames_decoded > 0 && g3_flushed);
        std::printf(
            "FLC_REPLAY_REPORT ok=%d path=\"%s\" records=%ld bytes=%llu decoded=%llu "
            "decode_errors=%llu backend=\"%s\" decode_ms=%.2f blocks_ok=%llu fec_rec=%llu "
            "fec_lost=%llu telem_rx=%llu msp_rx=%llu salvage_out=%llu "
            "g3_enabled=%d g3_endpoint=\"%s\" g3_frames=%llu g3_bytes=%llu g3_dropped=%llu "
            "g3_connects=%llu g3_flushed=%d\n",
            ok ? 1 : 0, replay_path.c_str(), nrec,
            static_cast<unsigned long long>(rctx.bytes),
            static_cast<unsigned long long>(dstat.frames_decoded),
            static_cast<unsigned long long>(dstat.decode_errors),
            decoder.active_backend().c_str(), dstat.mean_decode_ms,
            static_cast<unsigned long long>(hud.blocks_completed),
            static_cast<unsigned long long>(hud.blocks_fec_recovered),
            static_cast<unsigned long long>(hud.blocks_dropped),
            static_cast<unsigned long long>(telem.rx_count),
            static_cast<unsigned long long>(hud.msp_frames_rx),
            static_cast<unsigned long long>(hud.salvage_pics_out),
            g3st.enabled ? 1 : 0, g3st.endpoint.c_str(),
            static_cast<unsigned long long>(g3st.frames_sent),
            static_cast<unsigned long long>(g3st.bytes_sent),
            static_cast<unsigned long long>(g3st.dropped),
            static_cast<unsigned long long>(g3st.connects),
            g3_flushed ? 1 : 0);
        return ok ? 0 : 2;
    }

    if (!capture_path.empty()) {
        if (capture_sec <= 0) capture_sec = 5;
        bool bench_enabled_by_us = false;
        vtx_client.start();
        vtx_client.poll_now();
        if (enable_bench_rf) {
            std::string err;
            if (!vtx_client.set_bench_rf(true, true, err)) {
                std::fprintf(stderr, "[capture-rf] WARNING: bench_rf enable failed: %s\n", err.c_str());
            } else {
                bench_enabled_by_us = true;
                for (int w = 0; w < 40; ++w) {
                    vtx_client.poll_now();
                    std::this_thread::sleep_for(std::chrono::milliseconds(150));
                    std::lock_guard<std::mutex> lk(state.vtx_mu);
                    if (state.vtx.radio_ready && state.vtx.ring_attached) break;
                }
            }
        }
        rx_pipeline.reset();
        const int use_bw = (bw_mhz == 10) ? 10 : 20;
        if (!radio_rx.start(channel, use_bw)) {
            std::fprintf(stderr, "[capture-rf] Failed to start RadioRx\n");
            vtx_client.stop();
            return 2;
        }
        const auto warm0 = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - warm0).count() < 15.0) {
            {
                std::lock_guard<std::mutex> lk(state.metrics_mu);
                if (state.hud.rx_packets > 0) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!rx_pipeline.start_capture(capture_path)) {
            std::fprintf(stderr, "[capture-rf] Cannot open .flc output: %s\n", capture_path.c_str());
            radio_rx.stop();
            vtx_client.stop();
            return 2;
        }
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() <
               static_cast<double>(capture_sec)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const double elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t0).count();
        radio_rx.stop();
        const uint64_t recs = rx_pipeline.stop_capture();
        if (bench_enabled_by_us) {
            std::string err;
            (void)vtx_client.set_bench_rf(false, false, err);
        }
        vtx_client.stop();
        std::error_code ec;
        const uint64_t fbytes = static_cast<uint64_t>(std::filesystem::file_size(capture_path, ec));
        const bool ok = (recs > 0 && !ec);
        std::printf("FLC_CAPTURE_REPORT ok=%d path=\"%s\" seconds=%.2f records=%llu bytes=%llu ch=%d bw_mhz=%d\n",
                    ok ? 1 : 0, capture_path.c_str(), elapsed,
                    static_cast<unsigned long long>(recs),
                    static_cast<unsigned long long>(fbytes), channel, use_bw);
        return ok ? 0 : 2;
    }

    if (rf_diag_sec > 0) {
        bool bench_enabled_by_us = false;
        vtx_client.start();
        vtx_client.poll_now();

        if (enable_bench_rf) {
            std::string err;
            if (!vtx_client.set_bench_rf(true, true, err)) {
                std::fprintf(stderr, "[rf-diag] WARNING: bench_rf enable failed: %s\n", err.c_str());
            } else {
                bench_enabled_by_us = true;
                for (int w = 0; w < 25; ++w) {
                    vtx_client.poll_now();
                    std::this_thread::sleep_for(std::chrono::milliseconds(150));
                    std::lock_guard<std::mutex> lk(state.vtx_mu);
                    if (state.vtx.radio_ready && state.vtx.ring_attached) break;
                }
            }
        }

        if (sim_drop_pct > 0.0f) {
            rx_pipeline.set_sim_drop_pct(sim_drop_pct);
        }

        rx_pipeline.reset();
        decoder.start_async();
        const int use_bw = (bw_mhz == 10) ? 10 : 20;
        if (!radio_rx.start(channel, use_bw)) {
            std::fprintf(stderr, "[rf-diag] Failed to start RadioRx\n");
            decoder.stop_async();
            vtx_client.stop();
            return 2;
        }

        // Wait for devourer RX cold-init + first received Falcon packet before starting soak timer
        const auto t_init0 = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t_init0).count() < 18.0) {
            {
                std::lock_guard<std::mutex> lk(state.metrics_mu);
                if (state.hud.rx_packets > 0) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        decoder.reset_diagnostics();

        const auto t_start = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count() <
               static_cast<double>(rf_diag_sec)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            vtx_client.poll_now();
        }
        const double elapsed_s = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - t_start).count();

        radio_rx.stop();
        rx_pipeline.flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        decoder.stop_async();

        const auto dstat = decoder.diag_stats();
        falcon::RxHudMetrics hud{};
        falcon::AirTelemetrySnapshot telem{};
        falcon::VtxStatusState vtx{};
        {
            std::lock_guard<std::mutex> lk(state.metrics_mu);
            hud = state.hud;
            telem = state.air_telem;
        }
        {
            std::lock_guard<std::mutex> lk(state.vtx_mu);
            vtx = state.vtx;
        }

        if (bench_enabled_by_us) {
            std::string err;
            (void)vtx_client.set_bench_rf(false, false, err);
        }
        vtx_client.stop();

        const double avg_fps = elapsed_s > 0.0
            ? static_cast<double>(dstat.frames_decoded) / elapsed_s
            : 0.0;
        const bool ok = (dstat.frames_decoded > 0 && hud.rx_packets > 0);
        std::printf(
            "RF_DIAG_REPORT ok=%d ch=%d bw_mhz=%d duration_s=%.2f sim_drop_pct=%.1f\n"
            "  lock_ms=%.1f decoded=%llu avg_fps=%.1f backend=\"%s\" "
            "decode_mean_ms=%.2f decode_p95_ms=%.2f decode_errors=%llu au_drops=%llu\n"
            "  interval_p50_ms=%.2f interval_p95_ms=%.2f interval_max_ms=%.2f\n"
            "  rx_pkts=%llu corrupted_pkts=%llu sbi_valid=%llu sbi_salvage_pct=%.2f\n"
            "  blocks_ok=%llu fec_rec=%llu fec_rec_pct=%.2f blocks_lost=%llu loss_pct=%.2f\n"
            "  salvage_in=%llu salvage_out=%llu salvage_damaged=%llu first_slice_synth=%llu trunc_fwd=%llu\n"
            "  rssi_dbm=%.1f snr_db=%.1f rx_bitrate_kbps=%.1f rx_pps=%.1f telem_rx=%llu msp_rx=%llu\n"
            "  vtx_connected=%d vtx_rf_state=\"%s\" vtx_air_fps=%.1f vtx_bitrate_kbps=%u "
            "vtx_soc_temp_c=%.1f vtx_cpu_pct=%.1f vtx_wb_drops=%u\n",
            ok ? 1 : 0, channel, use_bw, elapsed_s, sim_drop_pct,
            dstat.first_frame_ms,
            static_cast<unsigned long long>(dstat.frames_decoded),
            avg_fps,
            decoder.active_backend().c_str(),
            dstat.mean_decode_ms, dstat.p95_decode_ms,
            static_cast<unsigned long long>(dstat.decode_errors),
            static_cast<unsigned long long>(hud.au_queue_drops),
            dstat.p50_interval_ms, dstat.p95_interval_ms, dstat.max_interval_ms,
            static_cast<unsigned long long>(hud.rx_packets),
            static_cast<unsigned long long>(hud.corrupted_pkts),
            static_cast<unsigned long long>(hud.sbi_valid),
            hud.sbi_salvaged_pct,
            static_cast<unsigned long long>(hud.blocks_completed),
            static_cast<unsigned long long>(hud.blocks_fec_recovered),
            hud.fec_recovered_pct,
            static_cast<unsigned long long>(hud.blocks_dropped),
            hud.fec_lost_pct,
            static_cast<unsigned long long>(hud.salvage_pics_in),
            static_cast<unsigned long long>(hud.salvage_pics_out),
            static_cast<unsigned long long>(hud.salvage_pics_damaged),
            static_cast<unsigned long long>(hud.salvage_first_slice_synth),
            static_cast<unsigned long long>(hud.salvage_truncated_fwd),
            hud.rssi_dbm, hud.snr_db, hud.bitrate_kbps, hud.rx_pps,
            static_cast<unsigned long long>(telem.rx_count),
            static_cast<unsigned long long>(hud.msp_frames_rx),
            vtx.connected ? 1 : 0,
            vtx.rf_state.c_str(),
            vtx.air_fps,
            vtx.air_bitrate_kbps,
            vtx.soc_temp_c,
            vtx.cpu_pct,
            vtx.waybeam_drop_cnt);
        return ok ? 0 : 2;
    }

    decoder.start_async();

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    const bool tour = !tour_dir.empty();
    const float content_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    float ui_scale = (content_scale > 0.5f) ? content_scale : 1.0f;
    bool use_window_scale = true;
    if (tour) {
        ui_scale = 1.0f;
        use_window_scale = false;
    } else if (prefs.ui_scale == "100%") {
        ui_scale = 1.0f;
        use_window_scale = false;
    } else if (prefs.ui_scale == "125%") {
        ui_scale = 1.25f;
        use_window_scale = false;
    }

    const int win_w = tour ? 1280 : static_cast<int>(1360 * ui_scale);
    const int win_h = tour ? 720 : static_cast<int>(840 * ui_scale);
    const SDL_WindowFlags win_flags = tour
        ? static_cast<SDL_WindowFlags>(SDL_WINDOW_RESIZABLE)
        : static_cast<SDL_WindowFlags>(SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Window* window = SDL_CreateWindow("Falcon Studio", win_w, win_h, win_flags);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    {
        falcon::ui::LogoImage mark = falcon::ui::load_logo_image("falcon_logo_mark.png");
        if (mark.ok()) {
            if (SDL_Surface* icon_surf = SDL_CreateSurfaceFrom(
                    mark.width, mark.height, SDL_PIXELFORMAT_RGBA32,
                    mark.rgba.data(), mark.width * 4)) {
                SDL_SetWindowIcon(window, icon_surf);
                SDL_DestroySurface(icon_surf);
            }
        } else if (SDL_Surface* icon_surf = SDL_CreateSurfaceFrom(
            falcon::ui::kIconSize, falcon::ui::kIconSize, SDL_PIXELFORMAT_RGBA32,
            const_cast<uint8_t*>(falcon::ui::kIconRgba), falcon::ui::kIconSize * 4)) {
            SDL_SetWindowIcon(window, icon_surf);
            SDL_DestroySurface(icon_surf);
        }
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(renderer, 0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    falcon::ui::apply_monochrome_theme();
    auto fonts = falcon::ui::load_fonts(ui_scale, use_window_scale ? window : nullptr);
    ImGui::GetStyle().ScaleAllSizes(ui_scale);

    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    vtx_client.start();
    if (sim_mode || tour) {
        if (!sim.start()) {
            state.log.error("sim", "Failed to start --sim loopback");
        }
    }

    falcon::ui::StudioServices svc{
        state, radio_rx, sweep, dvr, sim, vtx_client, decoder, g3_bridge, renderer, window, fonts, prefs
    };
    falcon::ui::UiShell shell(svc);

    bool running = true;
    if (tour) {
        std::error_code ec;
        std::filesystem::create_directories(tour_dir, ec);
        struct Shot {
            const char* name;
            falcon::ui::Screen screen;
            int adv_tab;
            int settle_frames;
            bool wait_video;
        };
        {
            shell.tour_set_screen(falcon::ui::Screen::Home, 0);
            shell.tour_begin_splash(0.70f);
            {
                std::lock_guard<std::mutex> lk(state.toast_mu);
                state.toasts.clear();
            }
            for (int f = 0; f < 3; ++f) {
                RenderFrame(renderer, shell);
                SDL_RenderPresent(renderer);
                SDL_Delay(4);
            }
            const std::string sp_path = (std::filesystem::path(tour_dir) / "00_splash.png").string();
            if (CaptureScreenshot(renderer, sp_path)) std::printf("WROTE_SCREENSHOT %s\n", sp_path.c_str());
            else std::fprintf(stderr, "SCREENSHOT_FAILED %s\n", sp_path.c_str());
            SDL_RenderPresent(renderer);
        }
        const Shot shots[] = {
            {"01_home.png", falcon::ui::Screen::Home, 0, 12, false},
            {"02_air_unit.png", falcon::ui::Screen::AirUnit, 0, 14, false},
            {"03_live_monitor.png", falcon::ui::Screen::LiveMonitor, 0, 30, true},
            {"04_advanced_rf.png", falcon::ui::Screen::Advanced, 0, 14, false},
            {"05_advanced_firmware.png", falcon::ui::Screen::Flash, 0, 14, false},
            {"06_settings.png", falcon::ui::Screen::Settings, 0, 14, false},
        };
        for (const auto& shot : shots) {
            shell.tour_set_screen(shot.screen, shot.adv_tab);
            {
                std::lock_guard<std::mutex> lk(state.toast_mu);
                state.toasts.clear();
            }
            for (int f = 0; f < shot.settle_frames; ++f) {
                RenderFrame(renderer, shell);
                SDL_RenderPresent(renderer);
                SDL_Delay(4);
            }
            if (shot.wait_video) {
                for (int k = 0; k < 240 && state.last_uploaded_frame_id == 0; ++k) {
                    RenderFrame(renderer, shell);
                    SDL_RenderPresent(renderer);
                    SDL_Delay(5);
                }
            }
            {
                std::lock_guard<std::mutex> lk(state.toast_mu);
                state.toasts.clear();
            }
            RenderFrame(renderer, shell);
            const std::string out_path = (std::filesystem::path(tour_dir) / shot.name).string();
            const bool ok = CaptureScreenshot(renderer, out_path);
            if (ok) std::printf("WROTE_SCREENSHOT %s\n", out_path.c_str());
            else std::fprintf(stderr, "SCREENSHOT_FAILED %s\n", out_path.c_str());
            SDL_RenderPresent(renderer);
        }
        running = false;
    }

    while (running) {
        bool had_event = false;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            had_event = true;
            ImGui_ImplSDL3_ProcessEvent(&ev);
            if (ev.type == SDL_EVENT_QUIT) running = false;
            if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                ev.window.windowID == SDL_GetWindowID(window)) {
                running = false;
            }
        }
        const uint64_t prev_frame_id = state.last_uploaded_frame_id;
        RenderFrame(renderer, shell);
        SDL_RenderPresent(renderer);
        if (!had_event && state.last_uploaded_frame_id == prev_frame_id) {
            SDL_Delay(1);
        }
    }

    sim.stop();
    radio_rx.stop();
    dvr.stop();
    vtx_client.stop();
    g3_bridge.stop();
    decoder.shutdown();

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
