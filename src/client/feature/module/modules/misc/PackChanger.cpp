#include "pch.h"
#include "PackChanger.h"

#include "client/Latite.h"
#include "client/event/events/RenderOverlayEvent.h"
#include "client/render/asset/Assets.h"
#include "mc/Addresses.h"
#include "util/Logger.h"
#include "util/memory.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace {
    // Temporary stage tracing: every state-machine gate that decides whether a refresh
    // can start is logged, so an in-world repro shows exactly which gate stopped.
    constexpr bool kTrace = true;

    template<typename... Args>
    inline void trace(std::string_view fmt, Args const&... args) {
        if (kTrace) {
            Logger::Info(fmt, args...);
        }
    }

    // State mirroring Flarial's PackChanger globals (verified against MC 26.70).
    std::atomic<bool> gActive { false };

    bool gInSettingsPackContext = false;               // CC6B
    bool gCtorTemp = false;                            // CC6C
    bool gScreenDerivedPreGame = false;                // CC6D
    bool gExitTemp = false;                            // CC6E
    bool gCommitMarker = false;                        // CC6F
    bool gExpectFinalizeLoad = false;                  // CC70
    bool gComposeRefreshActive = false;                // CC71
    std::atomic<bool> gBlockGraphicsBarrier { false }; // CC72
    bool gFinalizationActive = false;                  // CC73
    uint32_t gReplayTimeout = 0;                       // CC74 (kept for state parity)
    std::atomic<bool> gFinalizePending { false };      // CC78
    std::atomic<bool> gCloudRefreshPending { false };  // CC79
    bool gPackListChanged = false;                     // CC7A

    // Set once the vanilla apply chain has been observed reaching
    // GeneralSettingsScreenController::_setGlobalStack, which means the pack selection was pushed
    // into the ResourcePackManager and our own compose fallback must stand down.
    bool gVanillaApplySeen = false;
    // Frames granted to the vanilla apply chain (it is queued as a task) before we fall back to
    // driving ResourcePackManager::_composeFullStack ourselves.
    uint32_t gDirectComposeGrace = 0;
    // If _setGlobalStack ran but no compose ever followed, clear the stale commit after this long.
    uint64_t gCommitDeadlineMs = 0;

    // World render suppression during the reload window (see isWorldRenderSuppressed()).
    std::atomic<bool> gSuppressWorldRender { false };
    std::atomic<uint64_t> gSuppressDeadlineMs { 0 };
    constexpr uint64_t kSuppressFailsafeMs = 15000;
    // Progress shown by the reloading overlay (0..1) plus stage:
    //   0 = preparing, 1 = running the reload tasks, 2 = refreshing the world.
    std::atomic<uint64_t> gOverlayStartMs { 0 };
    std::atomic<float> gOverlayProgress { 0.f };
    std::atomic<int> gOverlayStage { 0 };
    uint64_t steadyNowMs() noexcept {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }
    void armWorldRenderSuppression() noexcept {
        gOverlayStartMs.store(steadyNowMs(), std::memory_order_release);
        gOverlayProgress.store(0.04f, std::memory_order_release);
        gOverlayStage.store(0, std::memory_order_release);
        gSuppressDeadlineMs.store(steadyNowMs() + kSuppressFailsafeMs, std::memory_order_release);
        gSuppressWorldRender.store(true, std::memory_order_release);
    }
    void clearWorldRenderSuppression() noexcept {
        gSuppressWorldRender.store(false, std::memory_order_release);
        gSuppressDeadlineMs.store(0, std::memory_order_release);
        gOverlayProgress.store(0.f, std::memory_order_release);
    }

    // Bumped on every _FinalizeLoad (any resource reload) so uploaded textures can be redone.
    std::atomic<uint32_t> gResourceGeneration { 0 };

    // Finalization must run on the MinecraftGame::update thread: the full post-reload callback
    // below touches game state and dispatches tasks that assume the main game thread.
    std::atomic<uint32_t> gGameThreadId { 0 };

    void* gClientInstance = nullptr;      // CC80
    void* gMinecraftGame = nullptr;       // CC88
    void* gLevelRendererPlayer = nullptr; // CC90

    uint32_t gPollerStage = 0;     // 1813A3244
    void* gPollerOwner = nullptr;  // 1813A3248
    uint32_t gPollerTimeout = 0;   // 1813A3250
    uint64_t gPollerTaskIndex = 0; // 1813A3258

    // Render chunk build barrier.
    alignas(4) volatile LONG gActiveBuilds = 0;
    alignas(1) volatile uint8_t gBuildBarrierActive = 0;
    thread_local int tlsBuildDepth = 0;
    std::mutex gBlockGraphicsBarrierMutex;

    using WaitOnAddressFn = BOOL(WINAPI*)(volatile VOID*, PVOID, SIZE_T, DWORD);
    using WakeByAddressAllFn = VOID(WINAPI*)(PVOID);

    WaitOnAddressFn waitOnAddressFn() {
        static WaitOnAddressFn fn =
            reinterpret_cast<WaitOnAddressFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WaitOnAddress"));
        return fn;
    }

    WakeByAddressAllFn wakeByAddressAllFn() {
        static WakeByAddressAllFn fn =
            reinterpret_cast<WakeByAddressAllFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WakeByAddressAll"));
        return fn;
    }

    void waitOnAddress(volatile void* address, void* compareAddress, size_t size) {
        auto fn = waitOnAddressFn();
        if (fn) {
            fn(address, compareAddress, size, INFINITE);
        } else {
            Sleep(1);
        }
    }

    void wakeByAddressAll(volatile void* address) {
        auto fn = wakeByAddressAllFn();
        if (fn) {
            fn(const_cast<void*>(reinterpret_cast<volatile void const*>(address)));
        }
    }

    constexpr uintptr_t kOffBlockGraphicsCachePtr = 0x120;
    constexpr uintptr_t kOffBlockGraphicsCacheClear = 0x30;

    constexpr uintptr_t kOffSchedulerPackListFlag = 0x538;
    constexpr uintptr_t kOffMinecraftGamePreflightState = 0x6a8;
    constexpr uintptr_t kOffPreflightStateReady = 0x48;
    // The native resume tasks gate themselves on *(state+0x40) == 0 && *(game+0x738) != 0 and
    // return "done" (1) when that gate is not met, so the poller must only start once it holds.
    constexpr uintptr_t kOffPreflightStatePending = 0x40;
    constexpr uintptr_t kOffMinecraftGameResumeContext = 0x738;

    constexpr uintptr_t kOffMinecraftGameResourceLoader = 0x6c8;
    // Verified in 1.26.70 MinecraftGame::update (sub_1411E1110 @ 0x1411e2c46):
    //   rpm = *(MinecraftGame + 0x230)
    //   if (rpm->0x18A == 0) { rpm->0x18A = 1; rpm->0x189 |= packStack non-empty; }
    //   ...
    //   if (rpm->0x189 == 1) ResourcePackManager::_composeFullStack();
    //   rpm->0x138 -> pack stack object, begin/end at +8/+16, element stride 0x50
    constexpr uintptr_t kOffMinecraftGameResourcePackManager = 0x230;
    constexpr uintptr_t kOffResourcePackManagerNeedCompose = 0x189;
    constexpr uintptr_t kOffResourcePackManagerComposeLatch = 0x18A;
    constexpr uintptr_t kOffResourcePackManagerStack = 0x138;
    // ResourcePackManager::_composeFullStack (0x1419E3A80) works on its own stack at
    // *(rpm + 0x58) (begin/end at +8/+16, element stride 0x120) and notifies the listener
    // list at *(rpm + 0xF8). It clears the word at rpm + 0x188 (0x189 included) when done.
    constexpr uintptr_t kOffResourcePackManagerComposeStack = 0x58;
    constexpr uintptr_t kOffResourcePackManagerComposeStride = 0x120;

    // Gates of the vanilla apply chain in 26.70:
    //   _handleMenuExitButton -> sub_146752B30 -> sub_146754880 -> _setGlobalStack
    // sub_146752B30 reads +0xd60, sub_146754880 requires +0xd61 == 1 and *(this + 0xdd0).
    constexpr uintptr_t kOffGeneralSettingsApplyGateD60 = 0xd60;
    constexpr uintptr_t kOffGeneralSettingsApplyGateD61 = 0xd61;
    constexpr uintptr_t kOffGeneralSettingsApplyObject = 0xdd0;
    constexpr uintptr_t kOffClientMinecraftGame = 0x1d0;
    constexpr uintptr_t kOffClientLevelRenderer = 0x1f0;

    constexpr uintptr_t kOffLevelRendererCoordinatorList = 0x30;
    constexpr uintptr_t kOffLevelRendererPlayerCamera = 0x990;
    constexpr uintptr_t kOffPreDimensionCallSite = 0x147;

    constexpr uintptr_t kOffGeneralSettingsPackStack = 0xd48;
    constexpr uintptr_t kOffGeneralSettingsDb0 = 0xdb0;
    constexpr uintptr_t kOffGeneralSettingsFlag1088 = 0x1088;
    constexpr uintptr_t kOffGeneralSettingsFlag1089 = 0x1089;

    // Structure read from SettingsScreenController::_handleMenuExitButton (26.70 = 0x146623D00):
    //   this+8                 -> settings screen context ("outer")
    //   outer+0x1089           -> ctor arg a3 of GeneralSettingsScreenController (== gs+0xD60)
    //   outer+0x108A           -> ctor arg a4 (== gs+0xD61); vanilla only calls the apply when it is 1
    //   outer+0x14E0           -> the GeneralSettingsScreenController instance ("gs")
    //   gs+0xD48               -> pack stack model, its vtable[0x10] returns the ResourcePackManager
    //   gs+0xDD0               -> UI "selected stack" model consumed by sub_142DBE6D0
    constexpr uintptr_t kOffSettingsScreenContext = 0x8;
    constexpr uintptr_t kOffSettingsScreenApplyGate1089 = 0x1089;
    constexpr uintptr_t kOffSettingsScreenApplyGate108A = 0x108A;
    constexpr uintptr_t kOffSettingsScreenGeneralSettings = 0x14e0;

    constexpr uintptr_t kOffCanComposeBaseCorrection = 0xc0;
    constexpr uintptr_t kOffCanComposeFlag = 0x538;
    constexpr uintptr_t kOffCanComposeStatePtr = 0x5e8;

    constexpr uintptr_t kOffLevelRendererPlayerCloudPtr = 0xcd8;
    constexpr uintptr_t kOffLevelRendererPlayerCloudByteD18 = 0xd18;
    constexpr uintptr_t kOffLevelRendererPlayerCloudByteD28 = 0xd28;

    constexpr uintptr_t kPackStackElementStride = 0x50;
    constexpr uintptr_t kGlobalStackVtableSlot = 0x10;
    constexpr uintptr_t kPackObjectForceFlagOffset = 0x189;
    constexpr uintptr_t kPreDimRefreshCallOpcode = 0xE8;

    constexpr size_t kMaxInvalidatedCoordinators = 0x40;

    // refreshCloudCubemap rebuilds a ResourceLocation on the stack and calls an unverified
    // loader slot. Debug RTC caught a stack overwrite there (LumeDebugCrash-2027-01-01_15-24-29.dmp,
    // PackChanger.cpp:992), so it stays off until the layout/signature is verified against 1.26.71.
    // The refresh pipeline itself (compose -> scheduler -> tasks -> chunk invalidation) does not
    // depend on it.
    constexpr bool kEnableCloudCubemapRefresh = false;

    constexpr const char* kGlobalPackTab = "screen_world_controls_and_settings_fullscreen - global_texture_pack_tab";
    constexpr const char* kLevelPackTab = "screen_world_controls_and_settings_fullscreen - level_texture_pack_tab";
    constexpr const char* kStartScreen = "start_screen";
    constexpr const char* kUnknownScreen = "unknown_screen";
    constexpr const char* kDebugScreen = "debug_screen";
    constexpr const char* kToastScreen = "toast_screen";
    constexpr const char* kCrosshairScreen = "hud_crosshair_screen";

    uintptr_t readPtr(uintptr_t address) noexcept {
        return *reinterpret_cast<uintptr_t*>(address);
    }

    bool gDirectComposeTried = false;

    bool readableRange(uintptr_t address, size_t size) noexcept {
        if (address < 0x10000) return false;
        MEMORY_BASIC_INFORMATION mbi {};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        return address + size <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    }

    // Best-effort: find a printable std::string inside a pack entry. MSVC std::string layout is
    // {ptr, size(+0x10), cap(+0x18)} for a string starting at `off`, with the 16-byte SSO buffer
    // living inline at `off`.
    std::string_view elementName(uintptr_t element, size_t span = kOffResourcePackManagerComposeStride) noexcept {
        for (uintptr_t off = 0; off + 0x20 <= span; off += 8) {
            const size_t cap = readPtr(element + off + 0x18);
            const size_t len = readPtr(element + off + 0x10);
            if (len == 0 || len > 200 || cap < len || cap > 0x1000) continue;
            const uintptr_t buf = cap >= 0x10 ? readPtr(element + off) : element + off;
            if (!readableRange(buf, len)) continue;
            bool printable = true;
            for (size_t i = 0; i < len; ++i) {
                const char c = reinterpret_cast<const char*>(buf)[i];
                if (c < 0x20 || c > 0x7E) {
                    printable = false;
                    break;
                }
            }
            if (printable) return std::string_view(reinterpret_cast<const char*>(buf), len);
        }
        return {};
    }

    // The stack ResourcePackManager::_composeFullStack iterates: 288-byte entries, each holding a
    // pack handle at +0xF8/+0x100.
    void dumpComposeStack(void* game, char const* tag) {
        const uintptr_t rpm = readPtr(reinterpret_cast<uintptr_t>(game) + kOffMinecraftGameResourcePackManager);
        if (!rpm) {
            trace("[PackChanger] {} compose stack: no rpm", tag);
            return;
        }
        const uintptr_t stack = readPtr(rpm + kOffResourcePackManagerComposeStack);
        if (!stack) {
            trace("[PackChanger] {} compose stack: no container", tag);
            return;
        }
        const uintptr_t begin = readPtr(stack + 8);
        const uintptr_t end = readPtr(stack + 16);
        if (end <= begin || !readableRange(begin, end - begin)) {
            trace("[PackChanger] {} compose stack: empty ({:#x}..{:#x})", tag, begin, end);
            return;
        }

        const size_t count = (end - begin) / kOffResourcePackManagerComposeStride;
        std::string handles;
        const size_t limit = count < 4 ? count : 4;
        for (size_t i = 0; i < limit; ++i) {
            const uintptr_t element = begin + i * kOffResourcePackManagerComposeStride;
            char buf[64];
            _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%llx:%llx;",
                        static_cast<unsigned long long>(readPtr(element + 0xF8)),
                        static_cast<unsigned long long>(readPtr(element + 0x100)));
            handles += buf;
        }
        trace("[PackChanger] {} compose stack: {} entries, first handles {}", tag, count, handles);
    }

    // Dump the pack identifiers of the stack ResourcePackManager::_composeFullStack iterates.
    void dumpPackStack(void* game, char const* tag) {
        const uintptr_t rpm = readPtr(reinterpret_cast<uintptr_t>(game) + kOffMinecraftGameResourcePackManager);
        if (!rpm) {
            trace("[PackChanger] {} pack stack: no rpm", tag);
            return;
        }
        const uintptr_t stack = readPtr(rpm + kOffResourcePackManagerComposeStack);
        if (!stack) {
            trace("[PackChanger] {} pack stack: no stack object", tag);
            return;
        }
        const uintptr_t begin = readPtr(stack + 8);
        const uintptr_t end = readPtr(stack + 16);
        if (end <= begin || !readableRange(begin, end - begin)) {
            trace("[PackChanger] {} pack stack: empty ({:#x}..{:#x})", tag, begin, end);
            return;
        }

        const size_t count = (end - begin) / kOffResourcePackManagerComposeStride;
        std::string joined;
        const size_t limit = count < 16 ? count : 16;
        for (size_t i = 0; i < limit; ++i) {
            const std::string_view name = elementName(begin + i * kOffResourcePackManagerComposeStride);
            if (name.empty()) {
                joined += "?;";
            } else {
                joined += std::string(name);
                joined += ';';
            }
        }
        trace("[PackChanger] {} pack stack ({}): {}", tag, count, joined);
    }

    // Scan an object for std::vector-like triples whose elements are 0x50-byte pack entries
    // (the type GeneralSettingsScreenController::_setGlobalStack consumes).
    [[maybe_unused]] void dumpCandidateVectors(void* object, char const* tag, size_t span) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(object);
        if (!base || !readableRange(base, span)) {
            trace("[PackChanger] {} scan skipped ({} not readable)", tag, span);
            return;
        }

        int reported = 0;
        for (uintptr_t off = 0; off + 24 <= span && reported < 6; off += 8) {
            const uintptr_t begin = readPtr(base + off);
            const uintptr_t end = readPtr(base + off + 8);
            const uintptr_t cap = readPtr(base + off + 16);
            if (!begin || end <= begin || cap < end) continue;
            const uintptr_t size = end - begin;
            if (size % kPackStackElementStride != 0) continue;
            const size_t count = size / kPackStackElementStride;
            if (count == 0 || count > 200) continue;
            if (!readableRange(begin, size)) continue;

            std::string joined;
            const size_t limit = count < 6 ? count : 6;
            for (size_t i = 0; i < limit; ++i) {
                const std::string_view name = elementName(begin + i * kPackStackElementStride, kPackStackElementStride);
                if (name.empty()) {
                    joined += "?;";
                } else {
                    joined += std::string(name);
                    joined += ';';
                }
            }
            trace("[PackChanger] {} +{:#x}: vector of {} -> {}", tag, off, count, joined);
            ++reported;
        }
        if (reported == 0) trace("[PackChanger] {} no 0x50-stride vector found", tag);
    }

    // isPreGame runs every frame; only log when the observed screen/state signature changes.
    std::string gLastPreGameTrace;
    uint8_t gLastSchedulerFlags = 0xFF;

    void resetPollerState() noexcept {
        gPollerStage = 0;
        gPollerOwner = nullptr;
        gPollerTimeout = 0;
        gPollerTaskIndex = 0;
        gReplayTimeout = 0;
    }
}

