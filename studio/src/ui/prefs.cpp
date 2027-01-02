#include "ui/prefs.hpp"

#include <SDL3/SDL_filesystem.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

namespace falcon::ui {

std::string StudioPrefsPath()
{
    if (const char* base = SDL_GetBasePath()) {
        return (std::filesystem::path(base) / "studio_prefs.json").string();
    }
    return "studio_prefs.json";
}

StudioPrefs LoadStudioPrefs()
{
    StudioPrefs p;
    std::ifstream in(StudioPrefsPath());
    if (!in) return p;
    try {
        nlohmann::json j;
        in >> j;
        if (!j.is_object()) return p;
        if (j.contains("dvr_folder") && j["dvr_folder"].is_string()) p.dvr_folder = j["dvr_folder"].get<std::string>();
        if (j.contains("hw_decoder") && j["hw_decoder"].is_string()) p.hw_decoder = j["hw_decoder"].get<std::string>();
        if (j.contains("ui_scale") && j["ui_scale"].is_string()) p.ui_scale = j["ui_scale"].get<std::string>();
        if (j.contains("vtx_ip") && j["vtx_ip"].is_string()) p.vtx_ip = j["vtx_ip"].get<std::string>();
        if (j.contains("vtx_port") && j["vtx_port"].is_number_integer()) {
            p.vtx_port = static_cast<uint16_t>(std::clamp(j["vtx_port"].get<int>(), 1024, 65535));
        }
        if (j.contains("g3_bridge_enabled") && j["g3_bridge_enabled"].is_boolean()) {
            p.g3_bridge_enabled = j["g3_bridge_enabled"].get<bool>();
        }
        if (j.contains("g3_bridge_mode") && j["g3_bridge_mode"].is_string()) {
            p.g3_bridge_mode = j["g3_bridge_mode"].get<std::string>();
        }
        if (j.contains("g3_bridge_host") && j["g3_bridge_host"].is_string()) {
            p.g3_bridge_host = j["g3_bridge_host"].get<std::string>();
        }
        if (j.contains("g3_bridge_port") && j["g3_bridge_port"].is_number_integer()) {
            p.g3_bridge_port = static_cast<uint16_t>(std::clamp(j["g3_bridge_port"].get<int>(), 1, 65535));
        }
    } catch (...) {
    }
    if (p.hw_decoder != "Auto" && p.hw_decoder != "D3D11VA" && p.hw_decoder != "CUDA" && p.hw_decoder != "Software") {
        p.hw_decoder = "Auto";
    }
    if (p.ui_scale != "Auto" && p.ui_scale != "100%" && p.ui_scale != "125%") {
        p.ui_scale = "Auto";
    }
    if (p.vtx_ip.empty()) p.vtx_ip = "192.168.1.10";
    if (p.g3_bridge_mode != "usb" && p.g3_bridge_mode != "tcp") p.g3_bridge_mode = "usb";
    if (p.g3_bridge_host.empty()) p.g3_bridge_host = "127.0.0.1";
    if (p.g3_bridge_port == 0) p.g3_bridge_port = 47800;
    if (p.dvr_folder.empty()) p.dvr_folder = "dvr";
    return p;
}

bool SaveStudioPrefs(const StudioPrefs& prefs)
{
    try {
        nlohmann::json j;
        j["dvr_folder"] = prefs.dvr_folder;
        j["hw_decoder"] = prefs.hw_decoder;
        j["ui_scale"] = prefs.ui_scale;
        j["vtx_ip"] = prefs.vtx_ip;
        j["vtx_port"] = prefs.vtx_port;
        j["g3_bridge_enabled"] = prefs.g3_bridge_enabled;
        j["g3_bridge_mode"] = prefs.g3_bridge_mode;
        j["g3_bridge_host"] = prefs.g3_bridge_host;
        j["g3_bridge_port"] = prefs.g3_bridge_port;
        std::ofstream out(StudioPrefsPath(), std::ios::trunc);
        if (!out) return false;
        out << j.dump(2) << "\n";
        return static_cast<bool>(out);
    } catch (...) {
        return false;
    }
}

} // namespace falcon::ui
