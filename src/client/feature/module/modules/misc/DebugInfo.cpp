#include "pch.h"
#include "DebugInfo.h"

#include "client/Latite.h"
#include "client/render/Renderer.h"
#include "client/event/events/DrawHUDModulesEvent.h"
#include "client/event/events/GetTimeEvent.h"
#include "client/event/events/RenderLayerEvent.h"

#include "mc/common/client/player/LocalPlayer.h"
#include "mc/common/network/GameConnectionInfo.h"
#include "mc/common/network/RemoteConnectorComposite.h"
#include "mc/common/world/level/BlockSource.h"
#include "mc/common/world/level/HitResult.h"
#include "mc/common/world/level/block/Block.h"
#include "mc/common/client/gui/ScreenView.h"
#include "mc/common/client/gui/controls/UIControl.h"
#include "mc/common/client/gui/controls/VisualTree.h"
#include <util/DrawContext.h>

DebugInfo::DebugInfo()
    : Module("DebugInfo", LocalizeString::get("client.module.debugInfo.name"),
             LocalizeString::get("client.module.debugInfo.desc"), GAME, VK_F3) {
    addSliderSetting("textSize", L"Text Size", L"Size of the debug overlay text.", textSize, FloatValue(12.f),
                     FloatValue(64.f), FloatValue(1.f));
    addSetting("showBackground", L"Background", L"Draw a background behind each line of debug text.", showBackground);
    addSetting("backgroundColor", L"Background Color", L"Color of the debug text background.", backgroundColor);

    listen<RenderLayerEvent>(static_cast<EventListenerFunc>(&DebugInfo::onRenderOverlay));
    listen<DrawHUDModulesEvent>(static_cast<EventListenerFunc>(&DebugInfo::onRenderHUDModules), false, 2);
    listen<GetTimeEvent>(static_cast<EventListenerFunc>(&DebugInfo::onTime));
}