PackChanger::PackChanger()
    : Module("PackChanger", LocalizeString::get("client.module.packChanger.name"),
             LocalizeString::get("client.module.packChanger.desc"), GAME | EXPERIENCE) {
    listen<RenderOverlayEvent>(static_cast<EventListenerFunc>(&PackChanger::renderOverlay));
}

void PackChanger::renderOverlay(Event& evG) {
    if (!isWorldRenderSuppressed()) return;

    auto& ev = reinterpret_cast<RenderOverlayEvent&>(evG);
    auto* ctx = ev.getDeviceContext();
    if (!ctx) return;

    const D2D1_SIZE_F size = Latite::getRenderer().getScreenSize();
    const float w = size.width;
    const float h = size.height;
    if (w <= 0.f || h <= 0.f) return;

    const float unit = std::min(w, h);
    const float s = unit / 1080.f;
    const float t = static_cast<float>(steadyNowMs() - gOverlayStartMs.load(std::memory_order_acquire)) / 1000.f;
    const float progress = std::clamp(gOverlayProgress.load(std::memory_order_acquire), 0.f, 1.f);
    const int stage = gOverlayStage.load(std::memory_order_acquire);

    const auto accent = d2d::Color(Latite::get().getAccentColor().getMainColor());

    const float cx = w * 0.5f;
    const float cy = h * 0.42f;
    const float logoSize = unit * (0.135f + 0.004f * std::sin(t * 2.2f));
    const float barW = unit * 0.30f;
    const float barH = std::max(4.f, 5.f * s);
    const float barY = cy + logoSize * 0.5f + unit * 0.105f;

    // Backdrop.
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(ctx->CreateSolidColorBrush(D2D1::ColorF(0.043f, 0.047f, 0.059f, 1.f), &brush))) return;
    ctx->FillRectangle(D2D1::RectF(0.f, 0.f, w, h), brush.Get());
    brush.Reset();

    // Soft accent glow behind the logo.
    {
        const float r = unit * 0.46f;
        D2D1_GRADIENT_STOP stops[3] = {
            { 0.00f, D2D1::ColorF(accent.r, accent.g, accent.b, 0.30f) },
            { 0.55f, D2D1::ColorF(accent.r, accent.g, accent.b, 0.07f) },
            { 1.00f, D2D1::ColorF(accent.r, accent.g, accent.b, 0.00f) },
        };
        ComPtr<ID2D1GradientStopCollection> collection;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 3, &collection))) {
            const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES props =
                D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy), D2D1::Point2F(0.f, 0.f), r, r);
            ComPtr<ID2D1RadialGradientBrush> glow;
            if (SUCCEEDED(ctx->CreateRadialGradientBrush(&props, nullptr, collection.Get(), &glow))) {
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), glow.Get());
            }
        }
    }

    // Spinner: a ring of dots trailing a bright head rotating around the logo.
    {
        ComPtr<ID2D1SolidColorBrush> dot;
        if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f, 1.f), &dot))) {
            constexpr int kDots = 32;
            const float ringR = logoSize * 0.92f;
            const float spinDeg = t * 150.f;
            for (int i = 0; i < kDots; ++i) {
                const float frac = static_cast<float>(i) / static_cast<float>(kDots);
                const float ang = (spinDeg + frac * 360.f) * 0.017453292f;
                const float alpha = std::pow(1.f - frac, 2.2f) * 0.85f;
                const float radius = std::max(1.2f, unit * 0.0022f) * (0.55f + (1.f - frac) * 0.65f);
                const D2D1_POINT_2F p = D2D1::Point2F(cx + std::cos(ang) * ringR, cy + std::sin(ang) * ringR);
                dot->SetColor(D2D1::ColorF(1.f, 1.f, 1.f, alpha));
                ctx->FillEllipse(D2D1::Ellipse(p, radius, radius), dot.Get());
            }
        }
    }

    // Logo.
    if (auto* bmp = Latite::getAssets().logoWhite.getBitmap()) {
        const float half = logoSize * 0.5f;
        const D2D1_RECT_F dst = D2D1::RectF(cx - half, cy - half, cx + half, cy + half);
        ctx->DrawBitmap(bmp, &dst, 1.f);
    }

    // Progress bar.
    {
        const D2D1_RECT_F track = D2D1::RectF(cx - barW * 0.5f, barY, cx + barW * 0.5f, barY + barH);
        ComPtr<ID2D1SolidColorBrush> trackBrush;
        if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f, 0.12f), &trackBrush))) {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(track, barH * 0.5f, barH * 0.5f), trackBrush.Get());
        }

        float fill = progress;
        if (stage == 0) {
            // Indeterminate pulse while waiting for the game to start the reload.
            fill = 0.12f + 0.08f * (0.5f + 0.5f * std::sin(t * 3.f));
        }
        const float fillW = std::clamp(barW * fill, barH, barW);
        const D2D1_RECT_F bar = D2D1::RectF(track.left, track.top, track.left + fillW, track.bottom);
        ComPtr<ID2D1SolidColorBrush> fillBrush;
        if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(accent.r, accent.g, accent.b, 1.f), &fillBrush))) {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(bar, barH * 0.5f, barH * 0.5f), fillBrush.Get());
        }
    }

    // Text formats (created once per screen scale).
    static ComPtr<IDWriteTextFormat> titleFmt;
    static ComPtr<IDWriteTextFormat> subFmt;
    static ComPtr<IDWriteTextFormat> brandFmt;
    static float fmtScale = 0.f;
    if (!titleFmt || fmtScale != s) {
        titleFmt.Reset();
        subFmt.Reset();
        brandFmt.Reset();
        fmtScale = s;
        auto* dwrite = Latite::getRenderer().getDWriteFactory();
        if (dwrite) {
            auto make = [&](ComPtr<IDWriteTextFormat>& f, float fontSize, DWRITE_FONT_WEIGHT weight,
                            DWRITE_TEXT_ALIGNMENT align) {
                if (SUCCEEDED(dwrite->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                       DWRITE_FONT_STRETCH_NORMAL, fontSize, L"en-us", &f))) {
                    f->SetTextAlignment(align);
                    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                }
            };
            make(titleFmt, 30.f * s, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
            make(subFmt, 18.f * s, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
            make(brandFmt, 16.f * s, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
    }

    auto drawLine = [&](IDWriteTextFormat* fmt, const wchar_t* text, D2D1_RECT_F rc, D2D1_COLOR_F col) {
        if (!fmt) return;
        ComPtr<ID2D1SolidColorBrush> textBrush;
        if (SUCCEEDED(ctx->CreateSolidColorBrush(col, &textBrush))) {
            ctx->DrawTextW(text, static_cast<UINT32>(wcslen(text)), fmt, rc, textBrush.Get());
        }
    };

    const float titleY = barY + 34.f * s;
    drawLine(titleFmt.Get(), L"Reloading resources", D2D1::RectF(0.f, titleY, w, titleY + 44.f * s),
             D2D1::ColorF(0.96f, 0.97f, 0.99f, 1.f));

    std::wstring sub;
    switch (stage) {
    case 0:
        sub = L"Preparing resource pack...";
        break;
    case 1:
        sub = L"Rebuilding textures and meshes...";
        break;
    default:
        sub = L"Refreshing the world...";
        break;
    }
    if (stage >= 1) {
        wchar_t pct[16];
        swprintf_s(pct, L"  %d%%", static_cast<int>(progress * 100.f + 0.5f));
        sub += pct;
    }
    drawLine(subFmt.Get(), sub.c_str(), D2D1::RectF(0.f, titleY + 48.f * s, w, titleY + 78.f * s),
             D2D1::ColorF(0.70f, 0.73f, 0.80f, 1.f));

    drawLine(brandFmt.Get(), L"Lume Client",
             D2D1::RectF(w - 260.f * s - 28.f * s, h - 46.f * s, w - 28.f * s, h - 16.f * s),
             D2D1::ColorF(0.45f, 0.48f, 0.55f, 1.f));
}

void PackChanger::onEnable() {
    gActive.store(true, std::memory_order_release);
    trace("[PackChanger] module enabled");
}

void PackChanger::onDisable() {
    gActive.store(false, std::memory_order_release);
    trace("[PackChanger] module disabled pollStage={} ctx={} derived={} commit={} expectFinalize={} pollerOwner={}",
          gPollerStage, gInSettingsPackContext, gScreenDerivedPreGame, gCommitMarker, gExpectFinalizeLoad,
          gPollerOwner != nullptr);
    gLastPreGameTrace.clear();
    gLastSchedulerFlags = 0xFF;

    gInSettingsPackContext = false;
    gCtorTemp = false;
    gScreenDerivedPreGame = false;
    gExitTemp = false;
    gCommitMarker = false;
    gExpectFinalizeLoad = false;
    gComposeRefreshActive = false;
    gFinalizationActive = false;
    gReplayTimeout = 0;
    gPackListChanged = false;
    gVanillaApplySeen = false;
    gDirectComposeGrace = 0;
    gCommitDeadlineMs = 0;

    gBlockGraphicsBarrier.store(false, std::memory_order_release);
    gFinalizePending.store(false, std::memory_order_release);
    gCloudRefreshPending.store(false, std::memory_order_release);
    clearWorldRenderSuppression();
    gMinecraftGame = nullptr;
    gClientInstance = nullptr;
    gLevelRendererPlayer = nullptr;
    resetPollerState();
}

bool PackChanger::isActive() noexcept {
    return gActive.load(std::memory_order_acquire);
}

bool PackChanger::isBarrierFlagActive() noexcept {
    return gBlockGraphicsBarrier.load(std::memory_order_acquire);
}

bool PackChanger::isWorldRenderSuppressed() noexcept {
    if (!gSuppressWorldRender.load(std::memory_order_acquire)) return false;
    const uint64_t deadline = gSuppressDeadlineMs.load(std::memory_order_acquire);
    if (deadline != 0 && steadyNowMs() > deadline) {
        clearWorldRenderSuppression();
        return false;
    }
    return true;
}

uint32_t PackChanger::resourceGeneration() noexcept {
    return gResourceGeneration.load(std::memory_order_acquire);
}

bool PackChanger::inWorld(void* client) noexcept {
    if (!client) return false;
    return memory::callVirtual<void*>(client, 0xD) != nullptr;
}

std::string PackChanger::topScreenName(void* client) {
    if (!client) return kUnknownScreen;

    const uintptr_t getTopScene = Signatures::ClientInstance__getTopScene.result;
    if (!getTopScene) return "unknown_screen";

    using GetTopSceneFn = void*(__fastcall*)(void*);
    void* scene = reinterpret_cast<GetTopSceneFn>(getTopScene)(client);
    if (!scene) return kUnknownScreen;
    if (*reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(scene) + 8) == 0) {
        return kStartScreen;
    }

    std::string name;
    memory::callVirtual<void>(scene, 0x37, &name);
    return name;
}

void PackChanger::onGetForBlock(void* blockGraphics) noexcept {
    if (!blockGraphics || !isActive()) return;
    const uintptr_t cache = readPtr(reinterpret_cast<uintptr_t>(blockGraphics) + kOffBlockGraphicsCachePtr);
    if (cache) {
        *reinterpret_cast<uintptr_t*>(cache + kOffBlockGraphicsCacheClear) = 0;
    }
}

void PackChanger::onComposeFullStack() noexcept {
    if (!isActive()) return;
    if (!gClientInstance || !inWorld(gClientInstance)) {
        trace("[PackChanger] composeFullStack skipped client={} world={}", gClientInstance != nullptr,
              gClientInstance && inWorld(gClientInstance));
        return;
    }

    const bool commit = gCommitMarker;
    gCommitMarker = false;
    gCommitDeadlineMs = 0;
    trace("[PackChanger] composeFullStack commit={} -> {} ", commit, commit ? "arming refresh" : "ignored (no commit)");
    if (!commit) return;

    gExitTemp = false;
    gExpectFinalizeLoad = true;
    gComposeRefreshActive = true;
    gBlockGraphicsBarrier.store(false, std::memory_order_release);
    gFinalizationActive = false;
    gReplayTimeout = 0;
    gFinalizePending.store(false, std::memory_order_release);
    gPackListChanged = false;
    gMinecraftGame = nullptr;
    gCloudRefreshPending.store(false, std::memory_order_release);
}

void PackChanger::onFinalizeLoad(void* closure) noexcept {
    // Bump for every resource reload, even outside the pack-change flow, so features that own
    // uploaded textures (TestCustomFont) know to re-upload them.
    gResourceGeneration.fetch_add(1, std::memory_order_acq_rel);
    if (!isActive()) return;

    if (gExpectFinalizeLoad) {
        gExpectFinalizeLoad = false;
        gFinalizationActive = true;
        if (!gSuppressWorldRender.load(std::memory_order_acquire)) {
            // Backstop in case the reload scheduler hook missed the reload start.
            armWorldRenderSuppression();
        } else {
            gOverlayProgress.store(0.12f, std::memory_order_release);
        }
        if (!gMinecraftGame && closure) {
            // Only trust the closure's +8 owner when the scheduler hook has not already given
            // us the real MinecraftGame*; on 1.26.71 that field yields a stack address.
            void* owner = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(closure) + 8);
            if (owner) gMinecraftGame = owner;
            trace("[PackChanger] finalizeLoad fallback owner from closure={:#x}", reinterpret_cast<uintptr_t>(owner));
        }
        trace("[PackChanger] finalizeLoad (first) owner={:#x} -> starting scheduler",
              reinterpret_cast<uintptr_t>(gMinecraftGame));
    } else if (gFinalizationActive && gPollerStage == 0) {
        // _FinalizeLoad runs many times per reload; retry the preflight gate each time.
        trace("[PackChanger] finalizeLoad retry owner={:#x} -> scheduler", reinterpret_cast<uintptr_t>(gMinecraftGame));
    } else {
        return;
    }

    startScheduler();
}

