#include "pch.h"
#include "RedstoneStrength.h"
#include "client/event/events/PreRenderLevelEvent.h"
#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/client/player/LocalPlayer.h"
#include "mc/common/client/renderer/MaterialPtr.h"
#include "mc/common/client/renderer/MeshUtils.h"
#include "mc/common/client/renderer/Tessellator.h"
#include "mc/common/client/renderer/game/LevelRenderer.h"
#include "mc/common/world/level/BlockSource.h"
#include "mc/common/world/level/block/Block.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace {
    // 3x5 bitmap font for digits '0'..'9' (5 rows, 3 bits per row, MSB = left).
    constexpr std::array<std::array<uint8_t, 5>, 10> kDigitBitmaps = {{
        { 0b111, 0b101, 0b101, 0b101, 0b111 }, // 0
        { 0b010, 0b110, 0b010, 0b010, 0b111 }, // 1
        { 0b111, 0b001, 0b111, 0b100, 0b111 }, // 2
        { 0b111, 0b001, 0b111, 0b001, 0b111 }, // 3
        { 0b101, 0b101, 0b111, 0b001, 0b001 }, // 4
        { 0b111, 0b100, 0b111, 0b001, 0b111 }, // 5
        { 0b111, 0b100, 0b111, 0b101, 0b111 }, // 6
        { 0b111, 0b001, 0b001, 0b001, 0b001 }, // 7
        { 0b111, 0b101, 0b111, 0b101, 0b111 }, // 8
        { 0b111, 0b101, 0b111, 0b001, 0b111 }, // 9
    }};

    d2d::Color signalColor(int signal) {
        if (signal <= 0) return d2d::Color(0.55f, 0.55f, 0.55f, 0.9f);
        float t = static_cast<float>(std::clamp(signal, 1, 15) - 1) / 14.f;
        return d2d::Color(0.55f + 0.45f * t, 0.1f + 0.55f * t, 0.1f, 1.f);
    }

    Vec3 crossVec3(Vec3 const& a, Vec3 const& b) {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    void emitDoubleSidedQuad(SDK::Tessellator* tess, Vec3 const& p0, Vec3 const& p1, Vec3 const& p2, Vec3 const& p3) {
        tess->vertex(p0.x, p0.y, p0.z);
        tess->vertex(p1.x, p1.y, p1.z);
        tess->vertex(p2.x, p2.y, p2.z);
        tess->vertex(p3.x, p3.y, p3.z);

        tess->vertex(p3.x, p3.y, p3.z);
        tess->vertex(p2.x, p2.y, p2.z);
        tess->vertex(p1.x, p1.y, p1.z);
        tess->vertex(p0.x, p0.y, p0.z);
    }

    void emitDigit(SDK::Tessellator* tess, int digit, Vec3 const& topLeft, Vec3 const& rightStep,
                   Vec3 const& downStep) {
        auto const& rows = kDigitBitmaps[static_cast<size_t>(digit)];
        for (int r = 0; r < 5; ++r) {
            uint8_t rowBits = rows[static_cast<size_t>(r)];
            for (int c = 0; c < 3; ++c) {
                if ((rowBits & (1 << (2 - c))) == 0) continue;

                Vec3 p0 = topLeft + rightStep * static_cast<float>(c) + downStep * static_cast<float>(r);
                Vec3 p1 = p0 + rightStep;
                Vec3 p2 = p1 + downStep;
                Vec3 p3 = p0 + downStep;
                emitDoubleSidedQuad(tess, p0, p1, p2, p3);
            }
        }
    }
}

RedstoneStrength::RedstoneStrength()
    : Module("RedstoneStrength", L"Redstone Strength",
             L"Displays signal strength (0-15) on nearby redstone dust.", GAME) {
    displayMode.addEntry({ mode_billboard, L"Billboard", L"Float upright facing the camera." });
    displayMode.addEntry({ mode_flat, L"Flat", L"Render flat on top of the redstone dust." });
    addEnumSetting("displayMode", L"Display Mode", L"How signal numbers are oriented.", displayMode);

    renderType.addEntry({ render_solid, L"Solid", L"Depth-tested opaque rendering (selection_box)." });
    renderType.addEntry({ render_alphablend, L"Alpha Blend", L"Depth-tested alpha-blended rendering (selection_overlay)." });
    renderType.addEntry({ render_transparent, L"Render Through", L"Render through blocks (ui_fill_color)." });
    addEnumSetting("renderType", L"Render Type", L"Material used to render signal numbers.", renderType);

    addSliderSetting("range", L"Range", L"Scan radius in blocks.", range, IntValue(4), IntValue(24), IntValue(1));
    addSliderSetting("textSize", L"Size", L"Size of the 3D signal number.", textSize, FloatValue(0.15f),
                     FloatValue(0.8f), FloatValue(0.05f));
    addSetting("faceCamera", L"Face Player", L"Rotate numbers toward the camera (off = block-aligned).", faceCamera);
    addSetting("showZero", L"Show 0", L"Show unpowered redstone dust (0).", showZero);
    addSetting("zeroColor", L"Zero Power Color", L"Color used for unpowered redstone dust (0).", zeroColor);
    addSetting("colorByStrength", L"Color by Strength", L"Tint powered numbers (1-15) based on signal strength.",
               colorByStrength);
    addSetting("textColor", L"Text Color", L"Color used for 1-15 when Color by Strength is off.", textColor);

    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&RedstoneStrength::onRender3d));
}

void RedstoneStrength::onDisable() {
    wires.clear();
    lastScan = {};
}

