#pragma once

#include "client/memory/hook/Hook.h"

class PackChangerHooks : public HookGroup {
private:
    static uintptr_t __fastcall getForBlockDetour(void* self);
    static uintptr_t __fastcall composeFullStackDetour(void* self);
    static uintptr_t __fastcall finalizeLoadDetour(void* a1, void* a2, void* a3, void* a4);
    static uintptr_t __fastcall generalSettingsCtorDetour(void* a1, void* a2, char a3, char a4, void* a5, char a6);
    static bool __fastcall isPreGameDetour(void* self);
    static void __fastcall frameUpdateDetour(void* self);
    static uintptr_t __fastcall reloadResourcesSchedulerDetour(void* a1, void* a2, char a3);
    static char __fastcall canComposeFullStackDetour(void* a1);
    static uintptr_t __fastcall setGlobalStackDetour(void* a1, void* a2, char a3, char a4);
    static uintptr_t __fastcall setGlobalStackOperatorDetour(void* a1, void* a2);
    static uintptr_t __fastcall handleMenuExitButtonDetour(void* a1);

public:
    PackChangerHooks();
};