bool PackChanger::onIsPreGame(void* client, bool originalResult) {
    if (client) gClientInstance = client;
    if (!isActive() || !client) {
        gScreenDerivedPreGame = false;
        return originalResult;
    }

    const std::string name = topScreenName(client);

    const bool world = inWorld(client);

    bool matchedPackTab = false;
    if (world) {
        if (name == kGlobalPackTab || name == kLevelPackTab) {
            gInSettingsPackContext = true;
            matchedPackTab = true;
        }
    }

    bool startScreenWhileSettings = false;
    if (gInSettingsPackContext && name == kStartScreen) {
        startScreenWhileSettings = true;
    }

    if (!name.empty()) {
        const bool isException = name == kDebugScreen || name == kToastScreen || name == kCrosshairScreen;
        if (!isException) {
            gScreenDerivedPreGame = gInSettingsPackContext && (matchedPackTab || startScreenWhileSettings);
        }
    }

    const bool result = originalResult || gScreenDerivedPreGame || gExitTemp || startScreenWhileSettings || gCtorTemp;

    if (kTrace) {
        std::string signature = name;
        signature += world ? "|world" : "|noworld";
        signature += matchedPackTab ? "|tab" : "|notab";
        signature += gInSettingsPackContext ? "|ctx" : "|-ctx";
        signature += gScreenDerivedPreGame ? "|derived" : "|-derived";
        signature += gExitTemp ? "|exit" : "|-exit";
        signature += gCtorTemp ? "|ctor" : "|-ctor";
        signature += result ? "|ret=1" : "|ret=0";
        if (signature != gLastPreGameTrace) {
            gLastPreGameTrace = signature;
            Logger::Info("[PackChanger] isPreGame name='{}' world={} matchedTab={} ctx={} derived={} exit={} ctor={} "
                         "original={} -> {}",
                         name.empty() ? "<empty>" : name, world, matchedPackTab, gInSettingsPackContext,
                         gScreenDerivedPreGame, gExitTemp, gCtorTemp, originalResult, result);
        }
    }

    return result;
}

