#include "ui/modals.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cfloat>

namespace falcon::ui {

bool BeginModal(const char* id, ModalState& state, const char* title, const char* subtitle,
                Icon icon, ImVec4 accent, float width)
{
    const float dt = AnimDt();
    if (state.open_requested) {
        state.open_requested = false;
        state.visible = true;
        state.esc_pressed = false;
        state.anim = 0.0f;
    }
    const float target = state.visible ? 1.0f : 0.0f;
    state.anim = ExpLerp(state.anim, target, 20.0f, dt);
    if (state.visible && state.anim > 0.995f) state.anim = 1.0f;
    if (!state.visible && state.anim < 0.01f) return false;

    if (state.visible && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        state.visible = false;
        state.esc_pressed = true;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 vp_pos = vp->WorkPos;
    const ImVec2 vp_sz = vp->WorkSize;

    ImGui::SetNextWindowPos(vp_pos);
    ImGui::SetNextWindowSize(vp_sz);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::Begin("##modal_backdrop", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBackground |
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* bdl = ImGui::GetWindowDrawList();
    bdl->AddRectFilled(vp_pos, ImVec2(vp_pos.x + vp_sz.x, vp_pos.y + vp_sz.y),
                       RawCol(ImVec4(0.0f, 0.0f, 0.0f, 0.68f), state.anim));
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    const ImVec2 center(vp_pos.x + vp_sz.x * 0.5f,
                        vp_pos.y + vp_sz.y * 0.5f + (1.0f - state.anim) * 10.0f);
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, std::max(120.0f, vp_sz.y - 48.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, state.anim);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(tokens::S24, tokens::S24));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, tokens::Card);
    ImGui::PushStyleColor(ImGuiCol_Border, tokens::BorderHover);
    if (state.visible) ImGui::SetNextWindowFocus();
    ImGui::Begin(id, nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_AlwaysAutoResize);

    if (icon != Icon::None) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(p, ImVec2(p.x + 40.0f, p.y + 40.0f),
                          Col(ImVec4(accent.x, accent.y, accent.z, 0.14f)), tokens::RadiusInput);
        dl->AddRect(p, ImVec2(p.x + 40.0f, p.y + 40.0f),
                    Col(ImVec4(accent.x, accent.y, accent.z, 0.42f)), tokens::RadiusInput, 0, 1.0f);
        DrawIcon(dl, icon, ImVec2(p.x + 20.0f, p.y + 20.0f), 20.0f, Col(accent), 1.8f);
        ImGui::Dummy(ImVec2(40.0f, 40.0f));
        ImGui::SameLine(0.0f, 12.0f);
    }
    ImGui::BeginGroup();
    ImFont* hf = UiFontHeading();
    if (hf) ImGui::PushFont(hf);
    ImGui::TextUnformatted(title ? title : "");
    if (hf) ImGui::PopFont();
    ImFont* cf = UiFontCaption();
    if (cf) ImGui::PushFont(cf);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(tokens::TextMuted, "%s", subtitle ? subtitle : "");
    ImGui::PopTextWrapPos();
    if (cf) ImGui::PopFont();
    ImGui::EndGroup();
    ImGui::Spacing();
    ImDrawList* wdl = ImGui::GetWindowDrawList();
    const float sep_y = ImGui::GetCursorScreenPos().y;
    wdl->AddLine(ImVec2(ImGui::GetCursorScreenPos().x, sep_y),
                 ImVec2(ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x, sep_y),
                 Col(tokens::Border), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    return true;
}

ModalResult EndModal(ModalState& state, bool confirm_enabled, const char* confirm_label,
                     bool danger, const char* cancel_label)
{
    ImGui::Dummy(ImVec2(0.0f, 10.0f));
    const bool has_cancel = (cancel_label && *cancel_label);
    const float cancel_w = has_cancel ? ButtonWidth(cancel_label, false) : 0.0f;
    const float confirm_w = ButtonWidth(confirm_label, false);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float offset = std::max(0.0f, avail - cancel_w - confirm_w - (has_cancel ? tokens::S8 : 0.0f));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offset);

    ModalResult result = ModalResult::None;
    ImGui::BeginDisabled(!state.visible);
    if (has_cancel) {
        if (SecondaryButton(cancel_label, 36.0f)) {
            state.visible = false;
            result = ModalResult::Cancelled;
        }
        ImGui::SameLine(0.0f, tokens::S8);
    }
    if (!confirm_enabled) ImGui::BeginDisabled();
    const bool confirm_clicked = danger ? DangerButton(confirm_label, 36.0f)
                                        : PrimaryButton(confirm_label, 36.0f);
    if (!confirm_enabled) ImGui::EndDisabled();
    if (confirm_clicked && state.visible) {
        state.visible = false;
        result = ModalResult::Confirmed;
    }
    ImGui::EndDisabled();

    if (state.esc_pressed) {
        state.esc_pressed = false;
        state.visible = false;
        if (result == ModalResult::None) result = ModalResult::Cancelled;
    }

    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
    return result;
}

} // namespace falcon::ui
