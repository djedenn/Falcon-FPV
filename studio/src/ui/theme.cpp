#include "ui/theme.hpp"
#include "ui/anim.hpp"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_video.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#else
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}
#include <fstream>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace falcon::ui {

void apply_monochrome_theme()
{
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding    = 0.0f;
    s.ChildRounding     = tokens::RadiusCard;
    s.FrameRounding     = tokens::RadiusInput;
    s.PopupRounding     = tokens::RadiusCard;
    s.ScrollbarRounding = 4.0f;
    s.GrabRounding      = 4.0f;
    s.TabRounding       = tokens::RadiusInput;

    s.WindowBorderSize  = 0.0f;
    s.ChildBorderSize   = 1.0f;
    s.FrameBorderSize   = 1.0f;
    s.PopupBorderSize   = 1.0f;
    s.TabBorderSize     = 0.0f;

    s.WindowPadding     = ImVec2(tokens::S24, tokens::S20);
    s.FramePadding      = ImVec2(tokens::S12, tokens::S8);
    s.ItemSpacing       = ImVec2(tokens::S8, tokens::S8);
    s.ItemInnerSpacing  = ImVec2(tokens::S8, tokens::S4);
    s.ScrollbarSize     = 8.0f;
    s.DisabledAlpha     = 0.40f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                   = tokens::Text;
    c[ImGuiCol_TextDisabled]           = tokens::TextMuted;
    c[ImGuiCol_WindowBg]               = tokens::Canvas;
    c[ImGuiCol_ChildBg]                = tokens::Card;
    c[ImGuiCol_PopupBg]                = tokens::Card;
    c[ImGuiCol_Border]                 = tokens::Border;
    c[ImGuiCol_BorderShadow]           = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_FrameBg]                = tokens::Input;
    c[ImGuiCol_FrameBgHovered]         = tokens::CardHover;
    c[ImGuiCol_FrameBgActive]          = tokens::Border;

    c[ImGuiCol_TitleBg]                = tokens::Rail;
    c[ImGuiCol_TitleBgActive]          = tokens::Rail;
    c[ImGuiCol_TitleBgCollapsed]       = tokens::Rail;
    c[ImGuiCol_MenuBarBg]              = tokens::Rail;

    c[ImGuiCol_ScrollbarBg]            = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab]          = tokens::Border;
    c[ImGuiCol_ScrollbarGrabHovered]   = tokens::BorderHover;
    c[ImGuiCol_ScrollbarGrabActive]    = tokens::BorderFocus;

    c[ImGuiCol_CheckMark]              = tokens::Accent;
    c[ImGuiCol_SliderGrab]             = tokens::Accent;
    c[ImGuiCol_SliderGrabActive]       = tokens::AccentHover;

    c[ImGuiCol_Button]                 = tokens::CardHover;
    c[ImGuiCol_ButtonHovered]          = tokens::BorderHover;
    c[ImGuiCol_ButtonActive]           = tokens::AccentBorder;

    c[ImGuiCol_Header]                 = tokens::CardHover;
    c[ImGuiCol_HeaderHovered]          = tokens::BorderHover;
    c[ImGuiCol_HeaderActive]           = tokens::BorderFocus;

    c[ImGuiCol_Separator]              = tokens::Border;
    c[ImGuiCol_SeparatorHovered]       = tokens::BorderHover;
    c[ImGuiCol_SeparatorActive]        = tokens::BorderFocus;

    c[ImGuiCol_ResizeGrip]             = tokens::Border;
    c[ImGuiCol_ResizeGripHovered]      = tokens::BorderHover;
    c[ImGuiCol_ResizeGripActive]       = tokens::Text;

    c[ImGuiCol_Tab]                    = tokens::Card;
    c[ImGuiCol_TabHovered]             = tokens::CardHover;
    c[ImGuiCol_TabSelected]            = tokens::CardHover;
    c[ImGuiCol_TabSelectedOverline]    = tokens::Accent;
    c[ImGuiCol_TabDimmed]              = tokens::Canvas;
    c[ImGuiCol_TabDimmedSelected]      = tokens::Card;

    c[ImGuiCol_PlotLines]              = tokens::Text;
    c[ImGuiCol_PlotLinesHovered]       = tokens::Ok;
    c[ImGuiCol_PlotHistogram]          = tokens::Text;
    c[ImGuiCol_PlotHistogramHovered]   = tokens::TextMuted;

    c[ImGuiCol_TableHeaderBg]          = tokens::CardHover;
    c[ImGuiCol_TableBorderStrong]      = tokens::Border;
    c[ImGuiCol_TableBorderLight]       = tokens::Border;
    c[ImGuiCol_TableRowBg]             = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt]          = ImVec4(1, 1, 1, 0.02f);

    c[ImGuiCol_TextSelectedBg]         = tokens::AccentSoft;
    c[ImGuiCol_DragDropTarget]         = tokens::Accent;
    c[ImGuiCol_NavCursor]              = tokens::Accent;
    c[ImGuiCol_NavWindowingHighlight]  = tokens::Text;
    c[ImGuiCol_NavWindowingDimBg]      = ImVec4(0, 0, 0, 0.68f);
    c[ImGuiCol_ModalWindowDimBg]       = ImVec4(0, 0, 0, 0.68f);
}

