#pragma once

#include "../../Module.h"

class ChunkBorderV3 final : public Module {
    ValueType transparent = BoolValue(true);
    ValueType wallColor = ColorValue(1.f, 0.f, 0.f, 0.12f);
    ValueType fullHeight = BoolValue(false);
    ValueType heightRange = FloatValue(32.f);

public:
    ChunkBorderV3();

    void onRender3d(Event& event);
};