void PackChanger::onReloadResourcesScheduler(void* owner) noexcept {
    if (!owner || !isActive() || !gComposeRefreshActive) return;

    const uint8_t flags = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(owner) + kOffSchedulerPackListFlag);
    if (flags & 1) {
        gMinecraftGame = owner;
        gPackListChanged = true;
        // The game's own resource reload starts here; from now on its atlases are being rebuilt,
        // so hide the world behind the reloading screen until our refresh finalized.
        if (!gSuppressWorldRender.load(std::memory_order_acquire)) {
            armWorldRenderSuppression();
        } else {
            gOverlayProgress.store(0.10f, std::memory_order_release);
        }
    } else if (!gPackListChanged) {
        gMinecraftGame = owner;
    }
    if (flags != gLastSchedulerFlags) {
        gLastSchedulerFlags = flags;
        trace("[PackChanger] reloadResourcesScheduler flags={:#04x} packListChanged={} owner={}", flags,
              gPackListChanged, owner);
    }
}

PackChanger::CanComposeGuard PackChanger::beginCanComposeFullStack(void* inner) noexcept {
    CanComposeGuard guard {};
    if (!inner) return guard;
    trace("[PackChanger] canComposeFullStack called (composeRefreshActive={})", gComposeRefreshActive != false);

    const bool activeRefresh = isActive() && gComposeRefreshActive;

    uint8_t* flagPtr = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(inner) - kOffCanComposeBaseCorrection +
                                                  kOffCanComposeFlag);
    const uint8_t savedFlag = *flagPtr;

    const uintptr_t state = readPtr(reinterpret_cast<uintptr_t>(inner) + kOffCanComposeStatePtr);
    uint8_t* statePtr = state ? reinterpret_cast<uint8_t*>(state + kOffPreflightStateReady) : nullptr;
    const uint8_t savedState = statePtr ? *statePtr : 0;

    const bool shouldClearFlag = activeRefresh && (savedFlag & 1);
    const bool shouldSetState = activeRefresh && (savedState == 0);

    if (activeRefresh) {
        trace("[PackChanger] canComposeFullStack active refresh flag={:#04x} state={} clear={} set={}", savedFlag,
              savedState, shouldClearFlag, shouldSetState);
    }

    if (flagPtr && shouldClearFlag) *flagPtr = savedFlag & 0xFE;
    if (statePtr && shouldSetState) *statePtr = 1;

    guard.flagPtr = flagPtr;
    guard.savedFlag = savedFlag;
    guard.clearFlag = shouldClearFlag;
    guard.statePtr = statePtr;
    guard.savedState = savedState;
    guard.setState = shouldSetState;
    return guard;
}

