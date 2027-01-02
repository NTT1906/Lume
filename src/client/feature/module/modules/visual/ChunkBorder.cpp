#include "pch.h"
#include "ChunkBorder.h"
#include <client/event/events/PreRenderLevelEvent.h>
#include <mc/common/client/renderer/MaterialPtr.h>
#include <mc/common/client/renderer/MeshUtils.h>
#include <mc/common/client/renderer/Tessellator.h>
#include <random>

namespace {
    constexpr float maxY = 320.f;
    constexpr float minY = -64.f;
    constexpr int slimeRadius = 4;
    constexpr int slimeGridSize = slimeRadius * 2 + 1;

    float dot(Vec3 const& a, Vec3 const& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    Vec3 cross(Vec3 const& a, Vec3 const& b) {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    bool sameColor(d2d::Color const& a, d2d::Color const& b) {
        return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
    }
}

ChunkBorder::ChunkBorder()
    : Module("ChunkBorder", L"Chunk Border", L"Flarial-style batched thick-ribbon chunk borders.", GAME) {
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
    addSliderSetting("lineThickness", L"Line Thickness", L"Thickness of the ribbon border lines.", lineThickness,
                     FloatValue(0.5f), FloatValue(10.f), FloatValue(0.5f));
    addSetting("highlightSlimeChunks", L"Highlight Slime Chunks", L"Highlight nearby slime chunks.",
               highlightSlimeChunks);
    addSetting("mainColor", L"Main Color", L"Color of the main chunk border and outer grid.", mainColor);
    addSetting("subdivisionColor", L"Subdivision Color", L"Color of subdivisions and non-16 height markers.",
               subdivisionColor);
    addSetting("slimeColor", L"Slime Color", L"Color of highlighted slime chunks.", slimeColor);

    vertices.reserve(4096);
    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&ChunkBorder::onRender3d));
}

void ChunkBorder::emitDoubleSidedQuad(Vec3 const& p0, Vec3 const& p1, Vec3 const& p2, Vec3 const& p3,
                                      d2d::Color const& color) {
    // Submit both sides so the ribbon remains visible regardless of back-face culling.
    vertices.push_back({ p0, color });
    vertices.push_back({ p1, color });
    vertices.push_back({ p2, color });
    vertices.push_back({ p3, color });
    vertices.push_back({ p3, color });
    vertices.push_back({ p2, color });
    vertices.push_back({ p1, color });
    vertices.push_back({ p0, color });
}

void ChunkBorder::addRibbon(Vec3 const& start, Vec3 const& end, Vec3 const& origin, d2d::Color const& color,
                            float halfThickness) {
    // Work in render-relative space so the camera sits at the origin.
    Vec3 a = start - origin;
    Vec3 b = end - origin;
    Vec3 delta = b - a;
    float length = delta.magnitude();
    if (length <= 0.0001f) return;

    Vec3 dir = delta * (1.f / length);
    Vec3 midpoint = (a + b) * 0.5f;
    Vec3 side = cross(dir, midpoint);
    float sideLength = side.magnitude();

    if (sideLength <= 0.0001f) {
        // Degenerate view direction: pick a stable perpendicular.
        side = cross(dir, { 0.f, 1.f, 0.f });
        sideLength = side.magnitude();
        if (sideLength <= 0.0001f) {
            side = cross(dir, { 1.f, 0.f, 0.f });
            sideLength = side.magnitude();
            if (sideLength <= 0.0001f) return;
        }
    }

    side = side * (halfThickness / sideLength);
    Vec3 extension = dir * halfThickness;

    // Extend the ends by half the thickness so adjacent segments overlap at joints.
    Vec3 startExt = a - extension;
    Vec3 endExt = b + extension;

    Vec3 p0 = startExt + side;
    Vec3 p1 = startExt - side;
    Vec3 p2 = endExt - side;
    Vec3 p3 = endExt + side;
    emitDoubleSidedQuad(p0, p1, p2, p3, color);
}

void ChunkBorder::ensureSlimeCache(int chunkX, int chunkZ) {
    if (slimeCacheValid && slimeCenterX == chunkX && slimeCenterZ == chunkZ) return;

    for (int dx = -slimeRadius; dx <= slimeRadius; ++dx) {
        for (int dz = -slimeRadius; dz <= slimeRadius; ++dz) {
            int x = chunkX + dx;
            int z = chunkZ + dz;
            uint32_t seed = static_cast<uint32_t>(x) ^ (522133279u * static_cast<uint32_t>(z));
            std::mt19937 rng(seed);
            uint32_t value = rng();
            slimeCache[(dx + slimeRadius) * slimeGridSize + (dz + slimeRadius)] = (value % 10 == 0) ? 1 : 0;
        }
    }

    slimeCenterX = chunkX;
    slimeCenterZ = chunkZ;
    slimeCacheValid = true;
}

