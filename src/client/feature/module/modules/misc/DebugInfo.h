#pragma once
#include "../../Module.h"

class DebugInfo : public Module {
public:
    DebugInfo();
    virtual ~DebugInfo() = default;

private:
    ValueType textSize = FloatValue(28.f);
    ValueType showBackground = BoolValue(false);
    ValueType backgroundColor = ColorValue(0.f, 0.f, 0.f, 0.4f);
    float timeOfDay = 0.f;
    bool hasTimeOfDay = false;

    void onRenderOverlay(Event& ev);
    void onRenderHUDModules(Event& ev);
    void onTime(Event& ev);
};
