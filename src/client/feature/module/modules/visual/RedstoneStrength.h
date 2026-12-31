#pragma once
#include "../../Module.h"
#include <chrono>
#include <vector>

namespace SDK {
    class BlockLegacy;
}

class RedstoneStrength : public Module {
public:
    RedstoneStrength();

    void onRender3d(Event& ev);
    void onDisable() override;

private:
    struct WireEntry {
        BlockPos pos;
        int signal;
    };

    EnumData displayMode;
    static constexpr int mode_billboard = 0;
    static constexpr int mode_flat = 1;

    EnumData renderType;
    static constexpr int render_solid = 0;
    static constexpr int render_alphablend = 1;
    static constexpr int render_transparent = 2;

    ValueType range = IntValue(12);
    ValueType textSize = FloatValue(0.35f);
    ValueType faceCamera = BoolValue(true);
    ValueType showZero = BoolValue(true);
    ValueType zeroColor = ColorValue(0.55f, 0.55f, 0.55f, 0.9f);
    ValueType colorByStrength = BoolValue(true);
    ValueType textColor = ColorValue(1.f, 0.2f, 0.2f, 1.f);

    std::vector<WireEntry> wires;
    SDK::BlockLegacy* cachedWireType = nullptr;
    std::chrono::steady_clock::time_point lastScan {};
};
