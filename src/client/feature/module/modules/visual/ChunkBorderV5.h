#pragma once

#include "../../Module.h"
#include <mc/common/client/renderer/Tessellator.h>
#include <util/DrawUtil3D.h>

// Flarial-style chunk border renderer:
// - builds camera-facing thick ribbons instead of using the LineList primitive
// - accumulates every border line into one reusable vertex buffer
// - submits one quad batch per frame through MeshHelpers::renderMeshImmediately
class ChunkBorderV5 final : public Module {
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
    ValueType lineThickness = FloatValue(2.f);
    ValueType highlightSlimeChunks = BoolValue(false);

    ValueType mainColor = ColorValue(0.f, 0.f, 1.f, 1.f);
    ValueType subdivisionColor = ColorValue(1.f, 1.f, 0.f, 1.f);
    ValueType slimeColor = ColorValue(0.2f, 1.f, 0.2f, 0.8f);

    struct Vertex {
        Vec3 pos;
        d2d::Color color;
    };

    std::vector<Vertex> vertices;

    int slimeCenterX = 0;
    int slimeCenterZ = 0;
    bool slimeCacheValid = false;
    std::array<uint8_t, 81> slimeCache {};

public:
    ChunkBorderV5();

    void onRender3d(Event& event);

private:
    void addRibbon(Vec3 const& start, Vec3 const& end, Vec3 const& origin, d2d::Color const& color,
                   float halfThickness);
    void emitDoubleSidedQuad(Vec3 const& p0, Vec3 const& p1, Vec3 const& p2, Vec3 const& p3,
                             d2d::Color const& color);
    void ensureSlimeCache(int chunkX, int chunkZ);
};
