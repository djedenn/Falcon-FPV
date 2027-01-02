#include "ui/widgets.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>

namespace falcon::ui {

namespace {

const Fonts* g_fonts = nullptr;

ImFont* BodyFont()   { return UiFontBody(); }
ImFont* HeadingFont(){ return UiFontHeading(); }
ImFont* CaptionFont(){ return UiFontCaption(); }
ImFont* MonoFont()   { return UiFontMono(); }

std::string VisibleLabel(const char* label)
{
    if (!label) return {};
    const std::string s(label);
    const size_t p = s.find("##");
    return p == std::string::npos ? s : s.substr(0, p);
}

ImVec2 Measure(ImFont* font, const char* text)
{
    if (!text || !*text) return ImVec2(0.0f, font ? font->FontSize : 0.0f);
    if (!font) return ImGui::CalcTextSize(text);
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text);
}

void AddTextF(ImDrawList* dl, ImFont* font, ImVec2 pos, ImU32 col, const char* text)
{
    if (!text || !*text) return;
    if (font) dl->AddText(font, font->FontSize, pos, col, text);
    else dl->AddText(pos, col, text);
}

float GetAnimated(ImGuiID key, float target, float speed)
{
    ImGuiStorage* st = ImGui::GetStateStorage();
    const float cur = st->GetFloat(key, target);
    const float val = ExpLerp(cur, target, speed, AnimDt());
    st->SetFloat(key, val);
    return val;
}

ImGuiID Derived(const char* id, const char* suffix)
{
    return ImGui::GetID((std::string(id) + suffix).c_str());
}

float BadgeWidth(const char* label, ImFont* font)
{
    const ImVec2 ts = Measure(font, label);
    return 12.0f + 6.0f + 6.0f + ts.x + 10.0f;
}

void DrawBadgeAt(ImDrawList* dl, ImVec2 pos, const char* label, ImVec4 accent, bool soft, bool pulse)
{
    ImFont* f = CaptionFont();
    const ImVec2 ts = Measure(f, label);
    const float h = 24.0f;
    const float w = BadgeWidth(label, f);
    const ImVec2 p1(pos.x + w, pos.y + h);
    const ImVec4 bg = soft ? ImVec4(accent.x, accent.y, accent.z, 0.13f) : tokens::CardHover;
    const ImVec4 bd = soft ? ImVec4(accent.x, accent.y, accent.z, 0.38f) : tokens::BorderHover;
    dl->AddRectFilled(pos, p1, Col(bg), h * 0.5f);
    dl->AddRect(pos, p1, Col(bd), h * 0.5f);
    const ImVec2 dot(pos.x + 12.0f, pos.y + h * 0.5f);
    dl->AddCircleFilled(dot, 3.0f, Col(accent, pulse ? PulseAlpha() : 1.0f));
    const ImVec2 tp(pos.x + 12.0f + 10.0f, pos.y + (h - ts.y) * 0.5f);
    AddTextF(dl, f, tp, Col(tokens::Text), label);
}

bool ButtonCore(const char* id, const char* label, ImVec2 size, ButtonVariant variant,
                bool enabled, Icon icon)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const std::string vis = VisibleLabel(label);
    ImFont* f = BodyFont();

    bool clicked = false;
    bool hovered = false;
    bool held = false;
    if (enabled) {
        clicked = ImGui::InvisibleButton(id, size);
        hovered = ImGui::IsItemHovered();
        held = ImGui::IsItemActive();
    } else {
        ImGui::Dummy(size);
    }

    const float hov = enabled ? GetAnimated(Derived(id, "_ang"), hovered ? 1.0f : 0.0f, 14.0f) : 0.0f;
    const float alpha = enabled ? 1.0f : 0.38f;
    const ImVec2 p0 = pos;
    const ImVec2 p1(pos.x + size.x, pos.y + size.y);
    const float rad = tokens::RadiusInput;

    ImVec4 bg, bd, fg;
    switch (variant) {
    case ButtonVariant::Primary:
        bg = MixColor(tokens::CtaBg, tokens::CtaBgHover, hov);
        if (held) bg = tokens::AccentPressed;
        bd = MixColor(tokens::Accent, tokens::AccentHover, hov);
        fg = tokens::CtaText;
        break;
    case ButtonVariant::Secondary:
        bg = MixColor(tokens::Input, tokens::CardHover, hov);
        bd = MixColor(tokens::Border, tokens::BorderHover, hov);
        fg = tokens::Text;
        break;
    case ButtonVariant::Danger:
        bg = MixColor(ImVec4(tokens::Err.x, tokens::Err.y, tokens::Err.z, 0.12f),
                      ImVec4(tokens::Err.x, tokens::Err.y, tokens::Err.z, 0.24f), hov);
        bd = MixColor(ImVec4(tokens::Err.x, tokens::Err.y, tokens::Err.z, 0.42f),
                      ImVec4(tokens::Err.x, tokens::Err.y, tokens::Err.z, 0.78f), hov);
        fg = tokens::Text;
        break;
    case ButtonVariant::Ghost:
        bg = ImVec4(tokens::CardHover.x, tokens::CardHover.y, tokens::CardHover.z, 0.70f * hov);
        bd = ImVec4(tokens::Border.x, tokens::Border.y, tokens::Border.z, 0.0f);
        fg = MixColor(tokens::TextMuted, tokens::Text, hov);
        break;
    }

