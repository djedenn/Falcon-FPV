#include "util/falcon_cfg.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace falcon {

const std::vector<UnifiedPreset>& unified_presets()
{
    static const std::vector<UnifiedPreset> kPresets = {
        {
            "racing", "Racing", "Lowest-latency 120fps racing",
            "1280x720", "1728x816", 120, 8192, 4, "off", true, -12, 0.25,
            20, 2, 1, 0, 8, 10
        },
        {
            "balanced", "Balanced", "Crisp everyday 1080p90 HD",
            "1920x1080", "1920x1080", 90, 10240, 4, "off", true, -10, 0.25,
            20, 2, 1, 0, 8, 10
        },
        {
            "detail", "Detail", "Maximum 60fps clarity",
            "2560x1440", "2816x1584", 60, 16384, 4, "off", true, -8, 0.5,
            20, 3, 1, 0, 8, 10
        },
        {
            "long_range", "Long Range", "10 MHz narrowband + high FEC",
            "1280x720", "1728x816", 60, 2200, 4, "off", true, -12, 0.25,
            10, 1, 1, 0, 8, 12
        },
        {
            "g3_sdr", "G3 SDR", "720p100 MCS2 LDPC 5.2M 1-slice RS(30,35) txp 35",
            "1280x720", "1728x816", 100, 5200, 1, "off", true, -5, 0.5,
            10, 2, 1, 0, 30, 35, -5, 35, 20, 42, 0
        },
        {
            "g3_sdr_1080", "G3 SDR 1080p", "1080p60 MCS2 LDPC 4.8M 1-slice RS(48,58) txp 35",
            "1920x1080", "1920x1080", 60, 4800, 1, "off", false, 0, 1.0,
            10, 2, 1, 0, 48, 58, 0, 35, 0, 0, 0
        },
        {
            "g3_sdr_1080p100", "G3 SDR 1080p100", "1080p100 daily (MCS3 LDPC 6.4M, 1-slice RS(40,46), txp 18)",
            "1920x1080", "1920x1080", 100, 6400, 1, "off", true, -5, 0.5,
            10, 3, 1, 0, 40, 46, -6, 18, 20, 42, 0
        },
        {
            "g3_sdr_1080p100_hq", "G3 SDR 1080p100 HQ", "1080p100 close-range HQ (MCS4 LDPC 7.5M, 1-slice RS(40,46), txp 15)",
            "1920x1080", "1920x1080", 100, 7500, 1, "off", true, -5, 0.5,
            10, 4, 1, 0, 40, 46, -6, 15, 20, 42, 0
        },
        {
            "g3_sdr_1080p90", "G3 SDR 1080p90", "1080p90 fallback (MCS3 LDPC 6.2M, 1-slice RS(40,46), txp 18)",
            "1920x1080", "1920x1080", 90, 6200, 1, "off", true, -5, 0.5,
            10, 3, 1, 0, 40, 46, -6, 18, 20, 42, 0
        },
        {
            "g3_sdr_race", "G3 SDR Race", "720p100 MCS2 LDPC 5.2M 1-slice RS(30,35) txp 35",
            "1280x720", "1280x720", 100, 5200, 1, "off", true, -5, 0.5,
            10, 2, 1, 0, 30, 35, -5, 35, 20, 42, 0
        },
        {
            "g3_sdr_lr", "G3 SDR Long Range", "720p60 MCS1 LDPC 3.2M 1-slice RS(30,36) txp 40",
            "1280x720", "1280x720", 60, 3200, 1, "off", true, -5, 0.5,
            10, 1, 1, 0, 30, 36, -6, 40, 20, 42, 0
        },
    };
    return kPresets;
}

