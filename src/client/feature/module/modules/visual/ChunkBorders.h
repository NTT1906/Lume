#pragma once
#include "../../Module.h"

class ChunkBorders : public Module {
    ValueType transparent = BoolValue(true);
    ValueType showOuterGrid = BoolValue(true);
    ValueType showCurrentBorder = BoolValue(true);
    ValueType showSubdivisions = BoolValue(true);
    ValueType showHeightMarkers = BoolValue(false);
    ValueType fullHeight = BoolValue(false);
    ValueType heightRange = FloatValue(32.f);
    ValueType markerSpacing = FloatValue(2.f);
    ValueType subdivisionCount = IntValue(8);
    ValueType outerGridRadius = IntValue(1);

public:
    ChunkBorders();

    void onRender3d(Event& evG);
};