    if (variant == ButtonVariant::Primary && hov > 0.01f) {
        dl->AddRect(ImVec2(p0.x - 1.0f, p0.y - 1.0f), ImVec2(p1.x + 1.0f, p1.y + 1.0f),
                    Col(tokens::AccentGlow, alpha * hov), rad + 1.0f, 0, 2.0f);
    }
    dl->AddRectFilled(p0, p1, Col(bg, alpha), rad);
    if (variant != ButtonVariant::Ghost || hov > 0.01f) {
        dl->AddRect(p0, p1, Col(bd, alpha), rad, 0, 1.0f);
    }

    const float icon_sz = (icon != Icon::None) ? 16.0f : 0.0f;
    const float gap = (icon != Icon::None) ? 8.0f : 0.0f;
    ImVec2 ts = Measure(f, vis.c_str());
    const float max_text_w = std::max(0.0f, size.x - 24.0f - icon_sz - gap);
    std::string draw_txt = vis;
    if (ts.x > max_text_w) {
        draw_txt = FitTextEllipsis(vis.c_str(), max_text_w, f);
        ts = Measure(f, draw_txt.c_str());
    }
    const float content_w = ts.x + icon_sz + gap;
    const float cx = p0.x + (size.x - content_w) * 0.5f;
    const float cy = p0.y + size.y * 0.5f;

    if (icon != Icon::None) {
        DrawIcon(dl, icon, ImVec2(cx + icon_sz * 0.5f, cy), icon_sz, Col(fg, alpha), 1.7f);
    }
    const ImVec2 tp(cx + icon_sz + gap, cy - ts.y * 0.5f);
    AddTextF(dl, f, tp, Col(fg, alpha), draw_txt.c_str());
    if (variant == ButtonVariant::Primary) {
        AddTextF(dl, f, ImVec2(tp.x + 0.45f, tp.y), Col(fg, alpha * 0.85f), draw_txt.c_str());
    }
    return clicked;
}

} // namespace

void BindWidgetFonts(const Fonts& fonts)
{
    g_fonts = &fonts;
}

ImFont* UiFontBody()    { return (g_fonts && g_fonts->body) ? g_fonts->body : ImGui::GetFont(); }
ImFont* UiFontHeading() { return (g_fonts && g_fonts->heading) ? g_fonts->heading : UiFontBody(); }
ImFont* UiFontCaption() { return (g_fonts && g_fonts->caption) ? g_fonts->caption : UiFontBody(); }
ImFont* UiFontMono()    { return (g_fonts && g_fonts->mono) ? g_fonts->mono : UiFontBody(); }
ImFont* UiFontDisplay() { return (g_fonts && g_fonts->display) ? g_fonts->display : UiFontHeading(); }
ImFont* UiFontMonoLarge() { return (g_fonts && g_fonts->mono_large) ? g_fonts->mono_large : UiFontMono(); }

float ButtonWidth(const char* label, bool with_icon)
{
    const std::string vis = VisibleLabel(label);
    const ImVec2 ts = Measure(BodyFont(), vis.c_str());
    return std::ceil(ts.x + 32.0f + (with_icon ? 24.0f : 0.0f));
}

bool PrimaryButton(const char* label, float height, Icon icon)
{
    const float w = ButtonWidth(label, icon != Icon::None);
    return ButtonCore(label, label, ImVec2(w, height), ButtonVariant::Primary, true, icon);
}

bool SecondaryButton(const char* label, float height, Icon icon)
{
    const float w = ButtonWidth(label, icon != Icon::None);
    return ButtonCore(label, label, ImVec2(w, height), ButtonVariant::Secondary, true, icon);
}

bool DangerButton(const char* label, float height, Icon icon)
{
    const float w = ButtonWidth(label, icon != Icon::None);
    return ButtonCore(label, label, ImVec2(w, height), ButtonVariant::Danger, true, icon);
}

bool DrawButtonAt(const char* id, const char* label, ImVec2 pos, ImVec2 size,
                  ButtonVariant variant, bool enabled, Icon icon)
{
    const ImVec2 saved = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(pos);
    const bool clicked = ButtonCore(id, label, size, variant, enabled, icon);
    ImGui::SetCursorScreenPos(saved);
    return clicked;
}

