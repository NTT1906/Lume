#include "pch.h"
#include "ChunkBorderV2.h"
#include <client/event/events/PreRenderLevelEvent.h>
#include <mc/common/client/renderer/MeshUtils.h>

namespace {
    constexpr float maxY = 320.f;
    constexpr float minY = -64.f;

    using Line = MCDrawUtil3D::Line;

    void addLine(std::vector<Line>& lines, Vec3 start, Vec3 end, d2d::Color color) {
        lines.push_back({ start, end, color });
    }

    void renderFace(std::vector<Line>& lines, float x1, float z1, float x2, float z2, float bottom, float top,
                    bool showSubdivisions, int subdivisionCount, bool showHeightMarkers, float markerSpacing) {
        addLine(lines, { x1, bottom, z1 }, { x1, top, z1 }, { 0.f, 0.f, 1.f, 1.f });

        if (showHeightMarkers) {
            float firstMarker = minY + std::ceil((bottom - minY) / markerSpacing) * markerSpacing;
            for (float y = firstMarker; y <= top; y += markerSpacing) {
                addLine(lines, { x1, y, z1 }, { x2, y, z2 },
                         static_cast<int>(y) % 16 == 0 ? d2d::Color(0.f, 0.f, 1.f, 1.f)
                                                       : d2d::Color(1.f, 1.f, 0.f, 1.f));
            }
        }

        if (!showSubdivisions || subdivisionCount <= 0) return;

        float diff = (!LatiteMath::aequals(x1, x2) ? x2 - x1 : z2 - z1) / static_cast<float>(subdivisionCount);
        for (int i = 1; i < subdivisionCount; ++i) {
            float offset = diff * static_cast<float>(i);
            if (!LatiteMath::aequals(x1, x2)) {
                addLine(lines, { x1 + offset, bottom, z1 }, { x1 + offset, top, z1 }, { 1.f, 1.f, 0.f, 1.f });
            } else {
                addLine(lines, { x1, bottom, z1 + offset }, { x1, top, z1 + offset }, { 1.f, 1.f, 0.f, 1.f });
            }
        }
    }

    void renderChunkBorder(std::vector<Line>& lines, float minX, float minZ, float bottom, float top,
                           bool showSubdivisions, int subdivisionCount, bool showHeightMarkers, float markerSpacing) {
        renderFace(lines, minX, minZ, minX + 16.f, minZ, bottom, top, showSubdivisions, subdivisionCount,
                   showHeightMarkers, markerSpacing);
        renderFace(lines, minX + 16.f, minZ, minX + 16.f, minZ + 16.f, bottom, top, showSubdivisions,
                   subdivisionCount, showHeightMarkers, markerSpacing);
        renderFace(lines, minX + 16.f, minZ + 16.f, minX, minZ + 16.f, bottom, top, showSubdivisions,
                   subdivisionCount, showHeightMarkers, markerSpacing);
        renderFace(lines, minX, minZ + 16.f, minX, minZ, bottom, top, showSubdivisions, subdivisionCount,
                   showHeightMarkers, markerSpacing);
    }
}

ChunkBorderV2::ChunkBorderV2()
    : Module("ChunkBorderV2", L"Chunk Border V2", L"Render chunk borders using cached tessellator geometry.", GAME) {
    addSetting("transparent", L"Transparent", L"Render through blocks.", transparent);
    addSetting("showOuterGrid", L"Show Outer Grid", L"Render borders around nearby chunks.", showOuterGrid);
    addSetting("showCurrentBorder", L"Show Current Border", L"Render the current chunk border.", showCurrentBorder);
    addSetting("showSubdivisions", L"Show Subdivisions", L"Render vertical subdivisions on the current border.",
               showSubdivisions);
    addSetting("showHeightMarkers", L"Show Height Markers", L"Render horizontal height markers.", showHeightMarkers);
    addSetting("fullHeight", L"Full Height", L"Render lines from the bottom to the top of the world.", fullHeight);
    addSliderSetting("heightRange", L"Height Range", L"Vertical distance above and below the player.", heightRange,
                     FloatValue(8.f), FloatValue(192.f), FloatValue(8.f));
    addSliderSetting("markerSpacing", L"Marker Spacing", L"Distance between horizontal markers.", markerSpacing,
                     FloatValue(2.f), FloatValue(16.f), FloatValue(2.f));
    addSliderSetting("subdivisionCount", L"Subdivision Count", L"Number of vertical subdivisions per edge.",
                     subdivisionCount, IntValue(0), IntValue(16), IntValue(1));
    addSliderSetting("outerGridRadius", L"Outer Grid Radius", L"Number of chunk rings around the current chunk.",
                     outerGridRadius, IntValue(0), IntValue(2), IntValue(1));

    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&ChunkBorderV2::onRender3d));
}

