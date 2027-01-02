#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon {

constexpr uint8_t kTxPowerBench     = 1;
constexpr uint8_t kTxPowerMax1T1R   = 45;
constexpr uint8_t kTxPowerMax2T2R   = 20;

struct UnifiedPreset {
    std::string id;
    std::string label;
    std::string subtitle;
    std::string size;
    std::string imx415_size;
    int fps = 60;
    int bitrate_kbps = 8192;
    int slice_count = 4;
    std::string resilience = "sprint";
    bool roi_enabled = true;
    int roi_qp = -12;
    double gop_size = 0.5;
    uint8_t bw_mhz = 20;
    uint8_t mcs = 2;
    uint8_t ldpc = 1;
    uint8_t stbc = 0;
    uint8_t fec_k = 8;
    uint8_t fec_n = 10;
    int qp_delta = -10;   /* waybeam.json video0.qpDelta */
    uint8_t txp = 0;      /* safe default flight_tx_power for this profile (0 = keep UI value) */
    int min_qp = 0;       /* waybeam.json video0.minQp (0 = driver default) */
    int max_qp = 0;       /* waybeam.json video0.maxQp (0 = driver default) */
    int noise_level = 0;  /* waybeam.json fpv.noiseLevel (0..5) */
};

struct FalconAirConfig {
    uint8_t     channel = 149;
    uint8_t     bw_mhz = 20;
    uint8_t     mcs = 2;
    uint8_t     ldpc = 1;
    uint8_t     stbc = 0;
    uint8_t     fec_k = 8;
    uint8_t     fec_n = 10;
    uint8_t     flight_tx_power = 25;
    uint16_t    usb_vid = 0x0BDA;
    uint16_t    usb_pid = 0x881A;
    uint16_t    http_port = 8080;
    uint16_t    waybeam_http_port = 8081;
    std::string ifname = "wlan0";
    std::string shm_name = "venc_frames";
    std::string preset = "racing";
    std::string msp_uart = "/dev/ttyS2";
    uint8_t     osd_enabled = 1;
    int         schema_ver = 5;
    uint32_t    crc32 = 0;
};

const std::vector<UnifiedPreset>& unified_presets();
const UnifiedPreset* find_unified_preset(const std::string& id);
// Returns 0..N-1 for canonical presets, or N (custom_preset_index()) for Custom/unknown.
int unified_preset_index(const std::string& id);
int custom_preset_index();
bool apply_preset_to_rf_config(const std::string& preset_id, FalconAirConfig& cfg);

uint32_t ieee_crc32(const void* data, size_t len);
uint32_t compute_config_crc32(const FalconAirConfig& cfg);
uint8_t  clamp_flight_tx_power(uint8_t requested, uint8_t stbc);
bool     validate_config(FalconAirConfig& cfg, bool clamp_tx, std::string* err = nullptr);

struct WaybeamEncoderDraft {
    std::string size = "1280x720";
    int         fps = 60;
    int         bitrate = 8192;
    int         slice_count = 4;
    std::string resilience = "off";
    double      gop_size = 0.5;
    bool        roi_enabled = true;
    int         roi_qp = -12;
    int         roi_steps = 2;
    int         gain_max = 0;
    int         shutter_max_us = 10000;
    std::string awb_mode = "auto";
    int         awb_ct = 5500;
};

std::vector<std::pair<std::string, std::string>> diff_waybeam_encoder_fields(
    const WaybeamEncoderDraft& base,
    const WaybeamEncoderDraft& cur);

std::string config_to_json(FalconAirConfig& cfg);
bool        config_from_json(const std::string& json_str, FalconAirConfig& out,
                             bool require_crc = false, bool clamp_tx = true,
                             std::string* err = nullptr);

} // namespace falcon
