#include "ui/icons.hpp"

#include <cmath>

namespace falcon::ui {

namespace {

inline ImVec2 N(ImVec2 c, float h, float x, float y)
{
    return ImVec2(c.x + x * h, c.y + y * h);
}

void Poly(ImDrawList* dl, const ImVec2* pts, int n, ImU32 col, float th, bool closed = false)
{
    dl->AddPolyline(pts, n, col, closed ? ImDrawFlags_Closed : 0, th);
}

void Arc(ImDrawList* dl, ImVec2 c, float r, float a0, float a1, ImU32 col, float th, int seg = 18)
{
    dl->PathArcTo(c, r, a0, a1, seg);
    dl->PathStroke(col, 0, th);
}

} // namespace

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float s, ImU32 col, float th)
{
    const float h = s * 0.5f;
    switch (icon) {
    case Icon::None:
        break;
    case Icon::Falcon: {
        const ImVec2 p1[] = { N(c, h, -0.82f, -0.20f), N(c, h, 0.0f, 0.72f), N(c, h, 0.82f, -0.20f) };
        const ImVec2 p2[] = { N(c, h, -0.44f, 0.10f), N(c, h, 0.0f, 0.72f), N(c, h, 0.44f, 0.10f) };
        Poly(dl, p1, 3, col, th);
        Poly(dl, p2, 3, col, th);
        dl->AddCircleFilled(N(c, h, 0.0f, -0.44f), th * 0.95f, col);
        break;
    }
    case Icon::Home: {
        const ImVec2 roof[] = { N(c, h, -0.78f, -0.04f), N(c, h, 0.0f, -0.74f), N(c, h, 0.78f, -0.04f) };
        Poly(dl, roof, 3, col, th);
        const ImVec2 walls[] = { N(c, h, -0.56f, -0.12f), N(c, h, -0.56f, 0.70f),
                                 N(c, h, 0.56f, 0.70f), N(c, h, 0.56f, -0.12f) };
        Poly(dl, walls, 4, col, th);
        dl->AddLine(N(c, h, -0.16f, 0.70f), N(c, h, -0.16f, 0.22f), col, th);
        dl->AddLine(N(c, h, 0.16f, 0.70f), N(c, h, 0.16f, 0.22f), col, th);
        dl->AddLine(N(c, h, -0.16f, 0.22f), N(c, h, 0.16f, 0.22f), col, th);
        break;
    }
    case Icon::Chip: {
        dl->AddRect(N(c, h, -0.52f, -0.52f), N(c, h, 0.52f, 0.52f), col, th * 1.5f, 0, th);
        dl->AddRect(N(c, h, -0.20f, -0.20f), N(c, h, 0.20f, 0.20f), col, th * 1.2f, 0, th);
        for (int i = -1; i <= 1; ++i) {
            const float o = static_cast<float>(i) * 0.30f;
            dl->AddLine(N(c, h, o, -0.52f), N(c, h, o, -0.78f), col, th);
            dl->AddLine(N(c, h, o, 0.52f), N(c, h, o, 0.78f), col, th);
            dl->AddLine(N(c, h, -0.52f, o), N(c, h, -0.78f, o), col, th);
            dl->AddLine(N(c, h, 0.52f, o), N(c, h, 0.78f, o), col, th);
        }
        break;
    }
    case Icon::PlaySignal: {
        const ImVec2 tri[] = { N(c, h, -0.62f, -0.48f), N(c, h, 0.02f, 0.0f), N(c, h, -0.62f, 0.48f) };
        Poly(dl, tri, 3, col, th, true);
        Arc(dl, N(c, h, 0.18f, 0.0f), s * 0.36f, -0.78f, 0.78f, col, th, 12);
        Arc(dl, N(c, h, 0.18f, 0.0f), s * 0.60f, -0.78f, 0.78f, col, th, 14);
        break;
    }
    case Icon::Sliders: {
        for (int i = -1; i <= 1; ++i) {
            const float y = static_cast<float>(i) * 0.40f;
            dl->AddLine(N(c, h, -0.74f, y), N(c, h, 0.74f, y), col, th);
            const float kx = (i == -1) ? -0.24f : (i == 0 ? 0.32f : -0.06f);
            dl->AddCircleFilled(N(c, h, kx, y), s * 0.105f, col);
            dl->AddCircle(N(c, h, kx, y), s * 0.14f, col, 0, th * 0.8f);
        }
        break;
    }
    case Icon::Settings: {
        dl->AddCircle(c, s * 0.27f, col, 0, th);
        dl->AddCircle(c, s * 0.10f, col, 0, th);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * 0.785398f;
            const float ca = std::cos(a), sa = std::sin(a);
            dl->AddLine(N(c, h, ca * 0.36f, sa * 0.36f), N(c, h, ca * 0.52f, sa * 0.52f), col, th * 1.2f);
        }
        break;
    }
    case Icon::Usb: {
        dl->AddLine(N(c, h, 0.0f, 0.76f), N(c, h, 0.0f, -0.62f), col, th);
        dl->AddCircleFilled(N(c, h, 0.0f, 0.76f), s * 0.10f, col);
        const ImVec2 head[] = { N(c, h, -0.18f, -0.52f), N(c, h, 0.0f, -0.80f), N(c, h, 0.18f, -0.52f) };
        Poly(dl, head, 3, col, th, true);
        dl->AddLine(N(c, h, 0.0f, 0.16f), N(c, h, 0.42f, -0.16f), col, th);
        dl->AddLine(N(c, h, 0.42f, -0.16f), N(c, h, 0.42f, -0.48f), col, th);
        dl->AddCircle(N(c, h, 0.42f, -0.54f), s * 0.055f, col, 0, th * 0.8f);
        dl->AddLine(N(c, h, 0.0f, 0.16f), N(c, h, -0.42f, -0.16f), col, th);
        dl->AddLine(N(c, h, -0.42f, -0.16f), N(c, h, -0.42f, -0.44f), col, th);
        dl->AddRectFilled(N(c, h, -0.48f, -0.48f), N(c, h, -0.36f, -0.36f), col);
        break;
    }
    case Icon::Antenna: {
        dl->AddLine(N(c, h, 0.0f, -0.62f), N(c, h, 0.0f, 0.74f), col, th);
        dl->AddLine(N(c, h, -0.26f, 0.74f), N(c, h, 0.26f, 0.74f), col, th);
        dl->AddCircleFilled(N(c, h, 0.0f, -0.70f), s * 0.09f, col);
        const ImVec2 top = N(c, h, 0.0f, -0.62f);
        Arc(dl, top, s * 0.32f, -0.15f, 1.25f, col, th, 10);
        Arc(dl, top, s * 0.32f, 1.89f, 3.29f, col, th, 10);
        Arc(dl, top, s * 0.54f, 0.1f, 1.0f, col, th, 10);
        Arc(dl, top, s * 0.54f, 2.14f, 3.04f, col, th, 10);
        break;
    }
    case Icon::Record: {
        dl->AddCircle(c, s * 0.37f, col, 0, th);
        dl->AddCircleFilled(c, s * 0.17f, col);
        break;
    }
    case Icon::Warn: {
        const ImVec2 tri[] = { N(c, h, 0.0f, -0.72f), N(c, h, 0.78f, 0.64f), N(c, h, -0.78f, 0.64f) };
        Poly(dl, tri, 3, col, th, true);
        dl->AddLine(N(c, h, 0.0f, -0.32f), N(c, h, 0.0f, 0.20f), col, th * 1.15f);
        dl->AddCircleFilled(N(c, h, 0.0f, 0.42f), s * 0.055f, col);
        break;
    }
    case Icon::Check: {
        const ImVec2 pts[] = { N(c, h, -0.62f, 0.02f), N(c, h, -0.16f, 0.50f), N(c, h, 0.66f, -0.42f) };
        Poly(dl, pts, 3, col, th * 1.15f);
        break;
    }
    case Icon::Refresh: {
        Arc(dl, c, s * 0.36f, -2.35f, 1.85f, col, th, 20);
        const float ia = -2.35f;
        const ImVec2 a1 = N(c, h, 0.36f * std::cos(ia), 0.36f * std::sin(ia));
        dl->AddLine(a1, N(c, h, 0.36f * std::cos(ia) - 0.36f, 0.36f * std::sin(ia) + 0.08f), col, th);
        dl->AddLine(a1, N(c, h, 0.36f * std::cos(ia) + 0.04f, 0.36f * std::sin(ia) - 0.34f), col, th);
        const float ib = 1.85f;
        const ImVec2 a2 = N(c, h, 0.36f * std::cos(ib), 0.36f * std::sin(ib));
        dl->AddLine(a2, N(c, h, 0.36f * std::cos(ib) + 0.36f, 0.36f * std::sin(ib) - 0.08f), col, th);
        dl->AddLine(a2, N(c, h, 0.36f * std::cos(ib) - 0.04f, 0.36f * std::sin(ib) + 0.34f), col, th);
        break;
    }
    case Icon::Folder: {
        const ImVec2 pts[] = {
            N(c, h, -0.72f, 0.56f), N(c, h, -0.72f, -0.42f), N(c, h, -0.28f, -0.42f),
            N(c, h, -0.12f, -0.24f), N(c, h, 0.72f, -0.24f), N(c, h, 0.72f, 0.56f)
        };
        Poly(dl, pts, 6, col, th, true);
        break;
    }
    case Icon::ChevronDown: {
        const ImVec2 pts[] = { N(c, h, -0.42f, -0.20f), N(c, h, 0.0f, 0.24f), N(c, h, 0.42f, -0.20f) };
        Poly(dl, pts, 3, col, th);
        break;
    }
    case Icon::ChevronRight: {
        const ImVec2 pts[] = { N(c, h, -0.20f, -0.42f), N(c, h, 0.24f, 0.0f), N(c, h, -0.20f, 0.42f) };
        Poly(dl, pts, 3, col, th);
        break;
    }
    case Icon::Download: {
        dl->AddLine(N(c, h, 0.0f, -0.72f), N(c, h, 0.0f, 0.32f), col, th);
        const ImVec2 head[] = { N(c, h, -0.36f, -0.06f), N(c, h, 0.0f, 0.36f), N(c, h, 0.36f, -0.06f) };
        Poly(dl, head, 3, col, th);
        const ImVec2 tray[] = { N(c, h, -0.68f, 0.34f), N(c, h, -0.68f, 0.72f),
                                N(c, h, 0.68f, 0.72f), N(c, h, 0.68f, 0.34f) };
        Poly(dl, tray, 4, col, th);
        break;
    }
    }
}

} // namespace falcon::ui
