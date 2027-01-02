#pragma once

#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <imgui.h>

namespace falcon::ui {

struct ModalState {
    bool open_requested = false;
    bool visible = false;
    bool esc_pressed = false;
    float anim = 0.0f;
};

enum class ModalResult { None, Confirmed, Cancelled };

bool BeginModal(const char* id, ModalState& state, const char* title, const char* subtitle,
                Icon icon = Icon::Warn, ImVec4 accent = tokens::Warn, float width = 460.0f);
ModalResult EndModal(ModalState& state, bool confirm_enabled = true,
                     const char* confirm_label = "Confirm", bool danger = false,
                     const char* cancel_label = "Cancel");

} // namespace falcon::ui
