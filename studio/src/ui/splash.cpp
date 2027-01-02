#include "ui/splash.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace falcon::ui {

namespace {

float Clamp01(float v)
{
    return std::clamp(v, 0.0f, 1.0f);
}

float EaseOutCubic(float t)
{
    const float u = 1.0f - Clamp01(t);
    return 1.0f - u * u * u;
}

float TrackedWidth(ImFont* font, const char* text, float tracking)
{
    if (!font || !text) return 0.0f;
    float w = 0.0f;
    const size_t n = std::strlen(text);
    for (size_t i = 0; i < n; ++i) {
        const char ch[2] = {text[i], 0};
        w += font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, ch, ch + 1).x;
        if (i + 1 < n) w += tracking;
    }
    return w;
}

void DrawTracked(ImDrawList* dl, ImFont* font, float center_x, float y, ImU32 col,
                 const char* text, float tracking)
{
    if (!font || !text) return;
    const float total = TrackedWidth(font, text, tracking);
    float x = center_x - total * 0.5f;
    const size_t n = std::strlen(text);
    for (size_t i = 0; i < n; ++i) {
        const char ch[2] = {text[i], 0};
        const float cw = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, ch, ch + 1).x;
        dl->AddText(font, font->FontSize, ImVec2(x, y), col, ch);
        x += cw + tracking;
    }
}

} // namespace

void SplashScreen::start(double now)
{
    active_ = true;
    posed_ = false;
    start_time_ = now;
    skip_time_ = -1.0;
}

void SplashScreen::pose(double now, float t)
{
    active_ = true;
    posed_ = true;
    start_time_ = now;
    skip_time_ = -1.0;
    posed_t_ = t;
}

void SplashScreen::stop()
{
    active_ = false;
    posed_ = false;
}

void SplashScreen::render(ImDrawList* dl, ImVec2 pos, ImVec2 size, SDL_Texture* logo,
                          int logo_w, int logo_h, ImFont* title_font, ImFont* caption_font,
                          ImFont* mono_font, double now)
{
    if (!active_ || !dl) return;

    if (!posed_ && skip_time_ < 0.0) {
        ImGuiIO& io = ImGui::GetIO();
        bool skip = io.MouseClicked[0] || io.MouseClicked[1] || io.MouseClicked[2];
        if (!skip) {
            for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
                if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false)) {
                    skip = true;
                    break;
                }
            }
        }
        if (skip) skip_time_ = now;
    }

    const float t = posed_ ? posed_t_ : static_cast<float>(now - start_time_);
    float alpha = 1.0f;
    if (!posed_) {
        if (skip_time_ >= 0.0) {
            const float out = static_cast<float>((now - skip_time_) / 0.16);
            alpha = 1.0f - Clamp01(out);
            if (out >= 1.0f) {
                active_ = false;
                return;
            }
        } else {
            if (t >= 3.0f) {
                active_ = false;
                return;
            }
            if (t > 2.8f) alpha = 1.0f - (t - 2.8f) / 0.20f;
        }
    }
    alpha = Clamp01(alpha);

    const ImVec2 p1(pos.x + size.x, pos.y + size.y);
    dl->AddRectFilled(pos, p1, RawCol(tokens::Canvas, alpha));

    const float cx = pos.x + size.x * 0.5f;
    const float cy = pos.y + size.y * 0.5f;
    const float glow_cy = cy - 34.0f;

    const float breath = 0.62f + 0.38f * std::sin(t * 3.1f);
    const int rings = 22;
    for (int i = 0; i < rings; ++i) {
        const float k = static_cast<float>(i) / static_cast<float>(rings - 1);
        const float rr = 26.0f + (1.0f - k) * 250.0f;
        const float a = (0.018f + 0.16f * k * k) * breath * alpha;
        dl->AddCircleFilled(ImVec2(cx, glow_cy), rr,
                            RawCol(ImVec4(tokens::Accent.x, tokens::Accent.y, tokens::Accent.z, a), 1.0f));
    }

    const float logo_p = Clamp01(t / 0.45f);
    const float logo_ease = EaseOutCubic(logo_p);
    const float logo_alpha = logo_ease * alpha;
    const float target_w = std::min(size.x * 0.36f, 420.0f);
    const float aspect = (logo_w > 0 && logo_h > 0) ? static_cast<float>(logo_h) / static_cast<float>(logo_w)
                                                    : 0.213f;
    const float target_h = target_w * aspect;
    if (logo && logo_w > 0 && logo_h > 0 && logo_p > 0.0f) {
        const float scale = 0.88f + 0.12f * logo_ease;
        const float w = target_w * scale;
        const float h = target_h * scale;
        dl->AddImage(reinterpret_cast<ImTextureID>(logo),
                     ImVec2(cx - w * 0.5f, glow_cy - h * 0.5f),
                     ImVec2(cx + w * 0.5f, glow_cy + h * 0.5f),
                     ImVec2(0, 0), ImVec2(1, 1),
                     RawCol(ImVec4(1.0f, 1.0f, 1.0f, logo_alpha), 1.0f));
    }

    const float text_p = Clamp01((t - 0.22f) / 0.43f);
    const float text_ease = EaseOutCubic(text_p);
    const float rise = (1.0f - text_ease) * 8.0f;
    const float text_alpha = text_ease * alpha;
    const float title_y = glow_cy + target_h * 0.5f + 38.0f + rise;
    if (title_font) {
        DrawTracked(dl, title_font, cx, title_y, RawCol(tokens::Text, text_alpha),
                    "FALCON STUDIO", 4.0f);
    }
    const float title_h = title_font ? title_font->FontSize : 24.0f;
    const float cap_y = title_y + title_h + 10.0f + rise * 0.6f;
    if (caption_font) {
        DrawTracked(dl, caption_font, cx, cap_y, RawCol(tokens::TextMuted, text_alpha),
                    "HD FPV WORKSTATION", 2.8f);
    }

    (void)mono_font;
}

} // namespace falcon::ui
