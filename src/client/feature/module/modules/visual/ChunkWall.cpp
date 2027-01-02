#include "pch.h"
#include "ChunkWall.h"
#include <client/event/events/PreRenderLevelEvent.h>
#include <mc/common/client/renderer/MeshUtils.h>
#include <mc/common/client/renderer/MaterialPtr.h>
#include <mc/common/client/renderer/Tessellator.h>

namespace {
    constexpr float maxY = 320.f;
    constexpr float minY = -64.f;

    void addWall(SDK::Tessellator* tess, Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 const& origin, d2d::Color const& color) {
        tess->color(color);

        a = a - origin;
        b = b - origin;
        c = c - origin;
        d = d - origin;

        // Submit both sides so the wall remains visible from inside and outside
        // the chunk even if the active material enables back-face culling.
        tess->vertex(a.x, a.y, a.z);
        tess->vertex(b.x, b.y, b.z);
        tess->vertex(c.x, c.y, c.z);
        tess->vertex(d.x, d.y, d.z);
        tess->vertex(d.x, d.y, d.z);
        tess->vertex(c.x, c.y, c.z);
        tess->vertex(b.x, b.y, b.z);
        tess->vertex(a.x, a.y, a.z);
    }
}

ChunkWall::ChunkWall()
    : Module("ChunkWall", L"Chunk Wall", L"Render the current chunk as a solid colored wall.", GAME) {
    addSetting("transparent", L"Transparent", L"Render through blocks.", transparent);
    addSetting("wallColor", L"Wall Color", L"Color and opacity of the chunk wall.", wallColor);
    addSetting("fullHeight", L"Full Height", L"Render the wall from the bottom to the top of the world.", fullHeight);
    addSliderSetting("heightRange", L"Height Range", L"Vertical distance above and below the player.", heightRange,
                     FloatValue(8.f), FloatValue(192.f), FloatValue(8.f));

    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&ChunkWall::onRender3d));
}

void ChunkWall::onRender3d(Event& eventG) {
    auto& event = reinterpret_cast<PreRenderLevelEvent&>(eventG);
    auto* client = SDK::ClientInstance::get();
    auto* player = client->getLocalPlayer();
    auto* screenContext = event.getScreenContext();
    auto* renderer = event.getLevelRenderer();
    if (!player || !screenContext || !renderer || !screenContext->tess) return;

    Vec3 pos = player->getPos();
    int blockX = static_cast<int>(std::floor(pos.x));
    int blockZ = static_cast<int>(std::floor(pos.z));
    float minX = static_cast<float>(blockX - (blockX & 15));
    float minZ = static_cast<float>(blockZ - (blockZ & 15));
    float maxX = minX + 16.f;
    float maxZ = minZ + 16.f;

    float range = std::get<FloatValue>(heightRange).value;
    bool useFullHeight = std::get<BoolValue>(fullHeight);
    float bottom = useFullHeight ? minY : std::max(minY, pos.y - range);
    float top = useFullHeight ? maxY : std::min(maxY, pos.y + range);
    auto color = std::get<ColorValue>(wallColor).getMainColor();
    auto& origin = renderer->getLevelRendererPlayer()->getOrigin();
    auto* tess = screenContext->tess;

    // Four walls, eight vertices per wall (front and back), one tessellator
    // submission. This intentionally avoids the LineList primitive.
    tess->begin(SDK::Primitive::Quad, 32);
    addWall(tess, { minX, bottom, minZ }, { maxX, bottom, minZ }, { maxX, top, minZ }, { minX, top, minZ }, origin,
            color);
    addWall(tess, { maxX, bottom, minZ }, { maxX, bottom, maxZ }, { maxX, top, maxZ }, { maxX, top, minZ }, origin,
            color);
    addWall(tess, { maxX, bottom, maxZ }, { minX, bottom, maxZ }, { minX, top, maxZ }, { maxX, top, maxZ }, origin,
            color);
    addWall(tess, { minX, bottom, maxZ }, { minX, bottom, minZ }, { minX, top, minZ }, { minX, top, maxZ }, origin,
            color);

    *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    SDK::MeshHelpers::renderMeshImmediately(screenContext, tess,
                                            std::get<BoolValue>(transparent)
                                                ? SDK::MaterialPtr::getSelectionOverlayMaterial()
                                                : SDK::MaterialPtr::getSelectionBoxMaterial());
}
