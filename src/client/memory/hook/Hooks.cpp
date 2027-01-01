#include "pch.h"
#include "Hooks.h"

#include "hooks/GeneralHooks.h"
#include "hooks/LevelRendererHooks.h"
#include "hooks/OptionHooks.h"
#include "hooks/DXHooks.h"
#include "hooks/MinecraftGameHooks.h"
#include "hooks/RenderControllerHooks.h"
#include "hooks/ScreenViewHooks.h"
#include "hooks/PacketHooks.h"
#include "hooks/PackChangerHooks.h"
#include "MinHook.h"
#include <vhook/vtable_hook.h>

using namespace std::chrono_literals;

namespace {
    uint64_t steadyMs() noexcept {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }
}

LatiteHooks::LatiteHooks() {
}

LatiteHooks::~LatiteHooks() {
    MH_Uninitialize();
}

void LatiteHooks::enable() {
    const uint64_t t0 = steadyMs();
    MH_EnableHook(MH_ALL_HOOKS);
    Logger::Info("[timing] MH_EnableHook {} ms", steadyMs() - t0);
}

void LatiteHooks::disable() {
    const uint64_t t0 = steadyMs();
    MH_DisableHook(MH_ALL_HOOKS);
    const uint64_t t1 = steadyMs();
    vh::unhook_all();
    Logger::Info("[timing] MH_DisableHook {} ms, vh::unhook_all {} ms", t1 - t0, steadyMs() - t1);
}