int SegmentedControl(const char* id, const char* const* labels, int count, int selected,
                     float width, float height)
{
    if (count <= 0 || !labels) return selected;
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float total_w = (width > 0.0f) ? width : ImGui::GetContentRegionAvail().x;
    const float pad = 4.0f;
    const float gap = 4.0f;
    const float seg_w = (total_w - pad * 2.0f - gap * static_cast<float>(count - 1)) / static_cast<float>(count);
    const float seg_h = height - pad * 2.0f;
    const ImVec2 p1(p0.x + total_w, p0.y + height);

    dl->AddRectFilled(p0, p1, Col(tokens::Input), tokens::RadiusCard);
    dl->AddRect(p0, p1, Col(tokens::Border), tokens::RadiusCard, 0, 1.0f);

    const float sel_anim = GetAnimated(ImGui::GetID("sel"), static_cast<float>(selected), 16.0f);
    const float pill_x = p0.x + pad + (seg_w + gap) * sel_anim;
    const ImVec2 pp0(pill_x, p0.y + pad);
    const ImVec2 pp1(pill_x + seg_w, p0.y + pad + seg_h);
    dl->AddRectFilled(pp0, pp1, Col(tokens::CardHover), tokens::RadiusInput);
    dl->AddRect(pp0, pp1, Col(tokens::AccentBorder), tokens::RadiusInput, 0, 1.0f);
    dl->AddRectFilled(ImVec2(pp0.x + 14.0f, pp1.y - 2.0f),
                      ImVec2(pp1.x - 14.0f, pp1.y), Col(tokens::Accent), 1.0f);

    ImFont* f = BodyFont();
    int result = selected;
    for (int i = 0; i < count; ++i) {
        const ImVec2 s0(p0.x + pad + (seg_w + gap) * static_cast<float>(i), p0.y + pad);
        const ImVec2 s1(s0.x + seg_w, s0.y + seg_h);
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(s0);
        if (ImGui::InvisibleButton("seg", ImVec2(seg_w, seg_h))) {
            result = i;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();

        const bool is_sel = (i == selected);
        const ImVec4 fg = is_sel ? tokens::Text
                         : (hovered ? tokens::Text : tokens::TextMuted);
        const std::string txt = FitTextEllipsis(labels[i], std::max(0.0f, seg_w - 12.0f), f);
        const ImVec2 ts = Measure(f, txt.c_str());
        const ImVec2 tp(s0.x + (seg_w - ts.x) * 0.5f, s0.y + (seg_h - ts.y) * 0.5f);
        AddTextF(dl, f, tp, Col(fg), txt.c_str());
        if (is_sel) AddTextF(dl, f, ImVec2(tp.x + 0.35f, tp.y), Col(fg), txt.c_str());
    }
    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(total_w, height));
    ImGui::PopID();
    return result;
}

bool ToggleSwitch(const char* id, bool* value)
{
    if (!value) return false;
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 size(44.0f, 24.0f);
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    const bool clicked = ImGui::InvisibleButton("##sw", size);
    if (clicked) *value = !*value;
    const bool hovered = ImGui::IsItemHovered();
    const float t = GetAnimated(ImGui::GetID("t"), *value ? 1.0f : 0.0f, 16.0f);

    const ImVec4 track = MixColor(tokens::Input, tokens::Accent, t);
    const ImVec4 border = MixColor(hovered ? tokens::BorderHover : tokens::Border,
                                   tokens::AccentHover, t);
    if (t > 0.05f) {
        dl->AddCircleFilled(ImVec2(p0.x + 12.0f + (size.x - 24.0f) * t, p0.y + 12.0f),
                            14.0f, Col(tokens::Accent, 0.18f * t));
    }
    dl->AddRectFilled(p0, p1, Col(track), 12.0f);
    dl->AddRect(p0, p1, Col(border), 12.0f, 0, 1.0f);
    const float knob_r = 8.0f;
    const float kx = p0.x + 12.0f + (size.x - 24.0f) * t;
    const ImVec4 knob = MixColor(tokens::TextMuted, tokens::CtaText, t);
    dl->AddCircleFilled(ImVec2(kx, p0.y + 12.0f), knob_r, Col(knob));
    ImGui::PopID();
    return clicked;
}

bool ChannelPicker(const char* id, int* channel, float width, float height)
{
    if (!channel) return false;
    static const int kChannels[] = {
        36, 40, 44, 48, 52, 56, 60, 64,
        100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
        149, 153, 157, 161, 165
    };
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImFont* body = BodyFont();
    const float pad_y = std::max(6.0f, (height - body->FontSize) * 0.5f - 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f, pad_y));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, tokens::Input);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, tokens::CardHover);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, tokens::Input);
    ImGui::PushStyleColor(ImGuiCol_Border, tokens::Border);
    ImGui::SetNextItemWidth(width);
    const bool open = ImGui::BeginCombo("##chcombo", "",
                                        ImGuiComboFlags_HeightLarge | ImGuiComboFlags_NoArrowButton);
    bool changed = false;
    if (open) {
        ImFont* mono = MonoFont();
        ImGui::PushFont(mono);
        for (int ch : kChannels) {
            char lbl[64];
            std::snprintf(lbl, sizeof(lbl), "Ch %3d      %4d MHz", ch, 5000 + ch * 5);
            if (ImGui::Selectable(lbl, ch == *channel)) {
                *channel = ch;
                changed = true;
            }
        }
        ImGui::PopFont();
        ImGui::EndCombo();
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();

    const float h = ImGui::GetFrameHeight();
    const ImVec2 p1(p0.x + width, p0.y + h);
    const float reserve = 36.0f;
    const float divider_x = p1.x - reserve;
    const bool hovered = ImGui::IsMouseHoveringRect(p0, p1) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (hovered || open) {
        dl->AddRect(p0, p1, Col(open ? tokens::AccentBorder : tokens::BorderHover),
                    tokens::RadiusInput, 0, 1.5f);
    }
    dl->AddLine(ImVec2(divider_x, p0.y + 8.0f), ImVec2(divider_x, p1.y - 8.0f),
                Col(tokens::Border), 1.0f);
    char mhz[32];
    std::snprintf(mhz, sizeof(mhz), "%d MHz", 5000 + *channel * 5);
    ImFont* mf = MonoFont();
    const ImVec2 ms = Measure(mf, mhz);
    const float mhz_right = divider_x - 12.0f;
    const float mhz_x = mhz_right - ms.x;
    const bool show_mhz = (mhz_x > p0.x + 64.0f);
    if (show_mhz) {
        AddTextF(dl, mf, ImVec2(mhz_x, p0.y + (h - ms.y) * 0.5f), Col(tokens::TextMuted), mhz);
    }
    char main_lbl[32];
    std::snprintf(main_lbl, sizeof(main_lbl), "Ch %d", *channel);
    const float right_limit = show_mhz ? (mhz_x - 8.0f) : (divider_x - 8.0f);
    const float label_max = std::max(24.0f, right_limit - (p0.x + 14.0f));
    const std::string label_fit = FitTextEllipsis(main_lbl, label_max, body);
    const ImVec2 ts = Measure(body, label_fit.c_str());
    AddTextF(dl, body, ImVec2(p0.x + 14.0f, p0.y + (h - ts.y) * 0.5f),
             Col(tokens::Text), label_fit.c_str());
    DrawIcon(dl, Icon::ChevronDown, ImVec2(divider_x + reserve * 0.5f, p0.y + h * 0.5f),
             14.0f, Col(tokens::TextMuted), 1.6f);
    ImGui::PopID();
    return changed;
}

