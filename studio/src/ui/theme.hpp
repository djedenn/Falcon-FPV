#pragma once

#include "ui/design_system.hpp"

#include <imgui.h>

#include <cstdint>
#include <vector>

struct SDL_Window;

namespace falcon::ui {

namespace palette {
inline constexpr ImVec4 Bg        = tokens::Canvas;
inline constexpr ImVec4 Surface   = tokens::Card;
inline constexpr ImVec4 Elevated  = tokens::CardHover;
inline constexpr ImVec4 Border    = tokens::Border;
inline constexpr ImVec4 Hover     = tokens::BorderHover;
inline constexpr ImVec4 Active    = tokens::BorderFocus;
inline constexpr ImVec4 Text      = tokens::Text;
inline constexpr ImVec4 Muted     = tokens::TextMuted;
inline constexpr ImVec4 AccentOk   = tokens::Ok;
inline constexpr ImVec4 AccentWarn = tokens::Warn;
inline constexpr ImVec4 AccentErr  = tokens::Err;
} // namespace palette

struct Fonts {
    ImFont* ui_regular = nullptr;
    ImFont* mono       = nullptr;
    ImFont* display    = nullptr;
    ImFont* heading    = nullptr;
    ImFont* body       = nullptr;
    ImFont* caption    = nullptr;
    ImFont* mono_small = nullptr;
    ImFont* mono_large = nullptr;
};

void apply_monochrome_theme();
Fonts load_fonts(float fallback_scale = 1.0f, SDL_Window* window = nullptr);

struct LogoImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
    bool ok() const { return width > 0 && height > 0 && rgba.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4; }
};
LogoImage load_logo_image(const char* filename);

} // namespace falcon::ui