static std::string resolve_font_path(const char* filename)
{
    std::vector<std::filesystem::path> dirs;
    if (const char* base = SDL_GetBasePath()) {
        dirs.push_back(std::filesystem::path(base) / "assets" / "fonts");
    }
    dirs.push_back(std::filesystem::path("assets") / "fonts");
    dirs.push_back(std::filesystem::path("studio") / "assets" / "fonts");
#ifdef FALCON_STUDIO_SOURCE_DIR
    dirs.push_back(std::filesystem::path(FALCON_STUDIO_SOURCE_DIR) / "assets" / "fonts");
#endif
    for (const auto& d : dirs) {
        std::error_code ec;
        auto p = d / filename;
        if (std::filesystem::exists(p, ec) && std::filesystem::file_size(p, ec) > 1024) {
            return p.string();
        }
    }
    return {};
}

static std::string resolve_asset_path(const char* filename)
{
    std::vector<std::filesystem::path> dirs;
    if (const char* base = SDL_GetBasePath()) {
        dirs.push_back(std::filesystem::path(base) / "assets");
    }
    dirs.push_back(std::filesystem::path("assets"));
    dirs.push_back(std::filesystem::path("studio") / "assets");
#ifdef FALCON_STUDIO_SOURCE_DIR
    dirs.push_back(std::filesystem::path(FALCON_STUDIO_SOURCE_DIR) / "assets");
#endif
    for (const auto& d : dirs) {
        std::error_code ec;
        auto p = d / filename;
        if (std::filesystem::exists(p, ec) && std::filesystem::file_size(p, ec) > 64) {
            return p.string();
        }
    }
    return {};
}

LogoImage load_logo_image(const char* filename)
{
    LogoImage img;
    if (!filename || !*filename) return img;
    const std::string path = resolve_asset_path(filename);
    if (path.empty()) return img;
#ifdef _WIN32
    Gdiplus::GdiplusStartupInput startup{};
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &startup, nullptr) != Gdiplus::Ok) return img;
    {
        const std::wstring wpath = std::filesystem::path(path).wstring();
        Gdiplus::Bitmap bmp(wpath.c_str());
        if (bmp.GetLastStatus() == Gdiplus::Ok && bmp.GetWidth() > 0 && bmp.GetHeight() > 0) {
            const int w = static_cast<int>(bmp.GetWidth());
            const int h = static_cast<int>(bmp.GetHeight());
            Gdiplus::Rect rect(0, 0, w, h);
            Gdiplus::BitmapData bd{};
            if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead,
                             PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
                img.width = w;
                img.height = h;
                img.rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                for (int y = 0; y < h; ++y) {
                    const uint8_t* src = static_cast<const uint8_t*>(bd.Scan0) +
                                         static_cast<ptrdiff_t>(y) * bd.Stride;
                    uint8_t* dst = img.rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
                    for (int x = 0; x < w; ++x) {
                        dst[x * 4 + 0] = src[x * 4 + 2];
                        dst[x * 4 + 1] = src[x * 4 + 1];
                        dst[x * 4 + 2] = src[x * 4 + 0];
                        dst[x * 4 + 3] = src[x * 4 + 3];
                    }
                }
                bmp.UnlockBits(&bd);
            }
        }
    }
    Gdiplus::GdiplusShutdown(token);