void StatusBadge(const char* label, ImVec4 accent, bool soft, bool pulse)
{
    if (!label) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float w = BadgeWidth(label, CaptionFont());
    DrawBadgeAt(dl, pos, label, accent, soft, pulse);
    ImGui::Dummy(ImVec2(w, 24.0f));
}

void SectionHeader(const char* title, const char* subtitle)
{
    if (!title) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float avail = std::max(100.0f, ImGui::GetContentRegionAvail().x);
    ImFont* hf = HeadingFont();
    const ImVec2 ts = Measure(hf, title);
    AddTextF(dl, hf, ImVec2(pos.x, pos.y), Col(tokens::Text), title);
    float w = ts.x;
    if (subtitle && *subtitle) {
        ImFont* cf = CaptionFont();
        const float sx = pos.x + ts.x + 10.0f;
        const float maxw = std::max(0.0f, avail - ts.x - 10.0f);
        const std::string fit = FitTextEllipsis(subtitle, maxw, cf);
        const ImVec2 cs = Measure(cf, fit.c_str());
        AddTextF(dl, cf, ImVec2(sx, pos.y + (ts.y - cs.y) - 1.0f), Col(tokens::TextMuted), fit.c_str());
        w = ts.x + 10.0f + cs.x;
    }
    ImGui::Dummy(ImVec2(std::min(w, avail), std::max(ts.y, 20.0f)));
}

void KeyValueRow(const char* key, const char* value, ImVec4 value_color)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float avail = std::max(80.0f, ImGui::GetContentRegionAvail().x);
    ImFont* kf = CaptionFont();
    ImFont* vf = BodyFont();
    const std::string key_fit = FitTextEllipsis(key ? key : "", avail * 0.46f, kf);
    const ImVec2 ks = Measure(kf, key_fit.c_str());
    const float val_max = std::max(0.0f, avail - std::max(ks.x, avail * 0.25f) - 12.0f);
    const std::string val_fit = FitTextEllipsis(value ? value : "", val_max, vf);
    const ImVec2 vs = Measure(vf, val_fit.c_str());
    const float h = std::max(ks.y, vs.y) + 10.0f;
    AddTextF(dl, kf, ImVec2(pos.x, pos.y + (h - ks.y) * 0.5f), Col(tokens::TextMuted), key_fit.c_str());
    AddTextF(dl, vf, ImVec2(pos.x + avail - vs.x, pos.y + (h - vs.y) * 0.5f),
             Col(value_color), val_fit.c_str());
    ImGui::Dummy(ImVec2(avail, h));
}

std::string FitTextEllipsis(const char* text, float max_width, ImFont* font)
{
    if (!text) return {};
    ImFont* f = font ? font : BodyFont();
    const std::string s(text);
    const ImVec2 full = Measure(f, s.c_str());
    if (full.x <= max_width) return s;
    const char* ell = "...";
    const float ell_w = Measure(f, ell).x;
    if (max_width <= ell_w) return {};
    size_t lo = 0, hi = s.size();
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        const std::string probe = s.substr(0, mid) + ell;
        if (Measure(f, probe.c_str()).x <= max_width) lo = mid;
        else hi = mid - 1;
    }
    return s.substr(0, lo) + ell;
}

void DrawTextEllipsis(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text, float max_width,
                      ImFont* font)
{
    ImFont* f = font ? font : BodyFont();
    const std::string fit = FitTextEllipsis(text, max_width, f);
    AddTextF(dl, f, pos, col, fit.c_str());
}

namespace {

struct CardCtx {
    ImDrawList* dl = nullptr;
    ImVec2 p0;
    float w = 0.0f;
    float padding = tokens::S20;
    bool selected = false;
    bool fixed_h = false;
    float hov = 0.0f;
    ImGuiID kx0 = 0;
    ImGuiID ky0 = 0;
    ImGuiID kx1 = 0;
    ImGuiID ky1 = 0;
};

std::vector<CardCtx> g_card_stack;
float g_last_card_h = 0.0f;

} // namespace

float LastCardHeight()
{
    return g_last_card_h;
}

