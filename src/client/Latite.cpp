#include "pch.h"
// LatiteRecode.cpp : Defines the entry point for the application.
//
#include <cstdint>

#include "Latite.h"
#include "BuildTimestamp.h"
#include "localization/LocalizeString.h"

#include "client/screen/TextBox.h"

#include "feature/module/ModuleManager.h"
#include "feature/command/CommandManager.h"
#include "script/PluginManager.h"

#include "config/ConfigManager.h"
#include "misc/ClientMessageQueue.h"
#include "misc/ServerDetection.h"
#include "misc/TempStorage.h"
#include "input/Keyboard.h"
#include "memory/hook/Hooks.h"
#include "event/Eventing.h"
#include "event/events/KeyUpdateEvent.h"
#include "event/events/RendererInitEvent.h"
#include "event/events/RendererCleanupEvent.h"
#include "event/events/FocusLostEvent.h"
#include "event/events/AppSuspendedEvent.h"
#include "event/events/UpdateEvent.h"
#include "event/events/CharEvent.h"
#include "event/events/ClickEvent.h"
#include "event/events/BobMovementEvent.h"
#include "event/events/LeaveGameEvent.h"

#include "mc/Addresses.h"

#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/client/game/MinecraftGame.h"
#include "mc/common/client/game/FontRepository.h"
#include "util/HttpClient.h"

#include <mc/common/client/gui/ScreenView.h>
#include <mc/common/client/gui/controls/VisualTree.h>
#include <mc/common/client/gui/controls/UIControl.h>

#include "event/events/MouseReleaseEvent.h"
#include "mc/common/client/game/GameCore.h"

#include "render/Renderer.h"
#include "screen/ScreenManager.h"
#include "render/asset/Assets.h"
#include "resource/Resource.h"
#include "feature/module/modules/game/Freelook.h"
#include "util/GameAllocator.h"

using namespace std;

namespace {
    alignas(Eventing) char eventing[sizeof(Eventing)] = {};
    alignas(Latite) char latiteBuf[sizeof(Latite)] = {};
    alignas(Renderer) char rendererBuf[sizeof(Renderer)] = {};
    alignas(ModuleManager) char mmgrBuf[sizeof(ModuleManager)] = {};
    alignas(ClientMessageQueue) char messageSinkBuf[sizeof(ClientMessageQueue)] = {};
    alignas(CommandManager) char commandMgrBuf[sizeof(CommandManager)] = {};
    alignas(ConfigManager) char configMgrBuf[sizeof(ConfigManager)] = {};
    alignas(SettingGroup) char mainSettingGroup[sizeof(SettingGroup)] = {};
    alignas(LatiteHooks) char hooks[sizeof(LatiteHooks)] = {};
    alignas(ScreenManager) char scnMgrBuf[sizeof(ScreenManager)] = {};
    alignas(Assets) char assetsBuf[sizeof(Assets)] = {};
    alignas(PluginManager) char scriptMgrBuf[sizeof(PluginManager)] = {};
    alignas(Keyboard) char keyboardBuf[sizeof(Keyboard)] = {};
    alignas(Notifications) char notificaitonsBuf[sizeof(Notifications)] = {};

    bool hasInjected = false;

    uint64_t steadyMs() noexcept {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    struct DllMainCall {
        HINSTANCE hinstDLL;
        DWORD fdwReason;
        LPVOID reserved;
    };

    DWORD WINAPI ejectThread(LPVOID module) {
        // Disable hooks off the render thread first, drain any in-flight hooks, then uninitialize MinHook
        // and call FreeLibraryAndExitThread without blocking the render thread or holding the OS loader lock.
        const uint64_t t0 = steadyMs();
        Latite::getHooks().disable();
        const uint64_t t1 = steadyMs();
        // Hooks are disabled now, so no thread can newly enter Lume code. Wait until every other
        // thread has been observed outside it (a thread may be inside a detour that called original
        // game code most of the frame, so wait per-thread for its next exit, not all at once).
        const bool drained = HookRuntime::waitForHooksDrained(500);
        const uint64_t t2 = steadyMs();
        MH_Uninitialize();
        LatiteTemp::cleanup();
        const uint64_t t3 = steadyMs();
        Logger::Info("[timing] ejectThread: disable={} ms drain={} ms (drained={}) uninit+cleanup={} ms", t1 - t0,
                     t2 - t1, drained, t3 - t2);
        FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
    }

    void centerCursorInGameWindow() {
        auto* gameCore = SDK::GameCore::get();
        if (!gameCore || !gameCore->hwnd) return;

        RECT clientRect {};
        if (!GetClientRect(gameCore->hwnd, &clientRect)) return;

        POINT center {
            (clientRect.left + clientRect.right) / 2,
            (clientRect.top + clientRect.bottom) / 2,
        };
        if (!ClientToScreen(gameCore->hwnd, &center)) return;

        SetCursorPos(center.x, center.y);
    }

}

#define MVSIG(...) \
    ([]() -> std::pair<SigImpl*, SigImpl*> {\
/*if (SDK::internalVers == SDK::VLATEST) */return {&Signatures::__VA_ARGS__, &Signatures::__VA_ARGS__}; }\
/*if (SDK::internalVers == SDK::V1_20_40) { return {&Signatures_1_20_40::__VA_ARGS__, &Signatures::__VA_ARGS__}; }*/ \
/*if (SDK::internalVers == SDK::V1_20_30) { return {&Signatures_1_20_30::__VA_ARGS__, &Signatures::__VA_ARGS__}; }*/ \
/*if (SDK::internalVers == SDK::V1_19_51) { return {&Signatures_1_19_51::__VA_ARGS__, &Signatures::__VA_ARGS__}; }*/ \
/*return {&Signatures_1_18_12::__VA_ARGS__, &Signatures::__VA_ARGS__}; }*/\
)()

#define LATITE_EXPORT extern "C" __declspec(dllexport)

LATITE_EXPORT const char* LatiteGetDllVersion() noexcept {
    return Latite::version.data();
}

LATITE_EXPORT uint32_t LatiteGetSupportedMinecraftVersionCount() noexcept {
    return Latite::supportedMinecraftVersions.size();
}

LATITE_EXPORT const char* LatiteGetSupportedMinecraftVersion(uint32_t index) noexcept {
    if (index >= Latite::supportedMinecraftVersions.size()) {
        return nullptr;
    }

    return Latite::supportedMinecraftVersions[index].data();
}

DWORD __stdcall startThreadImpl(HINSTANCE dll) {
    BEGIN_ERROR_HANDLER
    const uint64_t tStart = steadyMs();
    // Needed for Logger
    new (messageSinkBuf) ClientMessageQueue;
    new (eventing) Eventing();
    new (latiteBuf) Latite;
    new (notificaitonsBuf) Notifications;

    std::filesystem::create_directory(util::GetLatitePath());
    std::filesystem::create_directory(util::GetLatitePath() / "Assets");
    LatiteTemp::cleanup();
    Logger::Setup();
    const uint64_t tLogger = steadyMs();

#ifdef LATITE_CRASH_REPORTING
    DebugExceptionHandler::Install();
#endif

#if defined(LATITE_NIGHTLY)
    Logger::Info("Lume Client [NIGHTLY] {}", Latite::version);
#elif defined(LATITE_DEBUG)
    Logger::Info("Lume Client [DEBUG] {}", Latite::version);
#else
    Logger::Info("Lume Client {}", Latite::version);
#endif

    char path[MAX_PATH] {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);

    DWORD handle;
    DWORD size = GetFileVersionInfoSizeA(path, &handle);

    if (size == 0) {
        Logger::Fatal("Failed to get file version size");
    }

    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoA(path, handle, size, data.data())) {
        Logger::Fatal("Failed to get file version");
    }

