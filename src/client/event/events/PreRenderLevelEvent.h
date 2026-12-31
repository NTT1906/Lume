#pragma once
#include "client/event/Event.h"
#include "util/Crypto.h"
#include "mc/common/client/renderer/game/LevelRenderer.h"
#include "mc/common/client/renderer/screen/ScreenContext.h"

class PreRenderLevelEvent : public Event {
public:
    static const uint32_t hash = TOHASH(PreRenderLevelEvent);

    [[nodiscard]] SDK::LevelRenderer* getLevelRenderer() { return rend; }
    [[nodiscard]] SDK::ScreenContext* getScreenContext() { return screen; }

    PreRenderLevelEvent(SDK::LevelRenderer* rend, SDK::ScreenContext* ctx)
        : rend(rend)
        , screen(ctx) {}

private:
    SDK::LevelRenderer* rend;
    SDK::ScreenContext* screen;
};
