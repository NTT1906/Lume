#include "pch.h"
#include "Hitboxes.h"
#include <util/DrawUtil3D.h>

Hitboxes::Hitboxes()
    : Module("Hitboxes", LocalizeString::get("client.module.hitboxes.name"),
             LocalizeString::get("client.module.hitboxes.desc"), CHEAT) {
    addSetting("transparent", LocalizeString::get("client.module.hitboxes.transparent.name"),
               LocalizeString::get("client.module.hitboxes.transparent.desc"), transparent);
    addSetting("boxColor", LocalizeString::get("client.module.hitboxes.boxColor.name"),
               LocalizeString::get("client.module.hitboxes.boxColor.desc"), boxColor);
    addSetting("showEyeLine", LocalizeString::get("client.module.hitboxes.showEyeLine.name"),
               LocalizeString::get("client.module.hitboxes.showEyeLine.desc"), this->showEyeLine);
    addSetting("eyeLine", LocalizeString::get("client.module.hitboxes.eyeLine.name"),
               LocalizeString::get("client.module.hitboxes.eyeLine.desc"), this->eyeColor, "showEyeLine"_istrue);
    addSetting("showLookingAt", LocalizeString::get("client.module.hitboxes.showLookingAt.name"),
               LocalizeString::get("client.module.hitboxes.showLookingAt.desc"), this->showLine);
    addSetting("lookingAt", LocalizeString::get("client.module.hitboxes.lookingAt.name"),
               LocalizeString::get("client.module.hitboxes.lookingAt.desc"), this->lineColor, "showLookingAt"_istrue);
    addSetting("items", LocalizeString::get("client.module.hitboxes.items.name"),
               LocalizeString::get("client.module.hitboxes.items.desc"), items);

    Eventing::get().listen<RenderLevelEvent, &Hitboxes::onRenderLevel>(this);
}

namespace {
    void appendQuadLines(std::vector<MCDrawUtil3D::Line>& out, Vec3 const& a, Vec3 const& b, Vec3 const& c,
                         Vec3 const& d, d2d::Color const& col) {
        out.push_back({ a, b, col });
        out.push_back({ b, c, col });
        out.push_back({ c, d, col });
        out.push_back({ d, a, col });
    }

    void appendBoxLines(std::vector<MCDrawUtil3D::Line>& out, AABB const& box, d2d::Color const& col) {
        Vec3 const& lo = box.lower;
        Vec3 const& hi = box.higher;

        // Bottom face
        appendQuadLines(out, { lo.x, lo.y, lo.z }, { hi.x, lo.y, lo.z }, { hi.x, lo.y, hi.z }, { lo.x, lo.y, hi.z },
                        col);
        // Top face
        appendQuadLines(out, { lo.x, hi.y, lo.z }, { hi.x, hi.y, lo.z }, { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z },
                        col);
        // Vertical edges
        out.push_back({ { lo.x, lo.y, lo.z }, { lo.x, hi.y, lo.z }, col });
        out.push_back({ { hi.x, lo.y, lo.z }, { hi.x, hi.y, lo.z }, col });
        out.push_back({ { hi.x, lo.y, hi.z }, { hi.x, hi.y, hi.z }, col });
        out.push_back({ { lo.x, lo.y, hi.z }, { lo.x, hi.y, hi.z }, col });
    }
}

void Hitboxes::onRenderLevel(RenderLevelEvent& event) {
    auto* client = SDK::ClientInstance::get();
    auto* level = client->minecraft->getLevel();
    if (!level) return;

    auto* lp = client->getLocalPlayer();
    auto* connectionInfo = SDK::RemoteConnectorComposite::getConnectionInfo();
    bool hasServerIp = connectionInfo && !connectionInfo->hostIpAddress.empty();
    float alpha = client->minecraft->timer->alpha;

    bool showItems = std::get<BoolValue>(items);
    bool doShowLine = std::get<BoolValue>(showLine);
    bool doShowEyeLine = std::get<BoolValue>(showEyeLine);
    auto boxCol = std::get<ColorValue>(boxColor).getMainColor();
    auto lineCol = std::get<ColorValue>(lineColor).getMainColor();
    auto eyeCol = std::get<ColorValue>(eyeColor).getMainColor();

    lines.clear();

    for (const auto entt : level->getRuntimeActorList()) {
        if (entt->isInvisible()) continue;
        if (entt == lp) continue;
        if (!showItems && entt->getEntityTypeID() == 64) continue;

        Vec3 const& posOld = entt->getPosOld();
        Vec3 const& pos = entt->getPos();
        Vec3 newPos = {
            std::lerp(posOld.x, pos.x, alpha),
            std::lerp(posOld.y, pos.y, alpha),
            std::lerp(posOld.z, pos.z, alpha),
        };

        AABB bb = entt->getBoundingBox();
        float eyeOffset = pos.y - bb.lower.y;
        Vec3 rebasePos = newPos - Vec3 { 0.f, eyeOffset, 0.f } + Vec3 { 0.f, (bb.higher.y - bb.lower.y) * 0.5f, 0.f };
        bb.rebase(rebasePos);

        appendBoxLines(lines, bb, boxCol);

        float eyePos = newPos.y;
        float eyeLine = eyePos;
        bool customEyeLine = LatiteMath::aequals(bb.lower.y, eyePos);
        if (customEyeLine) {
            eyeLine = bb.lower.y + (bb.higher.y - bb.lower.y) * 0.85f;
        }

        if (doShowEyeLine) {
            appendQuadLines(lines, { bb.lower.x, eyeLine, bb.lower.z }, { bb.higher.x, eyeLine, bb.lower.z },
                            { bb.higher.x, eyeLine, bb.higher.z }, { bb.lower.x, eyeLine, bb.higher.z }, eyeCol);
        }

        if (doShowLine && (!entt->isPlayer() || !hasServerIp || entt == lp)) {
            float calcYaw = (entt->getRot().y + 90.f) * (pi_f / 180.f);
            float calcPitch = entt->getRot().x * -(pi_f / 180.f);

            Vec3 offset {
                cos(calcYaw) * cos(calcPitch),
                sin(calcPitch),
                sin(calcYaw) * cos(calcPitch),
            };

            Vec3 begin = newPos;
            begin.y = customEyeLine ? eyeLine : eyePos;
            lines.push_back({ begin, begin + offset, lineCol });
        }
    }

    if (!lines.empty()) {
        auto material = std::get<BoolValue>(transparent) ? SDK::MaterialPtr::getSelectionOverlayMaterial()
                                                         : SDK::MaterialPtr::getSelectionBoxMaterial();
        auto dc = MCDrawUtil3D(client->levelRenderer, SDK::ScreenContext::instance3d, material);
        dc.drawLines(lines);
        dc.flush();
    }
}