    VS_FIXEDFILEINFO* fileInfo = nullptr;
    UINT len = 0;

    if (VerQueryValueA(data.data(), "\\", reinterpret_cast<LPVOID*>(&fileInfo), &len)) {
        const auto major = HIWORD(fileInfo->dwFileVersionMS);
        const auto minor = LOWORD(fileInfo->dwFileVersionMS);
        const auto build = HIWORD(fileInfo->dwFileVersionLS);

        Latite::get().gameVersion = std::format("{}.{}.{}", major, minor, build);
    }

    Logger::Info("Minecraft {}", Latite::get().gameVersion);
    Logger::Info("Using {} memory allocator", GameAllocator::backendName());
    if (util::IsRunningUnderWine()) Logger::Info("Running under Wine");

    Logger::Info("Loading assets");
    Latite::get().dllInst = dll;
    // ... init assets
    Latite::get().initL10n();
    const uint64_t tL10n = steadyMs();

    Logger::Info("Resolving signatures..");

    int sigCount = 0;
    int deadCount = 0;

    if (Latite::supportsMinecraftVersion(Latite::get().gameVersion)) {
        // not needed as it will always just be latest
        // SDK::internalVers = vers;
    } else {
        std::stringstream ss;
        ss << "Lume Client does not support your version: " << Latite::get().gameVersion
           << ". Lume only supports the following versions:\n\n";

        for (const auto key : Latite::supportedMinecraftVersions) {
            ss << key << "\n";
        }

        Logger::Warn(ss.str());
    }

    std::vector<std::pair<SigImpl*, SigImpl*>> sigList = {
        MVSIG(MainWindow__windowProcCallback),
        MVSIG(LevelRenderer_renderLevel),
        MVSIG(Options_getGamma),
        MVSIG(Options_createOption),
        MVSIG(Options_getPerspective),
        MVSIG(Options_setPerspective),
        MVSIG(Options_getHideHand),
        MVSIG(ClientInstance_grabCursor),
        MVSIG(ClientInstance_releaseCursor),
        MVSIG(MultiPlayerLevel__subTick),
        MVSIG(ChatScreenController_sendChatMessage),
        MVSIG(Mouse_processInputQueue),
        MVSIG(MinecraftGame_onDeviceLost),
        MVSIG(RenderController_getOverlayColor),
        MVSIG(ScreenView_setupAndRender),
        MVSIG(MinecraftGame__update),
        MVSIG(AppPlatform_GameCorePC_pickImage),
        MVSIG(GpuInfo),
        MVSIG(ClientInputUpdateSystemInternal_tickUpdateClientInput),
        MVSIG(LocalPlayer_applyTurnDelta),
        MVSIG(ItemStackBase_getHoverName),
        MVSIG(I18n_getI18n),
        MVSIG(ItemStackVtable),
        MVSIG(ItemStackBase_destructor),
        MVSIG(Vtable::Level),
        MVSIG(Tessellator_begin),
        MVSIG(Tessellator_vertex),
        MVSIG(MeshHelpers_renderMeshImmediately),
        MVSIG(BaseActorRenderContext_BaseActorRenderContext),
        MVSIG(ItemRenderer_renderGuiItemNew),
        MVSIG(ActorRenderDispatcher_render),
        MVSIG(MolangVariable__findOrAddVariableIndex),
        MVSIG(MolangVariableMap__getOrAddMolangVariable),
        MVSIG(LevelRendererPlayer_renderOutlineSelection),
        MVSIG(Dimension_getSkyColor),
        MVSIG(Dimension_getTimeOfDay),
        MVSIG(Dimension_tick),
        MVSIG(Misc::thirdPersonNametag),
        MVSIG(ItemStackBase_getDamageValue),
        MVSIG(MinecraftPackets_createPacket),
        MVSIG(Actor_attack),
        MVSIG(Actor_getNameTag),
        MVSIG(Actor_setNameTag),
        MVSIG(GuiMessageVector_emplaceBack),
        MVSIG(_updatePlayer),
        MVSIG(GameArguments__onUri),
        MVSIG(RenderMaterialGroup__common),
        MVSIG(GuiData_displayClientMessage),
        MVSIG(ClientInstanceScreenModel_forwardSoundSubtitle),
        MVSIG(BaseActorRenderer_renderText),
        MVSIG(AppPlatformGDK_releaseMouse),
        MVSIG(TextureGroup_uploadTexture),
        MVSIG(ResourceLocation_ctor),
        MVSIG(Block_tryGetComponent),
        MVSIG(RenderChunkBuilder_build),
        MVSIG(RenderChunkCoordinator__setAllDirty),
        MVSIG(BlockGraphics_getForBlock),
        MVSIG(LevelRenderer__refreshBlockGraphics),
        MVSIG(MinecraftGame__onResourceReloadFinished),
        MVSIG(ResourcePackManager__composeFullStack),
        MVSIG(MinecraftGame__finishReloadingResources__FinalizeLoad),
        MVSIG(GeneralSettingsScreenController__GeneralSettingsScreenController),
        MVSIG(ClientInstance_isPreGame),
        MVSIG(LevelRendererPlayer__frameUpdate),
        MVSIG(MinecraftGame__reloadResourcesScheduler),
        MVSIG(MinecraftGame__ResourcePackManagerListener__canComposeFullStack),
        MVSIG(GeneralSettingsScreenController__setGlobalStack),
        MVSIG(GeneralSettingsScreenController__setGlobalStack_operator),
        MVSIG(SettingsScreenController__handleMenuExitButton),
        MVSIG(LevelRendererCamera__preDimensionChanged),
        MVSIG(MinecraftGame__ReloadResources__BlockGraphicsTask),
        MVSIG(MinecraftGame__onResumeWaitReloadTextures),
        MVSIG(MinecraftGame__onResumeReloadTexturesAtlas),
        MVSIG(MinecraftGame__onResumeQueueReloadActors),
        MVSIG(MinecraftGame__onResumeWaitReloadActors),
        MVSIG(MinecraftGame__onResumeWaitReloadTexturesAtlas),
        MVSIG(ClientInstance__getTopScene),
        MVSIG(Misc::Platform_GameCore),
        MVSIG(Misc::mouseDevice),
    };

