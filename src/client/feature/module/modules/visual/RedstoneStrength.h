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

    ValueType range = IntValue(12);
    ValueType textSize = FloatValue(0.35f);
    ValueType showZero = BoolValue(true);
    ValueType colorByStrength = BoolValue(true);
    ValueType transparent = BoolValue(false);
    ValueType textColor = ColorValue(1.f, 0.2f, 0.2f, 1.f);

    std::vector<WireEntry> wires;
    SDK::BlockLegacy* cachedWireType = nullptr;
    std::chrono::steady_clock::time_point lastScan {};
};
