#pragma once

namespace SDK {
    class MeshHelpers {
    public:
        static void renderMeshImmediately(class ScreenContext*, class Tessellator*, class MaterialPtr*);
        // Renders a Tessellator mesh with a single bound mce::ClientTexture (shared_ptr at textureSharedPtr).
        static void renderMeshImmediately(class ScreenContext*, class Tessellator*, class MaterialPtr*,
                                          void* textureSharedPtr);
    };
}
