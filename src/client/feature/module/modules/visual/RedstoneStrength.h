#pragma once
#include "../../Module.h"
#include <vector>

namespace SDK {
    class BlockLegacy;
}

class RedstoneStrength : public Module {
public:
    RedstoneStrength();

    void onTick(Event& ev);
    void onRenderLayer(Event& ev);
    void onDisable() override;

private:
    struct WireEntry {
        BlockPos pos;
        int signal;
    };

    ValueType range = IntValue(12);
    ValueType textSize = FloatValue(16.f);
    ValueType showZero = BoolValue(true);
    ValueType colorByStrength = BoolValue(true);
    ValueType textColor = ColorValue(1.f, 0.2f, 0.2f, 1.f);

    std::vector<WireEntry> wires;
    SDK::BlockLegacy* cachedWireType = nullptr;
    int tickCounter = 0;
};
