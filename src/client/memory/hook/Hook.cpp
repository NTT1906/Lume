#include "pch.h"
#include "Hook.h"
#include "util/Logger.h"
#include "MinHook.h"
#include "vhook/vtable_hook.h"

#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {
    uint64_t steadyMs() noexcept {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    std::atomic<uint64_t> gHookCreateTotalMs { 0 };
    std::atomic<uint32_t> gHookCreateMinHookCount { 0 };
    std::atomic<uint32_t> gHookCreateTableCount { 0 };
    std::mutex gHookSlowMutex;
    std::vector<std::pair<uint64_t, std::string>> gSlowHooks;
}

void HookRuntime::logHookCreateStats() {
    Logger::Info("[timing] hook creation: {} ms total ({} minhook, {} table)", gHookCreateTotalMs.load(),
                 gHookCreateMinHookCount.load(), gHookCreateTableCount.load());
    {
        std::lock_guard<std::mutex> lock(gHookSlowMutex);
        if (!gSlowHooks.empty()) {
            std::string slow;
            for (auto const& [ms, name] : gSlowHooks) {
                if (!slow.empty()) slow += ", ";
                slow += name + "(" + std::to_string(ms) + "ms)";
            }
            Logger::Info("[timing] slow hooks: {}", slow);
            gSlowHooks.clear();
        }
    }
    gHookCreateTotalMs.store(0);
    gHookCreateMinHookCount.store(0);
    gHookCreateTableCount.store(0);
}

Hook::Hook(uintptr_t targetAddress, void* detourFunc, std::string const& hookName, bool tableSwap)
    : funcPtr(nullptr)
    , detour(detourFunc)
    ,
#ifdef LATITE_DEBUG
    funcName(hookName)
    ,
#else
    funcName("")
    ,
#endif
    tableSwapHook(tableSwap)
    , target(targetAddress) {

    const uint64_t t0 = steadyMs();
    if (tableSwap) {
        auto res = vh::hook(reinterpret_cast<LPVOID*>(targetAddress), detourFunc, &this->funcPtr);
        if (res != 0) {
#ifdef LATITE_DEBUG
            Logger::Warn("Creation of hook {} failed with status {}", this->funcName, vh::status_to_string(res));
#endif
        }
        gHookCreateTableCount.fetch_add(1, std::memory_order_relaxed);
        const uint64_t dt = steadyMs() - t0;
        gHookCreateTotalMs.fetch_add(dt, std::memory_order_relaxed);
        if (dt >= 3) {
            std::lock_guard<std::mutex> lock(gHookSlowMutex);
            gSlowHooks.emplace_back(dt, hookName + " [table]");
        }
        return;
    }

    MH_STATUS res = MH_CreateHook(reinterpret_cast<LPVOID>(targetAddress), detourFunc, &this->funcPtr);
    if (res != MH_OK) {
#ifdef LATITE_DEBUG
        Logger::Warn("Creation of hook {} failed with status {}", this->funcName, MH_StatusToString(res));
#endif
    }
    gHookCreateMinHookCount.fetch_add(1, std::memory_order_relaxed);
    const uint64_t dt = steadyMs() - t0;
    gHookCreateTotalMs.fetch_add(dt, std::memory_order_relaxed);
    if (dt >= 3) {
        std::lock_guard<std::mutex> lock(gHookSlowMutex);
        gSlowHooks.emplace_back(dt, hookName);
    }
}

HookGroup::HookGroup(std::string const& groupName)
#ifdef LATITE_DEBUG
    : groupName(groupName)
#else
    // hopefully the name gets optimized away
    : groupName("")
#endif
{
}

std::shared_ptr<Hook> HookGroup::addHook(uintptr_t ptr, func_ptr_t detour, const char* name) {
#ifdef LATITE_DEBUG
    auto newHook = std::make_shared<Hook>(ptr, detour, name);
#else
    auto newHook = std::make_shared<Hook>(ptr, detour, "");
#endif
    hooks.emplace_back(newHook);
    return newHook;
}

std::shared_ptr<Hook> HookGroup::addTableSwapHook(uintptr_t ptr, func_ptr_t detour, const char* name) {
#ifdef LATITE_DEBUG
    auto newHook = std::make_shared<Hook>(ptr, detour, name, true);
#else
    auto newHook = std::make_shared<Hook>(ptr, detour, "", true);

#endif
    hooks.emplace_back(newHook);
    return newHook;
}
