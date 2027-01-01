#pragma once
#include "../../Module.h"
#include "util/LMath.h"

class Text3DTest : public Module {
public:
    Text3DTest();

    void onEnable() override;
    void onRender3d(Event& ev);

private:
    ValueType scale = FloatValue(0.02666667f);
    ValueType drawBackground = BoolValue(true);
    ValueType centered = BoolValue(true);
    ValueType shadow = BoolValue(false);
    ValueType renderThrough = BoolValue(false);
    ValueType faceCamera = BoolValue(true);
    ValueType useFixedPos = BoolValue(false);
    ValueType textColor = ColorValue(1.f, 1.f, 1.f, 1.f);
    ValueType bgColor = ColorValue(0.f, 0.f, 0.f, 0.45f);

    Vec3 anchorPos { 0.f, 70.f, 0.f };
    float anchorYaw = 0.f;
    bool hasAnchor = false;
};
