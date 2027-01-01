#pragma once
#include "../../Module.h"

#include <cstdint>
#include <string>

class PackChanger : public Module {
public:
    struct CanComposeGuard {
        uint8_t* flagPtr = nullptr;
        uint8_t savedFlag = 0;
        bool clearFlag = false;

        uint8_t* statePtr = nullptr;
        uint8_t savedState = 0;
        bool setState = false;
    };

    PackChanger();

    void onEnable() override;
    void onDisable() override;

    // 2D overlay painted while the world pass is suppressed during a reload.
    void renderOverlay(Event& ev);

    static bool isActive() noexcept;
    static bool isBarrierFlagActive() noexcept;
    // True while a resource-pack reload is in flight: the world render pass is skipped so the
    // frame does not show half-rebuilt atlases (missing-texture flash).
    static bool isWorldRenderSuppressed() noexcept;
    // Incremented whenever the game finishes reloading resources (_FinalizeLoad). Features that
    // upload textures into game-owned texture groups must re-upload when this changes.
    static uint32_t resourceGeneration() noexcept;

    // Hook callbacks
    static void onGetForBlock(void* blockGraphics) noexcept;
    static void onComposeFullStack() noexcept;
    static void onFinalizeLoad(void* closure) noexcept;
    static bool onIsPreGame(void* client, bool originalResult);
    static void onReloadResourcesScheduler(void* owner) noexcept;

    static CanComposeGuard beginCanComposeFullStack(void* inner) noexcept;
    static void endCanComposeFullStack(CanComposeGuard const& guard) noexcept;

    static void onSetGlobalStack(void* controller, void* stackVector, bool a3, bool a4) noexcept;
    static void onSetGlobalStackOperator(void* self, void* target) noexcept;

    static void onHandleMenuExitBefore(void* controller) noexcept;
    static void onHandleMenuExitAfter() noexcept;

    static void onGeneralSettingsCtorBefore() noexcept;
    static void onGeneralSettingsCtorAfter() noexcept;

    static void onFrameUpdateBefore(void* player) noexcept;
    static void onFrameUpdateAfter(void* player) noexcept;

    static void onGameUpdate(void* game) noexcept;
    static void probeResourcePackManager(void* game);

    // RenderChunkBuilder::build barrier (called from GeneralHooks)
    static void buildBarrierEnter() noexcept;
    static void buildBarrierExit() noexcept;

private:
    static bool inWorld(void* client) noexcept;
    static std::string topScreenName(void* client);
    static bool areTasksReady() noexcept;
    static bool runPreflight(void* owner);
    static bool startScheduler();
    static bool blockGraphicsBarrier(void* owner);
    static bool finalizeRefresh();
    static bool refreshSkybox(void* player) noexcept;
    static bool invalidateRenderChunks(void* levelRenderer) noexcept;
    static bool refreshCloudCubemap(void* player) noexcept;
    static void resetAll() noexcept;
    static void successReset() noexcept;
};