void PackChanger::endCanComposeFullStack(CanComposeGuard const& guard) noexcept {
    if (guard.statePtr && guard.setState) *guard.statePtr = guard.savedState;
    if (guard.flagPtr && guard.clearFlag) *guard.flagPtr = guard.savedFlag;
}

void PackChanger::onSetGlobalStack(void* controller, void* stackVector, bool a3, bool a4) noexcept {
    trace("[PackChanger] setGlobalStack controller={} commit={} a3={} a4={} stack={}", controller != nullptr,
          gCommitMarker, a3, a4, stackVector != nullptr);
    if (isActive() && gCommitMarker) {
        gVanillaApplySeen = true;
        if (gCommitDeadlineMs == 0) gCommitDeadlineMs = steadyNowMs() + 8000;
    }
    if (!controller || !isActive() || !gCommitMarker || !a3 || !a4 || !stackVector) return;

    const uintptr_t begin = readPtr(reinterpret_cast<uintptr_t>(stackVector));
    const uintptr_t end = readPtr(reinterpret_cast<uintptr_t>(stackVector) + 8);
    constexpr uintptr_t stride = kPackStackElementStride;
    if (!begin || end <= begin || (end - begin) % stride != 0) {
        trace("[PackChanger] setGlobalStack rejected stack range {:#x}..{:#x}", begin, end);
        return;
    }

    const uintptr_t stackObject = readPtr(reinterpret_cast<uintptr_t>(controller) + kOffGeneralSettingsPackStack);
    if (!stackObject || readPtr(stackObject) == 0) {
        trace("[PackChanger] setGlobalStack rejected stackObject={:#x}", stackObject);
        return;
    }

    void* packObject = memory::callVirtual<void*>(reinterpret_cast<void*>(stackObject), kGlobalStackVtableSlot);
    if (packObject) {
        *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(packObject) + kPackObjectForceFlagOffset) = 1;
        trace("[PackChanger] force flag set on pack object {} (rpm+0x189)", packObject);
    }
}

void PackChanger::onSetGlobalStackOperator(void* self, void* target) noexcept {
    trace("[PackChanger] setGlobalStack::operator self={} target={} commit={}", self != nullptr, target != nullptr,
          gCommitMarker);
    if (!self || !target || !isActive() || !gCommitMarker) return;

    const uintptr_t a1 = reinterpret_cast<uintptr_t>(self);
    const uint8_t flag20 = *reinterpret_cast<uint8_t*>(a1 + 0x20);
    const uint8_t flag21 = *reinterpret_cast<uint8_t*>(a1 + 0x21);
    if (!flag20 || !flag21) return;

    const uintptr_t begin = readPtr(a1 + 8);
    const uintptr_t end = readPtr(a1 + 16);
    if (!begin || end <= begin || (end - begin) % kPackStackElementStride != 0) return;

    if (!readPtr(reinterpret_cast<uintptr_t>(target))) return;
    void* object = memory::callVirtual<void*>(target, kGlobalStackVtableSlot);
    if (object) {
        *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(object) + kPackObjectForceFlagOffset) = 1;
        trace("[PackChanger] force flag set via operator() on {} (rpm+0x189)", object);
    }
}

void PackChanger::onHandleMenuExitBefore(void* controller) noexcept {
    if (!isActive()) return;
    if (!gInSettingsPackContext || !gClientInstance || !inWorld(gClientInstance)) {
        trace("[PackChanger] menuExit ignored (no pack context) ctx={} client={} world={}", gInSettingsPackContext,
              gClientInstance != nullptr, gClientInstance && inWorld(gClientInstance));
        return;
    }

    // Never stack a second reload on top of one that is still in flight: the game's own resource
    // reload does not tolerate overlapping requests (and it is slow anyway).
    if (gComposeRefreshActive || gFinalizationActive || gPollerStage != 0 ||
        gFinalizePending.load(std::memory_order_acquire) || gSuppressWorldRender.load(std::memory_order_acquire)) {
        trace("[PackChanger] menuExit ignored: refresh already in flight (compose={} fin={} poll={} pending={} "
              "suppress={})",
              gComposeRefreshActive, gFinalizationActive, gPollerStage,
              gFinalizePending.load(std::memory_order_acquire), gSuppressWorldRender.load(std::memory_order_acquire));
        return;
    }

    gCommitMarker = true;
    gExitTemp = true;
    gDirectComposeTried = false;
    gVanillaApplySeen = false;
    gDirectComposeGrace = 90;
    gCommitDeadlineMs = 0;
    // NOTE: world render suppression is armed in onComposeFullStack (the point where the reload
    // actually starts). Arming it here would hide the world for the ~1 s it takes the queued
    // _setGlobalStack request to run, and that request has to arrive with commit still set.

    // _handleMenuExitButton(this):
    //   outer = *(this + 8)                    // settings screen context
    //   if (*(outer + 0x108A) == 1)            // <- 0 in-world, 1 from the main menu
    //       GeneralSettingsScreenController::_handleMenuExitButton(*(outer + 0x14E0))
    const uintptr_t outer =
        controller ? readPtr(reinterpret_cast<uintptr_t>(controller) + kOffSettingsScreenContext) : 0;
    uintptr_t generalSettings = 0;
    if (outer) {
        generalSettings = readPtr(outer + kOffSettingsScreenGeneralSettings);
        const uint8_t gate1089 = *reinterpret_cast<uint8_t*>(outer + kOffSettingsScreenApplyGate1089);
        const uint8_t gate108A = *reinterpret_cast<uint8_t*>(outer + kOffSettingsScreenApplyGate108A);
        trace("[PackChanger] menuExit outer={:#x} f1089={} f108A={} gs={:#x}", outer, gate1089, gate108A,
              generalSettings);
        // Force the vanilla "commit the pack stack" call. This is the same gate Flarial NOPs
        // (its SettingsScreenOnExit_Patch); poking the byte is equivalent and reversible.
        *reinterpret_cast<uint8_t*>(outer + kOffSettingsScreenApplyGate108A) = 1;
    }

    void* packStack = nullptr;
    void* applyObject = nullptr;
    uint8_t gateD60 = 0;
    uint8_t gateD61 = 0;
    if (generalSettings) {
        const uintptr_t gs = generalSettings;
        packStack = *reinterpret_cast<void**>(gs + kOffGeneralSettingsPackStack);
        applyObject = *reinterpret_cast<void**>(gs + kOffGeneralSettingsApplyObject);
        gateD60 = *reinterpret_cast<uint8_t*>(gs + kOffGeneralSettingsApplyGateD60);
        gateD61 = *reinterpret_cast<uint8_t*>(gs + kOffGeneralSettingsApplyGateD61);
        trace("[PackChanger] menuExit gates: gs+0xd60={} gs+0xd61={} gs+0xdd0={:#x} stackObj={:#x}", gateD60, gateD61,
              reinterpret_cast<uintptr_t>(applyObject), reinterpret_cast<uintptr_t>(packStack));
        // sub_146752B30 takes the (menu-only) fast path when +0xd60 == 1 and otherwise falls back to
        // sub_146754880, which requires +0xd61 == 1 before it calls _setGlobalStack.
        if (gateD61 != 1) {
            *reinterpret_cast<uint8_t*>(gs + kOffGeneralSettingsApplyGateD61) = 1;
            trace("[PackChanger] forced gs+0xd61=1 so the vanilla fallback can reach _setGlobalStack");
        }
    }

    // Flarial forces the compose byte on the object returned by vtable[0x10] of the settings
    // stack object. Log it so we can compare against MinecraftGame+0x230 (the RPM the update
    // loop actually composes).
    if (packStack && *reinterpret_cast<void**>(packStack)) {
        void* rpmFromSettings = memory::callVirtual<void*>(packStack, kGlobalStackVtableSlot);
        trace("[PackChanger] settings stack vtable[0x10] -> {:#x}", reinterpret_cast<uintptr_t>(rpmFromSettings));
        if (rpmFromSettings) {
            auto* byte =
                reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(rpmFromSettings) + kPackObjectForceFlagOffset);
            trace("[PackChanger] settings stack target needCompose={} latch={}", *byte, *(byte + 1));
        }
    }

    trace("[PackChanger] menuExit done, commit={} (waiting for _setGlobalStack/_composeFullStack)", gCommitMarker);
}

