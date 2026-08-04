#include "pch.h"
#include "ChunkBorders.h"
#include <util/DrawUtil3D.h>

static constexpr float maxY = 320.f;
static constexpr float minY = -64.f;

ChunkBorders::ChunkBorders()
    : Module("ChunkBorders", LocalizeString::get("client.module.chunkBorders.name"),
             LocalizeString::get("client.module.chunkBorders.desc"), GAME) {
    addSetting("transparent", LocalizeString::get("client.module.chunkBorders.transparent.name"), L"", transparent);

    listen<RenderLevelEvent>(static_cast<EventListenerFunc>(&ChunkBorders::onRender3d));
}

namespace {
    using Line = MCDrawUtil3D::Line;

    void addLine(std::vector<Line>& lines, Vec3 start, Vec3 end, d2d::Color color) {
        lines.push_back({ start, end, color });
    }

    void renderFace(std::vector<Line>& lines, float x1, float z1, float x2, float z2, float opacity) {
        addLine(lines, { x1, minY, z1 }, { x1, maxY, z1 }, { 0.f, 0.f, 1.f, opacity });

        for (float y = minY + 2.f; y <= maxY; y += 2.f) {
            addLine(lines, { x1, y, z1 }, { x2, y, z2 },
                    static_cast<int>(y) % 16 == 0 ? Color(0.f, 0.f, 1.f, opacity)
                                                  : Color(1.f, 1.f, 0.f, opacity));
        }

        if (!LatiteMath::aequals(x1, x2)) {
            // X mode
            // render 8 horizontal
            float myDiff = (x2 - x1) / 8.f;

            if (myDiff > 0.f) {
                for (float myX = x1 + myDiff; myX < x2; myX += myDiff) {
                    addLine(lines, { myX, minY, z1 }, { myX, maxY, z1 }, { 1.f, 1.f, 0.f, opacity });
                }
            } else {
                for (float myX = x1 + myDiff; myX > x2; myX += myDiff) {
                    addLine(lines, { myX, minY, z1 }, { myX, maxY, z1 }, { 1.f, 1.f, 0.f, opacity });
                }
            }
        } else {
            float myDiff = (z2 - z1) / 8.f;

            if (myDiff > 0.f) {
                for (float myZ = z1 + myDiff; myZ < z2; myZ += myDiff) {
                    addLine(lines, { x1, minY, myZ }, { x1, maxY, myZ }, { 1.f, 1.f, 0.f, opacity });
                }
            } else {
                for (float myZ = z1 + myDiff; myZ > z2; myZ += myDiff) {
                    addLine(lines, { x1, minY, myZ }, { x1, maxY, myZ }, { 1.f, 1.f, 0.f, opacity });
                }
            }
            // Z mode
        }
    }

    void renderChunkBorder(std::vector<Line>& lines, float minX, float minZ, float opacity) {
        // last stuff

        renderFace(lines, minX, minZ, minX + 16.f, minZ, opacity);
        renderFace(lines, minX + 16.f, minZ, minX + 16.f, minZ + 16.f, opacity);
        renderFace(lines, minX + 16.f, minZ + 16.f, minX, minZ + 16.f, opacity);
        renderFace(lines, minX, minZ + 16.f, minX, minZ, opacity);
    }
}

void ChunkBorders::onRender3d(Event& evG) {
    auto& ev = reinterpret_cast<RenderLevelEvent&>(evG);
    MCDrawUtil3D dc { SDK::ClientInstance::get()->levelRenderer, ev.getScreenContext(),
                      std::get<BoolValue>(this->transparent) ? SDK::MaterialPtr::getSelectionOverlayMaterial()
                                                             : SDK::MaterialPtr::getSelectionBoxMaterial() };

    auto lp = SDK::ClientInstance::get()->getLocalPlayer();
    if (!lp) return;

    float alpha = 1.f;

    Vec3 pos = lp->getPos();
    int posX = (int)std::floor(pos.x);
    int posZ = (int)std::floor(pos.z);
    float minX = posX - static_cast<float>((posX & 15));
    float minZ = static_cast<float>(posZ - (posZ & 15));

    std::vector<MCDrawUtil3D::Line> lines;
    lines.reserve(440);

    auto red = d2d::Colors::RED.asAlpha(alpha);
    // Draw the 4x4 unique grid of vertical corner lines around the current
    // chunk. The old code submitted every edge of all eight chunks,
    // duplicating shared edges.
    for (int i = 0; i < 4; ++i) {
        float x = minX - 16.f + i * 16.f;
        for (int j = 0; j < 4; ++j) {
            float z = minZ - 16.f + j * 16.f;
            addLine(lines, { x, minY, z }, { x, maxY, z }, red);
        }
    }

    renderChunkBorder(lines, minX, minZ, alpha);

    dc.drawLines(lines);
    dc.flush();
}