void BeginCard(const char* id, ImVec2 size, float padding, bool selected)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = (size.x > 0.0f) ? size.x : ImGui::GetContentRegionAvail().x;
    const float h = (size.y > 0.0f) ? size.y : 0.0f;
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID kx0 = Derived(id, "_rx0");
    const ImGuiID ky0 = Derived(id, "_ry0");
    const ImGuiID kx1 = Derived(id, "_rx1");
    const ImGuiID ky1 = Derived(id, "_ry1");
    const ImVec2 prev0(st->GetFloat(kx0, 0.0f), st->GetFloat(ky0, 0.0f));
    const ImVec2 prev1(st->GetFloat(kx1, 0.0f), st->GetFloat(ky1, 0.0f));
    bool hovered = false;
    if (prev1.x > prev0.x && prev1.y > prev0.y) {
        hovered = ImGui::IsMouseHoveringRect(prev0, prev1) &&
                  ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                         ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    }
    const float hov = GetAnimated(Derived(id, "_cardhov"), (hovered && !selected) ? 1.0f : 0.0f, 14.0f);
    const ImVec4 fill = selected ? MixColor(tokens::Card, tokens::Accent, 0.10f)
                                 : MixColor(tokens::Card, tokens::CardHover, hov);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, fill);
    if (size.y <= 0.0f) {
        ImGui::BeginChild(id, ImVec2(w, 0.0f),
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    } else {
        ImGui::BeginChild(id, ImVec2(w, h), ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    }
    CardCtx ctx;
    ctx.dl = dl;
    ctx.p0 = p0;
    ctx.w = w;
    ctx.padding = padding;
    ctx.selected = selected;
    ctx.fixed_h = (size.y > 0.0f);
    ctx.hov = hov;
    ctx.kx0 = kx0;
    ctx.ky0 = ky0;
    ctx.kx1 = kx1;
    ctx.ky1 = ky1;
    g_card_stack.push_back(ctx);
}

void EndCard()
{
    if (g_card_stack.empty()) return;
    const CardCtx ctx = g_card_stack.back();
    g_card_stack.pop_back();
    const ImVec2 csz = ImGui::GetWindowSize();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    const float h = csz.y;
    const ImVec2 p1(ctx.p0.x + ctx.w, ctx.p0.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (ctx.selected) {
        dl->AddRect(ImVec2(ctx.p0.x - 1.0f, ctx.p0.y - 1.0f), ImVec2(p1.x + 1.0f, p1.y + 1.0f),
                    Col(tokens::AccentGlow, 0.55f), tokens::RadiusCard + 1.0f, 0, 3.0f);
        dl->AddRect(ctx.p0, p1, Col(tokens::AccentBorder), tokens::RadiusCard, 0, 1.5f);
    } else {
        dl->AddRect(ctx.p0, p1, Col(MixColor(tokens::Border, tokens::BorderHover, ctx.hov)),
                    tokens::RadiusCard, 0, 1.0f);
    }
    ImGuiStorage* st = ImGui::GetStateStorage();
    st->SetFloat(ctx.kx0, ctx.p0.x);
    st->SetFloat(ctx.ky0, ctx.p0.y);
    st->SetFloat(ctx.kx1, p1.x);
    st->SetFloat(ctx.ky1, p1.y);
    g_last_card_h = h;
}

namespace {

float TextLineH(ImFont* f)
{
    return std::max(1.0f, Measure(f, "Ag").y);
}

float KeyRowH()
{
    return std::max(TextLineH(CaptionFont()), TextLineH(BodyFont())) + 10.0f;
}

void DrawTagPill(ImDrawList* dl, ImVec2 pos, const char* label, bool selected)
{
    if (!label || !*label) return;
    ImFont* f = CaptionFont();
    const ImVec2 ts = Measure(f, label);
    const float h = 20.0f;
    const float w = ts.x + 16.0f;
    const ImVec2 p1(pos.x + w, pos.y + h);
    const ImVec4 bg = selected ? ImVec4(tokens::Accent.x, tokens::Accent.y, tokens::Accent.z, 0.14f)
                               : tokens::Input;
    const ImVec4 bd = selected ? tokens::AccentBorder : tokens::Border;
    dl->AddRectFilled(pos, p1, Col(bg), 5.0f);
    dl->AddRect(pos, p1, Col(bd), 5.0f, 0, 1.0f);
    AddTextF(dl, f, ImVec2(pos.x + 8.0f, pos.y + (h - ts.y) * 0.5f),
             Col(selected ? tokens::Text : tokens::TextMuted), label);
}

} // namespace

float DeviceCardHeight(const DeviceCardSpec& spec)
{
    float h = tokens::S20 * 2.0f + 40.0f + 16.0f;
    if (!spec.badges.empty()) h += 24.0f + 12.0f;
    h += KeyRowH() * static_cast<float>(spec.rows.size());
    if (!spec.rows.empty()) h += 8.0f;
    if (!spec.cta_label.empty()) h += 38.0f;
    return std::ceil(h) + 2.0f;
}

bool DeviceCard(const char* id, const DeviceCardSpec& spec, ImVec2 size)
{
    ImGui::PushID(id);
    const float pad = tokens::S20;
    BeginCard("##dc", ImVec2(size.x, size.y), pad, false);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 0.0f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float avail = ImGui::GetContentRegionAvail().x;

    const ImVec2 icon_r0(p0.x, p0.y);
    const ImVec2 icon_r1(p0.x + 40.0f, p0.y + 40.0f);
    dl->AddRectFilled(icon_r0, icon_r1, Col(tokens::Input), tokens::RadiusInput);
    dl->AddRect(icon_r0, icon_r1, Col(tokens::Border), tokens::RadiusInput, 0, 1.0f);
    DrawIcon(dl, spec.icon, ImVec2(p0.x + 20.0f, p0.y + 20.0f), 20.0f, Col(tokens::Text), 1.7f);

    const float text_x = p0.x + 54.0f;
    const float badge_w = spec.status_text.empty() ? 0.0f : BadgeWidth(spec.status_text.c_str(), CaptionFont());
    const float title_max = std::max(60.0f, avail - 54.0f - badge_w - 10.0f);
    ImFont* hf = HeadingFont();
    const std::string title_fit = FitTextEllipsis(spec.title.c_str(), title_max, hf);
    const ImVec2 ts = Measure(hf, title_fit.c_str());
    AddTextF(dl, hf, ImVec2(text_x, p0.y + 1.0f), Col(tokens::Text), title_fit.c_str());

    ImFont* cf = CaptionFont();
    const std::string sub_fit = FitTextEllipsis(spec.subtitle.c_str(), std::max(60.0f, avail - 54.0f), cf);
    AddTextF(dl, cf, ImVec2(text_x, p0.y + 1.0f + ts.y + 6.0f), Col(tokens::TextMuted), sub_fit.c_str());

    if (!spec.status_text.empty()) {
        DrawBadgeAt(dl, ImVec2(p0.x + avail - badge_w, p0.y + 4.0f), spec.status_text.c_str(),
                    spec.status_color, false, spec.pulse_status);
    }
    ImGui::Dummy(ImVec2(avail, 40.0f + 16.0f));

    if (!spec.badges.empty()) {
        const ImVec2 bp = ImGui::GetCursorScreenPos();
        float bx = bp.x;
        for (const auto& b : spec.badges) {
            const float bw = BadgeWidth(b.first.c_str(), CaptionFont());
            if (bx + bw > p0.x + avail + 1.0f) break;
            DrawBadgeAt(dl, ImVec2(bx, bp.y), b.first.c_str(), b.second, true,
                        std::abs(b.second.x - tokens::Warn.x) < 0.001f);
            bx += bw + 8.0f;
        }
        ImGui::Dummy(ImVec2(avail, 24.0f));
        ImGui::Dummy(ImVec2(avail, 12.0f));
    }

    for (const auto& row : spec.rows) {
        KeyValueRow(row.first.c_str(), row.second.c_str());
    }
    if (!spec.rows.empty()) ImGui::Dummy(ImVec2(avail, 8.0f));

    bool clicked = false;
    if (!spec.cta_label.empty()) {
        const float cta_h = 38.0f;
        if (size.y > 0.0f) {
            const float target_y = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - pad - cta_h;
            if (ImGui::GetCursorScreenPos().y < target_y) {
                ImGui::SetCursorScreenPos(ImVec2(p0.x, target_y));
            }
        }
        const std::string lbl = spec.cta_label + "##cta";
        if (!spec.cta_enabled) ImGui::BeginDisabled();
        if (spec.primary_cta) clicked = PrimaryButton(lbl.c_str(), cta_h);
        else clicked = SecondaryButton(lbl.c_str(), cta_h);
        if (!spec.cta_enabled) ImGui::EndDisabled();
    }
    ImGui::PopStyleVar();
    EndCard();
    ImGui::PopID();
    return clicked;
}

float PresetCardHeight(const PresetCardSpec& spec)
{
    const float title_h = std::max(TextLineH(HeadingFont()), 22.0f);
    const float caption_h = TextLineH(CaptionFont());
    const float mono_h = TextLineH(MonoFont());
    const float l3_h = spec.spec_line3.empty() ? 0.0f : (6.0f + caption_h);
    return std::ceil(tokens::S20 + title_h + 10.0f + 20.0f + 8.0f + caption_h +
                     14.0f + 1.0f + 12.0f + mono_h + 8.0f + caption_h + l3_h + tokens::S20 + 2.0f);
}

bool PresetCard(const char* id, const PresetCardSpec& spec, bool selected, ImVec2 size)
{
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    const bool clicked = ImGui::InvisibleButton("##pc", size);
    const bool hovered = ImGui::IsItemHovered();
    const float hov = GetAnimated(ImGui::GetID("hov"), hovered ? 1.0f : 0.0f, 14.0f);

    ImVec4 fill = MixColor(tokens::Card, tokens::CardHover, hov);
    if (selected) fill = MixColor(tokens::Card, tokens::Accent, 0.10f);
    dl->AddRectFilled(p0, p1, Col(fill), tokens::RadiusCard);
    if (selected) {
        dl->AddRect(ImVec2(p0.x - 1.0f, p0.y - 1.0f), ImVec2(p1.x + 1.0f, p1.y + 1.0f),
                    Col(tokens::AccentGlow, 0.55f), tokens::RadiusCard + 1.0f, 0, 3.0f);
        dl->AddRect(p0, p1, Col(tokens::AccentBorder), tokens::RadiusCard, 0, 1.5f);
    } else {
        dl->AddRect(p0, p1, Col(MixColor(tokens::Border, tokens::BorderHover, hov)),
                    tokens::RadiusCard, 0, 1.0f);
    }

    ImFont* hf = HeadingFont();
    ImFont* cf = CaptionFont();
    ImFont* mf = MonoFont();

    const float pad = tokens::S20;
    const float inner_w = size.x - pad * 2.0f;
    const float title_x = p0.x + pad;
    const float title_y = p0.y + pad;
    const float title_h = std::max(TextLineH(hf), 22.0f);
    const float caption_h = TextLineH(cf);
    const float mono_h = TextLineH(mf);

    const ImVec2 check_c(p1.x - pad - 10.0f, title_y + title_h * 0.5f);
    if (selected) {
        dl->AddCircleFilled(check_c, 16.0f, Col(tokens::AccentGlow, 0.55f));
        dl->AddCircleFilled(check_c, 10.0f, Col(tokens::Accent));
        DrawIcon(dl, Icon::Check, check_c, 12.0f, Col(ImVec4(1, 1, 1, 1)), 2.0f);
    } else {
        dl->AddCircle(check_c, 10.0f, Col(hovered ? tokens::BorderFocus : tokens::BorderHover), 0, 1.4f);
    }

    const std::string title_fit = FitTextEllipsis(spec.title.c_str(),
                                                  std::max(40.0f, inner_w - 30.0f), hf);
    AddTextF(dl, hf, ImVec2(title_x, title_y + (title_h - Measure(hf, title_fit.c_str()).y) * 0.5f),
             Col(tokens::Text), title_fit.c_str());

    float y = title_y + title_h + 10.0f;
    DrawTagPill(dl, ImVec2(title_x, y), spec.tag.c_str(), selected);
    y += 20.0f + 8.0f;

    const std::string sub_fit = FitTextEllipsis(spec.subtitle.c_str(), inner_w, cf);
    AddTextF(dl, cf, ImVec2(title_x, y), Col(tokens::TextMuted), sub_fit.c_str());
    y += caption_h + 14.0f;

    dl->AddLine(ImVec2(title_x, y), ImVec2(p1.x - pad, y), Col(tokens::Border), 1.0f);
    y += 1.0f + 12.0f;

    const std::string l1 = FitTextEllipsis(spec.spec_line1.c_str(), inner_w, mf);
    AddTextF(dl, mf, ImVec2(title_x, y), Col(tokens::Text), l1.c_str());
    y += mono_h + 8.0f;

    const std::string l2 = FitTextEllipsis(spec.spec_line2.c_str(), inner_w, cf);
    AddTextF(dl, cf, ImVec2(title_x, y), Col(tokens::TextMuted), l2.c_str());
    if (!spec.spec_line3.empty()) {
        y += caption_h + 6.0f;
        const std::string l3 = FitTextEllipsis(spec.spec_line3.c_str(), inner_w, cf);
        AddTextF(dl, cf, ImVec2(title_x, y), Col(tokens::TextFaint), l3.c_str());
    }

    ImGui::PopID();
    return clicked;
}
bool ActionCard(const char* id, const char* title, const char* subtitle, Icon icon, ImVec2 size)
{
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    const bool clicked = ImGui::InvisibleButton("##ac", size);
    const bool hovered = ImGui::IsItemHovered();
    const float hov = GetAnimated(ImGui::GetID("hov"), hovered ? 1.0f : 0.0f, 14.0f);
    const ImVec4 fill = MixColor(tokens::Card, tokens::CardHover, hov);
    const ImVec4 bd = MixColor(tokens::Border, tokens::BorderHover, hov);
    dl->AddRectFilled(p0, p1, Col(fill), tokens::RadiusCard);
    dl->AddRect(p0, p1, Col(bd), tokens::RadiusCard, 0, 1.0f);

    const float pad = tokens::S20;
    const ImVec2 ir0(p0.x + pad, p0.y + pad);
    const ImVec2 ir1(ir0.x + 36.0f, ir0.y + 36.0f);
    dl->AddRectFilled(ir0, ir1, Col(tokens::Input), tokens::RadiusInput);
    dl->AddRect(ir0, ir1, Col(tokens::Border), tokens::RadiusInput, 0, 1.0f);
    DrawIcon(dl, icon, ImVec2(ir0.x + 18.0f, ir0.y + 18.0f), 18.0f, Col(tokens::Text), 1.7f);

    DrawIcon(dl, Icon::ChevronRight, ImVec2(p1.x - pad - 4.0f, p0.y + pad + 10.0f), 14.0f,
             Col(MixColor(tokens::TextFaint, tokens::TextMuted, hov)), 1.6f);

    const float inner_w = size.x - pad * 2.0f;
    ImFont* hf = HeadingFont();
    const std::string title_fit = FitTextEllipsis(title ? title : "", inner_w, hf);
    AddTextF(dl, hf, ImVec2(p0.x + pad, p0.y + pad + 48.0f), Col(tokens::Text), title_fit.c_str());
    ImFont* cf = CaptionFont();
    const std::string sub_fit = FitTextEllipsis(subtitle ? subtitle : "", inner_w, cf);
    AddTextF(dl, cf, ImVec2(p0.x + pad, p0.y + pad + 72.0f), Col(tokens::TextMuted), sub_fit.c_str());
    ImGui::PopID();
    return clicked;
}

namespace {

bool FalconSliderCore(const char* id, const char* label, float* value, float vmin, float vmax,
                      float step, const char* suffix, bool is_int, bool ticks)
{
    if (!value) return false;
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = std::max(80.0f, ImGui::GetContentRegionAvail().x);
    const float row_h = 48.0f;
    const float track_y = p0.y + 35.0f;
    const float tx0 = p0.x + 7.0f;
    const float tx1 = p0.x + w - 7.0f;
    const float tw = std::max(1.0f, tx1 - tx0);
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("##slider", ImVec2(w, row_h));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    ImGuiIO& io = ImGui::GetIO();
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID drag_key = ImGui::GetID("dragok");
    float v = std::clamp(*value, vmin, vmax);
    bool changed = false;
    const bool near_track = io.MousePos.y >= p0.y + 22.0f && io.MousePos.y <= p0.y + row_h + 6.0f;
    if (ImGui::IsItemActivated()) st->SetInt(drag_key, near_track ? 1 : 0);
    const bool drag_ok = st->GetInt(drag_key, 0) != 0;
    auto apply_value = [&](float nv) {
        if (step > 0.0f) nv = vmin + std::round((nv - vmin) / step) * step;
        nv = std::clamp(nv, vmin, vmax);
        if (is_int) nv = std::round(nv);
        if (std::abs(nv - v) > 1e-5f) {
            v = nv;
            *value = is_int ? static_cast<int>(std::lround(nv)) : nv;
            changed = true;
        }
    };
    if (active && drag_ok) {
        const float frac = std::clamp((io.MousePos.x - tx0) / tw, 0.0f, 1.0f);
        apply_value(vmin + frac * (vmax - vmin));
    } else if (hovered && !active && std::abs(io.MouseWheel) > 0.01f) {
        const float delta = (step > 0.0f) ? step : (vmax - vmin) * 0.01f;
        apply_value(v + io.MouseWheel * delta);
    }

    char vb[64];
    if (is_int) std::snprintf(vb, sizeof(vb), "%d%s", static_cast<int>(std::lround(v)), suffix ? suffix : "");
    else std::snprintf(vb, sizeof(vb), "%.1f%s", v, suffix ? suffix : "");
    ImFont* bf = BodyFont();
    ImFont* mf = MonoFont();
    const ImVec2 ms = Measure(mf, vb);
    const float pill_h = 22.0f;
    const float pill_w = ms.x + 16.0f;
    const float pill_x = p0.x + w - pill_w;
    const ImVec2 pp0(pill_x, p0.y);
    const ImVec2 pp1(pill_x + pill_w, p0.y + pill_h);
    dl->AddRectFilled(pp0, pp1, Col(tokens::Input), 6.0f);
    dl->AddRect(pp0, pp1, Col(tokens::Border), 6.0f, 0, 1.0f);
    AddTextF(dl, mf, ImVec2(pill_x + 8.0f, p0.y + (pill_h - ms.y) * 0.5f), Col(tokens::Text), vb);

    const std::string lbl = FitTextEllipsis(label ? label : "", std::max(20.0f, w - pill_w - 12.0f), bf);
    const ImVec2 ls = Measure(bf, lbl.c_str());
    AddTextF(dl, bf, ImVec2(p0.x, p0.y + (pill_h - ls.y) * 0.5f), Col(tokens::Text), lbl.c_str());

    const float frac = (vmax > vmin) ? std::clamp((v - vmin) / (vmax - vmin), 0.0f, 1.0f) : 0.0f;
    const float anim_pos = GetAnimated(ImGui::GetID("pos"), frac, 22.0f);
    const float hov = GetAnimated(ImGui::GetID("hov"), (hovered || active) ? 1.0f : 0.0f, 16.0f);
    dl->AddRectFilled(ImVec2(tx0, track_y - 2.0f), ImVec2(tx1, track_y + 2.0f), Col(tokens::TrackWell), 2.0f);
    if (ticks && step > 0.0f) {
        const int n = static_cast<int>(std::lround((vmax - vmin) / step));
        if (n > 1 && n <= 40) {
            for (int i = 1; i < n; ++i) {
                const float tx = tx0 + tw * (static_cast<float>(i) / static_cast<float>(n));
                dl->AddLine(ImVec2(tx, track_y - 5.0f), ImVec2(tx, track_y + 5.0f),
                            Col(tokens::BorderHover, 0.75f), 1.0f);
            }
        }
    }
    const float vx = tx0 + tw * anim_pos;
    if (vx > tx0 + 0.5f) {
        dl->AddRectFilled(ImVec2(tx0, track_y - 2.0f), ImVec2(vx, track_y + 2.0f),
                          Col(MixColor(tokens::Accent, tokens::AccentHover, hov)), 2.0f);
    }
    const float r = 6.0f + 1.5f * hov;
    if (hov > 0.01f) {
        dl->AddCircleFilled(ImVec2(vx, track_y), r + 7.0f, Col(tokens::AccentGlow, 0.35f + 0.55f * hov));
    }
    dl->AddCircleFilled(ImVec2(vx, track_y), r + 2.0f, Col(tokens::Canvas));
    dl->AddCircleFilled(ImVec2(vx, track_y), r, Col(tokens::Text));

    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(w, row_h));
    ImGui::PopID();
    return changed;
}

} // namespace

bool FalconSliderInt(const char* id, const char* label, int* value, int min, int max,
                     int step, const char* suffix, bool ticks)
{
    if (!value) return false;
    float f = static_cast<float>(*value);
    const bool changed = FalconSliderCore(id, label, &f, static_cast<float>(min), static_cast<float>(max),
                                          static_cast<float>(step), suffix, true, ticks);
    if (changed) *value = static_cast<int>(std::lround(f));
    return changed;
}

bool FalconSliderFloat(const char* id, const char* label, float* value, float min, float max,
                       float step, const char* suffix, bool ticks)
{
    return FalconSliderCore(id, label, value, min, max, step, suffix, false, ticks);
}

PageLayout BeginPage(const char* id, float max_width, float padding)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    PageLayout pg;
    pg.width = std::min(max_width, std::max(120.0f, avail.x - padding * 2.0f));
    pg.x = std::max(0.0f, (avail.x - pg.width) * 0.5f);
    ImGui::Dummy(ImVec2(0.0f, tokens::S24));
    return pg;
}

void EndPage()
{
    ImGui::Dummy(ImVec2(0.0f, tokens::S24));
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

} // namespace falcon::ui
