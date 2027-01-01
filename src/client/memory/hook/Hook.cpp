#include "pch.h"
#include "Hook.h"
#include "util/Logger.h"
#include "MinHook.h"
#include "vhook/vtable_hook.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <tlhelp32.h>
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

    // MinHook trampoline slots (MEMORY_SLOT_SIZE = 64 on x64); used to detect threads still
    // executing inside a trampoline when ejecting.
    constexpr uintptr_t kTrampolineSlotSize = 64;
    std::mutex gTrampolineMutex;
    std::vector<std::pair<uintptr_t, uintptr_t>> gTrampolineRanges;

    bool addressInRanges(uintptr_t addr, std::vector<std::pair<uintptr_t, uintptr_t>> const& ranges) {
        for (auto const& [begin, end] : ranges) {
            if (addr >= begin && addr < end) return true;
        }
        return false;
    }

    // True when the suspended thread is executing Lume code, or is in game code called from one of
    // our detours (its stack then holds a return address back into Lume code).
    bool threadInsideHookCode(CONTEXT const& ctx, std::vector<std::pair<uintptr_t, uintptr_t>> const& ranges) {
        if (addressInRanges(ctx.Rip, ranges)) return true;

        constexpr size_t kStackScanLimit = 32 * 1024;
        const uintptr_t sp = ctx.Rsp;
        MEMORY_BASIC_INFORMATION mbi {};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(sp), &mbi, sizeof(mbi)) != sizeof(mbi)) return true;

        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const uintptr_t scanEnd = std::min<uintptr_t>(regionEnd, sp + kStackScanLimit);
        uintptr_t cur = sp;
        uint8_t buf[4096];
        while (cur < scanEnd) {
            const size_t chunk = static_cast<size_t>(std::min<uintptr_t>(sizeof(buf), scanEnd - cur));
            SIZE_T got = 0;
            if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(cur), buf, chunk, &got) &&
                got >= sizeof(uintptr_t)) {
                for (size_t off = 0; off + sizeof(uintptr_t) <= got; off += sizeof(uintptr_t)) {
                    uintptr_t value = 0;
                    std::memcpy(&value, buf + off, sizeof(value));
                    if (addressInRanges(value, ranges)) return true;
                }
            }
            cur += chunk;
        }
        return false;
    }
}

bool HookRuntime::waitForHooksDrained(uint32_t timeoutMs) {
    // Executable ranges of the Lume module (only executable sections, so data pointers on stacks
    // cannot cause false positives) plus MinHook trampoline slots.
    std::vector<std::pair<uintptr_t, uintptr_t>> ranges;
    {
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&HookRuntime::logHookCreateStats), &self) ||
            !self) {
            return false;
        }
        auto* base = reinterpret_cast<uint8_t*>(self);
        auto* dos = reinterpret_cast<PIMAGE_DOS_HEADER>(base);
        auto* nt = reinterpret_cast<PIMAGE_NT_HEADERS>(base + dos->e_lfanew);
        const uintptr_t imageBase = reinterpret_cast<uintptr_t>(base);
        auto* sections = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if ((sections[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
                const uintptr_t begin = imageBase + sections[i].VirtualAddress;
                ranges.emplace_back(begin, begin + sections[i].Misc.VirtualSize);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(gTrampolineMutex);
        ranges.insert(ranges.end(), gTrampolineRanges.begin(), gTrampolineRanges.end());
    }

    // Collect all other threads of the process. A thread is cleared from the pending set as soon as
    // it is observed outside Lume code: hooks are already disabled, so it can never re-enter.
    std::vector<DWORD> pending;
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return false;
        THREADENTRY32 te {};
        te.dwSize = sizeof(te);
        const DWORD pid = GetCurrentProcessId();
        const DWORD selfTid = GetCurrentThreadId();
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID == pid && te.th32ThreadID != selfTid) pending.push_back(te.th32ThreadID);
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }

    const uint64_t deadline = steadyMs() + timeoutMs;
    while (!pending.empty()) {
        for (auto it = pending.begin(); it != pending.end();) {
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, *it);
            if (!th) {
                it = pending.erase(it); // thread exited
                continue;
            }

            bool observed = false;
            bool inside = true;
            if (SuspendThread(th) != static_cast<DWORD>(-1)) {
                CONTEXT ctx {};
                ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(th, &ctx)) {
                    observed = true;
                    inside = threadInsideHookCode(ctx, ranges);
                }
                ResumeThread(th);
            }
            CloseHandle(th);

            if (observed && !inside) {
                it = pending.erase(it);
            } else {
                ++it;
            }
        }
        if (pending.empty()) break;
        if (steadyMs() >= deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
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
    if (this->funcPtr) {
        std::lock_guard<std::mutex> lock(gTrampolineMutex);
        const uintptr_t start = reinterpret_cast<uintptr_t>(this->funcPtr);
        gTrampolineRanges.emplace_back(start, start + kTrampolineSlotSize);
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
