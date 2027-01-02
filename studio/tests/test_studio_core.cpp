#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "app_state.hpp"
#include "sim/sim_loopback.hpp"
#include "util/falcon_cfg.hpp"
#include "util/sha256.hpp"
#include "video/dvr_recorder.hpp"
#include "video/g3_bridge.hpp"
#include "video/rx_pipeline.hpp"
#include "video/salvage_bridge.hpp"
#include "video/video_decoder.hpp"
#include "vtx/ota_flasher.hpp"
#include "vtx/sd_recovery.hpp"
#include "vtx/vtx_client.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED (%s:%d): %s\n",                    \
                         __FILE__, __LINE__, #expr);                              \
            std::exit(1);                                                         \
        }                                                                         \
    } while (0)

namespace {

void test_config_crc32_and_clamp()
{
    falcon::FalconAirConfig def;
    const uint32_t crc = falcon::compute_config_crc32(def);
    CHECK(crc == 0xaf19024eu);

    const std::string json_str = falcon::config_to_json(def);
    CHECK(json_str.find("\"schema_ver\": 5") != std::string::npos);
    falcon::FalconAirConfig parsed;
    std::string err;
    CHECK(falcon::config_from_json(json_str, parsed, true, false, &err));
    CHECK(parsed.crc32 == 0xaf19024eu);
    CHECK(parsed.schema_ver == 5);

    // Missing schema_ver from an older client defaults to the current schema.
    const std::string no_schema = R"({"channel":149,"bw_mhz":20,"mcs":2,"ldpc":1,"stbc":0,"fec_k":8,"fec_n":10,"flight_tx_power":25})";
    CHECK(falcon::config_from_json(no_schema, parsed, false, true, &err));
    CHECK(parsed.schema_ver == 5);

    // Tamper CRC -> must fail
    const std::string bad_json = R"({"channel":149,"bw_mhz":20,"mcs":1,"ldpc":1,"stbc":0,"fec_k":8,"fec_n":10,"flight_tx_power":25,"crc32":"0xdeadbeef"})";
    CHECK(!falcon::config_from_json(bad_json, parsed, true, true, &err));

    // Mario AIO TX power ceiling clamping
    CHECK(falcon::clamp_flight_tx_power(100, 0) == 45);
    CHECK(falcon::clamp_flight_tx_power(35, 1) == 20);
    CHECK(falcon::clamp_flight_tx_power(0, 0) == 1);
    std::printf("[PASS] test_config_crc32_and_clamp\n");
}

void test_ota_uboot_and_sha256_guards()
{
    const auto tmp = std::filesystem::temp_directory_path() / "falcon_test_ota.bin";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        std::vector<char> data(4096, 'F');
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
    }

    std::string expected_sha;
    uint64_t fsz = 0;
    CHECK(falcon::Sha256::hash_file(tmp.string(), expected_sha, &fsz));
    CHECK(fsz == 4096);
    CHECK(expected_sha.size() == 64);

    // 1. Hard-block U-Boot 0x00000 - 0x50000
    auto r1 = falcon::OtaSafetyValidator::validate(tmp.string(), 0x00000u, 0x50000u);
    CHECK(!r1.ok && r1.uboot_blocked);

    auto r2 = falcon::OtaSafetyValidator::validate(tmp.string(), 0x4FFFFu, 0x10000u);
    CHECK(!r2.ok && r2.uboot_blocked);

    // 2. Hard-block oversize image (> max_size)
    auto r3 = falcon::OtaSafetyValidator::validate(tmp.string(), 0x250000u, 2048u);
    CHECK(!r3.ok && r3.size_exceeded);

    // 3. Hard-block SHA-256 mismatch
    auto r4 = falcon::OtaSafetyValidator::validate(
        tmp.string(), 0x250000u, falcon::kRootfsMaxSize,
        "0000000000000000000000000000000000000000000000000000000000000000");
    CHECK(!r4.ok && r4.sha256_mismatch);

    // 4. Valid rootfs image with matching SHA-256
    auto r5 = falcon::OtaSafetyValidator::validate(
        tmp.string(), 0x250000u, falcon::kRootfsMaxSize, expected_sha);
    CHECK(r5.ok && !r5.uboot_blocked && !r5.size_exceeded && !r5.sha256_mismatch);
    CHECK(falcon::kKernelMaxSize == 0x00200000u);
    CHECK(falcon::kRootfsMaxSize == 0x00800000u);
    CHECK(falcon::mario_aio_partitions()[0].mtd_dev == "/dev/mtd2");
    CHECK(falcon::mario_aio_partitions()[1].mtd_dev == "/dev/mtd3");

    // 5. Hard-block direct /dev/mtd0 or /dev/mtd1 U-Boot / env targets
    falcon::OtaFlashRequest uboot_req;
    uboot_req.image_path = tmp.string();
    uboot_req.partition = {"boot", "/dev/mtd0", 0x00000000u, 0x00040000u};
    uboot_req.lipo_confirmed = true;
    auto ru = falcon::execute_safe_ota_flash(uboot_req, nullptr);
    CHECK(!ru.ok && ru.detail.find("Protected") != std::string::npos);

    // 5. Refuse execute_safe_ota_flash without lipo_confirmed
    falcon::OtaFlashRequest req;
    req.image_path = tmp.string();
    req.partition = falcon::mario_aio_partitions()[1];
    req.lipo_confirmed = false;
    auto rf = falcon::execute_safe_ota_flash(req, nullptr);
    CHECK(!rf.ok && rf.detail.find("LiPo") != std::string::npos);

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    std::printf("[PASS] test_ota_uboot_and_sha256_guards\n");
}

