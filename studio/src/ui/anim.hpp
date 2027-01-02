#pragma once

#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace falcon::ui {

inline float AnimDt()
{
    return std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
}

inline float ExpLerp(float current, float target, float speed, float dt)
{
    return target + (current - target) * std::exp(-speed * dt);
}

inline ImVec2 ExpLerp(const ImVec2& current, const ImVec2& target, float speed, float dt)
{
    return ImVec2(ExpLerp(current.x, target.x, speed, dt),
                  ExpLerp(current.y, target.y, speed, dt));
}

inline ImVec4 ExpLerp(const ImVec4& current, const ImVec4& target, float speed, float dt)
{
    return ImVec4(ExpLerp(current.x, target.x, speed, dt),
                  ExpLerp(current.y, target.y, speed, dt),
                  ExpLerp(current.z, target.z, speed, dt),
                  ExpLerp(current.w, target.w, speed, dt));
}

inline ImVec4 MixColor(const ImVec4& a, const ImVec4& b, float t)
{
    const float k = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k,
                  a.z + (b.z - a.z) * k, a.w + (b.w - a.w) * k);
}

inline ImU32 Col(const ImVec4& c, float alpha = 1.0f)
{
    const float a = std::clamp(c.w * alpha * ImGui::GetStyle().Alpha, 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, a));
}

inline ImU32 RawCol(const ImVec4& c, float alpha = 1.0f)
{
    const float a = std::clamp(c.w * alpha, 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, a));
}

inline float PulseAlpha()
{
    return 0.55f + 0.45f * (0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 4.5f));
}

} // namespace falcon::ui
