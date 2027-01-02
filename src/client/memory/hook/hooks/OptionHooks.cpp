#include "pch.h"
#include "OptionHooks.h"
#include "client/event/Eventing.h"
#include "client/event/events/GammaEvent.h"
#include "client/event/events/PerspectiveEvent.h"
#include "client/event/events/HideHandEvent.h"
#include "client/event/events/SensitivityEvent.h"

namespace {
    std::shared_ptr<Hook> createOptionHook;
    std::shared_ptr<Hook> getGammaHook;
    std::shared_ptr<Hook> getPerspectiveHook;
    std::shared_ptr<Hook> getHideHandHook;
    std::shared_ptr<Hook> getSensitivityHook;
    bool* smoothLighting;
}

void* OptionHooks::Options_createOption(void** outOption, int* arg1, int* arg2, int* arg3, const char* translationKey,
                                        const char* internalName, bool* value) {
    auto result = createOptionHook->oFunc<decltype(&Options_createOption)>()(outOption, arg1, arg2, arg3,
                                                                             translationKey, internalName, value);

    if (internalName && std::strcmp(internalName, "gfx_smoothlighting") == 0 && outOption && *outOption) {
        // Option layout: vtable at +0x00, current value at +0x10, default at +0x11.
        smoothLighting = reinterpret_cast<bool*>(reinterpret_cast<uintptr_t>(*outOption) + 0x10);
    }
    return result;
}

bool* OptionHooks::getSmoothLighting() {
    return smoothLighting;
}

float OptionHooks::Options_getGamma(void* options, void* a2) {
    auto o = getGammaHook->oFunc<decltype(&Options_getGamma)>()(options, a2);
    GammaEvent ev { o };
    Eventing::get().dispatch(ev);
    return o;
}

int OptionHooks::Options_getPerspective(void* options) {
    auto o = getPerspectiveHook->oFunc<decltype(&Options_getPerspective)>()(options);
    PerspectiveEvent ev { o };
    Eventing::get().dispatch(ev);
    return o;
}

bool OptionHooks::Options_getHideHand(void* options) {
    auto o = getHideHandHook->oFunc<decltype(&Options_getHideHand)>()(options);
    HideHandEvent ev { o };
    Eventing::get().dispatch(ev);
    return o;
}

float OptionHooks::Options_getSensitivity(void* options, unsigned int a2, int a3, int a4, int a5) {
    auto o = getSensitivityHook->oFunc<decltype(&Options_getSensitivity)>()(options, a2, a3, a4, a5);
    SensitivityEvent ev { o };
    Eventing::get().dispatch(ev);
    return o;
}

OptionHooks::OptionHooks() {
    createOptionHook = addHook(Signatures::Options_createOption.result, Options_createOption, "Options::createOption");
    getGammaHook = addHook(Signatures::Options_getGamma.result, Options_getGamma, "Options::getGamma");
    getPerspectiveHook =
        addHook(Signatures::Options_getPerspective.result, Options_getPerspective, "Options::getPerspective");
    getHideHandHook = addHook(Signatures::Options_getHideHand.result, Options_getHideHand, "Options::getHideHand");
    // getSensitivityHook = addHook(Signatures::Options_getSensitivity.result, Options_getSensitivity,
    // "Options::getSensitivity");
}
