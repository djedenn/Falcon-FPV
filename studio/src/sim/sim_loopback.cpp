#include "sim/sim_loopback.hpp"
#include "falcon_link.h"

#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>

namespace falcon {

namespace {

constexpr size_t kPacketMaxSubblocks = 5;

int find_sc(const uint8_t* buf, size_t len, size_t pos, size_t& sc_len)
{
    for (size_t i = pos; i + 3 < len; ++i) {
        if (buf[i] == 0x00 && buf[i + 1] == 0x00) {
            if (buf[i + 2] == 0x01) {
                sc_len = 3;
                return static_cast<int>(i);
            }
            if (i + 4 <= len && buf[i + 2] == 0x00 && buf[i + 3] == 0x01) {
                sc_len = 4;
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

} // namespace

SimLoopback::SimLoopback(AppState& state, RxPipeline& pipeline)
    : state_(state)
    , pipeline_(pipeline)
{
}

SimLoopback::~SimLoopback()
{
    stop();
}

std::string SimLoopback::find_default_bitstream()
{
    std::vector<std::filesystem::path> candidates;
    if (const char* base = SDL_GetBasePath()) {
        candidates.push_back(std::filesystem::path(base) / "assets" / "sim_multislice.h265");
    }
    candidates.push_back(std::filesystem::path("assets") / "sim_multislice.h265");
    candidates.push_back(std::filesystem::path("studio") / "assets" / "sim_multislice.h265");
#ifdef FALCON_STUDIO_SOURCE_DIR
    candidates.push_back(std::filesystem::path(FALCON_STUDIO_SOURCE_DIR) / "assets" / "sim_multislice.h265");
#endif

    for (const auto& p : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec) && std::filesystem::file_size(p, ec) > 0) {
            return p.string();
        }
    }
    return {};
}

bool SimLoopback::load_bitstream(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        state_.log.error("sim", "Cannot open simulation H.265 stream: " + path);
        return false;
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (raw.size() < 16) {
        state_.log.error("sim", "Simulation H.265 stream is too small");
        return false;
    }

    frames_.clear();
    SimFrame current_frame;
    std::vector<uint8_t> prefix;
    static constexpr uint8_t kSc[4] = {0x00, 0x00, 0x00, 0x01};

    size_t sc_len = 0;
    int pos = find_sc(raw.data(), raw.size(), 0, sc_len);
    while (pos >= 0) {
        const size_t nal_start = static_cast<size_t>(pos) + sc_len;
        size_t next_sc = 0;
        int next = find_sc(raw.data(), raw.size(), nal_start, next_sc);
        const size_t nal_end = (next >= 0) ? static_cast<size_t>(next) : raw.size();

        if (nal_end > nal_start + 1) {
            const uint8_t* nal = raw.data() + nal_start;
            const size_t nal_len = nal_end - nal_start;
            const uint8_t ntype = static_cast<uint8_t>((nal[0] >> 1) & 0x3Fu);

            if (ntype >= 32) {
                // Parameter sets / SEI attach to next VCL slice (matches tx_worker.c)
                if (!current_frame.slices.empty()) {
                    frames_.push_back(std::move(current_frame));
                    current_frame = SimFrame{};
                }
                prefix.insert(prefix.end(), kSc, kSc + 4);
                prefix.insert(prefix.end(), nal, nal + nal_len);
            } else {
                const bool first_slice = (nal_len >= 3) && ((nal[2] & 0x80u) != 0);
                if (first_slice && !current_frame.slices.empty()) {
                    frames_.push_back(std::move(current_frame));
                    current_frame = SimFrame{};
                }
                SimSlice sl;
                sl.is_idr = (ntype >= 16 && ntype <= 21);
                sl.annexb = std::move(prefix);
                prefix.clear();
                sl.annexb.insert(sl.annexb.end(), kSc, kSc + 4);
                sl.annexb.insert(sl.annexb.end(), nal, nal + nal_len);
                current_frame.slices.push_back(std::move(sl));
            }
        }
        if (next < 0) break;
        pos = next;
        sc_len = next_sc;
    }

    if (!current_frame.slices.empty()) {
        frames_.push_back(std::move(current_frame));
    }

    if (frames_.empty()) {
        state_.log.error("sim", "No H.265 slices parsed from " + path);
        return false;
    }

    state_.log.info("sim", "Loaded " + std::to_string(frames_.size()) +
                           " multi-slice H.265 frames (" + path + ")");
    return true;
}

bool SimLoopback::start()
{
    stop();
    const std::string path = find_default_bitstream();
    if (path.empty() || !load_bitstream(path)) {
        return false;
    }
    state_.sim_mode.store(true);
    state_.rx_running.store(true);
    {
        std::lock_guard<std::mutex> lk(state_.metrics_mu);
        state_.hud.sim_mode = true;
        state_.hud.link_active = true;
    }
    running_.store(true);
    worker_ = std::thread(&SimLoopback::worker_loop, this);
    return true;
}

void SimLoopback::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    state_.rx_running.store(false);
}

void SimLoopback::worker_loop()
{
    std::mt19937 rng(0xFA1C0002u);
    std::uniform_int_distribution<int> pct(0, 99);

    uint32_t video_block_id = 1;
    uint32_t telem_block_id = 1;
    uint32_t msp_block_id = 1;
    size_t frame_idx = 0;
    uint64_t total_frames = 0;
    uint8_t subblocks[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
    uint8_t pkt_buf[kPacketMaxSubblocks * FALCON_SUBBLOCK_SIZE];

    auto next_tick = std::chrono::steady_clock::now();
    auto start_tp = next_tick;

    while (running_.load()) {
        const auto& fr = frames_[frame_idx];
        frame_idx = (frame_idx + 1) % frames_.size();
        total_frames++;

        auto emit_packet = [&](const uint8_t* sb_ptr, int sb_count) {
            const size_t pkt_bytes = static_cast<size_t>(sb_count) * FALCON_SUBBLOCK_SIZE;
            std::memcpy(pkt_buf, sb_ptr, pkt_bytes);

            // 5% full packet drops
            if (pct(rng) < 5) {
                return;
            }
            // 10% localized byte corruption inside ONE sub-block
            bool crc_err = false;
            if (pct(rng) < 10) {
                crc_err = true;
                const int victim_sb = static_cast<int>(rng() % static_cast<uint32_t>(sb_count));
                const size_t byte_off = static_cast<size_t>(victim_sb) * FALCON_SUBBLOCK_SIZE +
                                        16u + (rng() % 200u);
                pkt_buf[byte_off] ^= 0x5Au;
                pkt_buf[byte_off + 1] ^= 0xA5u;
            }
            const float rssi = -54.0f + static_cast<float>(static_cast<int>(rng() % 7) - 3);
        (void)rssi;
            const float snr  = 21.0f + static_cast<float>(static_cast<int>(rng() % 5) - 2) * 0.5f;
            pipeline_.feed_packet(pkt_buf, pkt_bytes, crc_err, rssi, snr);
        };

        for (const auto& sl : fr.slices) {
            constexpr uint8_t kFecK = 8;
            constexpr uint8_t kFecN = 10;
            const size_t max_blk = static_cast<size_t>(kFecK) * FALCON_PAYLOAD_SIZE;
            size_t off = 0;
            while (off < sl.annexb.size()) {
                const size_t chunk = std::min(sl.annexb.size() - off, max_blk);
                uint8_t flags = 0;
                if (off == 0) flags |= FALCON_FLAG_SOF;
                if (off + chunk == sl.annexb.size()) flags |= FALCON_FLAG_EOF;
                if (sl.is_idr) flags |= FALCON_FLAG_IDR;

                int n_sb = falcon_block_encode(video_block_id++, FALCON_STREAM_VIDEO, flags,
                                               kFecK, kFecN, 0,
                                               sl.annexb.data() + off, chunk,
                                               subblocks, FALCON_FEC_MAX_N);
                for (int s = 0; s < n_sb; s += static_cast<int>(kPacketMaxSubblocks)) {
                    int cnt = std::min(n_sb - s, static_cast<int>(kPacketMaxSubblocks));
                    emit_packet(subblocks + static_cast<size_t>(s) * FALCON_SUBBLOCK_SIZE, cnt);
                }
                off += chunk;
            }
        }

        // 10 Hz telemetry sub-blocks (every 6 frames @ 60 fps)
        if ((total_frames % 6) == 1) {
            falcon_telemetry_t t{};
            t.magic = FALCON_TELEM_MAGIC;
            t.frame_type = FALCON_FRAME_TYPE_TELEMETRY;
            t.power_mode = FALCON_POWER_MODE_USB_BENCH;
            t.tx_power = 1;
            t.mcs = 1;
            t.bw_mhz = static_cast<uint8_t>(state_.rx_bw_mhz.load());
            t.channel = static_cast<uint8_t>(state_.rx_channel.load());
            t.stbc = 0;
            t.fec_k = 8;
            t.fec_n = 10;
            t.health_committed = 1;
            t.soc_temp_c_x10 = static_cast<int16_t>(540 + static_cast<int>(total_frames % 15));
            t.fps_x10 = 600;
            t.bitrate_kbps = 4500;
            t.waybeam_drop_cnt = 0;
            t.uptime_s = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - start_tp).count());
            t.rollback_cnt = 0;

            uint8_t wire[FALCON_PAYLOAD_SIZE];
            int wlen = falcon_telemetry_encode(&t, wire, sizeof(wire));
            if (wlen > 0) {
                uint8_t t_sb[2 * FALCON_SUBBLOCK_SIZE];
                int n_sb = falcon_block_encode(telem_block_id++, FALCON_STREAM_TELEMETRY,
                                               FALCON_FLAG_TELEMETRY | FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                               1u, 2u, 0, wire, static_cast<size_t>(wlen), t_sb, 2u);
                if (n_sb > 0) {
                    pipeline_.feed_packet(t_sb, static_cast<size_t>(n_sb) * FALCON_SUBBLOCK_SIZE,
                                          false, -52.0f, 22.0f);
                }
            }

            // Synthetic 10 Hz MSP DisplayPort HD OSD feed (simulates physical FC)
            const uint32_t up_s = t.uptime_s;
            char timer_buf[16], vbat_buf[16];
            std::snprintf(timer_buf, sizeof(timer_buf), "FLY %02u:%02u", up_s / 60u, up_s % 60u);
            std::snprintf(vbat_buf, sizeof(vbat_buf), "15.8V 3.95V");
            const std::vector<std::vector<uint8_t>> dp_cmds = {
                MspOsdState::make_clear(),
                MspOsdState::make_write_string(1, 2, 0, "FALCON HD"),
                MspOsdState::make_write_string(1, 41, 0, "ARMED"),
                MspOsdState::make_write_string(17, 2, 0, vbat_buf),
                MspOsdState::make_write_string(17, 40, 0, timer_buf),
                MspOsdState::make_write_string(18, 17, 0, "RSSI -54dBm  LQ 100%"),
                MspOsdState::make_draw_screen(),
            };
            for (const auto& cmd : dp_cmds) {
                uint8_t m_sb[2 * FALCON_SUBBLOCK_SIZE];
                int n_sb = falcon_block_encode(msp_block_id++, FALCON_STREAM_MSP,
                                               FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                               1u, 2u, 0, cmd.data(), cmd.size(), m_sb, 2u);
                if (n_sb > 0) {
                    pipeline_.feed_packet(m_sb, static_cast<size_t>(n_sb) * FALCON_SUBBLOCK_SIZE,
                                          false, -52.0f, 22.0f);
                }
            }
        }

        next_tick += std::chrono::microseconds(16667);
        std::this_thread::sleep_until(next_tick);
    }
}

SimHeadlessReport SimLoopback::run_headless(int num_frames, const std::string& h265_path)
{
    SimHeadlessReport rep;
    const std::string path = h265_path.empty() ? find_default_bitstream() : h265_path;
    if (path.empty() || !load_bitstream(path)) {
        rep.error = "Missing or invalid H.265 simulation bitstream";
        return rep;
    }

    pipeline_.reset();
    std::mt19937 rng(0xFA1C0002u);
    std::uniform_int_distribution<int> pct(0, 99);

    uint32_t video_block_id = 1;
    uint32_t telem_block_id = 1;
    uint32_t msp_block_id = 1;
    uint8_t subblocks[FALCON_FEC_MAX_N * FALCON_SUBBLOCK_SIZE];
    uint8_t pkt_buf[kPacketMaxSubblocks * FALCON_SUBBLOCK_SIZE];

    for (int f = 0; f < num_frames; ++f) {
        const auto& fr = frames_[static_cast<size_t>(f) % frames_.size()];
        rep.frames_streamed++;

        auto emit_packet = [&](const uint8_t* sb_ptr, int sb_count) {
            const size_t pkt_bytes = static_cast<size_t>(sb_count) * FALCON_SUBBLOCK_SIZE;
            std::memcpy(pkt_buf, sb_ptr, pkt_bytes);
            rep.packets_sent++;

            if (pct(rng) < 5) {
                rep.packets_dropped++;
                return;
            }
            bool crc_err = false;
            if (pct(rng) < 10) {
                crc_err = true;
                rep.packets_corrupted++;
                const int victim_sb = static_cast<int>(rng() % static_cast<uint32_t>(sb_count));
                const size_t byte_off = static_cast<size_t>(victim_sb) * FALCON_SUBBLOCK_SIZE +
                                        16u + (rng() % 200u);
                pkt_buf[byte_off] ^= 0x5Au;
                pkt_buf[byte_off + 1] ^= 0xA5u;
            }
            pipeline_.feed_packet(pkt_buf, pkt_bytes, crc_err, -53.0f, 21.5f);
        };

        for (const auto& sl : fr.slices) {
            constexpr uint8_t kFecK = 8;
            constexpr uint8_t kFecN = 10;
            const size_t max_blk = static_cast<size_t>(kFecK) * FALCON_PAYLOAD_SIZE;
            size_t off = 0;
            while (off < sl.annexb.size()) {
                const size_t chunk = std::min(sl.annexb.size() - off, max_blk);
                uint8_t flags = 0;
                if (off == 0) flags |= FALCON_FLAG_SOF;
                if (off + chunk == sl.annexb.size()) flags |= FALCON_FLAG_EOF;
                if (sl.is_idr) flags |= FALCON_FLAG_IDR;

                int n_sb = falcon_block_encode(video_block_id++, FALCON_STREAM_VIDEO, flags,
                                               kFecK, kFecN, 0,
                                               sl.annexb.data() + off, chunk,
                                               subblocks, FALCON_FEC_MAX_N);
                for (int s = 0; s < n_sb; s += static_cast<int>(kPacketMaxSubblocks)) {
                    int cnt = std::min(n_sb - s, static_cast<int>(kPacketMaxSubblocks));
                    emit_packet(subblocks + static_cast<size_t>(s) * FALCON_SUBBLOCK_SIZE, cnt);
                }
                off += chunk;
            }
        }

        if ((f % 6) == 0) {
            falcon_telemetry_t t{};
            t.magic = FALCON_TELEM_MAGIC;
            t.frame_type = FALCON_FRAME_TYPE_TELEMETRY;
            t.power_mode = FALCON_POWER_MODE_USB_BENCH;
            t.tx_power = 1;
            t.mcs = 1;
            t.bw_mhz = 20;
            t.channel = 149;
            t.fec_k = 8;
            t.fec_n = 10;
            t.health_committed = 1;
            t.soc_temp_c_x10 = 542;
            t.fps_x10 = 600;
            t.bitrate_kbps = 4500;
            t.uptime_s = static_cast<uint32_t>(f / 60);

            uint8_t wire[FALCON_PAYLOAD_SIZE];
            int wlen = falcon_telemetry_encode(&t, wire, sizeof(wire));
            if (wlen > 0) {
                uint8_t t_sb[2 * FALCON_SUBBLOCK_SIZE];
                int n_sb = falcon_block_encode(telem_block_id++, FALCON_STREAM_TELEMETRY,
                                               FALCON_FLAG_TELEMETRY | FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                               1u, 2u, 0, wire, static_cast<size_t>(wlen), t_sb, 2u);
                if (n_sb > 0) {
                    pipeline_.feed_packet(t_sb, static_cast<size_t>(n_sb) * FALCON_SUBBLOCK_SIZE,
                                          false, -52.0f, 22.0f);
                }
            }

            const std::vector<std::vector<uint8_t>> dp_cmds = {
                MspOsdState::make_clear(),
                MspOsdState::make_write_string(1, 2, 0, "FALCON HD"),
                MspOsdState::make_write_string(17, 2, 0, "15.8V 3.95V"),
                MspOsdState::make_write_string(18, 17, 0, "RSSI -53dBm  LQ 100%"),
                MspOsdState::make_draw_screen(),
            };
            for (const auto& cmd : dp_cmds) {
                uint8_t m_sb[2 * FALCON_SUBBLOCK_SIZE];
                int n_sb = falcon_block_encode(msp_block_id++, FALCON_STREAM_MSP,
                                               FALCON_FLAG_SOF | FALCON_FLAG_EOF,
                                               1u, 2u, 0, cmd.data(), cmd.size(), m_sb, 2u);
                if (n_sb > 0) {
                    pipeline_.feed_packet(m_sb, static_cast<size_t>(n_sb) * FALCON_SUBBLOCK_SIZE,
                                          false, -53.0f, 21.5f);
                }
            }
        }
    }

    pipeline_.flush();
    {
        std::lock_guard<std::mutex> mlk(state_.metrics_mu);
        rep.frames_decoded = state_.hud.frames_decoded;
        rep.telemetry_rx_count = state_.air_telem.rx_count;
        rep.msp_osd_frames = state_.hud.msp_frames_rx;
        rep.sbi_salvaged_pct = state_.hud.sbi_salvaged_pct;
        rep.fec_recovered_pct = state_.hud.fec_recovered_pct;
        rep.fec_lost_pct = state_.hud.fec_lost_pct;
        rep.first_slice_synthesised = state_.hud.salvage_first_slice_synth;
        rep.avg_decode_ms = state_.hud.decode_ms;
        rep.decode_backend = state_.hud.decode_backend;
    }

    rep.ok = (rep.frames_decoded > 0 &&
              rep.telemetry_rx_count > 0 &&
              rep.msp_osd_frames > 0 &&
              rep.sbi_salvaged_pct > 50.0);
    return rep;
}

} // namespace falcon
