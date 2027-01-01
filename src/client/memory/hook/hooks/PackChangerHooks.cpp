#include "pch.h"

#include "PackChangerHooks.h"

#include "client/feature/module/modules/misc/PackChanger.h"
#include "mc/Addresses.h"

namespace {
    std::shared_ptr<Hook> gGetForBlockHook;
    std::shared_ptr<Hook> gComposeFullStackHook;
    std::shared_ptr<Hook> gFinalizeLoadHook;
    std::shared_ptr<Hook> gGeneralSettingsCtorHook;
    std::shared_ptr<Hook> gIsPreGameHook;
    std::shared_ptr<Hook> gFrameUpdateHook;
    std::shared_ptr<Hook> gReloadResourcesSchedulerHook;
    std::shared_ptr<Hook> gCanComposeFullStackHook;
    std::shared_ptr<Hook> gSetGlobalStackHook;
    std::shared_ptr<Hook> gSetGlobalStackOperatorHook;
    std::shared_ptr<Hook> gHandleMenuExitButtonHook;
}

uintptr_t __fastcall PackChangerHooks::getForBlockDetour(void* self) {
    PackChanger::onGetForBlock(self);
    return gGetForBlockHook->oFunc<decltype(&getForBlockDetour)>()(self);
}

uintptr_t __fastcall PackChangerHooks::composeFullStackDetour(void* self) {
    PackChanger::onComposeFullStack();
    return gComposeFullStackHook->oFunc<decltype(&composeFullStackDetour)>()(self);
}

uintptr_t __fastcall PackChangerHooks::finalizeLoadDetour(void* a1, void* a2, void* a3, void* a4) {
    const uintptr_t result = gFinalizeLoadHook->oFunc<decltype(&finalizeLoadDetour)>()(a1, a2, a3, a4);
    PackChanger::onFinalizeLoad(a1);
    return result;
}

uintptr_t __fastcall PackChangerHooks::generalSettingsCtorDetour(void* a1, void* a2, char a3, char a4, void* a5,
                                                                 char a6) {
    if (!PackChanger::isActive()) {
        return gGeneralSettingsCtorHook->oFunc<decltype(&generalSettingsCtorDetour)>()(a1, a2, a3, a4, a5, a6);
    }

    PackChanger::onGeneralSettingsCtorBefore();
    // a3 -> gs+0xD60 (menu-only async fast path gate), a4 -> gs+0xD61 (fallback apply gate).
    // In-world Bedrock creates this controller with a4 == 0, which is why the vanilla exit chain
    // never reaches _setGlobalStack. Force a3 = 0 so sub_146752B30 always takes the synchronous
    // fallback (sub_146754880), and a4 = 1 so that fallback is allowed to run.
    const uintptr_t result =
        gGeneralSettingsCtorHook->oFunc<decltype(&generalSettingsCtorDetour)>()(a1, a2, 0, 1, a5, a6);
    PackChanger::onGeneralSettingsCtorAfter();
    return result;
}

bool __fastcall PackChangerHooks::isPreGameDetour(void* self) {
    const bool result = gIsPreGameHook->oFunc<decltype(&isPreGameDetour)>()(self);
    return PackChanger::onIsPreGame(self, result);
}

void __fastcall PackChangerHooks::frameUpdateDetour(void* self) {
    PackChanger::onFrameUpdateBefore(self);
    if (PackChanger::isBarrierFlagActive()) {
        return;
    }

    gFrameUpdateHook->oFunc<decltype(&frameUpdateDetour)>()(self);
    PackChanger::onFrameUpdateAfter(self);
}

uintptr_t __fastcall PackChangerHooks::reloadResourcesSchedulerDetour(void* a1, void* a2, char a3) {
    PackChanger::onReloadResourcesScheduler(a1);
    return gReloadResourcesSchedulerHook->oFunc<decltype(&reloadResourcesSchedulerDetour)>()(a1, a2, a3);
}

char __fastcall PackChangerHooks::canComposeFullStackDetour(void* a1) {
    auto guard = PackChanger::beginCanComposeFullStack(a1);
    struct RestoreGuard {
        PackChanger::CanComposeGuard& guard;
        ~RestoreGuard() { PackChanger::endCanComposeFullStack(guard); }
    } restore { guard };

    return gCanComposeFullStackHook->oFunc<decltype(&canComposeFullStackDetour)>()(a1);
}

uintptr_t __fastcall PackChangerHooks::setGlobalStackDetour(void* a1, void* a2, char a3, char a4) {
    PackChanger::onSetGlobalStack(a1, a2, a3 != 0, a4 != 0);
    return gSetGlobalStackHook->oFunc<decltype(&setGlobalStackDetour)>()(a1, a2, a3, a4);
}

uintptr_t __fastcall PackChangerHooks::setGlobalStackOperatorDetour(void* a1, void* a2) {
    PackChanger::onSetGlobalStackOperator(a1, a2);
    return gSetGlobalStackOperatorHook->oFunc<decltype(&setGlobalStackOperatorDetour)>()(a1, a2);
}

uintptr_t __fastcall PackChangerHooks::handleMenuExitButtonDetour(void* a1) {
    PackChanger::onHandleMenuExitBefore(a1);
    const uintptr_t result = gHandleMenuExitButtonHook->oFunc<decltype(&handleMenuExitButtonDetour)>()(a1);
    PackChanger::onHandleMenuExitAfter();
    return result;
}