namespace {
    std::string getMinecraftVersion() {
        return std::format("Lume Client {}, Minecraft {}", Latite::get().version, Latite::get().gameVersion);
    }
    std::string getFPS() {
        auto& timings = Latite::get().getTimings();
        return std::format("FPS: {} ({:.2f} ms)", timings.getFPS(), timings.getFrameTime());
    }
    std::string getDimension() {
        return std::format("Dimension: {}", SDK::ClientInstance::get()->getLocalPlayer()->dimension->dimensionName);
    }
    std::string getWorldInfo() {
        auto* client = SDK::ClientInstance::get();
        auto* level = client && client->minecraft ? client->minecraft->getLevel() : nullptr;

        std::string out;
        if (level) {
            out = "World: " + level->getLevelName();
        }

        if (auto* connectionInfo = SDK::RemoteConnectorComposite::getConnectionInfo();
            connectionInfo && (!connectionInfo->hostIpAddress.empty() || !connectionInfo->unresolvedUrl.empty())) {
            std::string address =
                !connectionInfo->unresolvedUrl.empty() ? connectionInfo->unresolvedUrl : connectionInfo->hostIpAddress;
            if (connectionInfo->port != 19132) {
                address += std::format(":{}", connectionInfo->port);
            }
            if (!out.empty()) out += '\n';
            out += "Server: " + address;
        }
        return out;
    }
    std::string getCoordinates() {
        auto* localPlayer = SDK::ClientInstance::get()->getLocalPlayer();
        Vec3 position = localPlayer->getPos();
        int blockX = static_cast<int>(std::floor(position.x));
        int blockY = static_cast<int>(std::floor(position.y));
        int blockZ = static_cast<int>(std::floor(position.z));
        int chunkX = static_cast<int>(std::floor(position.x / 16.f));
        int chunkZ = static_cast<int>(std::floor(position.z / 16.f));
        int localX = blockX - chunkX * 16;
        int localZ = blockZ - chunkZ * 16;

        std::string out =
            std::format("XYZ: {:.1f} / {:.1f} / {:.1f}\nBlock: {} {} {}\nChunk: {} {} ({} {})", position.x, position.y,
                        position.z, blockX, blockY, blockZ, chunkX, chunkZ, localX, localZ);
        if (localPlayer->dimension && localPlayer->dimension->dimensionName == "Nether") {
            out += std::format("\nOverworld: {:.1f} / {:.1f} / {:.1f}", position.x * 8.f, position.y, position.z * 8.f);
        }
        return out;
    }
    std::string getVelocity() {
        Vec3 velocity = SDK::ClientInstance::get()->getLocalPlayer()->getVelocity();
        return std::format("Velocity: {:.3f} / {:.3f} / {:.3f}", velocity.x, velocity.y, velocity.z);
    }
    std::string getRotation() {
        Vec2 rotation = SDK::ClientInstance::get()->getLocalPlayer()->getRot();
        float bearing = std::fmod(rotation.y + 180.f, 360.f);
        if (bearing < 0.f) bearing += 360.f;
        static constexpr char const* directions[] = { "North", "North-East", "East", "South-East",
                                                      "South", "South-West", "West", "North-West" };
        int directionIndex = static_cast<int>(std::floor((bearing + 22.5f) / 45.f)) % 8;
        return std::format("Facing: {} ({:.1f} / {:.1f})", directions[directionIndex], rotation.x, rotation.y);
    }
    std::string getPlayerInfo() {
        auto* localPlayer = SDK::ClientInstance::get()->getLocalPlayer();
        std::string out;

        if (auto health = localPlayer->getHealth(); health) {
            out += std::format("Health: {:.1f}", *health);
            if (auto maxHealth = localPlayer->getMaxHealth(); maxHealth) {
                out += std::format(" / {:.1f}", *maxHealth);
            }
        }
        if (auto hunger = localPlayer->getHunger(); hunger) {
            if (!out.empty()) out += '\n';
            out += std::format("Hunger: {:.1f}", *hunger);
        }
        if (auto saturation = localPlayer->getSaturation(); saturation) {
            if (!out.empty()) out += '\n';
            out += std::format("Saturation: {:.1f}", *saturation);
        }
        if (auto* level = SDK::ClientInstance::get()->minecraft->getLevel(); level && level->getPlayerList()) {
            if (!out.empty()) out += '\n';
            out += std::format("Players: {}", level->getPlayerList()->size());
        }
        return out;
    }
    std::string describeBlock(SDK::BlockSource* region, BlockPos blockPos, char const* label) {
        std::string blockId = "unknown";
        if (region) {
            if (auto* block = region->getBlock(blockPos); block && block->getBlockType()) {
                auto namespacedId = block->getBlockType()->namespacedId.getString();
                if (!namespacedId.empty()) blockId = std::move(namespacedId);
            }
        }
        return std::format("Looking at {}: {} @ {} {} {}", label, blockId, blockPos.x, blockPos.y, blockPos.z);
    }
    std::string getLookingAt() {
        auto* client = SDK::ClientInstance::get();
        auto* level = client && client->minecraft ? client->minecraft->getLevel() : nullptr;
        if (!level) return "";

        auto* localPlayer = client->getLocalPlayer();
        auto* region = client->getRegion();
        Vec3 position = localPlayer->getPos();
        std::string out;

        if (auto* hitResult = level->getHitResult(); hitResult && hitResult->hitType == SDK::HitType::BLOCK) {
            out += describeBlock(region, hitResult->hitBlock, "block");
            float distance = (hitResult->hitPos - position).magnitude();
            out += std::format(" ({:.1f}m)\n", distance);
        }
        if (auto* liquidHit = level->getLiquidHitResult(); liquidHit && liquidHit->hitType == SDK::HitType::BLOCK) {
            out += describeBlock(region, liquidHit->liquidBlock, "liquid");
        }
        return out;
    }
    std::string getTimeOfDay(float time, bool hasTime) {
        if (!hasTime) return "";
        float wrappedTime = std::fmod(time, 1.f);
        if (wrappedTime < 0.f) wrappedTime += 1.f;
        int dayTicks = static_cast<int>(wrappedTime * 24000.f);
        int hours = ((dayTicks / 1000) + 6) % 24;
        int minutes = (dayTicks % 1000) * 60 / 1000;
        return std::format("Time: {:02d}:{:02d} ({:.3f})", hours, minutes, time);
    }
    // TODO: tps info, tick speed info, biome info, days ran on server.

    std::string getMemUsage() {
        // Get the total available memory
        MEMORYSTATUSEX memStatus;
        memStatus.dwLength = sizeof(memStatus);
        GlobalMemoryStatusEx(&memStatus);

        // Convert memory usage values to GB
        double usedMemoryGB = static_cast<double>(memStatus.ullTotalPhys - memStatus.ullAvailPhys) /
                              (1024 * 1024 * 1024);                                                // Convert to GB
        double totalMemoryGB = static_cast<double>(memStatus.ullTotalPhys) / (1024 * 1024 * 1024); // Convert to GB

        return std::format("Memory Usage: {:.2f} GB / {:.2f} GB", usedMemoryGB, totalMemoryGB);
    }
    std::string getGpuInfo() {
        return std::format("Display: Unknown (DirectX{})", Latite::getRenderer().isDX11ByDefault() ? "11/10.1" : "12");
    }
    std::string getCpuInfo() {
        std::string cpuInfo = util::GetProcessorInfo();
        SYSTEM_INFO inf;
        GetSystemInfo(&inf);
        cpuInfo = std::to_string(inf.dwNumberOfProcessors) + "x " + cpuInfo;
        return cpuInfo;
    }
    std::string getRenderPerfInfo() {
        static std::vector<float> arpPerf = {};
        static std::vector<float> d2dPerf = {};
        static std::vector<float> d3dPerf = {};

        auto chkVec = [](std::vector<float>& vec, float add) -> float {
            vec.insert(vec.begin(), add);
            if (vec.size() > 100) {
                vec.pop_back();
            }

            float avg = 0.f;
            for (auto& a : vec) {
                avg += a;
            }
            return avg / (float)vec.size();
        };

        float arp = chkVec(arpPerf, Latite::getRenderer().arpPerf / 1000.f);
        float d2d = chkVec(d2dPerf, Latite::getRenderer().d2dPerf / 1000.f);
        float d3d = chkVec(d3dPerf, Latite::getRenderer().d3dPerf / 1000.f);

        return std::format("Render Averages:\nAcquireWrappedResources: {:.3f}ms\nLume Direct2D total: {:.3f}ms\nLume "
                           "Direct3D total: {:.3f}ms",
                           arp, d2d, d3d);
    }