void ChunkBorder::onRender3d(Event& eventG) {
    auto& event = reinterpret_cast<PreRenderLevelEvent&>(eventG);
    auto* client = SDK::ClientInstance::get();
    auto* player = client->getLocalPlayer();
    auto* screenContext = event.getScreenContext();
    auto* renderer = event.getLevelRenderer();
    if (!player || !screenContext || !renderer || !screenContext->tess) return;

    // Anchor to the interpolated camera render origin so the grid moves smoothly
    // between ticks and matches the game's current world transform.
    auto& origin = renderer->getLevelRendererPlayer()->getOrigin();
    int chunkX = static_cast<int>(std::floor(origin.x / 16.f));
    int chunkZ = static_cast<int>(std::floor(origin.z / 16.f));
    float minX = static_cast<float>(chunkX * 16);
    float minZ = static_cast<float>(chunkZ * 16);

    bool useFullHeight = std::get<BoolValue>(fullHeight);
    float range = std::get<FloatValue>(heightRange).value;
    float bottom = useFullHeight ? minY : std::max(minY, origin.y - range);
    float top = useFullHeight ? maxY : std::min(maxY, origin.y + range);

    float thicknessSetting = std::get<FloatValue>(lineThickness).value;
    float halfThickness = std::max(thicknessSetting * 0.005f, 0.0015f);

    d2d::Color mainCol = std::get<ColorValue>(mainColor).getMainColor();
    d2d::Color subCol = std::get<ColorValue>(subdivisionColor).getMainColor();
    d2d::Color slimeCol = std::get<ColorValue>(slimeColor).getMainColor();

    vertices.clear();

    if (std::get<BoolValue>(showOuterGrid)) {
        int radius = std::max(0, std::get<IntValue>(outerGridRadius).value);
        int gridSize = radius * 2 + 2;
        for (int xIndex = 0; xIndex < gridSize; ++xIndex) {
            float x = minX + static_cast<float>(xIndex - radius) * 16.f;
            for (int zIndex = 0; zIndex < gridSize; ++zIndex) {
                float z = minZ + static_cast<float>(zIndex - radius) * 16.f;
                addRibbon({ x, bottom, z }, { x, top, z }, origin, mainCol, halfThickness);
            }
        }
    }

    if (std::get<BoolValue>(showCurrentBorder)) {
        bool doSubdivisions = std::get<BoolValue>(showSubdivisions);
        int subdivCount = std::max(0, std::get<IntValue>(subdivisionCount).value);
        bool doMarkers = std::get<BoolValue>(showHeightMarkers);
        float spacing = std::max(2.f, std::get<FloatValue>(markerSpacing).value);

        auto renderFace = [&](float x1, float z1, float x2, float z2) {
            addRibbon({ x1, bottom, z1 }, { x1, top, z1 }, origin, mainCol, halfThickness);

            if (doMarkers) {
                float firstMarker = minY + std::ceil((bottom - minY) / spacing) * spacing;
                for (float y = firstMarker; y <= top; y += spacing) {
                    d2d::Color col = (static_cast<int>(y) % 16 == 0) ? mainCol : subCol;
                    addRibbon({ x1, y, z1 }, { x2, y, z2 }, origin, col, halfThickness);
                }
            }

            if (!doSubdivisions || subdivCount <= 0) return;

            if (!LatiteMath::aequals(x1, x2)) {
                float diff = (x2 - x1) / static_cast<float>(subdivCount);
                for (int i = 1; i < subdivCount; ++i) {
                    float x = x1 + diff * static_cast<float>(i);
                    addRibbon({ x, bottom, z1 }, { x, top, z1 }, origin, subCol, halfThickness);
                }
            } else {
                float diff = (z2 - z1) / static_cast<float>(subdivCount);
                for (int i = 1; i < subdivCount; ++i) {
                    float z = z1 + diff * static_cast<float>(i);
                    addRibbon({ x1, bottom, z }, { x1, top, z }, origin, subCol, halfThickness);
                }
            }
        };

        renderFace(minX, minZ, minX + 16.f, minZ);
        renderFace(minX + 16.f, minZ, minX + 16.f, minZ + 16.f);
        renderFace(minX + 16.f, minZ + 16.f, minX, minZ + 16.f);
        renderFace(minX, minZ + 16.f, minX, minZ);
    }

    if (std::get<BoolValue>(highlightSlimeChunks)) {
        ensureSlimeCache(chunkX, chunkZ);
        float y = std::floor(origin.y) + 0.03f;

        for (int dx = -slimeRadius; dx <= slimeRadius; ++dx) {
            for (int dz = -slimeRadius; dz <= slimeRadius; ++dz) {
                if (!slimeCache[(dx + slimeRadius) * slimeGridSize + (dz + slimeRadius)]) continue;
                float sx = static_cast<float>((chunkX + dx) * 16);
                float sz = static_cast<float>((chunkZ + dz) * 16);
                addRibbon({ sx, y, sz }, { sx + 16.f, y, sz }, origin, slimeCol, halfThickness);
                addRibbon({ sx + 16.f, y, sz }, { sx + 16.f, y, sz + 16.f }, origin, slimeCol, halfThickness);
                addRibbon({ sx + 16.f, y, sz + 16.f }, { sx, y, sz + 16.f }, origin, slimeCol, halfThickness);
                addRibbon({ sx, y, sz + 16.f }, { sx, y, sz }, origin, slimeCol, halfThickness);
            }
        }
    }

    if (vertices.empty()) return;

    auto* tess = screenContext->tess;
    *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    tess->begin(SDK::Primitive::Quad, static_cast<int>(vertices.size()));

    d2d::Color lastColor {};
    bool hasLastColor = false;
    for (auto const& vertex : vertices) {
        if (!hasLastColor || !sameColor(vertex.color, lastColor)) {
            tess->color(vertex.color);
            lastColor = vertex.color;
            hasLastColor = true;
        }
        tess->vertex(vertex.pos.x, vertex.pos.y, vertex.pos.z);
    }

    SDK::MeshHelpers::renderMeshImmediately(screenContext, tess,
                                            std::get<BoolValue>(transparent)
                                                ? SDK::MaterialPtr::getSelectionOverlayMaterial()
                                                : SDK::MaterialPtr::getSelectionBoxMaterial());
}
