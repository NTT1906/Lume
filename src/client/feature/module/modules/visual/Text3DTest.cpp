#include "pch.h"
#include "Text3DTest.h"
#include "client/event/events/PreRenderLevelEvent.h"
#include "client/render/Text3D.h"
#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/client/game/FontRepository.h"
#include "mc/common/client/game/MinecraftGame.h"
#include "mc/common/client/player/LocalPlayer.h"
#include "mc/common/client/renderer/game/LevelRenderer.h"
#include <cmath>

namespace {
    Color toMcColor(d2d::Color const& c) {
        return { c.r, c.g, c.b, c.a };
    }
}

Text3DTest::Text3DTest()
    : Module("Text3DTest", L"Text3D Test", L"Renders a floating 3D leaderboard label to test Text3D.", GAME | EXPERIENCE) {
    addSliderSetting("scale", L"Scale", L"World scale of the 3D text.", scale, FloatValue(0.005f), FloatValue(0.1f),
                     FloatValue(0.002f));
    addSetting("drawBackground", L"Draw Background", L"Render a dark quad behind the text.", drawBackground);
    addSetting("centered", L"Centered", L"Center each line horizontally.", centered);
    addSetting("shadow", L"Shadow", L"Enable Font::drawTransformed shadow flag.", shadow);
    addSetting("renderThrough", L"Render Through", L"Render text and background through blocks.", renderThrough);
    addSetting("faceCamera", L"Face Player", L"Rotate the label toward the camera every frame.", faceCamera);
    addSetting("useFixedPos", L"Use Fixed (0,70,0)", L"Render at (0, 70, 0) instead of in front of you on enable.",
               useFixedPos);
    addSetting("textColor", L"Text Color", L"Foreground text color.", textColor);
    addSetting("bgColor", L"Background Color", L"Background quad color.", bgColor);

    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&Text3DTest::onRender3d));
}

void Text3DTest::onEnable() {
    hasAnchor = false;
}

void Text3DTest::onRender3d(Event& evG) {
    auto& ev = reinterpret_cast<PreRenderLevelEvent&>(evG);
    auto* client = SDK::ClientInstance::get();
    if (!client || !client->minecraftGame) return;

    auto* fontRepo = client->minecraftGame->getFontRepository();
    auto* font = fontRepo ? fontRepo->getMinecraftFont() : nullptr;
    auto* screenCtx = ev.getScreenContext();
    auto* renderer = ev.getLevelRenderer();
    auto* lrp = renderer ? renderer->getLevelRendererPlayer() : nullptr;
    if (!font || !screenCtx || !lrp) return;

    Vec3 const& origin = lrp->getOrigin();

    if (!hasAnchor) {
        if (auto* player = client->getLocalPlayer()) {
            constexpr float kPi = 3.14159265f;
            float yawDeg = player->getRot().y;
            float yawRad = yawDeg * (kPi / 180.f);
            float dx = -std::sin(yawRad);
            float dz = std::cos(yawRad);
            anchorPos = { origin.x + dx * 3.f, origin.y, origin.z + dz * 3.f };
            anchorYaw = yawDeg;
            hasAnchor = true;
        }
    }

    const Vec3 drawPos = std::get<BoolValue>(useFixedPos) ? Vec3 { 0.f, 70.f, 0.f } : anchorPos;

    Text3D::Options opts;
    opts.scale = std::get<FloatValue>(scale);
    opts.drawBackground = std::get<BoolValue>(drawBackground);
    opts.centered = std::get<BoolValue>(centered);
    opts.shadow = std::get<BoolValue>(shadow);
    opts.renderThrough = std::get<BoolValue>(renderThrough);
    opts.faceCamera = std::get<BoolValue>(faceCamera);
    opts.fixedYawDeg = anchorYaw;
    opts.textColor = toMcColor(std::get<ColorValue>(textColor).getMainColor());
    opts.bgColor = toMcColor(std::get<ColorValue>(bgColor).getMainColor());

    Text3D::draw(screenCtx, font, drawPos, origin, std::vector<std::string_view> { "Leaderboard", "#1 Player - 100" },
                 opts);
}