    new (configMgrBuf) ConfigManager();
    if (!Latite::getConfigManager().loadMaster()) {
        Logger::Fatal("Could not load master config!");
    } else {
        Logger::Info("Loaded master config");
    }
    new (mainSettingGroup) SettingGroup("global");

    // The Language setting is a special case because we need it to apply names to other global settings.
    Latite::get().initLanguageSetting();
    Latite::getConfigManager().applyLanguageConfig("language");

    Latite::get().initSettings();
    Latite::getConfigManager().applyGlobalConfig();

    new (mmgrBuf) ModuleManager;
    new (commandMgrBuf) CommandManager;
    new (scnMgrBuf) ScreenManager(); // needs to be initialized before renderer

    new (scriptMgrBuf) PluginManager();
    new (rendererBuf) Renderer();
    new (assetsBuf) Assets();
    const uint64_t tConstruct = steadyMs();

    {
        struct SigCacheHeader {
            uint32_t magic;
            uint32_t version;
            uint32_t peTimeDateStamp;
            uint32_t peSizeOfImage;
            uint32_t peCheckSum;
            uint32_t sigCount;
            uint64_t sigSetHash;
        };

        constexpr uint32_t kSigCacheMagic = 0x454D554C; // "LUME"
        constexpr uint32_t kSigCacheVersion = 1;

        auto fnvMix = [](uint64_t& h, void const* data, size_t len) {
            auto const* bytes = static_cast<uint8_t const*>(data);
            for (size_t i = 0; i < len; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ULL;
            }
        };

        uint64_t sigSetHash = 14695981039346656037ULL;
        for (auto const& entry : sigList) {
            uint8_t active = entry.first->mod ? 1 : 0;
            fnvMix(sigSetHash, &active, sizeof(active));
            if (!entry.first->name.empty()) {
                fnvMix(sigSetHash, entry.first->name.data(), entry.first->name.size());
            }
            if (entry.first->signature.has_value()) {
                for (auto const& elem : *entry.first->signature) {
                    uint8_t pair[2] = { std::to_integer<uint8_t>(elem.byte()),
                                        std::to_integer<uint8_t>(elem.mask()) };
                    fnvMix(sigSetHash, pair, sizeof(pair));
                }
            }
        }

        auto* const baseBytes = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto const baseAddr = reinterpret_cast<uintptr_t>(baseBytes);
        auto* const dosHdr = reinterpret_cast<PIMAGE_DOS_HEADER>(baseBytes);
        auto* const ntHdrs = reinterpret_cast<PIMAGE_NT_HEADERS>(baseBytes + dosHdr->e_lfanew);

        const uint32_t peTimeDateStamp = ntHdrs->FileHeader.TimeDateStamp;
        const uint32_t peSizeOfImage = ntHdrs->OptionalHeader.SizeOfImage;
        const uint32_t peCheckSum = ntHdrs->OptionalHeader.CheckSum;
        const uint32_t totalSigs = static_cast<uint32_t>(sigList.size());

        std::filesystem::path cachePath = util::GetLatitePath() / "sigcache.bin";
        std::vector<uint64_t> cachedRvas(totalSigs, 0);
        bool cacheValid = false;

        if (std::ifstream in(cachePath, std::ios::binary); in.is_open()) {
            SigCacheHeader hdr {};
            if (in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr))) {
                if (hdr.magic == kSigCacheMagic && hdr.version == kSigCacheVersion &&
                    hdr.peTimeDateStamp == peTimeDateStamp && hdr.peSizeOfImage == peSizeOfImage &&
                    hdr.peCheckSum == peCheckSum && hdr.sigCount == totalSigs && hdr.sigSetHash == sigSetHash) {
                    if (in.read(reinterpret_cast<char*>(cachedRvas.data()),
                                static_cast<std::streamsize>(cachedRvas.size() * sizeof(uint64_t)))) {
                        cacheValid = true;
                    }
                }
            }
        }

        bool cacheDirty = !cacheValid;
        size_t cacheHits = 0;

        // Serial: parallelising the (already cached) verification showed no measurable gain and
        // competes with the game's threads.
        for (size_t i = 0; i < sigList.size(); ++i) {
            auto& entry = sigList[i];
            if (!entry.first->mod) continue;

            bool res = false;
            if (cacheValid && cachedRvas[i] != 0) {
                res = entry.first->resolveFromCachedRva(static_cast<uintptr_t>(cachedRvas[i]));
                if (res) {
                    ++cacheHits;
                } else {
                    cacheDirty = true;
                }
            }

            if (!res) {
                res = entry.first->resolve();
            }

            if (!res) {
#if LATITE_DEBUG
                Logger::Warn("Signature {} failed to resolve!", entry.first->name);
#endif
                deadCount++;
                cachedRvas[i] = 0;
            } else {
                entry.second->result = entry.first->result;
                entry.second->scan_result = entry.first->scan_result;
                cachedRvas[i] = entry.first->scan_result ? static_cast<uint64_t>(entry.first->scan_result - baseAddr) : 0;
                sigCount++;
            }
        }

        if (cacheDirty) {
            std::error_code ec;
            std::filesystem::create_directories(cachePath.parent_path(), ec);
            std::filesystem::path tmpPath = cachePath;
            tmpPath += L".tmp";

            SigCacheHeader hdr {
                kSigCacheMagic, kSigCacheVersion, peTimeDateStamp, peSizeOfImage, peCheckSum, totalSigs, sigSetHash,
            };

            if (std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc); out.is_open()) {
                out.write(reinterpret_cast<char const*>(&hdr), sizeof(hdr));
                out.write(reinterpret_cast<char const*>(cachedRvas.data()),
                          static_cast<std::streamsize>(cachedRvas.size() * sizeof(uint64_t)));
                out.flush();
                out.close();
                if (out) {
                    MoveFileExW(tmpPath.c_str(), cachePath.c_str(), MOVEFILE_REPLACE_EXISTING);
                }
            }
        }