void test_sd_recovery_files()
{
    const auto sd_dir = std::filesystem::temp_directory_path() / "falcon_test_sd";
    std::error_code ec;
    std::filesystem::create_directories(sd_dir, ec);

    std::string out_file, err;
    CHECK(falcon::write_recovery_safe_mode_marker(sd_dir.string(), out_file, err));
    CHECK(std::filesystem::exists(sd_dir / "FALCON_SAFE_MODE"));

    CHECK(falcon::write_recovery_reset_marker(sd_dir.string(), out_file, err));
    CHECK(std::filesystem::exists(sd_dir / "FALCON_RESET"));
    CHECK(std::filesystem::exists(sd_dir / "FALCON_RESET.txt"));

    falcon::FalconAirConfig cfg;
    cfg.channel = 157;
    cfg.bw_mhz = 10;
    cfg.flight_tx_power = 40;
    CHECK(falcon::write_recovery_falcon_json(sd_dir.string(), cfg, out_file, err));

    std::ifstream jf(sd_dir / "falcon.json");
    std::string content((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>());
    jf.close();

    falcon::FalconAirConfig loaded;
    CHECK(falcon::config_from_json(content, loaded, true, false, &err));
    CHECK(loaded.channel == 157 && loaded.bw_mhz == 10 && loaded.flight_tx_power == 40);

    std::filesystem::remove_all(sd_dir, ec);
    std::printf("[PASS] test_sd_recovery_files\n");
}

void test_find_latest_falcon_bundle()
{
    const auto b = falcon::find_latest_falcon_bundle();
    if (!b.found) {
        std::printf("[PASS] test_find_latest_falcon_bundle (skipped: out/star6e not built yet)\n");
        return;
    }
    CHECK(b.files.size() >= 3);
    CHECK(!b.config_path.empty());
    CHECK(std::filesystem::exists(b.config_path));
    std::printf("[PASS] test_find_latest_falcon_bundle (%zu files @ %s)\n",
                b.files.size(), b.bundle_dir.c_str());
}

void test_sim_loopback_pipeline()
{
    const std::string bs = falcon::SimLoopback::find_default_bitstream();
    CHECK(!bs.empty());

    falcon::AppState state;
    falcon::VideoDecoder dec(state);
    CHECK(dec.init(true));
    falcon::DvrRecorder dvr(state);
    falcon::SalvageBridge bridge(state, dec, dvr);
    falcon::RxPipeline rx(state, bridge);
    falcon::SimLoopback sim(state, rx);

    const auto rep = sim.run_headless(90, bs);
    std::printf("[SIM] backend=%s decoded=%llu/%llu sbi=%.1f%% fec_rec=%.2f%% telem=%llu synth=%llu\n",
                rep.decode_backend.c_str(),
                static_cast<unsigned long long>(rep.frames_decoded),
                static_cast<unsigned long long>(rep.frames_streamed),
                rep.sbi_salvaged_pct,
                rep.fec_recovered_pct,
                static_cast<unsigned long long>(rep.telemetry_rx_count),
                static_cast<unsigned long long>(rep.first_slice_synthesised));

    CHECK(rep.ok);
    CHECK(rep.frames_decoded >= 60);
    CHECK(rep.telemetry_rx_count >= 10);
    CHECK(rep.msp_osd_frames >= 10);
    CHECK(rep.sbi_salvaged_pct > 50.0);
    CHECK(state.osd.snapshot().has_content);
    std::printf("[PASS] test_sim_loopback_pipeline\n");
}

void test_unified_presets_and_msp_osd()
{
    const auto& presets = falcon::unified_presets();
    CHECK(presets.size() == 11);
    CHECK(presets[0].id == "racing");
    CHECK(presets[1].id == "balanced" && presets[1].size == "1920x1080" && presets[1].fps == 90);
    CHECK(presets[3].id == "long_range" && presets[3].bw_mhz == 10);
    CHECK(presets[4].id == "g3_sdr" && presets[4].bw_mhz == 10 && presets[4].mcs == 2 &&
          presets[4].ldpc == 1 && presets[4].stbc == 0 && presets[4].fps == 100 &&
          presets[4].bitrate_kbps == 5200 && presets[4].slice_count == 1 &&
          presets[4].roi_qp == -5 && presets[4].gop_size == 0.5 &&
          presets[4].qp_delta == -5 && presets[4].txp == 35 &&
          presets[4].min_qp == 20 && presets[4].max_qp == 42 && presets[4].noise_level == 0 &&
          presets[4].fec_k == 30 && presets[4].fec_n == 35);
    CHECK(presets[5].id == "g3_sdr_1080" && presets[5].size == "1920x1080" &&
          presets[5].bw_mhz == 10 && presets[5].mcs == 2 && presets[5].ldpc == 1 &&
          presets[5].stbc == 0 && presets[5].fps == 60 && presets[5].bitrate_kbps == 4800 &&
          presets[5].slice_count == 1 && !presets[5].roi_enabled && presets[5].roi_qp == 0 &&
          presets[5].gop_size == 1.0 && presets[5].qp_delta == 0 && presets[5].txp == 35 &&
          presets[5].min_qp == 0 && presets[5].max_qp == 0 && presets[5].noise_level == 0 &&
          presets[5].fec_k == 48 && presets[5].fec_n == 58);
    CHECK(presets[6].id == "g3_sdr_1080p100" && presets[6].size == "1920x1080" &&
          presets[6].bw_mhz == 10 && presets[6].mcs == 3 && presets[6].ldpc == 1 &&
          presets[6].stbc == 0 && presets[6].fps == 100 && presets[6].bitrate_kbps == 6400 &&
          presets[6].slice_count == 1 && presets[6].roi_qp == -5 && presets[6].gop_size == 0.5 &&
          presets[6].qp_delta == -6 && presets[6].txp == 18 &&
          presets[6].min_qp == 20 && presets[6].max_qp == 42 && presets[6].noise_level == 0 &&
          presets[6].fec_k == 40 && presets[6].fec_n == 46);
    CHECK(presets[7].id == "g3_sdr_1080p100_hq" && presets[7].size == "1920x1080" &&
          presets[7].bw_mhz == 10 && presets[7].mcs == 4 && presets[7].ldpc == 1 &&
          presets[7].stbc == 0 && presets[7].fps == 100 && presets[7].bitrate_kbps == 7500 &&
          presets[7].slice_count == 1 && presets[7].roi_qp == -5 && presets[7].gop_size == 0.5 &&
          presets[7].qp_delta == -6 && presets[7].txp == 15 &&
          presets[7].min_qp == 20 && presets[7].max_qp == 42 && presets[7].noise_level == 0 &&
          presets[7].fec_k == 40 && presets[7].fec_n == 46);
    CHECK(presets[8].id == "g3_sdr_1080p90" && presets[8].size == "1920x1080" &&
          presets[8].bw_mhz == 10 && presets[8].mcs == 3 && presets[8].ldpc == 1 &&
          presets[8].stbc == 0 && presets[8].fps == 90 && presets[8].bitrate_kbps == 6200 &&
          presets[8].slice_count == 1 && presets[8].roi_qp == -5 && presets[8].gop_size == 0.5 &&
          presets[8].qp_delta == -6 && presets[8].txp == 18 &&
          presets[8].min_qp == 20 && presets[8].max_qp == 42 && presets[8].noise_level == 0 &&
          presets[8].fec_k == 40 && presets[8].fec_n == 46);
    CHECK(presets[9].id == "g3_sdr_race" && presets[9].size == "1280x720" &&
          presets[9].bw_mhz == 10 && presets[9].mcs == 2 && presets[9].ldpc == 1 &&
          presets[9].stbc == 0 && presets[9].fps == 100 && presets[9].bitrate_kbps == 5200 &&
          presets[9].slice_count == 1 && presets[9].roi_qp == -5 && presets[9].gop_size == 0.5 &&
          presets[9].qp_delta == -5 && presets[9].txp == 35 &&
          presets[9].min_qp == 20 && presets[9].max_qp == 42 && presets[9].noise_level == 0 &&
          presets[9].fec_k == 30 && presets[9].fec_n == 35);
    CHECK(presets[10].id == "g3_sdr_lr" && presets[10].size == "1280x720" &&
          presets[10].bw_mhz == 10 && presets[10].mcs == 1 && presets[10].ldpc == 1 &&
          presets[10].stbc == 0 && presets[10].fps == 60 && presets[10].bitrate_kbps == 3200 &&
          presets[10].slice_count == 1 && presets[10].roi_qp == -5 && presets[10].gop_size == 0.5 &&
          presets[10].qp_delta == -6 && presets[10].txp == 40 &&
          presets[10].min_qp == 20 && presets[10].max_qp == 42 && presets[10].noise_level == 0 &&
          presets[10].fec_k == 30 && presets[10].fec_n == 36);
    CHECK(falcon::find_unified_preset("g3_sdr") != nullptr);
    CHECK(falcon::find_unified_preset("g3_sdr_1080") != nullptr);
    CHECK(falcon::find_unified_preset("g3_sdr_1080p100") != nullptr);
    CHECK(falcon::find_unified_preset("g3_sdr_1080p100_hq") != nullptr);
    CHECK(falcon::find_unified_preset("g3_sdr_1080p90") != nullptr);
    CHECK(falcon::find_unified_preset("g3_sdr_race") != nullptr);
    CHECK(falcon::find_unified_preset("g3_sdr_lr") != nullptr);
    CHECK(falcon::unified_preset_index("g3_sdr") == 4);
    CHECK(falcon::unified_preset_index("g3_sdr_1080") == 5);
    CHECK(falcon::unified_preset_index("g3_sdr_1080p100") == 6);
    CHECK(falcon::unified_preset_index("g3_sdr_1080p100_hq") == 7);
    CHECK(falcon::unified_preset_index("g3_sdr_1080p90") == 8);
    CHECK(falcon::unified_preset_index("g3_sdr_race") == 9);
    CHECK(falcon::unified_preset_index("g3_sdr_lr") == 10);
    CHECK(falcon::unified_preset_index("custom") == falcon::custom_preset_index());
    CHECK(falcon::custom_preset_index() == 11);

    for (const auto& p : presets) {
        falcon::FalconAirConfig cfg;
        CHECK(falcon::apply_preset_to_rf_config(p.id, cfg));
        std::string err;
        CHECK(falcon::validate_config(cfg, false, &err));
        if (p.txp != 0) CHECK(cfg.flight_tx_power == p.txp);
    }

    falcon::MspOsdState osd;
    auto c1 = falcon::MspOsdState::make_clear();
    auto c2 = falcon::MspOsdState::make_write_string(2, 5, 0, "FALCON");
    auto c3 = falcon::MspOsdState::make_draw_screen();
    osd.feed_displayport(c1.data(), c1.size());
    osd.feed_displayport(c2.data(), c2.size());
    osd.feed_displayport(c3.data(), c3.size());
    const auto snap = osd.snapshot();
    CHECK(snap.has_content && snap.draw_count == 1);
    CHECK(snap.grid[2 * falcon::MspOsdState::kCols + 5] == 'F');
    std::printf("[PASS] test_unified_presets_and_msp_osd\n");
}

void test_async_decoder_pipeline()
{
    const std::string bs = falcon::SimLoopback::find_default_bitstream();
    CHECK(!bs.empty());

    falcon::AppState state;
    falcon::VideoDecoder dec(state);
    CHECK(dec.init(true));
    dec.start_async();

    falcon::DvrRecorder dvr(state);
    falcon::SalvageBridge bridge(state, dec, dvr);
    falcon::RxPipeline rx(state, bridge);
    falcon::SimLoopback sim(state, rx);

    CHECK(sim.start());
    for (int i = 0; i < 100 && dec.decoded_frames() < 12; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    sim.stop();
    const uint64_t decoded = dec.decoded_frames();
    dec.stop_async();
    std::printf("[ASYNC] backend=%s decoded=%llu\n",
                dec.active_backend().c_str(),
                static_cast<unsigned long long>(decoded));
    CHECK(decoded >= 12);
    std::printf("[PASS] test_async_decoder_pipeline\n");
}

void test_vtx_status_parse_and_preset_capabilities()
{
    falcon::VtxStatusState prev;
    prev.connected = true;
    prev.ever_connected = true;
    prev.disconnect_count = 3;
    prev.fw_commit = "stale";
    const std::string body = R"({
        "ok": true,
        "data": {
            "fw_version": "1.0.0",
            "fw_commit": "a3d5809",
            "fw_build_time": "2026-12-21T22:00:00Z",
            "fw_dirty": false,
            "manifest_commit": "a3d5809",
            "manifest_build_time": "2026-12-21T22:00:00Z",
            "manifest_version": "1.0.0",
            "manifest_found": true,
            "supported_presets": ["racing", "g3_sdr", "g3_sdr_race", "g3_sdr_lr"],
            "active_preset": "g3_sdr_lr",
            "preset": "g3_sdr_lr",
            "power_mode": "USB_BENCH",
            "rf_state": "USB_SAFE_OFF",
            "lipo_vbat_mv": 15400,
            "rollback_cnt": 1,
            "rollback_active": true,
            "config_revision": 4,
            "uptime_s": 12,
            "last_ota_status": {
                "state": "applied_verified",
                "ok": true,
                "boot_verified": true,
                "partition": "rootfs",
                "image_commit": "a3d5809",
                "message": "Booted flashed image a3d5809",
                "error": ""
            }
        }
    })";
    bool parsed_ok = false;
    auto next = falcon::parse_vtx_status_json(body, prev, &parsed_ok);
    CHECK(parsed_ok);
    CHECK(next.fw_commit == "a3d5809");
    CHECK(next.fw_build_time == "2026-12-21T22:00:00Z");
    CHECK(!next.fw_dirty);
    CHECK(next.manifest_commit == "a3d5809");
    CHECK(next.supported_presets.size() == 4);
    CHECK(next.active_preset == "g3_sdr_lr");
    CHECK(next.last_ota_state == "applied_verified");
    CHECK(next.last_ota_boot_verified);
    CHECK(next.last_ota_image_commit == "a3d5809");
    CHECK(next.ever_connected && next.disconnect_count == 3);
    CHECK(next.lipo_vbat_mv == 15400);
    CHECK(next.rollback_active);
    CHECK(falcon::format_vbat(0) == "N/A (no FC)");
    CHECK(falcon::format_vbat(15400) == "15.4 V");
    CHECK(falcon::format_vbat(16400) == "16.4 V");

    CHECK(falcon::preset_supported_by_vtx("g3_sdr_lr", next.supported_presets));
    CHECK(!falcon::preset_supported_by_vtx("g3_sdr_1080", next.supported_presets));
    CHECK(falcon::preset_supported_by_vtx("custom", next.supported_presets));
    CHECK(falcon::preset_supported_by_vtx("anything", {})); // legacy firmware: let VTX answer
    CHECK(falcon::format_running_fw(next) == "a3d5809 (2026-12-21T22:00:00Z)");

    const auto up = falcon::compare_running_vs_selected(next, "a3d5809", "2026-12-21T22:00:00Z");
    CHECK(up.relation == falcon::FirmwareRelation::UpToDate && up.label == "Up to date");
    const auto upd = falcon::compare_running_vs_selected(next, "deadbeef", "2026-12-21T23:00:00Z");
    CHECK(upd.relation == falcon::FirmwareRelation::UpdateAvailable && upd.label == "Update available");
    next.manifest_commit = "deadbeef";
    const auto mis = falcon::compare_running_vs_selected(next, "deadbeef", "");
    CHECK(mis.relation == falcon::FirmwareRelation::Mismatch && mis.label == "Mismatch");
    std::printf("[PASS] test_vtx_status_parse_and_preset_capabilities\n");
}

