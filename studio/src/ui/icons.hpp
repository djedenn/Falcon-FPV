#pragma once

#include <imgui.h>

namespace falcon::ui {

enum class Icon {
    None = 0,
    Falcon,
    Home,
    Chip,
    PlaySignal,
    Sliders,
    Settings,
    Usb,
    Antenna,
    Record,
    Warn,
    Check,
    Refresh,
    Folder,
    ChevronDown,
    ChevronRight,
    Download,
};

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 color, float thickness = 1.7f);

} // namespace falcon::ui
