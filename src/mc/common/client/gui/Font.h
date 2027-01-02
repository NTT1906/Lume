#pragma once
#include "mc/Util.h"
#include <cstdint>
#include <string_view>

namespace SDK {
    class MaterialPtr;
    class ScreenContext;

    class Font {
    private:
        uintptr_t* vtable;

    public:
        // vtable[0x4] (+0x20) verified in 1.26.70 (BitmapFont @ 0x15039B2B0 -> 0x142556D40)
        bool drawTransformed(ScreenContext* screenContext, std::string_view const& text, float x, float y,
                             Color const& color, bool angle = false, bool shadow = false, bool isTextShadow = false,
                             MaterialPtr* material = nullptr, int caretPosition = -1, bool showColorSymbol = false,
                             int reserved0 = 0, Color const* highlightColor = nullptr,
                             Color const* overrideColor = nullptr, float reserved1 = 0.0f, int reserved2 = 0,
                             void* outScratch = nullptr, bool reserved3 = false) {
            static constexpr Color kZeroColor { 0.f, 0.f, 0.f, 0.f };
            alignas(16) uint64_t scratch[41] {};

            using Fn = bool(__thiscall*)(Font*, ScreenContext*, std::string_view const*, float, float, Color const*,
                                         bool, bool, bool, MaterialPtr*, int, bool, int, Color const*, Color const*,
                                         float, int, void*, bool);
            return reinterpret_cast<Fn>(vtable[0x4])(this, screenContext, &text, x, y, &color, angle, shadow,
                                                     isTextShadow, material, caretPosition, showColorSymbol, reserved0,
                                                     highlightColor ? highlightColor : &kZeroColor,
                                                     overrideColor ? overrideColor : &kZeroColor, reserved1, reserved2,
                                                     outScratch ? outScratch : scratch, reserved3);
        }

        int getLineLength(std::string_view str, float fontSize, bool showColorSymbol = false) {
            using Fn = int(__thiscall*)(Font*, std::string_view, float, bool);
            return reinterpret_cast<Fn>(vtable[0x6])(this, str, fontSize, showColorSymbol);
        }

        float getLineHeight() { return reinterpret_cast<float (*)(Font*)>(vtable[0x7])(this); }
    };
}
