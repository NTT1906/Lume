#pragma once

#include "../../Module.h"
#include <mc/common/client/renderer/Tessellator.h>
#include <util/DrawUtil3D.h>

class ChunkBorderV4 final : public Module {
    ValueType transparent = BoolValue(false);
    ValueType showOuterGrid = BoolValue(true);
    ValueType showCurrentBorder = BoolValue(true);
    ValueType showSubdivisions = BoolValue(true);
    ValueType showHeightMarkers = BoolValue(false);
    ValueType fullHeight = BoolValue(false);
    ValueType heightRange = FloatValue(32.f);
    ValueType markerSpacing = FloatValue(2.f);
    ValueType subdivisionCount = IntValue(8);
    ValueType outerGridRadius = IntValue(1);

    struct CacheKey {
        int chunkX = 0;
        int chunkZ = 0;
        float bottom = 0.f;
        float top = 0.f;
        float markerSpacing = 0.f;
        int subdivisionCount = 0;
        int outerGridRadius = 0;
        bool showOuterGrid = false;
        bool showCurrentBorder = false;
        bool showSubdivisions = false;
        bool showHeightMarkers = false;
        bool fullHeight = false;

        bool operator==(CacheKey const&) const = default;
    };

    // Only rebuild the tessellator mesh when the anchor chunk changes. Between
    // frames we just re-submit the same cached mesh, so full-height borders do
    // not re-upload thousands of vertices every frame.
    std::vector<MCDrawUtil3D::Line> cachedLines;
    SDK::Tessellator* persistentBuffer = nullptr;
    SDK::LevelRenderer* cachedRenderer = nullptr;
    CacheKey cacheKey;
    bool cacheValid = false;

public:
    ChunkBorderV4();

    void onRender3d(Event& event);

private:
    void rebuild(SDK::ScreenContext* screenContext, SDK::LevelRenderer* renderer, CacheKey const& key,
                 Vec3 const& renderOrigin);
    void uploadCachedGeometry(SDK::ScreenContext* screenContext, Vec3 const& renderOrigin);
};