    void appendLine(std::string& out, std::string const& line) {
        if (line.empty()) return;
        if (!out.empty()) out += '\n';
        out += line;
    }

    void drawLineBackgrounds(MCDrawUtil& dc, std::string const& text, float size, float screenWidth,
                             DWRITE_TEXT_ALIGNMENT alignment, d2d::Color const& color) {
        float y = 0.f;
        for (auto line : text | std::views::split('\n')) {
            std::wstring wideLine(line.begin(), line.end());
            if (!wideLine.empty()) {
                float lineWidth =
                    dc.getTextSize(wideLine, Renderer::FontSelection::PrimaryRegular, size, true, false).x;
                float left = alignment == DWRITE_TEXT_ALIGNMENT_TRAILING ? screenWidth - lineWidth : 0.f;
                dc.fillRectangle({ left, y, left + lineWidth, y + size }, color);
            }
            y += size;
        }
    }
}
#undef GETFPS

void DebugInfo::onRenderOverlay(Event& evG) {
    RenderLayerEvent& ev = reinterpret_cast<RenderLayerEvent&>(evG);
    MCDrawUtil dc { ev.getUIRenderContext(), Latite::get().getFont() };

    if (!SDK::ClientInstance::get()->getLocalPlayer()) return;

    if (ev.getScreenView()->visualTree->rootControl->name == "hud_screen") {
        auto [width, height] = SDK::ClientInstance::get()->getGuiData()->screenSize;
        d2d::Rect rect = { 0.f, 0.f, width, height };
        float size = std::get<FloatValue>(textSize).value;

        std::string leftText;
        appendLine(leftText, getMinecraftVersion());
        appendLine(leftText, getFPS());
        appendLine(leftText, getWorldInfo());
        appendLine(leftText, getDimension());
        appendLine(leftText, getTimeOfDay(timeOfDay, hasTimeOfDay));
        appendLine(leftText, getCoordinates());
        appendLine(leftText, getRotation());
        appendLine(leftText, getVelocity());
        appendLine(leftText, getPlayerInfo());
        appendLine(leftText, getLookingAt());

        std::string rightText;
        appendLine(rightText, getMemUsage());
        appendLine(rightText, getGpuInfo());
        appendLine(rightText, getCpuInfo());
        appendLine(rightText, getRenderPerfInfo());

        if (std::get<BoolValue>(showBackground)) {
            d2d::Color background = std::get<ColorValue>(backgroundColor).getMainColor();
            drawLineBackgrounds(dc, leftText, size, width, DWRITE_TEXT_ALIGNMENT_LEADING, background);
            drawLineBackgrounds(dc, rightText, size, width, DWRITE_TEXT_ALIGNMENT_TRAILING, background);
        }

        const std::wstring topLeftDebugInfo = util::StrToWStr(leftText);
        const std::wstring topRightDebugInfo = util::StrToWStr(rightText);

        dc.drawText(rect, topLeftDebugInfo, d2d::Colors::WHITE, Renderer::FontSelection::PrimaryRegular, size,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false);

        dc.drawText(rect, topRightDebugInfo, d2d::Colors::WHITE, Renderer::FontSelection::PrimaryRegular, size,
                    DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false);

        dc.flush(true, false);
    }
}

void DebugInfo::onRenderHUDModules(Event& evGeneric) {
    auto& ev = reinterpret_cast<DrawHUDModulesEvent&>(evGeneric);
    ev.setCancelled(true);
}

void DebugInfo::onTime(Event& evG) {
    auto& ev = reinterpret_cast<GetTimeEvent&>(evG);
    timeOfDay = ev.getTime();
    hasTimeOfDay = true;
}