void test_vtx_sync_and_rollback()
{
    // 1. Rollback with new revision MUST overwrite dirty draft & sync RX
    const auto rb = falcon::evaluate_vtx_sync(
        true, true, 2, 3, "ROLLED_BACK", "racing", "Simulated failure", true, false);
    CHECK(rb.overwrite_draft && rb.sync_rx);
    CHECK(rb.toast_sev == falcon::ToastSeverity::Err);
    CHECK(rb.toast.find("Rolled back to Racing") != std::string::npos);

    // 2. Apply timeout MUST force draft overwrite & RX sync even if draft was dirty
    const auto to = falcon::evaluate_vtx_sync(
        true, true, 2, 2, "IDLE", "balanced", "", true, true);
    CHECK(to.overwrite_draft && to.sync_rx);
    CHECK(to.toast_sev == falcon::ToastSeverity::Warn);
    CHECK(to.toast.find("Balanced") != std::string::npos);

    // 3. Reconnect MUST resync UI & RX
    const auto rc = falcon::evaluate_vtx_sync(
        false, true, 1, 2, "IDLE", "long_range", "", false, false);
    CHECK(rc.overwrite_draft && rc.sync_rx);

    // 4. Silent VTX revision change updates clean UI, preserves dirty draft
    const auto clean = falcon::evaluate_vtx_sync(
        true, true, 2, 3, "IDLE", "detail", "", false, false);
    CHECK(clean.overwrite_draft && clean.sync_rx);
    const auto dirty = falcon::evaluate_vtx_sync(
        true, true, 2, 3, "IDLE", "detail", "", true, false);
    CHECK(!dirty.overwrite_draft && !dirty.sync_rx);

    std::printf("[PASS] test_vtx_sync_and_rollback\n");
}