#if LATITE_DEBUG
        Logger::Info("Resolved {} signatures ({} dead, {} cached)", sigCount, deadCount, cacheHits);
#endif
    }
    const uint64_t tSigs = steadyMs();

    MH_Initialize();
    new (hooks) LatiteHooks();
    HookRuntime::logHookCreateStats();
    const uint64_t tHooks = steadyMs();

    new (keyboardBuf) Keyboard();

    Logger::Info("Waiting for game to load..");

    while (!SDK::ClientInstance::get()) {
        std::this_thread::sleep_for(10ms);
    }
    const uint64_t tWait = steadyMs();

    Latite::get().initialize(dll);
    const uint64_t tInit = steadyMs();

    Logger::Info("[timing] startup: logger={} l10n={} construct={} sigs={} hooksCreate={} waitGame={} initialize={} "
                 "total={} ms",
                 tLogger - tStart, tL10n - tLogger, tConstruct - tL10n, tSigs - tConstruct, tHooks - tSigs, tWait - tHooks,
                 tInit - tWait, tInit - tStart);
    Logger::Info("Initialized Lume Client");
    return 0ul;
    END_ERROR_HANDLER
}

DWORD __stdcall startThread(LPVOID context) {
#ifdef LATITE_CRASH_REPORTING
    return static_cast<DWORD>(DebugExceptionHandler::RunWithSehGuard(
        [](void* param) -> std::uintptr_t {
            return startThreadImpl(static_cast<HINSTANCE>(param));
        },
        context, "Caught SEH exception in Lume startup thread"));
#else
    return startThreadImpl(static_cast<HINSTANCE>(context));
#endif
}

BOOL WINAPI DllMainImpl(HINSTANCE hinstDLL, // handle to DLL module
                        DWORD fdwReason,    // reason for calling function
                        LPVOID reserved)    // reserved
{
    BEGIN_ERROR_HANDLER
    if (GetModuleHandleA("Minecraft.Windows.exe") != GetModuleHandleA(NULL)) return TRUE;

    if (fdwReason == DLL_PROCESS_ATTACH) {
        hasInjected = true;

        DisableThreadLibraryCalls(hinstDLL);
        CloseHandle(CreateThread(nullptr, 0, startThread, hinstDLL, 0, nullptr));
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (reserved != nullptr) {
            hasInjected = false;
            return TRUE;
        }

        const bool ejectedGracefully = Latite::get().isEjectReadyForRenderThread();

        if (!ejectedGracefully) {
            Latite::getHooks().disable();
            // Wait for all running hooks across different threads to stop executing
            std::this_thread::sleep_for(200ms);
            Latite::getConfigManager().saveCurrentConfig();
        }

        const uint64_t tDetach = steadyMs();
        Latite::getKeyboard().~Keyboard();
        Latite::getModuleManager().~ModuleManager();
        Latite::getClientMessageQueue().~ClientMessageQueue();
        Latite::getCommandManager().~CommandManager();
        Latite::getSettings().~SettingGroup();
        Latite::getHooks().~LatiteHooks();
        Latite::getEventing().~Eventing();
        Latite::getRenderer().~Renderer();
        Latite::getAssets().~Assets();
        Latite::getScreenManager().~ScreenManager();
        Latite::getPluginManager().~PluginManager();
        Latite::getNotifications().~Notifications();
        Latite::get().~Latite();

        if (!ejectedGracefully) {
            LatiteTemp::cleanup();
            MH_Uninitialize();
        }

        hasInjected = false;
        Logger::Info("Lume Client detached.");
        Logger::Info("[timing] dll detach destructors {} ms", steadyMs() - tDetach);

#ifdef LATITE_CRASH_REPORTING
        DebugExceptionHandler::Uninstall();
#endif
    }
    return TRUE; // Successful DLL_PROCESS_ATTACH.
    END_ERROR_HANDLER
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, // handle to DLL module
                    DWORD fdwReason,    // reason for calling function
                    LPVOID reserved)    // reserved
{
#ifdef LATITE_CRASH_REPORTING
    DllMainCall call { hinstDLL, fdwReason, reserved };
    return static_cast<BOOL>(DebugExceptionHandler::RunWithSehGuard(
        [](void* context) -> std::uintptr_t {
            auto* call = static_cast<DllMainCall*>(context);
            return DllMainImpl(call->hinstDLL, call->fdwReason, call->reserved);
        },
        &call, "Caught SEH exception in Lume DllMain"));
#else
    return DllMainImpl(hinstDLL, fdwReason, reserved);
#endif
}

Latite& Latite::get() noexcept {
    return *std::launder(reinterpret_cast<Latite*>(latiteBuf));
}

ModuleManager& Latite::getModuleManager() noexcept {
    return *std::launder(reinterpret_cast<ModuleManager*>(mmgrBuf));
}

CommandManager& Latite::getCommandManager() noexcept {
    return *std::launder(reinterpret_cast<CommandManager*>(commandMgrBuf));
}

ConfigManager& Latite::getConfigManager() noexcept {
    return *std::launder(reinterpret_cast<ConfigManager*>(configMgrBuf));
}

ClientMessageQueue& Latite::getClientMessageQueue() noexcept {
    return *std::launder(reinterpret_cast<ClientMessageQueue*>(messageSinkBuf));
}

SettingGroup& Latite::getSettings() noexcept {
    return *std::launder(reinterpret_cast<SettingGroup*>(mainSettingGroup));
}

LatiteHooks& Latite::getHooks() noexcept {
    return *std::launder(reinterpret_cast<LatiteHooks*>(hooks));
}

Eventing& Latite::getEventing() noexcept {
    return *std::launder(reinterpret_cast<Eventing*>(eventing));
}

Renderer& Latite::getRenderer() noexcept {
    return *std::launder(reinterpret_cast<Renderer*>(rendererBuf));
}

ScreenManager& Latite::getScreenManager() noexcept {
    return *std::launder(reinterpret_cast<ScreenManager*>(scnMgrBuf));
}

Assets& Latite::getAssets() noexcept {
    return *std::launder(reinterpret_cast<Assets*>(assetsBuf));
}

PluginManager& Latite::getPluginManager() noexcept {
    return *std::launder(reinterpret_cast<PluginManager*>(scriptMgrBuf));
}

Keyboard& Latite::getKeyboard() noexcept {
    return *std::launder(reinterpret_cast<Keyboard*>(keyboardBuf));
}

Notifications& Latite::getNotifications() noexcept {
    return *std::launder(reinterpret_cast<Notifications*>(notificaitonsBuf));
}

