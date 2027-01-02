#include "ui/toasts.hpp"
#include "ui/anim.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon::ui {

namespace {

struct ToastAnimEntry {
    float slide = 0.0f;
    double last_seen = 0.0;
};

std::unordered_map<int64_t, ToastAnimEntry> g_toast_anims;

ImVec4 SeverityColor(ToastSeverity sev)
{
    switch (sev) {
    case ToastSeverity::Ok:   return tokens::Ok;
    case ToastSeverity::Warn: return tokens::Warn;
    case ToastSeverity::Err:  return tokens::Err;
    default:                  return tokens::TextMuted;
    }
}

} // namespace

void RenderToasts(AppState& state, const Fonts& fonts)
{
    const auto now = std::chrono::steady_clock::now();
    const double now_s = std::chrono::duration<double>(now.time_since_epoch()).count();
    const float dt = AnimDt();

    std::vector<ToastNotification> active;
    {
        std::lock_guard<std::mutex> lk(state.toast_mu);
        while (!state.toasts.empty()) {
            const float age = std::chrono::duration<float>(now - state.toasts.front().created_at).count();
            if (age > state.toasts.front().duration_s + 0.30f) {
                state.toasts.pop_front();
            } else {
                break;
            }
        }
        const size_t n = state.toasts.size();
        const size_t start = n > 3 ? n - 3 : 0;
        for (size_t i = start; i < n; ++i) {
            active.push_back(state.toasts[i]);
        }
    }
    if (active.empty()) {
        for (auto it = g_toast_anims.begin(); it != g_toast_anims.end();) {
            if (now_s - it->second.last_seen > 2.0) it = g_toast_anims.erase(it);
            else ++it;
        }
        return;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* body = fonts.body ? fonts.body : ImGui::GetFont();
    ImFont* caption = fonts.caption ? fonts.caption : body;

    const float h = 48.0f;
    const float gap = 8.0f;
    const float right_x = vp->WorkPos.x + vp->WorkSize.x - 20.0f;
    const float bottom_y = vp->WorkPos.y + vp->WorkSize.y - 20.0f;
    const float total_h = h * static_cast<float>(active.size()) + gap * static_cast<float>(active.size() - 1);
    const float top_y = bottom_y - total_h;
    const float max_w = 420.0f;

    for (size_t i = 0; i < active.size(); ++i) {
        const auto& t = active[i];
        const float age = std::chrono::duration<float>(now - t.created_at).count();
        const bool exiting = age >= t.duration_s;
        const int64_t key = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t.created_at.time_since_epoch()).count());
        auto& entry = g_toast_anims[key];
        entry.last_seen = now_s;
        entry.slide = ExpLerp(entry.slide, exiting ? 0.0f : 1.0f, 16.0f, dt);
        const float slide = std::clamp(entry.slide, 0.0f, 1.0f);
        if (slide < 0.004f && exiting) continue;

        const ImVec4 accent = SeverityColor(t.severity);
        const float text_max = max_w - 42.0f;
        const std::string msg = FitTextEllipsis(t.message.c_str(), text_max, body);
        const ImVec2 ts = body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, msg.c_str());
        const float w = std::clamp(ts.x + 46.0f, 220.0f, max_w);
        const float y = top_y + static_cast<float>(i) * (h + gap);
        const float x = right_x - w + (1.0f - slide) * (w + 24.0f);
        const ImVec2 p0(x, y);
        const ImVec2 p1(x + w, y + h);
        const float alpha = slide;

        dl->AddRectFilled(p0, p1, RawCol(tokens::Card, alpha * 0.98f), tokens::RadiusCard);
        dl->AddRect(p0, p1, RawCol(tokens::BorderHover, alpha), tokens::RadiusCard, 0, 1.0f);
        dl->AddRectFilled(ImVec2(p0.x + 1.0f, p0.y + 8.0f),
                          ImVec2(p0.x + 4.0f, p1.y - 8.0f),
                          RawCol(accent, alpha), 1.5f);

        const float text_y = p0.y + (h - ts.y) * 0.5f - 2.0f;
        dl->AddText(body, body->FontSize, ImVec2(p0.x + 18.0f, text_y),
                    RawCol(tokens::Text, alpha), msg.c_str());

        const float frac = std::clamp(1.0f - age / std::max(0.1f, t.duration_s), 0.0f, 1.0f);
        const float bar_y = p1.y - 3.0f;
        dl->AddRectFilled(ImVec2(p0.x + 12.0f, bar_y),
                          ImVec2(p1.x - 12.0f, bar_y + 1.6f),
                          RawCol(tokens::Border, alpha * 0.7f), 0.8f);
        const float bar_w = std::max(0.0f, (w - 24.0f) * frac);
        if (bar_w > 0.5f) {
            dl->AddRectFilled(ImVec2(p0.x + 12.0f, bar_y),
                              ImVec2(p0.x + 12.0f + bar_w, bar_y + 1.6f),
                              RawCol(accent, alpha), 0.8f);
        }
        (void)caption;
    }
}

} // namespace falcon::ui
