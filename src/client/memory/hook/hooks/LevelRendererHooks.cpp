#include "pch.h"
#include "LevelRendererHooks.h"
#include "client/event/Eventing.h"
#include "client/event/events/PreRenderLevelEvent.h"
#include "client/event/events/RenderLevelEvent.h"
#include "client/render/Renderer.h"
#include "client/Latite.h"
#include "client/feature/module/modules/misc/PackChanger.h"

namespace {
    std::shared_ptr<Hook> renderLevelHook;
}

void LevelRendererHooks::LevelRenderer_renderLevel(SDK::LevelRenderer* lvl, SDK::ScreenContext* scn, void* unk) {
    SDK::ScreenContext::instance3d = scn;

    // Resource reload in flight: skip the world pass instead of drawing half-rebuilt atlases.
    if (PackChanger::isWorldRenderSuppressed()) return;

    if (Latite::getPluginManager().hasListeners(PluginManager::EventType::Render3D)) {
        PluginManager::Event ev { PluginManager::EventType::Render3D, {}, true };
        if (Latite::getPluginManager().dispatchEvent(ev)) {
            return;
        }
    }

    {
        // Fire before the level is drawn, mirroring Flarial. Drawing 3D overlays
        // before the world render keeps the mesh submit inside the level's normal
        // pass instead of forcing a material/pipeline change at the tail of the
        // frame, which is what caused the chunk border frame hitches.
        PreRenderLevelEvent ev { lvl, scn };
        Eventing::get().dispatch(ev);
    }

    renderLevelHook->oFunc<decltype(&LevelRenderer_renderLevel)>()(lvl, scn, unk);
    {
        RenderLevelEvent ev { lvl, scn };
        Eventing::get().dispatch(ev);
    }
}

LevelRendererHooks::LevelRendererHooks() {
    renderLevelHook =
        addHook(Signatures::LevelRenderer_renderLevel.result, LevelRenderer_renderLevel, "LevelRenderer::renderLevel");
}
