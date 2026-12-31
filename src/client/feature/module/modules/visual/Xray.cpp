#include "pch.h"
#include "Xray.h"
#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/world/level/BlockSource.h"
#include "mc/common/world/level/block/Block.h"
#include "mc/common/client/renderer/MaterialPtr.h"
#include "mc/common/client/renderer/MeshUtils.h"
#include "mc/common/client/renderer/Tessellator.h"
#include "client/event/events/GammaEvent.h"
#include "client/memory/hook/hooks/OptionHooks.h"

namespace {
    constexpr int MAX_BLOCKS_PER_FRAME = 50'000;
    constexpr int minWorldY = -64;
    constexpr int maxWorldY = 320;

    // HashedString is { int64_t hash; std::string string; ... }. We read the
    // std::string by reference (no copy/alloc) to avoid allocating a string for
    // every scanned block. Only the short name is used, e.g. deepslate_diamond_ore.
    std::string const& legacyShortName(SDK::BlockLegacy* legacy) {
        return *reinterpret_cast<std::string const*>(reinterpret_cast<uintptr_t const*>(&legacy->name) + 1);
    }

    void addFace(SDK::Tessellator* tess, Vec3 const& origin, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
        a = a - origin;
        b = b - origin;
        c = c - origin;
        d = d - origin;

        // Submit both sides so the face remains visible from inside and outside
        // even if the active material enables back-face culling.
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

Xray::Xray()
    : Module("Xray", LocalizeString::get("client.module.xray.name"),
             LocalizeString::get("client.module.xray.desc"), GAME) {
    addSliderSetting("radius", L"Radius", L"Distance around the player to scan for target blocks.", radius,
                     IntValue(8), IntValue(64), IntValue(8));
    addSetting("ores", L"Ores", L"Show ore blocks and ancient debris.", ores);
    addSetting("chests", L"Chests", L"Show chests through the world.", chests);
    listen<RenderLevelEvent>(static_cast<EventListenerFunc>(&Xray::onRenderLevel));
    listen<GammaEvent>(static_cast<EventListenerFunc>(&Xray::onGamma));
}

void Xray::applySmoothLighting() {
    bool* option = OptionHooks::getSmoothLighting();
    if (!option) return;

    if (option != smoothLighting) {
        if (smoothLightingOverridden && smoothLighting) *smoothLighting = previousSmoothLighting;
        smoothLighting = option;
        previousSmoothLighting = *smoothLighting;
        smoothLightingOverridden = true;
    }
    *smoothLighting = false;
}

void Xray::onEnable() {
    applySmoothLighting();
}

void Xray::onDisable() {
    if (smoothLightingOverridden && smoothLighting) *smoothLighting = previousSmoothLighting;
    smoothLighting = nullptr;
    smoothLightingOverridden = false;
    scanning = false;
    found.clear();
    pending.clear();
}

void Xray::onGamma(Event& genericEvent) {
    reinterpret_cast<GammaEvent&>(genericEvent).getGamma() = 25.f;
}

void Xray::startScan(BlockPos const& center, int r) {
    scanCenter = center;
    scanRadius = r;
    scanOres = std::get<BoolValue>(ores);
    scanChests = std::get<BoolValue>(chests);
    pending.clear();
    scanX = center.x - r;
    scanY = std::max(center.y - r, minWorldY);
    scanZ = center.z - r;
    scanning = true;
}

int Xray::classifyBlock(SDK::Block* block) {
    auto* legacy = block->legacyBlock;
    if (!legacy) return 0;

    std::string const& name = legacyShortName(legacy);
    if (name.empty()) return 0;

    if (scanChests && name.find("chest") != std::string::npos) return 2;
    if (scanOres &&
        (name.size() > 4 && name.compare(name.size() - 4, 4, "_ore") == 0 || name == "ancient_debris")) {
        return 1;
    }
    return 0;
}

void Xray::stepScan(SDK::BlockSource* region) {
    int r = scanRadius;
    int x0 = scanCenter.x - r;
    int z0 = scanCenter.z - r;
    int x1 = scanCenter.x + r;
    int z1 = scanCenter.z + r;
    int yLow = std::max(scanCenter.y - r, minWorldY);
    int yHigh = std::min(scanCenter.y + r, maxWorldY);

    if (yLow > yHigh) {
        scanning = false;
        return;
    }

    int cx = scanCenter.x;
    int cy = scanCenter.y;
    int cz = scanCenter.z;
    long long r2 = static_cast<long long>(r) * r;
    int processed = 0;

    for (; scanX <= x1; ++scanX) {
        for (; scanY <= yHigh; ++scanY) {
            for (; scanZ <= z1; ++scanZ) {
                long long dx = scanX - cx;
                long long dy = scanY - cy;
                long long dz = scanZ - cz;
                if (dx * dx + dy * dy + dz * dz <= r2) {
                    SDK::Block* block = region->getBlock(BlockPos { scanX, scanY, scanZ });
                    if (block) {
                        int kind = classifyBlock(block);
                        if (kind) pending.push_back({ { scanX, scanY, scanZ }, kind == 2 });
                    }
                }
                if (++processed >= MAX_BLOCKS_PER_FRAME) return;
            }
            scanZ = z0;
        }
        scanY = yLow;
    }
    scanning = false;
}

void Xray::renderFound(RenderLevelEvent& event) {
    if (found.empty()) return;

    auto* screenContext = event.getScreenContext();
    auto* renderer = event.getLevelRenderer();
    if (!screenContext || !renderer || !screenContext->tess) return;

    auto* tess = screenContext->tess;
    Vec3 const origin = renderer->getLevelRendererPlayer()->getOrigin();

    tess->begin(SDK::Primitive::Quad, static_cast<int>(found.size() * 48));

    for (auto const& f : found) {
        float x = static_cast<float>(f.pos.x);
        float y = static_cast<float>(f.pos.y);
        float z = static_cast<float>(f.pos.z);

        d2d::Color color = f.chest ? d2d::Color(0.85f, 0.45f, 0.2f, 0.55f) : d2d::Color(1.f, 0.95f, 0.25f, 0.5f);
        tess->color(color);

        float x1 = x + 1.f;
        float y1 = y + 1.f;
        float z1 = z + 1.f;

        addFace(tess, origin, { x, y, z }, { x1, y, z }, { x1, y, z1 }, { x, y, z1 });   // bottom
        addFace(tess, origin, { x, y1, z }, { x1, y1, z }, { x1, y1, z1 }, { x, y1, z1 }); // top
        addFace(tess, origin, { x, y, z }, { x1, y, z }, { x1, y1, z }, { x, y1, z });     // front
        addFace(tess, origin, { x, y, z1 }, { x1, y, z1 }, { x1, y1, z1 }, { x, y1, z1 }); // back
        addFace(tess, origin, { x, y, z }, { x, y, z1 }, { x, y1, z1 }, { x, y1, z });     // left
        addFace(tess, origin, { x1, y, z }, { x1, y, z1 }, { x1, y1, z1 }, { x1, y1, z }); // right
    }

    *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    SDK::MeshHelpers::renderMeshImmediately(screenContext, tess, SDK::MaterialPtr::getSelectionOverlayMaterial());
}

void Xray::onRenderLevel(Event& genericEvent) {
    applySmoothLighting();

    auto& event = reinterpret_cast<RenderLevelEvent&>(genericEvent);
    auto* client = SDK::ClientInstance::get();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    if (!player) return;

    auto* region = client->getRegion();
    if (!region) return;

    Vec3 const pos = player->getPos();
    BlockPos center(static_cast<int>(std::floor(pos.x)), static_cast<int>(std::floor(pos.y)),
                    static_cast<int>(std::floor(pos.z)));
    int r = std::clamp(std::get<IntValue>(this->radius).value, 1, 64);
    bool wantOres = std::get<BoolValue>(ores);
    bool wantChests = std::get<BoolValue>(chests);

    bool moved = center.x != scanCenter.x || center.y != scanCenter.y || center.z != scanCenter.z;
    if (moved || r != scanRadius || wantOres != scanOres || wantChests != scanChests) {
        startScan(center, r);
    }

    if (scanning) {
        stepScan(region);
        if (!scanning) found = std::move(pending);
    }

    renderFound(event);
}