std::optional<float> Latite::getMenuBlur() {
    if (std::get<BoolValue>(this->menuBlurEnabled)) {
        return std::get<FloatValue>(this->menuBlur);
    }
    return std::nullopt;
}

std::vector<std::string> Latite::getLatiteUsers() {
    return latiteUsers;
}

int Latite::getSelectedLanguage() {
    if (!l10nData) return 0;
    return l10nData->resolveLanguageSetting(clientLanguage.getSelectedKey());
}

void Latite::queueEject() noexcept {
    SetWindowTextW(SDK::GameCore::get()->hwnd, L"Minecraft");
    if (this->shouldEject.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
}

extern "C" __declspec(dllexport) void LumeQueueEject() {
    Latite::get().queueEject();
}

bool Latite::isEjectQueued() const noexcept {
    return this->shouldEject.load(std::memory_order_acquire);
}

bool Latite::isEjectReadyForRenderThread() const noexcept {
    return this->shouldEject.load(std::memory_order_acquire) &&
           this->mainThreadEjectCleanupComplete.load(std::memory_order_acquire);
}

void Latite::completeEjectFromRenderThread() noexcept {
    if (!this->isEjectReadyForRenderThread()) {
        return;
    }

    const uint64_t tEject = steadyMs();
    if (Latite::getRenderer().hasInitialized()) {
        this->releaseDeferredD2DResources();
        Latite::getAssets().unloadAll();
        Latite::getRenderer().shutdownForEject();
    }
    Logger::Info("[timing] eject render-thread cleanup {} ms", steadyMs() - tEject);

    if (!this->unloadStarted.exchange(true, std::memory_order_acq_rel)) {
        CloseHandle(CreateThread(nullptr, 0, ejectThread, dllInst, 0, nullptr));
    }
}

SDK::Font* Latite::getFont() {
    switch (this->mcRendFont.getSelectedKey()) {
    case 0:
        return SDK::ClientInstance::get()->minecraftGame->getFontRepository()->getMinecraftFont();
    case 1:
        return SDK::ClientInstance::get()->minecraftGame->getFontRepository()->getSmoothFont();
    default:
        Logger::Fatal("Unknown font selected: {}", this->mcRendFont.getSelectedKey());
        throw std::runtime_error("Unknown font");
    }
}

void Latite::initialize(HINSTANCE hInst) {
    this->dllInst = hInst;

    Latite::getPluginManager().init();
    Logger::Info("Script manager initialized.");

    Latite::getEventing().listen<UpdateEvent, &Latite::onUpdate>(this, 2);
    Latite::getEventing().listen<KeyUpdateEvent, &Latite::onKey>(this, 2);
    Latite::getEventing().listen<RendererInitEvent, &Latite::onRendererInit>(this, 2);
    Latite::getEventing().listen<RendererCleanupEvent, &Latite::onRendererCleanup>(this, 2);
    Latite::getEventing().listen<AppSuspendedEvent, &Latite::onSuspended>(this, 2);
    Latite::getEventing().listen<CharEvent, &Latite::onChar>(this, 2);
    Latite::getEventing().listen<ClickEvent, &Latite::onClick>(this, 2);
    Latite::getEventing().listen<BobMovementEvent, &Latite::onBobView>(this, 2);
    Latite::getEventing().listen<LeaveGameEvent, &Latite::onLeaveGame>(this, 2);
    Latite::getEventing().listen<RenderLayerEvent, &Latite::onRenderLayer>(this, 2);
    Latite::getEventing().listen<RenderOverlayEvent, &Latite::onRenderOverlay>(this, 2);
    Latite::getEventing().listen<TickEvent, &Latite::onTick>(this, 2);
    Latite::getEventing().listen<MouseReleaseEvent, &Latite::onMouseRelease>(this, 2);

    Logger::Info("Initialized Hooks");
    const uint64_t tHooksEnable = steadyMs();
    getHooks().enable();
    Logger::Info("Enabled Hooks");
    Logger::Info("[timing] hooks enable {} ms", steadyMs() - tHooksEnable);

    // doesn't work, maybe it's stored somewhere else too
    // if (SDK::internalVers < SDK::V1_20) {
    //    patchKey();
    //}
}

void Latite::threadsafeInit() {
    const uint64_t tInit0 = steadyMs();
    this->gameThreadId = std::this_thread::get_id();
    // TODO: latite beta only
    // if (SDK::ClientInstance::get()->minecraftGame->xuid.size() > 0) wnd->postXUID();

    std::string vstr(this->version);

#if defined(LATITE_NIGHTLY)
    auto ws = util::StrToWStr("Lume Client [NIGHTLY] " + gameVersion + " " + vstr + "/" + getBuildTimestamp());
#elif defined(LATITE_DEBUG)
    auto ws = util::StrToWStr("Lume Client [DEBUG] " + gameVersion + " " + vstr + "/" + getBuildTimestamp());
#else
    auto ws = util::StrToWStr("Lume Client " + vstr);
#endif

    SetWindowTextW(SDK::GameCore::get()->hwnd, ws.c_str());
    const uint64_t tTitle = steadyMs();
    Latite::getPluginManager().loadPrerunScripts();
    const uint64_t tScripts = steadyMs();
    Logger::Info("Loaded startup scripts");

    Latite::getConfigManager().applyModuleConfig();
    const uint64_t tCfg = steadyMs();

    Latite::getRenderer().setShouldInit();

    Latite::getCommandManager().prefix = Latite::get().getCommandPrefix();
    Latite::getNotifications().push(LocalizeString::get("client.intro.welcome"));
    Latite::getNotifications().push(
        util::FormatWString(LocalizeString::get("client.intro.menubutton"),
                            { util::StrToWStr(util::KeyToString(Latite::get().getMenuKey().value)) }));
    Logger::Info("[timing] threadsafeInit {} ms (title={} scripts={} moduleConfig={})", steadyMs() - tInit0,
                 tTitle - tInit0, tScripts - tTitle, tCfg - tScripts);
}

static void setModuleBlocked(std::string_view moduleName, bool shouldBlock) {
    std::vector<std::wstring> blockedList;
    Latite::getModuleManager().forEach([&](std::shared_ptr<Module> mod) {
        if (mod->name() == moduleName && mod->isBlocked() != shouldBlock) {
            if (shouldBlock) {
                blockedList.push_back(mod->getDisplayName());
            }
            mod->setBlocked(shouldBlock);
        }
    });

    if (!blockedList.empty()) {
        std::wstring str;
        for (size_t i = 0; i < blockedList.size(); i++) {
            str += blockedList[i];
            if (i != blockedList.size() - 1) {
                str += L", ";
            }
        }
        Latite::getNotifications().push(
            util::FormatWString(LocalizeString::get("client.modules.blockedOnServer.name"), { str }));
    }
}

void Latite::updateModuleBlocking() {
    auto* connectionInfo = SDK::RemoteConnectorComposite::getConnectionInfo();
    const auto* server = ServerDetection::identify(connectionInfo);
    const bool isHiveOrGalaxite =
        server && (server->id == ServerDetection::ServerId::Hive || server->id == ServerDetection::ServerId::Galaxite);
    const bool isCubeCraft = server && server->id == ServerDetection::ServerId::CubeCraft;

    static_assert(std::is_base_of_v<Module, Freelook>);

    setModuleBlocked("Freelook", isHiveOrGalaxite);
    setModuleBlocked("Gyro", isCubeCraft);
}

std::string Latite::getBuildTimestamp() {
#if defined(LATITE_BUILD_TIMESTAMP)
    return LATITE_BUILD_TIMESTAMP;
#else
    return LatiteBuild::getTimestamp();
#endif
}

std::wstring Latite::GetCurrentModuleFilePath(HMODULE hModule) {
    std::vector<wchar_t> buffer(MAX_PATH);

    DWORD result = GetModuleFileNameW(hModule, buffer.data(), static_cast<DWORD>(buffer.size()));

    if (result > 0 && result < buffer.size()) {
        return std::wstring(buffer.data());
    } else if (result >= buffer.size()) {
        buffer.resize(result + 1);
        result = GetModuleFileNameW(hModule, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (result > 0 && result < buffer.size()) {
            return std::wstring(buffer.data());
        }
    }

    return std::wstring(L"couldn't get file path");
}

void Latite::initSettings() {
    {
        auto set = std::make_shared<Setting>("menuKey", LocalizeString::get("client.settings.menuKey.name"),
                                             LocalizeString::get("client.settings.menuKey.desc"));
        set->value = &this->menuKey;
        set->callback = [this](Setting& set) {
            Latite::getScreenManager().get<HUDEditor>().key = this->getMenuKey();
        };
        this->getSettings().addSetting(set);
    }
    {
        auto set = std::make_shared<Setting>("ejectKey", LocalizeString::get("client.settings.ejectKey.name"),
                                             LocalizeString::get("client.settings.ejectKey.desc"));
        set->value = &this->ejectKey;
        this->getSettings().addSetting(set);
    }
    {
        auto set =
            std::make_shared<Setting>("menuBlurEnabled", LocalizeString::get("client.settings.menuBlurEnabled.name"),
                                      LocalizeString::get("client.settings.menuBlurEnabled.desc"));
        set->value = &this->menuBlurEnabled;
        this->getSettings().addSetting(set);
    }
    {
        auto set = std::make_shared<Setting>("useDX11", LocalizeString::get("client.settings.useDX11.name"),
                                             LocalizeString::get("client.settings.useDX11.desc"));
        set->value = &this->useDX11;
        this->getSettings().addSetting(set);
    }
    {
        auto set = std::make_shared<Setting>("forceDisableVSync",
                                             LocalizeString::get("client.settings.forceDisableVSync.name"),
                                             LocalizeString::get("client.settings.forceDisableVSync.desc"));
        set->value = &this->forceDisableVSync;
        this->getSettings().addSetting(set);
    }
    {
        auto set = std::make_shared<Setting>("commandPrefix", LocalizeString::get("client.settings.commandPrefix.name"),
                                             LocalizeString::get("client.settings.commandPrefix.desc"));
        set->value = &this->commandPrefix;
        set->visible = false;
        this->getSettings().addSetting(set);
    }
    {
        auto set = std::make_shared<Setting>("menuIntensity", LocalizeString::get("client.settings.menuIntensity.name"),
                                             LocalizeString::get("client.settings.menuIntensity.desc"));
        set->value = &this->menuBlur;
        set->min = FloatValue(1.f);
        set->max = FloatValue(30.f);
        set->interval = FloatValue(1.f);
        this->getSettings().addSetting(set);
    }
    {
        auto set = std::make_shared<Setting>("accentColor", LocalizeString::get("client.settings.accentColor.name"),
                                             LocalizeString::get("client.settings.accentColor.desc"));
        set->value = &this->accentColor;
        this->getSettings().addSetting(set);
    }

    {
        auto set = std::make_shared<Setting>("minViewBob", L"Minimal View Bob (UNSTABLE)",
                                             L"Only bob the item in hand, not the camera");
        set->value = &this->minimalViewBob;
        this->getSettings().addSetting(set);
    }

    {
        auto set = std::make_shared<Setting>("minecraftRenderer",
                                             LocalizeString::get("client.settings.minecraftRenderer.name"),
                                             LocalizeString::get("client.settings.minecraftRenderer.desc"));
        set->value = &this->minecraftRenderer;
        this->getSettings().addSetting(set);
    }

    {
        auto set = std::make_shared<Setting>("textShadow", LocalizeString::get("client.settings.textShadow.name"),
                                             LocalizeString::get("client.settings.textShadow.desc"));
        set->value = &this->textShadow;
        this->getSettings().addSetting(set);
    }

#ifdef LATITE_DEBUG
    {
        auto set = std::make_shared<Setting>("debugTextRects", L"Debug Text Rects",
                                             L"Draw text bounds and highlight likely text overflow.");
        set->value = &this->debugTextRects;
        this->getSettings().addSetting(set);
    }
#endif

    {
        auto set = std::make_shared<Setting>("secondaryFont", LocalizeString::get("client.settings.secondaryFont.name"),
                                             LocalizeString::get("client.settings.secondaryFont.desc"));
        set->value = &this->secondaryFont;
        this->getSettings().addSetting(set);
    }

    {
        auto set =
            std::make_shared<Setting>("mcRendererFont", LocalizeString::get("client.settings.mcRendererFont.name"),
                                      LocalizeString::get("client.settings.mcRendererFont.desc"));
        set->enumData = &this->mcRendFont;
        set->value = set->enumData->getValue();
        set->enumData->addEntry({ 0, LocalizeString::get("client.settings.mcRendererFont.default.name"),
                                  LocalizeString::get("client.settings.mcRendererFont.default.desc") });
        set->enumData->addEntry({ 1, LocalizeString::get("client.settings.mcRendererFont.notoSans.name"),
                                  LocalizeString::get("client.settings.mcRendererFont.notoSans.desc") });
        this->getSettings().addSetting(set);
    }

    {
        // auto set = std::make_shared<Setting>("broadcastClientUsage", "Latite Client Presence", "If you leave this on,
        // others with Latite will see that you are using Latite and you will see other people who use Latite.");
        // set->value = &this->broadcastUsage;
        // this->getSettings().addSetting(set);
    }

    {
        auto set = std::make_shared<Setting>(""
                                             "centerCursor",
                                             LocalizeString::get("client.settings.centerCursor.name"),
                                             LocalizeString::get("client.settings.centerCursor.desc"));
        set->value = &this->centerCursorMenus;
        this->getSettings().addSetting(set);
    }

    {
        auto set = std::make_shared<Setting>("snapLines", LocalizeString::get("client.settings.snapLines.name"),
                                             LocalizeString::get("client.settings.snapLines.desc"));
        set->value = &this->snapLines;
        this->getSettings().addSetting(set);
    }

    {
        auto set = std::make_shared<Setting>("rgbSpeed", LocalizeString::get("client.settings.rgbSpeed.name"),
                                             LocalizeString::get("client.settings.rgbSpeed.desc"));
        set->value = &this->rgbSpeed;
        set->min = FloatValue(0.f);
        set->max = FloatValue(3.f);
        set->interval = FloatValue(0.1f);
        this->getSettings().addSetting(set);
    }
}

void Latite::queueForUIRender(std::function<void(SDK::MinecraftUIRenderContext* ctx)> callback) {
    if (isEjectQueued()) return;
    this->uiRenderQueue.push(callback);
}

void Latite::queueForClientThread(std::function<void()> callback) {
    if (isEjectQueued()) return;
    this->clientThreadQueue.push(callback);
}

void Latite::queueForDXRender(std::function<void(ID2D1DeviceContext* ctx)> callback) {
    if (isEjectQueued()) return;
    this->dxRenderQueue.push(callback);
}

void Latite::deferD2DResourceRelease(IUnknown* resource) noexcept {
    if (!resource) {
        return;
    }

    std::lock_guard lock(this->deferredD2DReleaseMutex);
    this->deferredD2DReleases.push_back(resource);
}

void Latite::releaseDeferredD2DResources() noexcept {
    std::vector<IUnknown*> resources;
    {
        std::lock_guard lock(this->deferredD2DReleaseMutex);
        resources.swap(this->deferredD2DReleases);
    }

    for (auto* resource : resources) {
        resource->Release();
    }
}

void Latite::initL10n() {
    l10nData = LocalizeData();
}

namespace {
    constexpr auto chakraCoreUrl = L"https://raw.githubusercontent.com/Imrglop/Latite-Releases/main/bin/ChakraCore.dll";
}

void Latite::downloadChakraCore() {
    if (downloadingAssets) return;
    downloadingAssets = true;

    auto download = http::request(L"GET", chakraCoreUrl);
    if (!download || download->status != 200) {
        Logger::Warn("Could not download ChakraCore: {}",
                     download ? std::format("HTTP {}", download->status) : download.error());
        downloadingAssets = false;
        return;
    }

    auto assetPath = util::GetLatitePath() / "Assets" / "ChakraCore.dll";
    std::filesystem::create_directories(assetPath.parent_path());
    std::ofstream output(assetPath, std::ios::binary);
    output.write(reinterpret_cast<char const*>(download->body.data()), download->body.size());
    if (!output) Logger::Warn("Could not write ChakraCore.dll to {}", assetPath.string());

    downloadingAssets = false;
}

void Latite::initLanguageSetting() {
    auto set = std::make_shared<Setting>("language", LocalizeString::get("client.settings.language.name"),
                                         LocalizeString::get("client.settings.language.desc"));
    set->enumData = &this->clientLanguage;
    set->value = set->enumData->getValue();
    set->userUpdateCallback = [](Setting&) {
        Latite::get().onLanguageChanged();
    };

    set->enumData->addEntry({ LocalizeData::systemDefaultLanguageSettingValue,
                              LocalizeString::get("client.settings.language.systemDefault.name") });

    for (int i = 0; auto& lang : l10nData->getLanguages()) {
        set->enumData->addEntry({ i + 1, util::StrToWStr(lang->name) });
        i++;
    }
    this->getSettings().addSetting(set);
}

void Latite::onLanguageChanged() {
    Latite::getRenderer().refreshTextFormats();
    Latite::getSettings().refreshLocalization();

    Latite::getModuleManager().forEach([](std::shared_ptr<Module> mod) {
        mod->refreshLocalization();
    });

    Latite::getCommandManager().refreshLocalization();
    Latite::getScreenManager().get<ClickGUI>().requestModuleListRebuild();
    Latite::getScreenManager().get<ClickGUI>().refreshLocalization();
}

void Latite::onUpdate(Event& evGeneric) {
    auto& ev = reinterpret_cast<UpdateEvent&>(evGeneric);
    timings.update();
    auto now = std::chrono::system_clock::now();
    static auto lastSend = now;

    if (this->shouldEject.load(std::memory_order_acquire)) {
        if (!this->mainThreadEjectCleanupComplete.load(std::memory_order_acquire)) {
            const uint64_t tEject = steadyMs();
            Latite::getScreenManager().shutdownForEject();
            Latite::getConfigManager().saveCurrentConfig();
            Latite::getModuleManager().shutdownForEject();
            Latite::getPluginManager().unloadAll();
            this->mainThreadEjectCleanupComplete.store(true, std::memory_order_release);
            Logger::Info("[timing] eject main-thread cleanup {} ms", steadyMs() - tEject);
        }

        if (!Latite::getRenderer().hasInitialized()) {
            this->completeEjectFromRenderThread();
        }
        return;
    }

    while (!this->clientThreadQueue.empty()) {
        auto& latest = this->clientThreadQueue.front();
        latest();
        this->clientThreadQueue.pop();
    }

    auto* connectionInfo = SDK::RemoteConnectorComposite::getConnectionInfo();

    if (!connectionInfo || (connectionInfo->unresolvedUrl.empty() && connectionInfo->hostIpAddress.empty() &&
                            connectionInfo->thirdPartyServerInfo.creatorName.empty())) {
        // updateModuleBlocking();
        getModuleManager().forEach([](std::shared_ptr<Module> mod) {
            mod->setBlocked(false);
        });
    }

    if (std::get<BoolValue>(centerCursorMenus) && SDK::ClientInstance::get()->minecraftGame->isCursorGrabbed()) {
        centerCursorInGameWindow();
    }

    latiteUsers = latiteUsersDirty;

    if (!hasInit) {
        threadsafeInit();
        hasInit = true;
    }
    getKeyboard().findTextInput();
    Latite::getPluginManager().runScriptingOperations();

    static bool lastDX11 = std::get<BoolValue>(this->useDX11);
    if (std::get<BoolValue>(useDX11) != lastDX11) {
        if (lastDX11) {
            Latite::getClientMessageQueue().display(
                util::WFormat(LocalizeString::get("client.settings.dx11EnabledMsg.name")));
        } else {
            Latite::getRenderer().setShouldReinit();
        }
        lastDX11 = std::get<BoolValue>(useDX11);
    }

    rgbHue += SDK::ClientInstance::get()->minecraft->timer->alpha * 0.005f * std::get<FloatValue>(rgbSpeed);
    if (rgbHue > 1.f) {
        rgbHue = 0.f;
    }
}

void Latite::onKey(Event& evGeneric) {
    auto& ev = reinterpret_cast<KeyUpdateEvent&>(evGeneric);
    if (ev.getKey() == std::get<KeyValue>(ejectKey) && ev.isDown()) {
        this->queueEject();
        Logger::Info("Uninject key pressed");

        ev.setCancelled();
        return;
    }

    if (ev.isDown()) {
        for (auto& tb : textBoxes) {
            if (tb->isSelected()) {
                tb->onKeyDown(ev.getKey());
            }
        }
    }
}

void Latite::onClick(Event& evGeneric) {
    auto& ev = reinterpret_cast<ClickEvent&>(evGeneric);
    timings.onClick(ev.getMouseButton(), ev.isDown());
}

bool Latite::hasSelectedTextBox() const {
    for (auto* tb : textBoxes) {
        if (tb && tb->isSelected()) return true;
    }
    return false;
}

void Latite::onChar(Event& evGeneric) {
    auto& ev = reinterpret_cast<CharEvent&>(evGeneric);
    for (auto tb : textBoxes) {
        if (tb->isSelected()) {
            if (ev.isChar()) {
                tb->onChar(ev.getChar());
            } else {
                auto ch = ev.getChar();
                switch (ch) {
                case 0x1:
                    util::SetClipboardText(tb->getText());
                    break;
                case 0x2:
                    tb->setSelected(false);
                    break;
                case 0x3:
                    tb->reset();
                    break;
                default:
                    break;
                }
            }
            ev.setCancelled(true);
        }
    }
}

void Latite::onRendererInit(Event&) {
    getAssets().unloadAll(); // should be safe even if we didn't load resources yet
    getAssets().loadAll();

    ID2D1DeviceContext* d2dCtx = getRenderer().getDeviceContext();
    if (!d2dCtx) return;

    this->hudBlurBitmap = getRenderer().getCopiedBitmap();
    if (!this->hudBlurBitmap) {
        Logger::Warn("HUD blur bitmap unavailable during renderer init");
        this->gaussianBlurEffect = nullptr;
        this->hudBlurBrush = nullptr;
        return;
    }

    HRESULT effectHr = d2dCtx->CreateEffect(CLSID_D2D1GaussianBlur, gaussianBlurEffect.GetAddressOf());
    if (FAILED(effectHr) || !gaussianBlurEffect) {
        Logger::Warn("Failed to create HUD blur effect: hr=0x{:08X}", static_cast<unsigned>(effectHr));
        this->gaussianBlurEffect = nullptr;
        this->hudBlurBrush = nullptr;
        return;
    }

    gaussianBlurEffect->SetInput(0, hudBlurBitmap.Get());
    gaussianBlurEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION,
                                 std::get<FloatValue>(this->hudBlurIntensity));
    gaussianBlurEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    gaussianBlurEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED);

    HRESULT brushHr = d2dCtx->CreateBitmapBrush(hudBlurBitmap.Get(), this->hudBlurBrush.GetAddressOf());
    if (FAILED(brushHr) || !hudBlurBrush) {
        Logger::Warn("Failed to create HUD blur brush: hr=0x{:08X}", static_cast<unsigned>(brushHr));
        this->hudBlurBrush = nullptr;
    }
}

