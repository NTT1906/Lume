#include "pch.h"
#include "RedstoneStrength.h"
#include "client/Latite.h"
#include "client/event/events/RenderLayerEvent.h"
#include "client/event/events/TickEvent.h"
#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/client/gui/controls/UIControl.h"
#include "mc/common/client/gui/controls/VisualTree.h"
#include "mc/common/client/player/LocalPlayer.h"
#include "mc/common/world/level/BlockSource.h"
#include "mc/common/world/level/block/Block.h"
#include "util/DrawContext.h"
#include "util/WorldToScreen.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace {
    const std::array<std::wstring, 16> kSignalLabels = {
        L"0", L"1", L"2",  L"3",  L"4",  L"5",  L"6",  L"7",
        L"8", L"9", L"10", L"11", L"12", L"13", L"14", L"15",
    };

    d2d::Color signalColor(int signal) {
        if (signal <= 0) return d2d::Color(0.55f, 0.55f, 0.55f, 0.9f);
        float t = static_cast<float>(std::clamp(signal, 1, 15) - 1) / 14.f;
        // Gradient from dark red (1) -> bright red/orange (15)
        return d2d::Color(0.55f + 0.45f * t, 0.1f + 0.55f * t, 0.1f, 1.f);
    }
}

RedstoneStrength::RedstoneStrength()
    : Module("RedstoneStrength", L"Redstone Strength",
             L"Displays signal strength (0-15) on nearby redstone dust.", GAME) {
    addSliderSetting("range", L"Range", L"Scan radius in blocks.", range, IntValue(4), IntValue(24), IntValue(1));
    addSliderSetting("textSize", L"Text Size", L"Font size of the signal number.", textSize, FloatValue(10.f),
                     FloatValue(32.f), FloatValue(1.f));
    addSetting("showZero", L"Show 0", L"Show unpowered redstone dust (0).", showZero);
    addSetting("colorByStrength", L"Color by Strength", L"Tint numbers based on signal strength.", colorByStrength);
    addSetting("textColor", L"Text Color", L"Color used when Color by Strength is off.", textColor);

    listen<TickEvent>(static_cast<EventListenerFunc>(&RedstoneStrength::onTick));
    listen<RenderLayerEvent>(static_cast<EventListenerFunc>(&RedstoneStrength::onRenderLayer));
}

void RedstoneStrength::onDisable() {
    wires.clear();
}

void RedstoneStrength::onTick(Event&) {
    if (++tickCounter < 2) return;
    tickCounter = 0;

    wires.clear();

    auto* client = SDK::ClientInstance::get();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    auto* region = client ? client->getRegion() : nullptr;
    if (!player || !region) return;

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

                SDK::Block* block = region->getBlock(x, y, z);
                if (!block) continue;

                if (cachedWireType && block->getBlockType() != cachedWireType) continue;

                int signal = 0;
                if (!block->getRedstoneSignal(signal)) continue;

                if (!cachedWireType) cachedWireType = block->getBlockType();
                if (!includeZero && signal == 0) continue;

                wires.push_back({ { x, y, z }, std::clamp(signal, 0, 15) });
            }
        }
    }
}

void RedstoneStrength::onRenderLayer(Event& evG) {
    if (wires.empty()) return;

    auto& ev = reinterpret_cast<RenderLayerEvent&>(evG);
    if (!SDK::ClientInstance::get()->getLocalPlayer()) return;
    if (ev.getScreenView()->visualTree->rootControl->name != "hud_screen") return;

    MCDrawUtil dc { ev.getUIRenderContext(), Latite::get().getFont() };
    float size = std::get<FloatValue>(textSize).value;
    bool dynamicColor = std::get<BoolValue>(colorByStrength);
    d2d::Color fixedCol = std::get<ColorValue>(textColor).getMainColor();

    constexpr float kHalfBox = 24.f;
    for (auto const& wire : wires) {
        Vec3 worldPos {
            static_cast<float>(wire.pos.x) + 0.5f,
            static_cast<float>(wire.pos.y) + 0.15f,
            static_cast<float>(wire.pos.z) + 0.5f,
        };

        auto screenPos = WorldToScreen::convert(worldPos);
        if (!screenPos) continue;

        d2d::Rect rect {
            screenPos->x - kHalfBox,
            screenPos->y - kHalfBox,
            screenPos->x + kHalfBox,
            screenPos->y + kHalfBox,
        };

        d2d::Color col = dynamicColor ? signalColor(wire.signal) : fixedCol;
        dc.drawText(rect, kSignalLabels[static_cast<size_t>(wire.signal)], col,
                    Renderer::FontSelection::PrimaryRegular, size, DWRITE_TEXT_ALIGNMENT_CENTER,
                    DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    }

    dc.flush(true, false);
}