PackChangerHooks::PackChangerHooks()
    : HookGroup("PackChanger") {
    auto missing = [](const char* name, bool resolved) {
        if (!resolved) Logger::Warn("[PackChanger] hook skipped: signature '{}' did not resolve", name);
    };
    missing("BlockGraphics::getForBlock", Signatures::BlockGraphics_getForBlock.result != 0);
    missing("ResourcePackManager::_composeFullStack", Signatures::ResourcePackManager__composeFullStack.result != 0);
    missing("_finishReloadingResources::_FinalizeLoad",
            Signatures::MinecraftGame__finishReloadingResources__FinalizeLoad.result != 0);
    missing("GeneralSettingsScreenController::GeneralSettingsScreenController",
            Signatures::GeneralSettingsScreenController__GeneralSettingsScreenController.result != 0);
    missing("ClientInstance::isPreGame", Signatures::ClientInstance_isPreGame.result != 0);
    missing("ClientInstance::getTopScene", Signatures::ClientInstance__getTopScene.result != 0);
    missing("LevelRendererPlayer::frameUpdate", Signatures::LevelRendererPlayer__frameUpdate.result != 0);
    missing("MinecraftGame::_reloadResourcesScheduler",
            Signatures::MinecraftGame__reloadResourcesScheduler.result != 0);
    missing("canComposeFullStack", Signatures::MinecraftGame__ResourcePackManagerListener__canComposeFullStack.result != 0);
    missing("GeneralSettingsScreenController::_setGlobalStack",
            Signatures::GeneralSettingsScreenController__setGlobalStack.result != 0);
    missing("GeneralSettingsScreenController::_setGlobalStack::operator()",
            Signatures::GeneralSettingsScreenController__setGlobalStack_operator.result != 0);
    missing("SettingsScreenController::_handleMenuExitButton",
            Signatures::SettingsScreenController__handleMenuExitButton.result != 0);
    if (Signatures::BlockGraphics_getForBlock.result) {
        gGetForBlockHook = addHook(Signatures::BlockGraphics_getForBlock.result, getForBlockDetour,
                                   "BlockGraphics::getForBlock");
    }
    if (Signatures::ResourcePackManager__composeFullStack.result) {
        gComposeFullStackHook = addHook(Signatures::ResourcePackManager__composeFullStack.result,
                                        composeFullStackDetour, "ResourcePackManager::_composeFullStack");
    }
    if (Signatures::MinecraftGame__finishReloadingResources__FinalizeLoad.result) {
        gFinalizeLoadHook = addHook(Signatures::MinecraftGame__finishReloadingResources__FinalizeLoad.result,
                                    finalizeLoadDetour, "MinecraftGame::_finishReloadingResources::_FinalizeLoad");
    }
    if (Signatures::GeneralSettingsScreenController__GeneralSettingsScreenController.result) {
        gGeneralSettingsCtorHook =
            addHook(Signatures::GeneralSettingsScreenController__GeneralSettingsScreenController.result,
                    generalSettingsCtorDetour, "GeneralSettingsScreenController::GeneralSettingsScreenController");
    }
    if (Signatures::ClientInstance_isPreGame.result) {
        gIsPreGameHook =
            addHook(Signatures::ClientInstance_isPreGame.result, isPreGameDetour, "ClientInstance::isPreGame");
    }
    if (Signatures::LevelRendererPlayer__frameUpdate.result) {
        gFrameUpdateHook = addHook(Signatures::LevelRendererPlayer__frameUpdate.result, frameUpdateDetour,
                                   "LevelRendererPlayer::frameUpdate");
    }
    if (Signatures::MinecraftGame__reloadResourcesScheduler.result) {
        gReloadResourcesSchedulerHook =
            addHook(Signatures::MinecraftGame__reloadResourcesScheduler.result, reloadResourcesSchedulerDetour,
                    "MinecraftGame::_reloadResourcesScheduler");
    }
    if (Signatures::MinecraftGame__ResourcePackManagerListener__canComposeFullStack.result) {
        gCanComposeFullStackHook =
            addHook(Signatures::MinecraftGame__ResourcePackManagerListener__canComposeFullStack.result,
                    canComposeFullStackDetour, "MinecraftGame::ResourcePackManagerListener::canComposeFullStack");
    }
    if (Signatures::GeneralSettingsScreenController__setGlobalStack.result) {
        gSetGlobalStackHook =
            addHook(Signatures::GeneralSettingsScreenController__setGlobalStack.result, setGlobalStackDetour,
                    "GeneralSettingsScreenController::_setGlobalStack");
    }
    if (Signatures::GeneralSettingsScreenController__setGlobalStack_operator.result) {
        gSetGlobalStackOperatorHook =
            addHook(Signatures::GeneralSettingsScreenController__setGlobalStack_operator.result,
                    setGlobalStackOperatorDetour, "GeneralSettingsScreenController::_setGlobalStack::operator()");
    }
    if (Signatures::SettingsScreenController__handleMenuExitButton.result) {
        gHandleMenuExitButtonHook =
            addHook(Signatures::SettingsScreenController__handleMenuExitButton.result, handleMenuExitButtonDetour,
                    "SettingsScreenController::_handleMenuExitButton");
    }
}