#else
    std::ifstream f(path, std::ios::binary);
    if (!f) return img;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_PNG);
    if (!codec || bytes.empty()) return img;
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    AVPacket* pkt = av_packet_alloc();
    AVFrame* fr = av_frame_alloc();
    if (ctx && pkt && fr && avcodec_open2(ctx, codec, nullptr) >= 0) {
        pkt->data = bytes.data();
        pkt->size = static_cast<int>(bytes.size());
        if (avcodec_send_packet(ctx, pkt) >= 0 && avcodec_receive_frame(ctx, fr) >= 0 &&
            fr->width > 0 && fr->height > 0) {
            img.width = fr->width;
            img.height = fr->height;
            img.rgba.resize(static_cast<size_t>(fr->width) * static_cast<size_t>(fr->height) * 4);
            SwsContext* sws = sws_getContext(
                fr->width, fr->height, static_cast<enum AVPixelFormat>(fr->format),
                fr->width, fr->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (sws) {
                uint8_t* dst[4] = {img.rgba.data(), nullptr, nullptr, nullptr};
                int dst_ls[4] = {fr->width * 4, 0, 0, 0};
                sws_scale(sws, fr->data, fr->linesize, 0, fr->height, dst, dst_ls);
                sws_freeContext(sws);
            } else {
                img.width = 0;
                img.height = 0;
                img.rgba.clear();
            }
        }
    }
    if (fr) av_frame_free(&fr);
    if (pkt) av_packet_free(&pkt);
    if (ctx) avcodec_free_context(&ctx);
#endif
    return img;
}

static ImFont* add_tier(const std::string& path, float size, ImFont* fallback)
{
    ImFont* f = nullptr;
    if (!path.empty()) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        f = ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), size, &cfg);
    }
    return f ? f : fallback;
}

Fonts load_fonts(float fallback_scale, SDL_Window* window)
{
    ImGuiIO& io = ImGui::GetIO();
    Fonts fonts;

    float scale = 0.0f;
    if (window) {
        scale = SDL_GetWindowDisplayScale(window);
    }
    if (scale < 0.5f) {
        scale = (fallback_scale > 0.5f) ? fallback_scale : 1.0f;
    }
    scale = std::clamp(scale, 0.75f, 3.0f);

    std::string body_path    = resolve_font_path("Barlow-Medium.ttf");
    std::string heading_path = resolve_font_path("Barlow-SemiBold.ttf");
    std::string display_path = resolve_font_path("Barlow-Bold.ttf");
    const std::string mono_path = resolve_font_path("JetBrainsMono-Regular.ttf");
    if (body_path.empty()) body_path = resolve_font_path("Inter-Regular.ttf");
    if (heading_path.empty()) heading_path = body_path;
    if (display_path.empty()) display_path = heading_path;

    ImFont* base = nullptr;
    if (!body_path.empty()) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        base = io.Fonts->AddFontFromFileTTF(body_path.c_str(), tokens::FontBody * scale, &cfg);
    }
    if (!base) {
        base = io.Fonts->AddFontDefault();
    }

    fonts.body       = base;
    fonts.ui_regular = base;
    fonts.display    = add_tier(display_path, tokens::FontDisplay * scale, base);
    fonts.heading    = add_tier(heading_path, tokens::FontHeading * scale, base);
    fonts.caption    = add_tier(body_path, tokens::FontCaption * scale, base);
    fonts.mono       = add_tier(mono_path, tokens::FontMono * scale, base);
    fonts.mono_small = fonts.mono;
    fonts.mono_large = add_tier(mono_path, tokens::FontMonoLarge * scale, base);
    io.FontDefault  = fonts.body;

    return fonts;
}

} // namespace falcon::ui