void test_malformed_msp_osd()
{
    falcon::MspOsdState osd;
    auto feed = [&](std::vector<uint8_t> v) { osd.feed_displayport(v.data(), v.size()); };
    feed({2});
    feed({3, 20, 0, 0, 'X'});                   // row 20 (> 19)
    feed({3, 255, 255, 0, 'X', 'Y'});           // row/col 255
    feed({3, 0, 53, 0, 'X'});                   // col 53 (> 52)
    feed({3, 0, 255, 0, 'X'});
    feed({3});                                  // short frames
    feed({3, 1});
    feed({3, 1, 2});
    feed({3, 1, 2, 0});                         // no chars
    feed({4});
    auto snap = osd.snapshot();
    CHECK(!snap.has_content);
    for (char c : snap.grid) CHECK(c == ' ');
    // empty / zero frames are ignored without touching the canvas
    osd.feed_displayport(nullptr, 0);
    osd.feed_displayport(nullptr, 10);
    feed({4});

    // string longer than the row clips at col 52 and never wraps
    feed({2});
    std::vector<uint8_t> long_ws = {3, 19, 51, 0, 'A', 'B', 'C', 'D', 'E'};
    feed(long_ws);
    feed({3, 1, 0, 0, 'A', 0, 'B'});            // embedded NUL stops this string
    feed({3, 0, 0, 0, 0x01, 0x7F, 0xFF, 'O', 'K'});
    feed({4});
    snap = osd.snapshot();
    CHECK(snap.has_content);
    CHECK(snap.grid[19 * falcon::MspOsdState::kCols + 51] == 'A');
    CHECK(snap.grid[19 * falcon::MspOsdState::kCols + 52] == 'B');
    CHECK(snap.grid[1 * falcon::MspOsdState::kCols + 0] == 'A');
    CHECK(snap.grid[1 * falcon::MspOsdState::kCols + 2] == ' ');
    CHECK(snap.grid[0 * falcon::MspOsdState::kCols + 0] == ' ');
    CHECK(snap.grid[0 * falcon::MspOsdState::kCols + 2] == ' ');
    CHECK(snap.grid[0 * falcon::MspOsdState::kCols + 3] == 'O');
    CHECK(snap.grid[0 * falcon::MspOsdState::kCols + 4] == 'K');

    // random malformed DisplayPort frames: canvas always stays printable, no crash
    uint32_t rng = 0x13579BDFu;
    for (int it = 0; it < 2500; it++) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        std::vector<uint8_t> f(1 + (rng % 242u));
        for (auto& b : f) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            b = static_cast<uint8_t>(rng);
        }
        if ((it % 9) == 0) f[0] = static_cast<uint8_t>(rng % 5u);   // bias to valid subcommands
        osd.feed_displayport(f.data(), f.size());
        if ((it % 250) == 0) {
            const auto s = osd.snapshot();
            for (char c : s.grid) CHECK(c == ' ' || (c >= 32 && c < 127));
        }
    }
    feed({1});                                   // release
    snap = osd.snapshot();
    CHECK(!snap.has_content);
    for (char c : snap.grid) CHECK(c == ' ');
    std::printf("[PASS] test_malformed_msp_osd\n");
}

#ifdef _WIN32
using tsock_t = SOCKET;
constexpr tsock_t kBadSock = INVALID_SOCKET;
inline void tclose(tsock_t s) { closesocket(s); }
#else
using tsock_t = int;
constexpr tsock_t kBadSock = -1;
inline void tclose(tsock_t s) { ::close(s); }
#endif