void RedstoneStrength::onRender3d(Event& evG) {
    auto& event = reinterpret_cast<PreRenderLevelEvent&>(evG);
    auto* client = SDK::ClientInstance::get();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    auto* region = client ? client->getRegion() : nullptr;
    auto* screenContext = event.getScreenContext();
    auto* renderer = event.getLevelRenderer();
    if (!player || !region || !screenContext || !renderer || !screenContext->tess) return;

    auto now = std::chrono::steady_clock::now();
    if (now - lastScan >= std::chrono::milliseconds(100)) {
        lastScan = now;
        wires.clear();

        Vec3 const& pos = player->getPos();
        int cx = static_cast<int>(std::floor(pos.x));
        int cy = static_cast<int>(std::floor(pos.y));
        int cz = static_cast<int>(std::floor(pos.z));

        int r = std::clamp(std::get<IntValue>(range).value, 1, 32);
        int yLow = std::max(-64, cy - r);
        int yHigh = std::min(319, cy + r);
        int r2 = r * r;
        bool includeZero = std::get<BoolValue>(showZero);

        for (int x = cx - r; x <= cx + r; ++x) {
            int dx = x - cx;
            for (int z = cz - r; z <= cz + r; ++z) {
                int dz = z - cz;
                if (dx * dx + dz * dz > r2) continue;

                for (int y = yLow; y <= yHigh; ++y) {
                    int dy = y - cy;
                    if (dx * dx + dy * dy + dz * dz > r2) continue;

                    SDK::Block* block = region->getBlock(BlockPos { x, y, z });
                    if (!block) continue;

                    auto* type = block->getBlockType();
                    if (!type) continue;
                    if (cachedWireType && type != cachedWireType) continue;

                    int signal = 0;
                    if (!block->getRedstoneSignal(signal)) continue;

                    if (!cachedWireType) cachedWireType = type;
                    if (!includeZero && signal == 0) continue;

                    wires.push_back({ { x, y, z }, std::clamp(signal, 0, 15) });
                }
            }
        }
    }

    if (wires.empty()) return;

    Vec3 const& origin = renderer->getLevelRendererPlayer()->getOrigin();
    float height = std::get<FloatValue>(textSize).value;
    float pixel = height / 5.f;
    bool flatMode = displayMode.getSelectedKey() == mode_flat;
    bool rotateToCamera = std::get<BoolValue>(faceCamera);
    bool dynamicColor = std::get<BoolValue>(colorByStrength);
    d2d::Color zeroCol = std::get<ColorValue>(zeroColor).getMainColor();
    d2d::Color fixedCol = std::get<ColorValue>(textColor).getMainColor();

    auto* tess = screenContext->tess;
    *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    // Max 2 digits * 15 pixels * 8 vertices = 240 vertices per wire.
    tess->begin(SDK::Primitive::Quad, static_cast<int>(wires.size() * 240));

    for (auto const& wire : wires) {
        float yOffset = flatMode ? 0.03f : 0.35f;
        Vec3 center {
            static_cast<float>(wire.pos.x) + 0.5f - origin.x,
            static_cast<float>(wire.pos.y) + yOffset - origin.y,
            static_cast<float>(wire.pos.z) + 0.5f - origin.z,
        };

        Vec3 right { 1.f, 0.f, 0.f };
        if (rotateToCamera) {
            // forward x up points to the camera's right so digits read left-to-right.
            Vec3 camRight = crossVec3(center, { 0.f, 1.f, 0.f });
            float rightLen = camRight.magnitude();
            if (rightLen > 0.0001f) {
                right = camRight * (1.f / rightLen);
            }
        }

        Vec3 rightStep = right * pixel;
        Vec3 upDir { 0.f, 1.f, 0.f };
        Vec3 downStep { 0.f, -pixel, 0.f };

        if (flatMode) {
            if (rotateToCamera) {
                // Lie flat on XZ plane: top of digit points away from camera, bottom toward camera.
                Vec3 forwardXZ { center.x, 0.f, center.z };
                float fwdLen = forwardXZ.magnitude();
                if (fwdLen <= 0.0001f) {
                    forwardXZ = { 0.f, 0.f, -1.f };
                } else {
                    forwardXZ = forwardXZ * (1.f / fwdLen);
                }
                upDir = forwardXZ;
                downStep = forwardXZ * (-pixel);
            } else {
                // Block/pixel-aligned on XZ plane: +X right, +Z down (north = up).
                upDir = { 0.f, 0.f, -1.f };
                downStep = { 0.f, 0.f, pixel };
            }
        }

        d2d::Color col =
            (wire.signal <= 0) ? zeroCol : (dynamicColor ? signalColor(wire.signal) : fixedCol);
        tess->color(col);

        if (wire.signal >= 10) {
            float totalWidth = 7.f * pixel;
            Vec3 topLeft = center - right * (totalWidth * 0.5f) + upDir * (height * 0.5f);
            emitDigit(tess, wire.signal / 10, topLeft, rightStep, downStep);
            emitDigit(tess, wire.signal % 10, topLeft + rightStep * 4.f, rightStep, downStep);
        } else {
            float totalWidth = 3.f * pixel;
            Vec3 topLeft = center - right * (totalWidth * 0.5f) + upDir * (height * 0.5f);
            emitDigit(tess, wire.signal, topLeft, rightStep, downStep);
        }
    }

    SDK::MaterialPtr* material = SDK::MaterialPtr::getSelectionBoxMaterial();
    switch (renderType.getSelectedKey()) {
    case render_alphablend:
        material = SDK::MaterialPtr::getSelectionOverlayMaterial();
        break;
    case render_transparent:
        material = SDK::MaterialPtr::getUIColor();
        break;
    default:
        break;
    }

    SDK::MeshHelpers::renderMeshImmediately(screenContext, tess, material);
}