void PackChanger::onHandleMenuExitAfter() noexcept {
    if (!isActive()) return;
    trace("[PackChanger] menuExit done, commit={} (waiting for composeFullStack)", gCommitMarker);
    gExitTemp = false;
    gInSettingsPackContext = false;
    gScreenDerivedPreGame = false;
}

void PackChanger::onGeneralSettingsCtorBefore() noexcept {
    if (!isActive()) return;
    trace("[PackChanger] GeneralSettingsScreenController ctor (forcing pack menu unlocked)");
    gInSettingsPackContext = true;
    gCtorTemp = true;
}

void PackChanger::onGeneralSettingsCtorAfter() noexcept {
    gCtorTemp = false;
}

void PackChanger::onFrameUpdateBefore(void* player) noexcept {
    gLevelRendererPlayer = player;
    if (isActive() && gFinalizePending.load(std::memory_order_acquire)) {
        finalizeRefresh();
    }
}

void PackChanger::onFrameUpdateAfter(void* player) noexcept {
    if (!gCloudRefreshPending.load(std::memory_order_acquire)) return;
    if (!kEnableCloudCubemapRefresh) {
        gCloudRefreshPending.store(false, std::memory_order_release);
        trace("[PackChanger] cloud cubemap refresh disabled (unverified helper)");
        return;
    }
    if (refreshCloudCubemap(player)) {
        gCloudRefreshPending.store(false, std::memory_order_release);
    }
}

bool PackChanger::areTasksReady() noexcept {
    return Signatures::MinecraftGame__onResumeWaitReloadTextures.result &&
           Signatures::MinecraftGame__onResumeReloadTexturesAtlas.result &&
           Signatures::MinecraftGame__onResumeQueueReloadActors.result &&
           Signatures::MinecraftGame__onResumeWaitReloadActors.result &&
           Signatures::MinecraftGame__onResumeWaitReloadTexturesAtlas.result;
}

bool PackChanger::runPreflight(void* owner) {
    const bool tasks = areTasksReady();
    const bool blockGraphics = Signatures::MinecraftGame__ReloadResources__BlockGraphicsTask.result != 0;

    if (owner && tasks && blockGraphics) {
        gPollerOwner = owner;
        gPollerTimeout = 0;
        gPollerTaskIndex = 0;
        gPollerStage = 1;
        gOverlayStage.store(1, std::memory_order_release);
        gOverlayProgress.store(0.16f, std::memory_order_release);
        trace("[PackChanger] preflight ok - poller started (owner={} tasksReady=1 blockGraphics=1)", owner);

        gExitTemp = false;
        gCommitMarker = false;
        gExpectFinalizeLoad = false;
        gFinalizationActive = false;
        gReplayTimeout = 0;
        gPackListChanged = false;
        gFinalizePending.store(false, std::memory_order_release);
        gBlockGraphicsBarrier.store(false, std::memory_order_release);
        return true;
    }

    Logger::Warn("[PackChanger] Resource refresh preflight failed game={} tasks={} blockGraphics={}", owner != nullptr,
                 tasks, blockGraphics);
    return false;
}

bool PackChanger::startScheduler() {
    if (!isActive() || !gFinalizationActive) {
        trace("[PackChanger] scheduler skipped active={} finalizationActive={}", isActive(), gFinalizationActive);
        return false;
    }

    void* owner = gMinecraftGame;
    if (gPackListChanged) {
        if (!owner) {
            trace("[PackChanger] scheduler aborted: pack list changed but MinecraftGame owner unknown");
            return false;
        }
        const uintptr_t state = readPtr(reinterpret_cast<uintptr_t>(owner) + kOffMinecraftGamePreflightState);
        const uint8_t ready = state ? *reinterpret_cast<uint8_t*>(state + kOffPreflightStateReady) : 0xFF;
        const uint64_t pending = state ? readPtr(state + kOffPreflightStatePending) : ~0ULL;
        const uintptr_t resumeCtx = readPtr(reinterpret_cast<uintptr_t>(owner) + kOffMinecraftGameResumeContext);
        const bool gate = state && pending == 0 && resumeCtx != 0;
        if (!gate) {
            static uintptr_t lastWaitState = 0;
            static uint64_t lastPending = 0;
            static uint8_t lastWaitReady = 0xFF;
            if (state != lastWaitState || pending != lastPending || ready != lastWaitReady) {
                lastWaitState = state;
                lastPending = pending;
                lastWaitReady = ready;
                trace("[PackChanger] scheduler waiting: state {:#x} pending={} ready={} ctx={:#x} (owner={})", state,
                      pending, ready, resumeCtx, owner);
            }
            return false;
        }
    }

    if (runPreflight(owner)) return true;

    resetAll();
    return false;
}

bool PackChanger::blockGraphicsBarrier(void* owner) {
    if (!owner) return false;

    const uintptr_t fnAddr = Signatures::MinecraftGame__ReloadResources__BlockGraphicsTask.result;
    if (!fnAddr) return false;
    if (tlsBuildDepth != 0) return false;

    using BlockGraphicsTaskFn = void*(__fastcall*)(void* out, void* ctx);

    std::lock_guard<std::mutex> lock(gBlockGraphicsBarrierMutex);

    gBuildBarrierActive = 1;
    while (gActiveBuilds != 0) {
        LONG current = gActiveBuilds;
        waitOnAddress(&gActiveBuilds, &current, sizeof(current));
    }

    gBlockGraphicsBarrier.store(true, std::memory_order_release);

    struct ReleaseGuard {
        ~ReleaseGuard() {
            gBlockGraphicsBarrier.store(false, std::memory_order_release);
            gBuildBarrierActive = 0;
            wakeByAddressAll(&gBuildBarrierActive);
        }
    } releaseGuard;

    alignas(16) uint64_t out[2] {};
    struct Context {
        uint64_t pad;
        void* owner;
    } ctx { 0, owner };

    reinterpret_cast<BlockGraphicsTaskFn>(fnAddr)(out, &ctx);
    trace("[PackChanger] BlockGraphicsTask done (barrier released)");
    return true;
}

void PackChanger::successReset() noexcept {
    trace("[PackChanger] refresh succeeded - scheduling skybox/chunk/cloud finalization");
    gOverlayStage.store(2, std::memory_order_release);
    gOverlayProgress.store(0.90f, std::memory_order_release);
    resetPollerState();
    gExitTemp = false;
    gCommitMarker = false;
    gExpectFinalizeLoad = false;
    gFinalizationActive = false;
    gPackListChanged = false;
    gMinecraftGame = nullptr;
    gBlockGraphicsBarrier.store(false, std::memory_order_release);
    gFinalizePending.store(true, std::memory_order_release);
    gCloudRefreshPending.store(true, std::memory_order_release);
}

void PackChanger::resetAll() noexcept {
    gDirectComposeTried = false;
    if (gPollerStage != 0 || gExpectFinalizeLoad || gCommitMarker || gComposeRefreshActive) {
        trace("[PackChanger] resetAll stage={} task={} expectFinalize={} commit={} composeActive={} packListChanged={}",
              gPollerStage, gPollerTaskIndex, gExpectFinalizeLoad, gCommitMarker, gComposeRefreshActive,
              gPackListChanged);
    }
    resetPollerState();
    gExitTemp = false;
    gCommitMarker = false;
    gCommitDeadlineMs = 0;
    gExpectFinalizeLoad = false;
    gFinalizationActive = false;
    gPackListChanged = false;
    gMinecraftGame = nullptr;
    gBlockGraphicsBarrier.store(false, std::memory_order_release);
    gFinalizePending.store(false, std::memory_order_release);
    gCloudRefreshPending.store(false, std::memory_order_release);
    gComposeRefreshActive = false;
    clearWorldRenderSuppression();
}