const UnifiedPreset* find_unified_preset(const std::string& id)
{
    for (const auto& p : unified_presets()) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

int unified_preset_index(const std::string& id)
{
    const auto& presets = unified_presets();
    for (size_t i = 0; i < presets.size(); ++i) {
        if (presets[i].id == id) return static_cast<int>(i);
    }
    return static_cast<int>(presets.size()); // Custom slot
}

int custom_preset_index()
{
    return static_cast<int>(unified_presets().size());
}

bool apply_preset_to_rf_config(const std::string& preset_id, FalconAirConfig& cfg)
{
    const UnifiedPreset* p = find_unified_preset(preset_id);
    if (!p) return false;
    cfg.bw_mhz = p->bw_mhz;
    cfg.mcs = p->mcs;
    cfg.ldpc = p->ldpc;
    cfg.stbc = p->stbc;
    cfg.fec_k = p->fec_k;
    cfg.fec_n = p->fec_n;
    if (p->txp != 0) {
        cfg.flight_tx_power = clamp_flight_tx_power(p->txp, cfg.stbc);
    } else {
        cfg.flight_tx_power = clamp_flight_tx_power(cfg.flight_tx_power, cfg.stbc);
    }
    cfg.preset = p->id;
    cfg.crc32 = compute_config_crc32(cfg);
    return true;
}

uint32_t ieee_crc32(const void* data, size_t len)
{
    const auto* p = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(p[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

uint32_t compute_config_crc32(const FalconAirConfig& cfg)
{
    char buf[256];
    int n = std::snprintf(buf, sizeof(buf),
                          "v2|%u|%u|%u|%u|%u|%u|%u|%u|%04x:%04x|%u|%u|%s|%s",
                          cfg.channel, cfg.bw_mhz, cfg.mcs, cfg.ldpc, cfg.stbc,
                          cfg.fec_k, cfg.fec_n, cfg.flight_tx_power,
                          cfg.usb_vid, cfg.usb_pid,
                          cfg.http_port, cfg.waybeam_http_port,
                          cfg.ifname.c_str(), cfg.shm_name.c_str());
    if (n < 0 || static_cast<size_t>(n) >= sizeof(buf)) {
        return 0;
    }
    return ieee_crc32(buf, static_cast<size_t>(n));
}

uint8_t clamp_flight_tx_power(uint8_t requested, uint8_t stbc)
{
    const uint8_t max_pwr = stbc ? kTxPowerMax2T2R : kTxPowerMax1T1R;
    if (requested < 1) return 1;
    if (requested > max_pwr) return max_pwr;
    return requested;
}

static bool valid_wifi_channel(uint8_t ch)
{
    return (ch >= 1 && ch <= 14) || (ch >= 32 && ch <= 177);
}

bool validate_config(FalconAirConfig& cfg, bool clamp_tx, std::string* err)
{
    auto fail = [&](const char* m) {
        if (err) *err = m;
        return false;
    };
    if (!valid_wifi_channel(cfg.channel)) return fail("invalid Wi-Fi channel");
    if (cfg.bw_mhz != 10 && cfg.bw_mhz != 20) return fail("bw_mhz must be 10 or 20");
    if (cfg.mcs > 15) return fail("mcs must be 0..15");
    if (cfg.ldpc > 1 || cfg.stbc > 1) return fail("ldpc/stbc must be 0 or 1");
    if (cfg.fec_k < 1 || cfg.fec_k > 56 || cfg.fec_n < cfg.fec_k || cfg.fec_n > 64) {
        return fail("invalid FEC k/n");
    }
    const uint8_t max_pwr = cfg.stbc ? kTxPowerMax2T2R : kTxPowerMax1T1R;
    if (clamp_tx) {
        cfg.flight_tx_power = clamp_flight_tx_power(cfg.flight_tx_power, cfg.stbc);
    } else if (cfg.flight_tx_power < 1 || cfg.flight_tx_power > max_pwr) {
        return fail("flight_tx_power out of Mario AIO bounds");
    }
    if (cfg.http_port < 1024 || cfg.waybeam_http_port < 1024 ||
        cfg.http_port == cfg.waybeam_http_port) {
        return fail("invalid HTTP ports");
    }
    if (cfg.ifname.empty() || cfg.shm_name.empty()) {
        return fail("ifname/shm_name cannot be empty");
    }
    if (cfg.preset != "racing" && cfg.preset != "balanced" &&
        cfg.preset != "detail" && cfg.preset != "long_range" &&
        cfg.preset != "g3_sdr" && cfg.preset != "g3_sdr_1080" &&
        cfg.preset != "g3_sdr_1080p100" && cfg.preset != "g3_sdr_1080p100_hq" &&
        cfg.preset != "g3_sdr_1080p90" &&
        cfg.preset != "g3_sdr_race" && cfg.preset != "g3_sdr_lr" &&
        cfg.preset != "custom") {
        return fail("invalid preset name");
    }
    if (cfg.osd_enabled > 1) {
        return fail("osd_enabled must be 0 or 1");
    }
    return true;
}

std::string config_to_json(FalconAirConfig& cfg)
{
    cfg.crc32 = compute_config_crc32(cfg);
    char vid_buf[16], pid_buf[16], crc_buf[16];
    std::snprintf(vid_buf, sizeof(vid_buf), "0x%04x", cfg.usb_vid);
    std::snprintf(pid_buf, sizeof(pid_buf), "0x%04x", cfg.usb_pid);
    std::snprintf(crc_buf, sizeof(crc_buf), "0x%08x", cfg.crc32);

    nlohmann::json j = {
        {"channel", cfg.channel},
        {"bw_mhz", cfg.bw_mhz},
        {"mcs", cfg.mcs},
        {"ldpc", cfg.ldpc},
        {"stbc", cfg.stbc},
        {"fec_k", cfg.fec_k},
        {"fec_n", cfg.fec_n},
        {"flight_tx_power", cfg.flight_tx_power},
        {"usb_vid", vid_buf},
        {"usb_pid", pid_buf},
        {"http_port", cfg.http_port},
        {"waybeam_http_port", cfg.waybeam_http_port},
        {"ifname", cfg.ifname},
        {"shm_name", cfg.shm_name},
        {"preset", cfg.preset.empty() ? "racing" : cfg.preset},
        {"msp_uart", cfg.msp_uart},
        {"osd_enabled", cfg.osd_enabled ? 1 : 0},
        {"schema_ver", cfg.schema_ver > 0 ? cfg.schema_ver : 5},
        {"crc32", crc_buf}
    };
    return j.dump(2);
}

static bool parse_u32_field(const nlohmann::json& j, const char* key, uint32_t& out)
{
    if (!j.contains(key)) return false;
    const auto& v = j.at(key);
    if (v.is_number_unsigned() || v.is_number_integer()) {
        auto val = v.get<int64_t>();
        if (val < 0) return false;
        out = static_cast<uint32_t>(val);
        return true;
    }
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        char* endp = nullptr;
        unsigned long parsed = std::strtoul(s.c_str(), &endp, 0);
        if (endp == s.c_str() || *endp != '\0') return false;
        out = static_cast<uint32_t>(parsed);
        return true;
    }
    return false;
}

bool config_from_json(const std::string& json_str, FalconAirConfig& out,
                      bool require_crc, bool clamp_tx, std::string* err)
{
    try {
        auto j = nlohmann::json::parse(json_str);
        if (!j.is_object()) {
            if (err) *err = "JSON root is not an object";
            return false;
        }
        FalconAirConfig cfg;
        auto get_u8 = [&](const char* k, uint8_t& dst) -> bool {
            if (!j.contains(k)) return true;
            const auto& v = j.at(k);
            if (!v.is_number_integer() && !v.is_number_unsigned()) {
                if (err) *err = std::string(k) + " must be an integer";
                return false;
            }
            const int64_t val = v.get<int64_t>();
            if (val < 0 || val > 255) {
                if (err) *err = std::string(k) + " out of uint8 range (0..255)";
                return false;
            }
            dst = static_cast<uint8_t>(val);
            return true;
        };
        auto get_u16 = [&](const char* k, uint16_t& dst) -> bool {
            if (!j.contains(k)) return true;
            uint32_t tmp = 0;
            if (!parse_u32_field(j, k, tmp) || tmp > 65535u) {
                if (err) *err = std::string(k) + " out of uint16 range (0..65535)";
                return false;
            }
            dst = static_cast<uint16_t>(tmp);
            return true;
        };

        if (!get_u8("channel", cfg.channel)) return false;
        if (!get_u8("bw_mhz", cfg.bw_mhz)) return false;
        if (!get_u8("mcs", cfg.mcs)) return false;
        if (!get_u8("ldpc", cfg.ldpc)) return false;
        if (!get_u8("stbc", cfg.stbc)) return false;
        if (!get_u8("fec_k", cfg.fec_k)) return false;
        if (!get_u8("fec_n", cfg.fec_n)) return false;
        if (!get_u8("flight_tx_power", cfg.flight_tx_power)) return false;
        if (!get_u16("usb_vid", cfg.usb_vid)) return false;
        if (!get_u16("usb_pid", cfg.usb_pid)) return false;
        if (!get_u16("http_port", cfg.http_port)) return false;
        if (!get_u16("waybeam_http_port", cfg.waybeam_http_port)) return false;
        if (j.contains("ifname") && j.at("ifname").is_string()) {
            cfg.ifname = j.at("ifname").get<std::string>();
        }
        if (j.contains("shm_name") && j.at("shm_name").is_string()) {
            cfg.shm_name = j.at("shm_name").get<std::string>();
        }
        if (j.contains("preset") && j.at("preset").is_string()) {
            cfg.preset = j.at("preset").get<std::string>();
        }
        if (j.contains("msp_uart") && j.at("msp_uart").is_string()) {
            cfg.msp_uart = j.at("msp_uart").get<std::string>();
        }
        if (!get_u8("osd_enabled", cfg.osd_enabled)) return false;

        cfg.schema_ver = 5;
        if (j.contains("schema_ver")) {
            const auto& sv = j.at("schema_ver");
            if (!sv.is_number_integer() && !sv.is_number_unsigned()) {
                if (err) *err = "schema_ver must be an integer";
                return false;
            }
            const int64_t val = sv.get<int64_t>();
            if (val < 0 || val > 255) {
                if (err) *err = "schema_ver out of range (0..255)";
                return false;
            }
            cfg.schema_ver = static_cast<int>(val);
        }

        if (!validate_config(cfg, clamp_tx, err)) {
            return false;
        }

        const uint32_t expected_crc = compute_config_crc32(cfg);
        uint32_t file_crc = 0;
        if (j.contains("crc32") || require_crc) {
            if (!parse_u32_field(j, "crc32", file_crc) || file_crc != expected_crc) {
                if (err) *err = "config CRC32 mismatch or invalid";
                return false;
            }
        }
        cfg.crc32 = expected_crc;

        out = std::move(cfg);
        return true;
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }
}

static std::string format_gop_decimal(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    std::string s(buf);
    while (s.size() > 1 && s.back() == '0' && s[s.size() - 2] != '.') {
        s.pop_back();
    }
    return s;
}

std::vector<std::pair<std::string, std::string>> diff_waybeam_encoder_fields(
    const WaybeamEncoderDraft& base,
    const WaybeamEncoderDraft& cur)
{
    std::vector<std::pair<std::string, std::string>> kvs;
    if (cur.size != base.size) kvs.push_back({"video0.size", cur.size});
    if (cur.fps != base.fps) kvs.push_back({"video0.fps", std::to_string(cur.fps)});
    if (cur.bitrate != base.bitrate) kvs.push_back({"video0.bitrate", std::to_string(cur.bitrate)});
    if (cur.slice_count != base.slice_count) kvs.push_back({"video0.sliceCount", std::to_string(cur.slice_count)});
    if (cur.resilience != base.resilience) kvs.push_back({"video0.resilience", cur.resilience});
    if (std::fabs(cur.gop_size - base.gop_size) > 0.005) {
        kvs.push_back({"video0.gopSize", format_gop_decimal(cur.gop_size)});
    }
    if (cur.roi_enabled != base.roi_enabled) kvs.push_back({"fpv.roiEnabled", cur.roi_enabled ? "true" : "false"});
    if (cur.roi_qp != base.roi_qp) kvs.push_back({"fpv.roiQp", std::to_string(cur.roi_qp)});
    if (cur.roi_steps != base.roi_steps) kvs.push_back({"fpv.roiSteps", std::to_string(cur.roi_steps)});
    if (cur.gain_max != base.gain_max) kvs.push_back({"isp.gainMax", std::to_string(cur.gain_max)});
    if (cur.shutter_max_us != base.shutter_max_us) kvs.push_back({"isp.shutterMaxUs", std::to_string(cur.shutter_max_us)});
    if (cur.awb_mode != base.awb_mode) kvs.push_back({"isp.awbMode", cur.awb_mode});
    if (cur.awb_ct != base.awb_ct) kvs.push_back({"isp.awbCt", std::to_string(cur.awb_ct)});
    return kvs;
}

} // namespace falcon
