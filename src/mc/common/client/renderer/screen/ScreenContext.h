#pragma once
#include "mc/Util.h"
#include <glm/mat4x4.hpp>
#include <stack>

namespace SDK {
    class ScreenContext {
    public:
        CLASS_FIELD(Color*, shaderColor, 0x30);
        CLASS_FIELD(class Tessellator*, tess, 0xB0);

        // this is mce::Camera
        struct MatrixPtr {
            CLASS_FIELD(std::stack<glm::mat4>, viewMatrixStack, 0x0);
            // worldMatrixStack
            CLASS_FIELD(std::stack<glm::mat4>, matrixStack, 0x40);
            CLASS_FIELD(std::stack<glm::mat4>, projectionMatrixStack, 0x80);

            // Raw MSVC Release std::deque layout for matrix stacks (avoids Debug/Release ABI mismatch).
            // Offsets verified in BaseActorRenderer::renderText (1.26.70):
            //   stack +0x08 = _Map, +0x10 = _Mapsize, +0x18 = _Myoff, +0x20 = _Mysize, +0x38 = mIsDirty.
            glm::mat4* getStackTop(size_t stackOffset) {
                auto base = reinterpret_cast<uintptr_t>(this) + stackOffset;
                auto map = *reinterpret_cast<glm::mat4***>(base + 0x08);
                auto mapSize = *reinterpret_cast<size_t*>(base + 0x10);
                auto off = *reinterpret_cast<size_t*>(base + 0x18);
                auto size = *reinterpret_cast<size_t*>(base + 0x20);
                if (!map || mapSize == 0 || size == 0) return nullptr;
                return map[(off + size - 1) & (mapSize - 1)];
            }

            glm::mat4* getViewMatrixTop() { return getStackTop(0x0); }
            glm::mat4* getWorldMatrixTop() { return getStackTop(0x40); }
            glm::mat4* getProjectionMatrixTop() { return getStackTop(0x80); }

            void markWorldMatrixDirty() { *reinterpret_cast<bool*>(reinterpret_cast<uintptr_t>(this) + 0x78) = true; }
        };
        CLASS_FIELD(MatrixPtr*, matrix, 0x18);

        inline static ScreenContext* instance3d = nullptr;
    };
}
