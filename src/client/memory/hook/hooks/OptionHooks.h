#pragma once
#include "../Hook.h"

class OptionHooks : public HookGroup {
private:
    static void* Options_createOption(void** outOption, int* arg1, int* arg2, int* arg3, const char* translationKey,
                                      const char* internalName, bool* value);
    static float Options_getGamma(void* options, void*);
    static int Options_getPerspective(void* options);
    static bool Options_getHideHand(void* options);
    static float Options_getSensitivity(void* options, unsigned int, int a3, int a4, int a5);

public:
    OptionHooks();

    // Points at the current-value byte of Options::gfx_smoothlighting.
    static bool* getSmoothLighting();
};