bool tsock_recv_exact(tsock_t s, uint8_t* out, size_t n)
{
    size_t got = 0;
    while (got < n) {
        int r = recv(s, reinterpret_cast<char*>(out + got), static_cast<int>(n - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

tsock_t tsock_accept_timeout(tsock_t ls, int timeout_ms)
{
#ifdef _WIN32
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(ls, &rfds);
    TIMEVAL tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (select(0, &rfds, nullptr, nullptr, &tv) <= 0) return kBadSock;
    return accept(ls, nullptr, nullptr);
#else
    struct pollfd pfd{};
    pfd.fd = ls;
    pfd.events = POLLIN;
    if (poll(&pfd, 1, timeout_ms) <= 0) return kBadSock;
    return accept(ls, nullptr, nullptr);
#endif
}

void tsock_set_recv_timeout(tsock_t s, int ms)
{
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv{};
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

uint32_t read_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void expect_g3_frame(tsock_t cs, const std::vector<uint8_t>& payload, uint32_t ts)
{
    uint8_t hdr[8];
    CHECK(tsock_recv_exact(cs, hdr, sizeof hdr));
    CHECK(read_be32(hdr) == payload.size());
    CHECK(read_be32(hdr + 4) == ts);
    std::vector<uint8_t> got(payload.size());
    CHECK(tsock_recv_exact(cs, got.data(), got.size()));
    CHECK(got == payload);
}

void test_g3_bridge_forwarder()
{
    std::string host;
    uint16_t port = 0;
    CHECK(falcon::ParseG3Endpoint("127.0.0.1:47800", host, port));
    CHECK(host == "127.0.0.1" && port == 47800);
    CHECK(falcon::ParseG3Endpoint("[::1]:9000", host, port) && host == "::1" && port == 9000);
    CHECK(falcon::FormatG3Endpoint("127.0.0.1", 47800) == "127.0.0.1:47800");
    CHECK(!falcon::ParseG3Endpoint("", host, port));
    CHECK(!falcon::ParseG3Endpoint("nohost", host, port));
    CHECK(!falcon::ParseG3Endpoint(":1", host, port));
    CHECK(!falcon::ParseG3Endpoint("host:0", host, port));
    CHECK(!falcon::ParseG3Endpoint("host:65536", host, port));
    CHECK(!falcon::ParseG3Endpoint("host:abc", host, port));

    tsock_t ls = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(ls != kBadSock);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(ls, reinterpret_cast<struct sockaddr*>(&addr), sizeof addr) == 0);
    CHECK(listen(ls, 4) == 0);
#ifdef _WIN32
    int alen = sizeof addr;
#else
    socklen_t alen = sizeof addr;
#endif
    CHECK(getsockname(ls, reinterpret_cast<struct sockaddr*>(&addr), &alen) == 0);
    const uint16_t lport = ntohs(addr.sin_port);
    CHECK(lport > 0);

    falcon::G3BridgeForwarder fwd;
    fwd.set_mode(falcon::G3BridgeMode::Tcp);
    fwd.set_endpoint("127.0.0.1", lport);
    fwd.set_enabled(true);
    fwd.start();
    tsock_t cs = tsock_accept_timeout(ls, 3000);
    CHECK(cs != kBadSock);
    tsock_set_recv_timeout(cs, 3000);

    std::vector<uint8_t> p1(256), p2(512), p3(256);
    for (size_t i = 0; i < p1.size(); i++) p1[i] = static_cast<uint8_t>(i * 3 + 1);
    for (size_t i = 0; i < p2.size(); i++) p2[i] = static_cast<uint8_t>(i * 5 + 7);
    for (size_t i = 0; i < p3.size(); i++) p3[i] = static_cast<uint8_t>(255 - i);
    fwd.send_frame(p1.data(), 100, 1);           // <256: ignored
    fwd.send_frame(p1.data(), p1.size(), 111);
    fwd.send_frame(p2.data(), p2.size(), 222);
    fwd.send_frame(p3.data(), p3.size(), 0xFFFFFFFFu);
    expect_g3_frame(cs, p1, 111);
    expect_g3_frame(cs, p2, 222);
    expect_g3_frame(cs, p3, 0xFFFFFFFFu);

    // disconnect + automatic reconnect: next frame is resent on a fresh connection
    tclose(cs);
    bool saw_disconnect = false;
    for (int i = 0; i < 100 && !saw_disconnect; i++) {
        if (fwd.stats().disconnects >= 1) { saw_disconnect = true; break; }
        fwd.send_frame(p1.data(), p1.size(), 250 + static_cast<uint32_t>(i));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(saw_disconnect);
    tsock_t cs2 = tsock_accept_timeout(ls, 3000);
    CHECK(cs2 != kBadSock);
    tsock_set_recv_timeout(cs2, 3000);
    fwd.send_frame(p1.data(), p1.size(), 333);
    // drain any frames queued around the disconnect until a fresh marked frame arrives
    bool saw_marker = false;
    for (int k = 0; k < 12 && !saw_marker; k++) {
        uint8_t hdr[8];
        CHECK(tsock_recv_exact(cs2, hdr, sizeof hdr));
        const uint32_t flen = read_be32(hdr);
        const uint32_t fts = read_be32(hdr + 4);
        CHECK(flen == 256 || flen == 512);
        std::vector<uint8_t> body(flen);
        CHECK(tsock_recv_exact(cs2, body.data(), body.size()));
        if (fts == 333) { saw_marker = true; CHECK(body == p1); }
    }
    CHECK(saw_marker);
    tclose(cs2);
    tclose(ls);
    fwd.stop();

    // bounded queue against an unreachable endpoint: enqueue never blocks, excess drops
    tsock_t tmp = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(tmp != kBadSock);
    struct sockaddr_in a2{};
    a2.sin_family = AF_INET;
    a2.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a2.sin_port = 0;
    CHECK(bind(tmp, reinterpret_cast<struct sockaddr*>(&a2), sizeof a2) == 0);
#ifdef _WIN32
    int a2len = sizeof a2;
#else
    socklen_t a2len = sizeof a2;
#endif
    CHECK(getsockname(tmp, reinterpret_cast<struct sockaddr*>(&a2), &a2len) == 0);
    const uint16_t dead_port = ntohs(a2.sin_port);
    tclose(tmp);
    falcon::G3BridgeForwarder dead;
    dead.set_mode(falcon::G3BridgeMode::Tcp);
    dead.set_endpoint("127.0.0.1", dead_port);
    dead.set_enabled(true);
    dead.start();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 17000; i++) dead.send_frame(p1.data(), p1.size(), static_cast<uint32_t>(i));
    const double enqueue_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const auto ds = dead.stats();
    CHECK(ds.queued == 16384 && ds.dropped >= 616);
    CHECK(enqueue_ms < 1500.0);
    CHECK(!dead.flush(60));
    dead.set_enabled(false);
    CHECK(dead.stats().queued == 0);
    CHECK(dead.flush(50));
    dead.stop();
    std::printf("[PASS] test_g3_bridge_forwarder (framing, reconnect, bounded non-blocking queue %.1f ms)\n", enqueue_ms);
}

void test_g3_tglink_protocol_and_usb_mode()
{
    falcon::G3BridgeMode mode = falcon::G3BridgeMode::Tcp;
    std::string host;
    uint16_t port = 0;
    CHECK(falcon::ParseG3Target("usb", mode, host, port) && mode == falcon::G3BridgeMode::UsbDirect);
    CHECK(falcon::ParseG3Target("USB_DIRECT", mode, host, port) && mode == falcon::G3BridgeMode::UsbDirect);
    CHECK(falcon::ParseG3Target("usb_bulk", mode, host, port) && mode == falcon::G3BridgeMode::UsbDirect);
    CHECK(falcon::ParseG3Target("127.0.0.1:47800", mode, host, port) &&
          mode == falcon::G3BridgeMode::Tcp && host == "127.0.0.1" && port == 47800);
    CHECK(!falcon::ParseG3Target("invalid", mode, host, port));

    // Verify SDK 1.5.0 links-v1 8-byte frame header and protobuf tags.
    auto hello = falcon::tglink::EncodeHello("falcon-studio 2.0");
    auto hfrm = falcon::tglink::WrapFrame(0u, hello.data(), hello.size());
    CHECK(hfrm.size() == 8u + hello.size());
    CHECK(hfrm[0] == 'T' && hfrm[1] == 1 && hfrm[2] == 0 && hfrm[3] == 0);
    uint8_t ch = 99;
    std::vector<uint8_t> pl;
    size_t consumed = 0;
    CHECK(falcon::tglink::ParseFrame(hfrm.data(), hfrm.size(), ch, pl, consumed));
    CHECK(ch == 0 && pl == hello && consumed == hfrm.size());

    // Synthetic Welcome { protocol=2, version="0.5.0" } wrapped in ServerMessage.welcome (field 1).
    const uint8_t welcome_msg[] = {
        0x0A, 0x09,             // ServerMessage.welcome = 1, len 9
        0x08, 0x02,             // Welcome.protocol = 2
        0x12, 0x05, '0', '.', '5', '.', '0',
    };
    uint32_t proto = 0;
    std::string ver;
    CHECK(falcon::tglink::DecodeWelcome(welcome_msg, sizeof welcome_msg, proto, ver));
    CHECK(proto == 2u && ver == "0.5.0");

    // StreamOpen / StreamClose encode cleanly.
    auto sopen = falcon::tglink::EncodeStreamOpen(1u, "falcon");
    auto sclose = falcon::tglink::EncodeStreamClose(2u, 3u);
    CHECK(!sopen.empty() && !sclose.empty());

    // Synthetic Response { id=1, code=0, stream_opened={ channel=3 } } (field 2 -> field 20 -> field 1).
    const uint8_t resp_ok[] = {
        0x12, 0x09,             // ServerMessage.response = 2, len 9
        0x08, 0x01,             // Response.id = 1
        0x10, 0x00,             // Response.code = 0 (CODE_OK)
        0xA2, 0x01, 0x02,       // Response.stream_opened = 20 (tag 0xA2 0x01), len 2
        0x08, 0x03,             // StreamOpened.channel = 3
    };
    uint32_t code = 99, sch = 0;
    std::string msg;
    CHECK(falcon::tglink::DecodeStreamOpened(resp_ok, sizeof resp_ok, 1u, code, sch, msg));
    CHECK(code == 0u && sch == 3u && msg.empty());

    // USB Direct start/stop cleanly with no Goggles 3 attached (zero hang, zero crash).
    falcon::G3BridgeForwarder usb;
    usb.set_mode(falcon::G3BridgeMode::UsbDirect);
    usb.set_enabled(true);
    usb.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const auto st = usb.stats();
    CHECK(st.mode == falcon::G3BridgeMode::UsbDirect && !st.connected);
    CHECK(st.endpoint == "usb:2ca3:0020");
    usb.stop();
    std::printf("[PASS] test_g3_tglink_protocol_and_usb_mode (SDK 1.5.0 links-v1 framing + protobuf + offline USB)\n");
}

} // namespace

int main()
{
    test_config_crc32_and_clamp();
    test_unified_presets_and_msp_osd();
    test_malformed_msp_osd();
    test_ota_uboot_and_sha256_guards();
    test_sd_recovery_files();
    test_find_latest_falcon_bundle();
    test_sim_loopback_pipeline();
    test_async_decoder_pipeline();
    test_vtx_status_parse_and_preset_capabilities();
    test_vtx_sync_and_rollback();
    test_g3_bridge_forwarder();
    test_g3_tglink_protocol_and_usb_mode();
    // Loopback HTTP OTA streaming & early-error recovery tests
    {
#ifdef _WIN32
        using test_sock_t = SOCKET;
        static constexpr test_sock_t kInvalidTestSock = INVALID_SOCKET;
        auto close_ts = [](test_sock_t s) { closesocket(s); };
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
#else
        using test_sock_t = int;
        static constexpr test_sock_t kInvalidTestSock = -1;
        auto close_ts = [](test_sock_t s) { close(s); };
#endif
        struct OtaServerRecord {
            std::string target;
            std::string headers;
            size_t body_bytes = 0;
            bool saw_content_length = false;
        };
        struct MockOtaServer {
            test_sock_t listen_fd = kInvalidTestSock;
            uint16_t port = 0;
            std::atomic<bool> stop{false};
            std::atomic<int> reject_ota_status{0};
            std::atomic<bool> flash_done{false};
            std::atomic<bool> simulate_down{true};
            std::atomic<int> status_after_flash{0};
            std::thread th;
            std::mutex mu;
            std::vector<OtaServerRecord> ota_uploads;
            std::string old_commit = "oldcommit0000";
            std::string new_commit = "newcommit1234";
            std::string old_build = "2026-12-21T19:00:00Z";
            std::string new_build = "2026-12-21T23:00:00Z";
            std::string post_commit;
            std::string post_build;
            std::string post_state = "applied_verified";
            std::string post_error;

            void reset_ota_state()
            {
                reject_ota_status.store(0);
                flash_done.store(false);
                simulate_down.store(true);
                status_after_flash.store(0);
                std::lock_guard<std::mutex> lk(mu);
                ota_uploads.clear();
                post_commit = new_commit;
                post_build = new_build;
                post_state = "applied_verified";
                post_error.clear();
            }

            static void send_resp(test_sock_t c, int code, const char* txt, const std::string& body)
            {
                std::ostringstream o;
                o << "HTTP/1.0 " << code << " " << txt << "\r\n"
                  << "Content-Type: application/json\r\n"
                  << "Content-Length: " << body.size() << "\r\n"
                  << "Connection: close\r\n\r\n" << body;
                const std::string s = o.str();
                size_t off = 0;
                while (off < s.size()) {
                    int w = send(c, s.data() + off, static_cast<int>(s.size() - off), 0);
                    if (w <= 0) break;
                    off += static_cast<size_t>(w);
                }
            }

            bool start()
            {
                listen_fd = socket(AF_INET, SOCK_STREAM, 0);
                if (listen_fd == kInvalidTestSock) return false;
                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                addr.sin_port = 0;
                if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
                    listen(listen_fd, 8) != 0) {
                    return false;
                }
#ifdef _WIN32
                int alen = sizeof(addr);
#else
                socklen_t alen = sizeof(addr);
#endif
                getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
                port = ntohs(addr.sin_port);
                th = std::thread([this]() {
                    while (!stop.load()) {
                        fd_set rfds;
                        FD_ZERO(&rfds);
                        FD_SET(listen_fd, &rfds);
                        timeval tv{0, 50000};
#ifdef _WIN32
                        int sel = select(0, &rfds, nullptr, nullptr, &tv);
#else
                        int sel = select(listen_fd + 1, &rfds, nullptr, nullptr, &tv);
#endif
                        if (sel <= 0) continue;
                        test_sock_t c = accept(listen_fd, nullptr, nullptr);
                        if (c == kInvalidTestSock) continue;
                        std::string buf;
                        char tmp[8192];
                        size_t hdr_end = std::string::npos;
                        while (hdr_end == std::string::npos && buf.size() < 65536u) {
                            int r = recv(c, tmp, sizeof(tmp), 0);
                            if (r <= 0) break;
                            buf.append(tmp, static_cast<size_t>(r));
                            hdr_end = buf.find("\r\n\r\n");
                        }
                        if (hdr_end == std::string::npos) {
#ifdef _WIN32
                            closesocket(c);
#else
                            close(c);
#endif
                            continue;
                        }
                        const std::string hdrs = buf.substr(0, hdr_end);
                        std::string method, target;
                        {
                            std::istringstream iss(hdrs);
                            iss >> method >> target;
                        }
                        if (target == "/api/v1/prepare_flash") {
                            send_resp(c, 200, "OK", "{\"ok\":true}");
                        } else if (target == "/api/v1/status" || target == "/api/status") {
                            if (flash_done.load() && simulate_down.load()) {
                                if (status_after_flash.fetch_add(1) == 0) {
                                    send_resp(c, 503, "Service Unavailable", "{\"ok\":false}");
#ifdef _WIN32
                                    closesocket(c);
#else
                                    close(c);
#endif
                                    continue;
                                }
                            }
                            std::string commit = old_commit, build = old_build;
                            std::string st = "none", err, msg;
                            bool boot_verified = false;
                            if (flash_done.load()) {
                                std::lock_guard<std::mutex> lk(mu);
                                commit = post_commit;
                                build = post_build;
                                st = post_state;
                                err = post_error;
                                boot_verified = (st == "applied_verified");
                                msg = boot_verified ? ("Booted flashed image " + commit) : "";
                            }
                            std::ostringstream js;
                            js << "{\"ok\":true,\"data\":{\"fw_commit\":\"" << commit
                               << "\",\"fw_build_time\":\"" << build
                               << "\",\"uptime_s\":3,\"last_ota_status\":{\"state\":\"" << st
                               << "\",\"ok\":" << (boot_verified ? "true" : "false")
                               << ",\"boot_verified\":" << (boot_verified ? "true" : "false")
                               << ",\"image_commit\":\"" << commit
                               << "\",\"message\":\"" << msg << "\",\"error\":\"" << err << "\"}}}";
                            send_resp(c, 200, "OK", js.str());
                        } else if (target.rfind("/api/v1/ota", 0) == 0) {
                            const int rej = reject_ota_status.load();
                            if (rej == 411) {
                                send_resp(c, 411, "Length Required",
                                          "{\"ok\":false,\"error\":\"Content-Length or chunked body required\"}");
                            } else if (rej == 409) {
                                send_resp(c, 409, "Conflict",
                                          "{\"ok\":false,\"error\":\"FLASH_PREP required before OTA upload\"}");
                            } else if (rej == 502) {
                                send_resp(c, 502, "Bad Gateway",
                                          "{\"ok\":false,\"error\":\"waybeam HTTP unreachable\"}");
                            } else {
                                size_t clen = 0;
                                bool has_cl = false;
                                std::string low = hdrs;
                                for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                                const size_t p = low.find("content-length:");
                                if (p != std::string::npos) {
                                    has_cl = true;
                                    clen = static_cast<size_t>(std::strtoull(low.c_str() + p + 15, nullptr, 10));
                                }
                                size_t have = buf.size() - (hdr_end + 4);
                                while (have < clen) {
                                    int r = recv(c, tmp, sizeof(tmp), 0);
                                    if (r <= 0) break;
                                    have += static_cast<size_t>(r);
                                }
                                {
                                    std::lock_guard<std::mutex> lk(mu);
                                    ota_uploads.push_back({target, hdrs, have, has_cl});
                                }
                                if (target.find("reboot=1") != std::string::npos) {
                                    status_after_flash.store(0);
                                    flash_done.store(true);
                                }
                                send_resp(c, 200, "OK",
                                          "{\"ok\":true,\"state\":\"flashed_pending_reboot\"}");
                            }
                        } else {
                            send_resp(c, 404, "Not Found", "{\"ok\":false}");
                        }
#ifdef _WIN32
                        closesocket(c);
#else
                        close(c);
#endif
                    }
                });
                return true;
            }
            void shutdown()
            {
                stop.store(true);
                if (th.joinable()) th.join();
                if (listen_fd != kInvalidTestSock) {
#ifdef _WIN32
                    closesocket(listen_fd);
#else
                    close(listen_fd);
#endif
                    listen_fd = kInvalidTestSock;
                }
            }
        };

        const auto tmp_dir = std::filesystem::temp_directory_path() / "falcon_http_ota_test";
        std::filesystem::create_directories(tmp_dir);
        const auto rootfs_path = tmp_dir / "rootfs.bin";
        const auto kernel_path = tmp_dir / "kernel.bin";
        auto write_bin = [](const std::filesystem::path& p, size_t n, uint8_t seed) {
            std::ofstream f(p, std::ios::binary | std::ios::trunc);
            std::vector<char> d(n);
            for (size_t i = 0; i < n; i++) d[i] = static_cast<char>((i * 29u + seed) & 0xFFu);
            f.write(d.data(), static_cast<std::streamsize>(d.size()));
        };
        write_bin(rootfs_path, 512u * 1024u, 7u);
        write_bin(kernel_path, 128u * 1024u, 3u);

        MockOtaServer srv;
        CHECK(srv.start());

        // 1. Happy path: upload -> write -> reboot -> reconnect -> verified running commit
        srv.reset_ota_state();
        falcon::OtaFlashRequest req;
        req.transport = falcon::OtaTransport::Http;
        req.allow_ssh_fallback = false;
        req.host = "127.0.0.1";
        req.http_port = srv.port;
        req.image_path = rootfs_path.string();
        req.kernel_path = kernel_path.string();
        req.partition = falcon::mario_aio_partitions()[1];
        req.lipo_confirmed = true;
        req.reboot_after_flash = true;
        req.expected_commit = srv.new_commit;
        req.expected_build_time = srv.new_build;
        req.reboot_timeout_s = 5;
        std::vector<std::string> stages;
        const auto r_ok = falcon::execute_safe_ota_flash(
            req, [&](float, const std::string& stage) { stages.push_back(stage); });
        CHECK(r_ok.ok && r_ok.verified && r_ok.outcome == falcon::OtaFlashOutcome::Verified);
        CHECK(r_ok.running_commit == srv.new_commit);
        CHECK(r_ok.detail.find("Step 5/5") != std::string::npos);
        CHECK(r_ok.detail.find("Verified commit " + srv.new_commit) != std::string::npos);
        auto saw_stage = [&](const char* needle) {
            for (const auto& s : stages) if (s.find(needle) != std::string::npos) return true;
            return false;
        };
        CHECK(saw_stage("Step 1/5"));
        CHECK(saw_stage("Step 2/5"));
        CHECK(saw_stage("Step 3/5"));
        CHECK(saw_stage("Step 4/5"));
        CHECK(saw_stage("Step 5/5"));
        CHECK(saw_stage("Reconnecting"));
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            CHECK(srv.ota_uploads.size() == 2);
            CHECK(srv.ota_uploads[0].saw_content_length && srv.ota_uploads[0].body_bytes == 128u * 1024u);
            CHECK(srv.ota_uploads[0].target.find("partition=kernel") != std::string::npos);
            CHECK(srv.ota_uploads[0].target.find("reboot=0") != std::string::npos);
            CHECK(srv.ota_uploads[1].saw_content_length && srv.ota_uploads[1].body_bytes == 512u * 1024u);
            CHECK(srv.ota_uploads[1].target.find("partition=rootfs") != std::string::npos);
            CHECK(srv.ota_uploads[1].target.find("reboot=1") != std::string::npos);
            CHECK(srv.ota_uploads[1].target.find("commit=newcommit1234") != std::string::npos);
            CHECK(srv.ota_uploads[1].target.find("build_time=2026-12-21T23%3A00%3A00Z") != std::string::npos);
        }

        // 2. Early HTTP 411 rejection mid-upload: must surface 411 + JSON body (NOT "Socket send failed")
        srv.reset_ota_state();
        srv.reject_ota_status.store(411);
        req.kernel_path.clear();
        const auto r_411 = falcon::execute_safe_ota_flash(req, nullptr);
        CHECK(!r_411.ok);
        CHECK(r_411.detail.find("411") != std::string::npos);
        CHECK(r_411.detail.find("Socket send failed") == std::string::npos);

        // 3. Early HTTP 409 rejection: must surface 409 + JSON body
        srv.reset_ota_state();
        srv.reject_ota_status.store(409);
        const auto r_409 = falcon::execute_safe_ota_flash(req, nullptr);
        CHECK(!r_409.ok);
        CHECK(r_409.detail.find("409") != std::string::npos);
        CHECK(r_409.detail.find("FLASH_PREP") != std::string::npos);

        // 4. Legacy pre-OTA 502 Bad Gateway: must surface 502 cleanly (NOT "Socket send failed")
        srv.reset_ota_state();
        srv.reject_ota_status.store(502);
        const auto r_502 = falcon::execute_safe_ota_flash(req, nullptr);
        CHECK(!r_502.ok);
        CHECK(r_502.detail.find("502") != std::string::npos);
        CHECK(r_502.detail.find("Socket send failed") == std::string::npos);

        // 5. Post-reboot mismatch: came back on the old commit -> explicit red failure, never success
        srv.reset_ota_state();
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            srv.post_commit = srv.old_commit;
            srv.post_build = srv.old_build;
            srv.post_state = "flash_not_applied_rolled_back";
            srv.post_error = "expected newcommit1234, running oldcommit0000";
        }
        const auto r_mis = falcon::execute_safe_ota_flash(req, nullptr);
        CHECK(!r_mis.ok && !r_mis.verified && r_mis.outcome == falcon::OtaFlashOutcome::Mismatch);
        CHECK(r_mis.detail.find("Flash Not Applied / Rolled Back") != std::string::npos);
        CHECK(r_mis.detail.find("expected newcommit1234") != std::string::npos);
        CHECK(r_mis.detail.find("running oldcommit0000") != std::string::npos);
        CHECK(r_mis.detail.find("expected newcommit1234, running oldcommit0000") != std::string::npos);
        CHECK(r_mis.running_commit == srv.old_commit);

        // 6. Never reboots / times out: actionable timeout, never fake success
        srv.reset_ota_state();
        srv.simulate_down.store(false);
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            srv.post_commit = srv.old_commit;
            srv.post_build = srv.old_build;
        }
        req.reboot_timeout_s = 2;
        const auto r_to = falcon::execute_safe_ota_flash(req, nullptr);
        CHECK(!r_to.ok && r_to.outcome == falcon::OtaFlashOutcome::Timeout);
        CHECK(r_to.detail.find("Timed out waiting for Air Unit to reboot") != std::string::npos);
        CHECK(r_to.detail.find("newcommit1234") != std::string::npos);

        // 7. Missing manifest commit: written image cannot be verified -> Unverified failure
        srv.reset_ota_state();
        req.reboot_timeout_s = 5;
        req.expected_commit.clear();
        req.expected_build_time.clear();
        const auto r_unv = falcon::execute_safe_ota_flash(req, nullptr);
        CHECK(!r_unv.ok && r_unv.outcome == falcon::OtaFlashOutcome::Unverified);
        CHECK(r_unv.detail.find("no falcon-release.json git_commit") != std::string::npos);

        srv.shutdown();
        std::error_code ec;
        std::filesystem::remove_all(tmp_dir, ec);
        (void)close_ts;
        std::printf("[PASS] test_http_ota_streaming_and_error_recovery (Content-Length, 411/409/502, staged verification, mismatch/timeout/unverified)\n");
    }

    // 8. Final hardening regression tests: dirty-only encoder diff, decimal GOP, uint8 bounds,
    // custom preset index, VtxClient clean shutdown, and 5-step flash reassurance messages.
    {
        falcon::WaybeamEncoderDraft base;
        base.shutter_max_us = 10000;
        base.gop_size = 0.5;
        auto cur = base;
        CHECK(falcon::diff_waybeam_encoder_fields(base, cur).empty());
        cur.gop_size = 0.25;
        auto kvs = falcon::diff_waybeam_encoder_fields(base, cur);
        CHECK(kvs.size() == 1 && kvs[0].first == "video0.gopSize" && kvs[0].second == "0.25");
        for (const auto& kv : kvs) {
            CHECK(kv.first != "isp.shutterMaxUs");
        }

        CHECK(falcon::unified_preset_index("custom") == falcon::custom_preset_index());
        CHECK(falcon::custom_preset_index() == static_cast<int>(falcon::unified_presets().size()));

        falcon::FalconAirConfig parsed;
        std::string err;
        CHECK(!falcon::config_from_json(R"({"channel":300,"bw_mhz":10,"mcs":2,"fec_k":8,"fec_n":10,"flight_tx_power":20})", parsed, false, true, &err));
        CHECK(!falcon::config_from_json(R"({"channel":149,"bw_mhz":10,"mcs":-1,"fec_k":8,"fec_n":10,"flight_tx_power":20})", parsed, false, true, &err));

        const std::string s3 = falcon::format_flash_step_message(3, "/dev/mtd3", 12);
        CHECK(s3.find("Step 3/5") != std::string::npos);
        CHECK(s3.find("Normal to pause here") != std::string::npos);
        CHECK(s3.find("[Elapsed: 12s]") != std::string::npos);
        const std::string s4 = falcon::format_flash_step_message(4, "", 25);
        CHECK(s4.find("Step 4/5") != std::string::npos);
        CHECK(s4.find("completely normal") != std::string::npos);
        CHECK(s4.find("[Elapsed: 25s]") != std::string::npos);
        const std::string s5 = falcon::format_flash_step_message(5, "abc123def456");
        CHECK(s5.find("Step 5/5") != std::string::npos && s5.find("abc123def456") != std::string::npos);

        {
            falcon::AppState st;
            falcon::VtxClient cli(st);
            cli.set_endpoint("127.0.0.1", 1);
            cli.start();
            std::string aerr;
            {
                std::lock_guard<std::mutex> lk(st.vtx_mu);
                st.vtx.connected = true;
            }
            (void)cli.apply_unified_preset(falcon::unified_presets()[0], 149, 25, true, aerr);
            cli.stop();
        }
        std::printf("[PASS] test_hardening_ux_and_safety (dirty-only diff, bounds, custom preset, 5-step flash UX, VtxClient shutdown)\n");
    }
    return 0;
}
