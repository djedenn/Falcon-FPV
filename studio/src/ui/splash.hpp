#pragma once

#include <imgui.h>

struct SDL_Texture;

namespace falcon::ui {

class SplashScreen {
public:
    void start(double now);
    void pose(double now, float t);
    void stop();
    bool active() const { return active_; }
    bool covering(double now) const {
        if (!active_ || posed_) return active_;
        if (skip_time_ >= 0.0) return false;
        return (now - start_time_) < 2.8;
    }
    void render(ImDrawList* dl, ImVec2 pos, ImVec2 size, SDL_Texture* logo, int logo_w, int logo_h,
                ImFont* title_font, ImFont* caption_font, ImFont* mono_font, double now);

private:
    bool active_ = false;
    bool posed_ = false;
    double start_time_ = 0.0;
    double skip_time_ = -1.0;
    float posed_t_ = 0.70f;
};

} // namespace falcon::ui