void ChunkBorderV2::rebuild(SDK::ScreenContext* screenContext, SDK::LevelRenderer* renderer, CacheKey const& key,
                            Vec3 const& renderOrigin) {
    cachedLines.clear();
    cachedLines.reserve(256);

    float minX = static_cast<float>(key.chunkX * 16);
    float minZ = static_cast<float>(key.chunkZ * 16);
    if (key.showOuterGrid) {
        int gridSize = key.outerGridRadius * 2 + 2;
        auto red = d2d::Colors::RED;
        for (int x = 0; x < gridSize; ++x) {
            for (int z = 0; z < gridSize; ++z) {
                float px = minX + (x - key.outerGridRadius) * 16.f;
                float pz = minZ + (z - key.outerGridRadius) * 16.f;
                addLine(cachedLines, { px, key.bottom, pz }, { px, key.top, pz }, red);
            }
        }
    }
    if (key.showCurrentBorder) {
        renderChunkBorder(cachedLines, minX, minZ, key.bottom, key.top, key.showSubdivisions,
                          key.subdivisionCount, key.showHeightMarkers, key.markerSpacing);
    }

    persistentBuffer = screenContext->tess;
    uploadCachedGeometry(screenContext, renderOrigin);
    cachedRenderer = renderer;
    cacheKey = key;
    cacheValid = true;
}

void ChunkBorderV2::uploadCachedGeometry(SDK::ScreenContext* screenContext, Vec3 const& renderOrigin) {
    // MeshHelpers::renderMeshImmediately consumes the game tessellator's current
    // mesh. Keep the expensive line construction cached, but populate this
    // frame's tessellator before every submission.
    persistentBuffer = screenContext->tess;
    persistentBuffer->begin(SDK::Primitive::LineList, static_cast<int>(cachedLines.size() * 2));
    for (auto const& line : cachedLines) {
        persistentBuffer->color(line.color);
        Vec3 start = line.start - renderOrigin;
        Vec3 end = line.end - renderOrigin;
        persistentBuffer->vertex(start.x, start.y, start.z);
        persistentBuffer->vertex(end.x, end.y, end.z);
    }
}

void ChunkBorderV2::onRender3d(Event& eventG) {
    auto& event = reinterpret_cast<PreRenderLevelEvent&>(eventG);
    auto* client = SDK::ClientInstance::get();
    auto* player = client->getLocalPlayer();
    if (!player || !event.getScreenContext() || !event.getLevelRenderer()) return;

    Vec3 pos = player->getPos();
    int posX = static_cast<int>(std::floor(pos.x));
    int posZ = static_cast<int>(std::floor(pos.z));
    int chunkX = static_cast<int>(std::floor(static_cast<float>(posX) / 16.f));
    int chunkZ = static_cast<int>(std::floor(static_cast<float>(posZ) / 16.f));
    float range = std::get<FloatValue>(heightRange).value;

    CacheKey key {
        chunkX,
        chunkZ,
        std::get<BoolValue>(fullHeight) ? minY : std::max(minY, pos.y - range),
        std::get<BoolValue>(fullHeight) ? maxY : std::min(maxY, pos.y + range),
        std::max(2.f, std::get<FloatValue>(markerSpacing).value),
        std::max(0, std::get<IntValue>(subdivisionCount).value),
        std::max(0, std::get<IntValue>(outerGridRadius).value),
        std::get<BoolValue>(showOuterGrid), std::get<BoolValue>(showCurrentBorder),
        std::get<BoolValue>(showSubdivisions), std::get<BoolValue>(showHeightMarkers), std::get<BoolValue>(fullHeight)
    };

    auto* screenContext = event.getScreenContext();
    auto* renderer = event.getLevelRenderer();
    auto& origin = renderer->getLevelRendererPlayer()->getOrigin();
    if (!cacheValid || !(cacheKey == key) || cachedRenderer != renderer || persistentBuffer != screenContext->tess) {
        rebuild(screenContext, renderer, key, origin);
    } else {
        uploadCachedGeometry(screenContext, origin);
    }

    *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    SDK::MeshHelpers::renderMeshImmediately(
        screenContext, persistentBuffer,
        std::get<BoolValue>(transparent) ? SDK::MaterialPtr::getSelectionOverlayMaterial()
                                         : SDK::MaterialPtr::getSelectionBoxMaterial());
}