void PackChanger::probeResourcePackManager(void* game) {
    const uintptr_t rpm = readPtr(reinterpret_cast<uintptr_t>(game) + kOffMinecraftGameResourcePackManager);
    uint8_t need = 0;
    uint8_t latch = 0;
    size_t seeded = 0;
    size_t composable = 0;
    if (rpm) {
        need = *reinterpret_cast<uint8_t*>(rpm + kOffResourcePackManagerNeedCompose);
        latch = *reinterpret_cast<uint8_t*>(rpm + kOffResourcePackManagerComposeLatch);
        const uintptr_t stack = readPtr(rpm + kOffResourcePackManagerStack);
        if (stack) {
            const uintptr_t begin = readPtr(stack + 8);
            const uintptr_t end = readPtr(stack + 16);
            if (end > begin) seeded = (end - begin) / kPackStackElementStride;
        }
        const uintptr_t composeStack = readPtr(rpm + kOffResourcePackManagerComposeStack);
        if (composeStack) {
            const uintptr_t begin = readPtr(composeStack + 8);
            const uintptr_t end = readPtr(composeStack + 16);
            if (end > begin) composable = (end - begin) / kOffResourcePackManagerComposeStride;
        }
    }

    static uintptr_t lastRpm = 0;
    static uint8_t lastNeed = 0xFF;
    static uint8_t lastLatch = 0xFF;
    static size_t lastSeeded = static_cast<size_t>(-1);
    static size_t lastComposable = static_cast<size_t>(-1);
    if (rpm != lastRpm || need != lastNeed || latch != lastLatch || seeded != lastSeeded ||
        composable != lastComposable) {
        lastRpm = rpm;
        lastNeed = need;
        lastLatch = latch;
        lastSeeded = seeded;
        lastComposable = composable;
        Logger::Info("[PackChanger] rpm={:#x} needCompose(+0x189)={} latch(+0x18a)={} seeded={} composeStack={}", rpm,
                     need, latch, seeded, composable);
    }
}

void PackChanger::onGameUpdate(void* game) noexcept {
    gGameThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    if (gCommitMarker && gVanillaApplySeen && gCommitDeadlineMs != 0 && steadyNowMs() > gCommitDeadlineMs) {
        trace("[PackChanger] no compose after _setGlobalStack - clearing stale commit");
        gCommitMarker = false;
        gCommitDeadlineMs = 0;
    }
    if (isActive() && game && gCommitMarker && !gDirectComposeTried) {
        // The vanilla apply chain (_handleMenuExitButton -> sub_146752B30 -> sub_146754880 ->
        // _setGlobalStack) is now armed by the gate pokes in onHandleMenuExitBefore, but it runs as
        // a queued task. Give it a grace window first; only if it never shows up do we drive
        // ResourcePackManager::_composeFullStack ourselves (which then composes the old stack).
        if (gVanillaApplySeen) {
            gDirectComposeTried = true;
            trace("[PackChanger] vanilla apply reached _setGlobalStack - skipping direct compose");
        } else if (gDirectComposeGrace > 0) {
            --gDirectComposeGrace;
            if (gDirectComposeGrace == 0) {
                trace("[PackChanger] vanilla apply never reached _setGlobalStack - falling back to direct compose");
            }
            return;
        } else {
            const uintptr_t rpm = readPtr(reinterpret_cast<uintptr_t>(game) + kOffMinecraftGameResourcePackManager);
            const auto composeFn = reinterpret_cast<uintptr_t(__fastcall*)(void*)>(
                Signatures::ResourcePackManager__composeFullStack.result);
            gDirectComposeTried = true;
            if (rpm && composeFn) {
                dumpPackStack(game, "before-compose");
                trace("[PackChanger] invoking _composeFullStack({:#x}) directly", rpm);
                composeFn(reinterpret_cast<void*>(rpm));
                trace("[PackChanger] _composeFullStack returned (needCompose now {})",
                      *reinterpret_cast<uint8_t*>(rpm + kOffResourcePackManagerNeedCompose));
                dumpPackStack(game, "after-compose");
            } else {
                trace("[PackChanger] cannot compose directly: rpm={:#x} fn={}", rpm, composeFn != nullptr);
            }
        }
    }
    if (kTrace && isActive() && game && (gCommitMarker || gComposeRefreshActive)) {
        probeResourcePackManager(game);
    }
    // Finalization also has to run from here: LevelRendererPlayer::frameUpdate stops while the
    // game's modal_progress_screen is up, which used to delay `finalization done` by many seconds
    // (17:24:57 refresh succeeded -> 17:25:11 finalization done).
    if (isActive() && gFinalizePending.load(std::memory_order_acquire)) {
        finalizeRefresh();
    }
    // The preflight gate waits for the game's resource task state to go idle; _FinalizeLoad only
    // fires during the reload burst, so keep polling here until the gate opens.
    if (isActive() && gFinalizationActive && gPollerStage == 0) {
        startScheduler();
    }
    if (gPollerStage == 0) return;

    if (!isActive()) {
        resetAll();
        return;
    }

    if (!game || game != gPollerOwner) {
        Logger::Warn("[PackChanger] Resource refresh lost its MinecraftGame owner");
        resetAll();
        return;
    }

    if (++gPollerTimeout > 3600) {
        Logger::Warn("[PackChanger] Resource refresh timed out at stage {} task {}", gPollerStage, gPollerTaskIndex);
        resetAll();
        return;
    }

    if (gPollerStage != 1) {
        resetAll();
        return;
    }

    constexpr uint64_t kTaskCount = 5;
    const uint64_t taskIndex = gPollerTaskIndex;

    if (taskIndex >= kTaskCount) {
        if (blockGraphicsBarrier(game)) {
            successReset();
        } else {
            Logger::Warn("[PackChanger] BlockGraphics refresh failed");
            resetAll();
        }
        return;
    }

    uintptr_t fnAddr = 0;
    switch (taskIndex) {
    case 0:
        fnAddr = Signatures::MinecraftGame__onResumeWaitReloadTextures.result;
        break;
    case 1:
        fnAddr = Signatures::MinecraftGame__onResumeReloadTexturesAtlas.result;
        break;
    case 2:
        fnAddr = Signatures::MinecraftGame__onResumeQueueReloadActors.result;
        break;
    case 3:
        fnAddr = Signatures::MinecraftGame__onResumeWaitReloadActors.result;
        break;
    case 4:
        fnAddr = Signatures::MinecraftGame__onResumeWaitReloadTexturesAtlas.result;
        break;
    default:
        break;
    }

    if (!fnAddr) {
        Logger::Warn("[PackChanger] Native resource task {} failed", taskIndex);
        resetAll();
        return;
    }

    using NativeTaskFn = uint8_t(__fastcall*)(void* owner);
    const bool done = reinterpret_cast<NativeTaskFn>(fnAddr)(game) != 0;

    // Task 2's descriptor flag is 0, so its completion is polled across updates.
    const bool alwaysAdvance = taskIndex == 1;
    // Polling happens every update (~170/s); only log when a task finishes/advances.
    if (alwaysAdvance || done) {
        trace("[PackChanger] poller task {}/5 done={} advance={}", taskIndex, done, alwaysAdvance || done);
        gPollerTaskIndex = taskIndex + 1;
        gOverlayProgress.store(0.16f + 0.62f * (static_cast<float>(gPollerTaskIndex) / 5.f), std::memory_order_release);
        if (gPollerTaskIndex == kTaskCount) {
            if (blockGraphicsBarrier(game)) {
                successReset();
            } else {
                Logger::Warn("[PackChanger] BlockGraphics refresh failed");
                resetAll();
            }
        }
    }
}

bool PackChanger::refreshSkybox(void* player) noexcept {
    if (!player) return false;

    const uintptr_t camera = readPtr(reinterpret_cast<uintptr_t>(player) + kOffLevelRendererPlayerCamera);
    if (!camera) return false;

    const uintptr_t preDim = Signatures::LevelRendererCamera__preDimensionChanged.result;
    if (!preDim) return false;

    const uintptr_t site = preDim + kOffPreDimensionCallSite;
    if (*reinterpret_cast<uint8_t*>(site) != kPreDimRefreshCallOpcode) return false;

    const int32_t rel = *reinterpret_cast<int32_t*>(site + 1);
    const uintptr_t target = site + 5 + static_cast<intptr_t>(rel);
    if (!target) return false;

    using PreDimensionRefreshFn = void(__fastcall*)(void* player, void* camera);
    reinterpret_cast<PreDimensionRefreshFn>(target)(player, reinterpret_cast<void*>(camera));
    return true;
}

