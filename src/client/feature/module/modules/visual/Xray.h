#pragma once

#include "../../Module.h"
#include "client/event/events/RenderLevelEvent.h"
#include "util/LMath.h"
#include <climits>
#include <vector>

class Xray final : public Module {
public:
    Xray();

    void onEnable() override;
    void onDisable() override;
    void onRenderLevel(Event& event);
    void onGamma(Event& event);

private:
    struct FoundBlock {
        BlockPos pos;
        bool chest;
    };

    void applySmoothLighting();
    void startScan(BlockPos const& center, int radius);
    void stepScan(class SDK::BlockSource* region);
    int classifyBlock(class SDK::Block* block);
    void renderFound(RenderLevelEvent& event);

    ValueType radius = IntValue(32);
    ValueType ores = BoolValue(true);
    ValueType chests = BoolValue(false);
    bool* smoothLighting = nullptr;
    bool previousSmoothLighting = false;
    bool smoothLightingOverridden = false;

    bool scanOres = false;
    bool scanChests = false;
    bool scanning = false;
    BlockPos scanCenter = BlockPos(INT_MAX, INT_MAX, INT_MAX);
    int scanRadius = 0;
    int scanX = 0;
    int scanY = 0;
    int scanZ = 0;
    std::vector<FoundBlock> found;
    std::vector<FoundBlock> pending;
};
