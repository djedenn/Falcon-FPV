#pragma once

#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/theme.hpp"

#include <string>
#include <utility>
#include <vector>

namespace falcon::ui {

void BindWidgetFonts(const Fonts& fonts);
ImFont* UiFontBody();
ImFont* UiFontHeading();
ImFont* UiFontCaption();
ImFont* UiFontMono();
ImFont* UiFontDisplay();
ImFont* UiFontMonoLarge();

enum class ButtonVariant { Primary, Secondary, Danger, Ghost };

float ButtonWidth(const char* label, bool with_icon = false);
bool PrimaryButton(const char* label, float height = 36.0f, Icon icon = Icon::None);
bool SecondaryButton(const char* label, float height = 36.0f, Icon icon = Icon::None);
bool DangerButton(const char* label, float height = 36.0f, Icon icon = Icon::None);
bool DrawButtonAt(const char* id, const char* label, ImVec2 pos, ImVec2 size,
                  ButtonVariant variant, bool enabled = true, Icon icon = Icon::None);

int SegmentedControl(const char* id, const char* const* labels, int count, int selected,
                     float width = 0.0f, float height = 36.0f);
bool ToggleSwitch(const char* id, bool* value);
bool ChannelPicker(const char* id, int* channel, float width = 280.0f, float height = 40.0f);

bool FalconSliderInt(const char* id, const char* label, int* value, int min, int max,
                     int step = 1, const char* suffix = "", bool ticks = false);
bool FalconSliderFloat(const char* id, const char* label, float* value, float min, float max,
                       float step = 0.1f, const char* suffix = "", bool ticks = false);

void StatusBadge(const char* label, ImVec4 accent, bool soft = true, bool pulse = false);
void SectionHeader(const char* title, const char* subtitle = nullptr);
void KeyValueRow(const char* key, const char* value, ImVec4 value_color = tokens::Text);

std::string FitTextEllipsis(const char* text, float max_width, ImFont* font = nullptr);
void DrawTextEllipsis(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text, float max_width,
                      ImFont* font = nullptr);

struct DeviceCardSpec {
    std::string title;
    std::string subtitle;
    std::string status_text;
    ImVec4 status_color = tokens::TextMuted;
    std::vector<std::pair<std::string, ImVec4>> badges;
    std::vector<std::pair<std::string, std::string>> rows;
    std::string cta_label;
    Icon icon = Icon::Chip;
    bool primary_cta = false;
    bool cta_enabled = true;
    bool pulse_status = false;
};
bool DeviceCard(const char* id, const DeviceCardSpec& spec, ImVec2 size);
float DeviceCardHeight(const DeviceCardSpec& spec);

struct PresetCardSpec {
    std::string title;
    std::string tag;
    std::string subtitle;
    std::string spec_line1;
    std::string spec_line2;
    std::string spec_line3;
};
bool PresetCard(const char* id, const PresetCardSpec& spec, bool selected, ImVec2 size);
float PresetCardHeight(const PresetCardSpec& spec);
bool ActionCard(const char* id, const char* title, const char* subtitle, Icon icon, ImVec2 size);

void BeginCard(const char* id, ImVec2 size, float padding = tokens::S20, bool selected = false);
void EndCard();
float LastCardHeight();

struct PageLayout {
    float x = 0.0f;
    float width = 0.0f;
};
PageLayout BeginPage(const char* id, float max_width = tokens::PageMaxWidth,
                     float padding = tokens::PagePadding);
void EndPage();

} // namespace falcon::ui
