#pragma once

#include <cstdint>
#include <string>

namespace falcon::ui {

struct StudioPrefs {
    std::string dvr_folder = "dvr";
    std::string hw_decoder = "Auto";
    std::string ui_scale = "Auto";
    std::string vtx_ip = "192.168.1.10";
    uint16_t vtx_port = 8080;
    bool g3_bridge_enabled = false;
    std::string g3_bridge_mode = "usb"; // "usb" or "tcp"
    std::string g3_bridge_host = "127.0.0.1";
    uint16_t g3_bridge_port = 47800;
};

std::string StudioPrefsPath();
StudioPrefs LoadStudioPrefs();
bool SaveStudioPrefs(const StudioPrefs& prefs);

} // namespace falcon::ui
