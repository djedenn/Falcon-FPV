#pragma once

#include <imgui.h>

namespace falcon::ui {

namespace tokens {

inline constexpr ImVec4 Canvas      = ImVec4(0.035294f, 0.035294f, 0.043137f, 1.0f); // #09090B
inline constexpr ImVec4 Rail        = ImVec4(0.047059f, 0.047059f, 0.058824f, 1.0f); // #0C0C0F
inline constexpr ImVec4 Card        = ImVec4(0.070588f, 0.070588f, 0.086275f, 1.0f); // #121216
inline constexpr ImVec4 CardHover   = ImVec4(0.094118f, 0.094118f, 0.117647f, 1.0f); // #18181E
inline constexpr ImVec4 Input       = ImVec4(0.039216f, 0.039216f, 0.050980f, 1.0f); // #0A0A0D
inline constexpr ImVec4 Recessed    = ImVec4(0.039216f, 0.039216f, 0.050980f, 1.0f); // #0A0A0D
inline constexpr ImVec4 TrackWell   = ImVec4(0.113725f, 0.113725f, 0.141176f, 1.0f); // #1D1D24

inline constexpr ImVec4 Accent       = ImVec4(0.898039f, 0.145098f, 0.219608f, 1.0f); // #E52538
inline constexpr ImVec4 AccentHover  = ImVec4(0.956863f, 0.247059f, 0.321569f, 1.0f); // #F43F52
inline constexpr ImVec4 AccentPressed= ImVec4(0.784314f, 0.117647f, 0.188235f, 1.0f); // #C81E30
inline constexpr ImVec4 AccentSoft   = ImVec4(0.898039f, 0.145098f, 0.219608f, 0.14f);
inline constexpr ImVec4 AccentBorder = ImVec4(0.898039f, 0.145098f, 0.219608f, 0.55f);
inline constexpr ImVec4 AccentGlow   = ImVec4(0.898039f, 0.145098f, 0.219608f, 0.22f);

inline constexpr ImVec4 Border      = ImVec4(0.133333f, 0.133333f, 0.164706f, 1.0f); // #22222A
inline constexpr ImVec4 BorderHover = ImVec4(0.219608f, 0.219608f, 0.258824f, 1.0f);
inline constexpr ImVec4 BorderFocus = ImVec4(0.321569f, 0.321569f, 0.368627f, 1.0f);

inline constexpr ImVec4 Text        = ImVec4(0.980392f, 0.980392f, 0.980392f, 1.0f);
inline constexpr ImVec4 TextMuted   = ImVec4(0.631373f, 0.631373f, 0.666667f, 1.0f);
inline constexpr ImVec4 TextFaint   = ImVec4(0.419608f, 0.419608f, 0.462745f, 1.0f);

inline constexpr ImVec4 CtaBg       = Accent;
inline constexpr ImVec4 CtaBgHover  = AccentHover;
inline constexpr ImVec4 CtaText     = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

inline constexpr ImVec4 Ok          = ImVec4(0.133333f, 0.772549f, 0.368627f, 1.0f);
inline constexpr ImVec4 Warn        = ImVec4(0.960784f, 0.619608f, 0.043137f, 1.0f);
inline constexpr ImVec4 Err         = ImVec4(0.937255f, 0.266667f, 0.266667f, 1.0f);

inline constexpr float S4  = 4.0f;
inline constexpr float S8  = 8.0f;
inline constexpr float S12 = 12.0f;
inline constexpr float S16 = 16.0f;
inline constexpr float S20 = 20.0f;
inline constexpr float S24 = 24.0f;
inline constexpr float S32 = 32.0f;

inline constexpr float PageMaxWidth = 1040.0f;
inline constexpr float PagePadding  = 32.0f;
inline constexpr float RailWidth    = 224.0f;
inline constexpr float TopBarHeight = 48.0f;

inline constexpr float RadiusCard   = 10.0f;
inline constexpr float RadiusInput  = 8.0f;
inline constexpr float RadiusPill   = 999.0f;

inline constexpr float FontDisplay   = 24.0f;
inline constexpr float FontHeading   = 16.0f;
inline constexpr float FontBody      = 14.0f;
inline constexpr float FontCaption   = 12.0f;
inline constexpr float FontMono      = 13.0f;
inline constexpr float FontMonoLarge = 20.0f;

} // namespace tokens

} // namespace falcon::ui
