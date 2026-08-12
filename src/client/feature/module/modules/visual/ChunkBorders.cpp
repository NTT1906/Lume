#include "pch.h"
#include "ChunkBorders.h"
#include <util/DrawUtil3D.h>

static constexpr float maxY = 320.f;
static constexpr float minY = -64.f;

ChunkBorders::ChunkBorders()
    : Module("ChunkBorders", LocalizeString::get("client.module.chunkBorders.name"),
             LocalizeString::get("client.module.chunkBorders.desc"), GAME) {
    addSetting("transparent", LocalizeString::get("client.module.chunkBorders.transparent.name"), L"", transparent);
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

    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&ChunkBorders::onRender3d));
}

namespace {
    using Line = MCDrawUtil3D::Line;

    void addLine(std::vector<Line>& lines, Vec3 start, Vec3 end, d2d::Color color) {
        lines.push_back({ start, end, color });
    }

    void renderFace(std::vector<Line>& lines, float x1, float z1, float x2, float z2, float opacity, float bottom,
                    float top, bool showSubdivisions, int subdivisionCount, bool showHeightMarkers,
                    float markerSpacing) {
        addLine(lines, { x1, bottom, z1 }, { x1, top, z1 }, { 0.f, 0.f, 1.f, opacity });

        if (showHeightMarkers) {
            // Markers are fixed to world coordinates. The height range only
            // culls which static markers are visible; it must not move them
            // with the player.
            float firstMarker = minY + std::ceil((bottom - minY) / markerSpacing) * markerSpacing;
            for (float y = firstMarker; y <= top; y += markerSpacing) {
                addLine(lines, { x1, y, z1 }, { x2, y, z2 },
                        static_cast<int>(y) % 16 == 0 ? Color(0.f, 0.f, 1.f, opacity)
                                                      : Color(1.f, 1.f, 0.f, opacity));
            }
        }

        if (!showSubdivisions || subdivisionCount <= 0) return;

        if (!LatiteMath::aequals(x1, x2)) {
            float diff = (x2 - x1) / static_cast<float>(subdivisionCount);
            for (float x = x1 + diff; diff > 0.f ? x < x2 : x > x2; x += diff) {
                addLine(lines, { x, bottom, z1 }, { x, top, z1 }, { 1.f, 1.f, 0.f, opacity });
            }
        } else {
            float diff = (z2 - z1) / static_cast<float>(subdivisionCount);
            for (float z = z1 + diff; diff > 0.f ? z < z2 : z > z2; z += diff) {
                addLine(lines, { x1, bottom, z }, { x1, top, z }, { 1.f, 1.f, 0.f, opacity });
            }
        }
    }

    void renderChunkBorder(std::vector<Line>& lines, float minX, float minZ, float opacity, float bottom, float top,
                           bool showSubdivisions, int subdivisionCount, bool showHeightMarkers, float markerSpacing) {
        renderFace(lines, minX, minZ, minX + 16.f, minZ, opacity, bottom, top, showSubdivisions, subdivisionCount,
                   showHeightMarkers, markerSpacing);
        renderFace(lines, minX + 16.f, minZ, minX + 16.f, minZ + 16.f, opacity, bottom, top, showSubdivisions,
                   subdivisionCount, showHeightMarkers, markerSpacing);
        renderFace(lines, minX + 16.f, minZ + 16.f, minX, minZ + 16.f, opacity, bottom, top, showSubdivisions,
                   subdivisionCount, showHeightMarkers, markerSpacing);
        renderFace(lines, minX, minZ + 16.f, minX, minZ, opacity, bottom, top, showSubdivisions, subdivisionCount,
                   showHeightMarkers, markerSpacing);
    }
}

void ChunkBorders::onRender3d(Event& evG) {
    auto& ev = reinterpret_cast<PreRenderLevelEvent&>(evG);
    MCDrawUtil3D dc { SDK::ClientInstance::get()->levelRenderer, ev.getScreenContext(),
                      std::get<BoolValue>(this->transparent) ? SDK::MaterialPtr::getSelectionOverlayMaterial()
                                                             : SDK::MaterialPtr::getSelectionBoxMaterial() };

    auto lp = SDK::ClientInstance::get()->getLocalPlayer();
    if (!lp) return;

    Vec3 pos = lp->getPos();
    int posX = static_cast<int>(std::floor(pos.x));
    int posZ = static_cast<int>(std::floor(pos.z));
    float minX = posX - static_cast<float>((posX & 15));
    float minZ = static_cast<float>(posZ - (posZ & 15));
    float opacity = 1.f;

    bool useFullHeight = std::get<BoolValue>(fullHeight);
    float range = std::get<FloatValue>(heightRange).value;
    float bottom = useFullHeight ? minY : std::max(minY, pos.y - range);
    float top = useFullHeight ? maxY : std::min(maxY, pos.y + range);
    bool showSubdivisionsValue = std::get<BoolValue>(showSubdivisions);
    int subdivisionCountValue = std::max(0, std::get<IntValue>(subdivisionCount).value);
    bool showHeightMarkersValue = std::get<BoolValue>(showHeightMarkers);
    float markerSpacingValue = std::max(2.f, std::get<FloatValue>(markerSpacing).value);

    std::vector<MCDrawUtil3D::Line> lines;
    lines.reserve(256);
    auto red = d2d::Colors::RED.asAlpha(opacity);

    if (std::get<BoolValue>(showOuterGrid)) {
        int radius = std::max(0, std::get<IntValue>(outerGridRadius).value);
        int gridSize = radius * 2 + 2;
        for (int xIndex = 0; xIndex < gridSize; ++xIndex) {
            float x = minX + (xIndex - radius) * 16.f;
            for (int zIndex = 0; zIndex < gridSize; ++zIndex) {
                float z = minZ + (zIndex - radius) * 16.f;
                addLine(lines, { x, bottom, z }, { x, top, z }, red);
            }
        }
    }

    if (std::get<BoolValue>(showCurrentBorder)) {
        renderChunkBorder(lines, minX, minZ, opacity, bottom, top, showSubdivisionsValue,
                          subdivisionCountValue, showHeightMarkersValue, markerSpacingValue);
    }

    dc.drawLines(lines);
    dc.flush();
}
