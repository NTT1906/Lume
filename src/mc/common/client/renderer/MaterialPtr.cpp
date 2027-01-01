#include "pch.h"
#include "MaterialPtr.h"
#include "util/Util.h"

SDK::MaterialPtr* SDK::MaterialPtr::getUIColor() {
    static auto uiFillColorMaterial = createMaterial(HashedString("ui_fill_color"));
    return uiFillColorMaterial.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getUIText() {
    static auto uiTextMaterial = createMaterial(HashedString("ui_text"));
    return uiTextMaterial.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getUITextureAndColor() {
    static auto uiTexturedMaterial = createMaterial(HashedString("ui_textured"));
    return uiTexturedMaterial.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getNameTag() {
    static auto material = createMaterial(HashedString("name_tag_with_backface"));
    return material.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getNameTagDepthTested() {
    static auto material = createMaterial(HashedString("name_tag_depth_tested_with_backface"));
    return material.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getNameTagText() {
    static auto material = createMaterial(HashedString("name_tag_text_with_backface"));
    return material.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getNameTagTextDepthTested() {
    static auto material = createMaterial(HashedString("name_text_depth_tested_with_backface"));
    return material.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getSelectionBoxMaterial() {
    static auto material = SDK::MaterialPtr::createMaterial(HashedString("selection_box"));
    return material.get();
}

SDK::MaterialPtr* SDK::MaterialPtr::getSelectionOverlayMaterial() {
    static auto material = SDK::MaterialPtr::createMaterial(HashedString("selection_overlay"));
    return material.get();
}

std::shared_ptr<SDK::MaterialPtr> SDK::MaterialPtr::createMaterial(const SDK::HashedString& name) {
    static class RenderMaterialGroup* materialGroup =
        Signatures::RenderMaterialGroup__common.as_ptr<class RenderMaterialGroup>();

    std::shared_ptr<SDK::MaterialPtr> material;
    memory::callVirtual<void, std::shared_ptr<SDK::MaterialPtr>&, const SDK::HashedString&>(materialGroup, 1, material,
                                                                                            name);
    return material;
}
