#pragma once
#include "mc/Util.h"
#include "util/LMath.h"
#include <string_view>
#include <vector>

namespace SDK {
    class Font;
    class ScreenContext;
}

namespace Text3D {
    struct Options {
        float scale = 0.02666667f; // ~1/37.5, close to vanilla nametag scale
        Color textColor { 1.f, 1.f, 1.f, 1.f };
        Color bgColor { 0.f, 0.f, 0.f, 0.45f };
        bool drawBackground = true;
        bool centered = true;
        bool shadow = false;
        bool renderThrough = false; // Uses name_tag / name_tag_text when true
        bool faceCamera = true;     // When false, uses fixedYawDeg instead of billboarding toward cameraOrigin
        float fixedYawDeg = 0.f;    // Minecraft yaw in degrees (used when faceCamera == false)
        float paddingX = 2.f;
        float paddingY = 1.f;
        float lineSpacing = 1.f; // Multiplier on font->getLineHeight()
    };

    // Renders nametag/leaderboard-style floating 3D text facing cameraOrigin.
    // Call from a 3D render event (e.g., PreRenderLevelEvent or RenderLevelEvent).
    void draw(SDK::ScreenContext* screenContext, SDK::Font* font, Vec3 const& worldPos, Vec3 const& cameraOrigin,
              std::vector<std::string_view> const& lines, Options const& options = {});

    // Convenience overload for a single line.
    void draw(SDK::ScreenContext* screenContext, SDK::Font* font, Vec3 const& worldPos, Vec3 const& cameraOrigin,
              std::string_view text, Options const& options = {});
}