bool PackChanger::invalidateRenderChunks(void* levelRenderer) noexcept {
    if (!levelRenderer) return false;

    const uintptr_t fnAddr = Signatures::RenderChunkCoordinator__setAllDirty.result;
    if (!fnAddr) return true;

    using SetAllDirtyFn = void(__fastcall*)(uintptr_t coordinator, uint8_t a2, uint8_t a3);
    auto setAllDirty = reinterpret_cast<SetAllDirtyFn>(fnAddr);

    auto* head =
        *reinterpret_cast<uintptr_t**>(reinterpret_cast<uintptr_t>(levelRenderer) + kOffLevelRendererCoordinatorList);
    if (!head) return true;

    size_t count = 0;
    for (auto* node = reinterpret_cast<uintptr_t*>(head[0]);
         node && node != head && count < kMaxInvalidatedCoordinators; node = reinterpret_cast<uintptr_t*>(node[0])) {
        const uintptr_t coordinator = node[3];
        if (coordinator) {
            setAllDirty(coordinator, 0, 1);
            ++count;
        }
        const uintptr_t next = node[0];
        if (next == reinterpret_cast<uintptr_t>(node)) break;
    }
    if (count == 0) {
        Logger::Warn("[PackChanger] render chunk invalidation found no coordinators (head={:#x})",
                     reinterpret_cast<uintptr_t>(head));
    } else {
        trace("[PackChanger] invalidated {} render chunk coordinators", count);
    }
    return true;
}

bool PackChanger::finalizeRefresh() {
    if (!isActive() || !gFinalizePending.load(std::memory_order_acquire)) return false;

    void* player = gLevelRendererPlayer;
    if (!player) return false;

    void* client = gClientInstance;
    if (!client) return false;

    void* levelRenderer =
        reinterpret_cast<void*>(readPtr(reinterpret_cast<uintptr_t>(client) + kOffClientLevelRenderer));
    if (!levelRenderer) return false;

    const uint32_t gameThread = gGameThreadId.load(std::memory_order_acquire);
    if (gameThread != 0 && gameThread != GetCurrentThreadId()) return false;

    if (!gFinalizePending.exchange(false, std::memory_order_acq_rel)) return false;

    if (!refreshSkybox(player)) {
        Logger::Warn("[PackChanger][Skybox] Cubemap refresh unavailable");
        resetAll();
        return false;
    }

    // Run the game's own post-resource-reload callback (the lambda MinecraftGame::_update registers
    // when the atlas finishes reloading). Our forced pack-change pipeline bypasses the normal
    // completion state machine, so this never ran on its own. It performs the complete LevelRenderer
    // refresh: refreshBlockGraphics + chunk task/tree flushes + texture refreshes + block/item
    // graphics re-registration + setAllDirty/coordinator refresh. Skipping it left ItemRenderer and
    // per-block graphics caches pointing at stale atlas data.
    const uintptr_t fullRefreshFn = Signatures::MinecraftGame__onResourceReloadFinished.result;
    void* minecraftGame =
        reinterpret_cast<void*>(readPtr(reinterpret_cast<uintptr_t>(client) + kOffClientMinecraftGame));
    if (fullRefreshFn && minecraftGame) {
        // The real lambda captures only `this` (MinecraftGame*) at +8; the lambda body reads
        // nothing else from its closure.
        struct Closure {
            uintptr_t pad = 0;
            void* game = nullptr;
        } closure { 0, minecraftGame };

        using ResourceReloadFinishedFn = void(__fastcall*)(void*, void*);
        const uint64_t t0 = steadyNowMs();
        trace("[PackChanger] invoking full post-reload refresh (game={:#x})",
              reinterpret_cast<uintptr_t>(minecraftGame));
        reinterpret_cast<ResourceReloadFinishedFn>(fullRefreshFn)(&closure, client);
        trace("[PackChanger] full post-reload refresh done in {} ms", steadyNowMs() - t0);
    } else {
        trace("[PackChanger] full reload handler unavailable (fn={} game={:#x}) - using manual refresh",
              fullRefreshFn != 0, reinterpret_cast<uintptr_t>(minecraftGame));
        // Fallback: refresh the per-block texture mappings for the new atlas before re-dirtying chunks.
        if (const uintptr_t refreshFn = Signatures::LevelRenderer__refreshBlockGraphics.result; refreshFn) {
            const uint64_t t0 = steadyNowMs();
            using RefreshBlockGraphicsFn = void(__fastcall*)(void*);
            reinterpret_cast<RefreshBlockGraphicsFn>(refreshFn)(levelRenderer);
            trace("[PackChanger] refreshed block graphics in {} ms", steadyNowMs() - t0);
        } else {
            trace("[PackChanger] refreshBlockGraphics signature unavailable");
        }

        if (!invalidateRenderChunks(levelRenderer)) {
            Logger::Warn("[PackChanger] Render chunk invalidation failed");
            resetAll();
            return false;
        }
    }

    gFinalizePending.store(false, std::memory_order_release);
    gComposeRefreshActive = false;
    clearWorldRenderSuppression();
    trace("[PackChanger] finalization done (skybox + render chunks refreshed)");
    return true;
}

bool PackChanger::refreshCloudCubemap(void* player) noexcept {
    if (!player) return false;

    void* client = gClientInstance;
    if (!client) return false;

    const uintptr_t minecraftGame = readPtr(reinterpret_cast<uintptr_t>(client) + kOffClientMinecraftGame);
    if (!minecraftGame) return false;

    const uintptr_t resourceLoaderRaw = readPtr(minecraftGame + kOffMinecraftGameResourceLoader);
    if (!resourceLoaderRaw) return false;

    const uintptr_t resLocCtor = Signatures::ResourceLocation_ctor.result;
    if (!resLocCtor) return false;

    alignas(8) uint8_t resourceLocation[0x38] {};
    constexpr std::string_view cloudPath = "textures/environment/clouds";
    std::string_view pathView = cloudPath;
    using ResourceLocationCtorFn = void (*)(void*, std::string_view*);
    reinterpret_cast<ResourceLocationCtorFn>(resLocCtor)(resourceLocation, &pathView);

    struct SharedOut {
        void* raw;
        void* control;
    };
    SharedOut out { nullptr, nullptr };

    const uintptr_t resource = resourceLoaderRaw + 0x18;
    auto* vtable = *reinterpret_cast<uintptr_t**>(resource);
    if (vtable) {
        using LoadCloudFn = void(__fastcall*)(void*, SharedOut*, void*, bool, uint64_t, uint64_t, uint64_t);
        auto loadFn = reinterpret_cast<LoadCloudFn>(vtable[1]);
        if (loadFn) {
            loadFn(reinterpret_cast<void*>(resource), &out, resourceLocation, true, 0, 0, 0);
        }
    }

    // ResourceLocation owns a heap std::string for the 27-character path.
    reinterpret_cast<std::string*>(resourceLocation + 8)->~basic_string();

    if (!out.raw) {
        return false;
    }

    const uintptr_t playerAddr = reinterpret_cast<uintptr_t>(player);
    void* oldControl = *reinterpret_cast<void**>(playerAddr + kOffLevelRendererPlayerCloudPtr + 8);

    *reinterpret_cast<void**>(playerAddr + kOffLevelRendererPlayerCloudPtr) = out.raw;
    *reinterpret_cast<void**>(playerAddr + kOffLevelRendererPlayerCloudPtr + 8) = out.control;
    *reinterpret_cast<uint8_t*>(playerAddr + kOffLevelRendererPlayerCloudByteD18) = 0;
    *reinterpret_cast<uint8_t*>(playerAddr + kOffLevelRendererPlayerCloudByteD28) = 0xFF;

    if (oldControl) {
        auto* control = reinterpret_cast<volatile LONG*>(oldControl);
        if (InterlockedDecrement(control + 3) == 0) {
            auto* oldVtable = *reinterpret_cast<uintptr_t**>(oldControl);
            if (oldVtable) {
                auto destroyFn = reinterpret_cast<void(__fastcall*)(void*)>(oldVtable[1]);
                if (destroyFn) destroyFn(oldControl);
            }
        }
    }

    trace("[PackChanger] cloud cubemap refreshed");
    return true;
}

void PackChanger::buildBarrierEnter() noexcept {
    const int oldDepth = tlsBuildDepth;
    tlsBuildDepth = oldDepth + 1;
    if (oldDepth != 0) return;

    for (;;) {
        while (gBuildBarrierActive != 0) {
            uint8_t compare = 1;
            waitOnAddress(&gBuildBarrierActive, &compare, sizeof(compare));
        }

        InterlockedIncrement(&gActiveBuilds);
        if (gBuildBarrierActive == 0) break;

        if (InterlockedDecrement(&gActiveBuilds) == 0) {
            wakeByAddressAll(&gActiveBuilds);
        }
    }
}

void PackChanger::buildBarrierExit() noexcept {
    if (tlsBuildDepth <= 0) return;
    const int oldDepth = tlsBuildDepth--;
    if (oldDepth == 1) {
        if (InterlockedDecrement(&gActiveBuilds) == 0) {
            wakeByAddressAll(&gActiveBuilds);
        }
    }
}