void Latite::onRendererCleanup(Event& ev) {
    this->hudBlurBitmap = nullptr;
    this->gaussianBlurEffect = nullptr;
    this->hudBlurBrush = nullptr;
}

void Latite::onSuspended(Event& ev) {
    Latite::getConfigManager().saveCurrentConfig();
    Logger::Info("Saved config");
}

void Latite::onBobView(Event& ev) {
    if (std::get<BoolValue>(this->minimalViewBob)) {
        reinterpret_cast<Cancellable&>(ev).setCancelled(true);
    }
}

void Latite::onLeaveGame(Event& ev) {
    getRenderer().clearTextCache();
}

void Latite::onRenderLayer(Event& evG) {
    if (isEjectQueued()) return;

    auto& ev = reinterpret_cast<RenderLayerEvent&>(evG);
    while (!this->uiRenderQueue.empty()) {
        auto& latest = this->uiRenderQueue.front();
        latest(ev.getUIRenderContext());
        this->uiRenderQueue.pop();
    }
}

void Latite::onRenderOverlay(Event& evG) {
    if (isEjectQueued()) return;

    auto& ev = reinterpret_cast<RenderOverlayEvent&>(evG);

    this->releaseDeferredD2DResources();

    if (getRenderer().getFontFamily2() != std::get<TextValue>(secondaryFont).str) {
        getRenderer().updateSecondaryFont(std::get<TextValue>(secondaryFont).str);
    }

    while (!this->dxRenderQueue.empty()) {
        auto& latest = this->dxRenderQueue.front();
        latest(ev.getDeviceContext());
        this->dxRenderQueue.pop();
    }
}

void Latite::onPacketReceive(Event& evG) {
    // disabled
    auto& ev = reinterpret_cast<PacketReceiveEvent&>(evG);
}

void Latite::onTick(Event& ev) {
    updateModuleBlocking();
}

void Latite::onMouseRelease(Event& ev) {
    if (std::get<BoolValue>(centerCursorMenus)) {
        centerCursorInGameWindow();
    }
}

void Latite::loadLanguageConfig(std::shared_ptr<Setting> languageSetting) {
    this->getSettings().forEach([&](std::shared_ptr<Setting> set) {
        if (set->name() == languageSetting->name()) {
            std::visit(
                [&](auto&& obj) {
                    *set->value = obj;
                    set->update();
                },
                languageSetting->resolvedValue);
        }
    });
}

void Latite::loadConfig(SettingGroup& gr) {
    gr.forEach([&](std::shared_ptr<Setting> set) {
        this->getSettings().forEach([&](std::shared_ptr<Setting> modSet) {
            if (modSet->name() == set->name()) {
                std::visit(
                    [&](auto&& obj) {
                        *modSet->value = obj;
                        modSet->update();
                    },
                    set->resolvedValue);
            }
        });
    });
}
