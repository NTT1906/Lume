#pragma once
#include "../../Module.h"
#include "util/LMath.h"
#include <atomic>
#include <glm/mat4x4.hpp>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class TestCustomFont : public Module {
public:
    TestCustomFont();
    ~TestCustomFont() override;

    void onEnable() override;
    void onShutdownForEject() override;
    void onUpdate(Event& ev);
    void onRender3d(Event& ev);
    void onRenderOverlay(Event& ev);

private:
    struct Span {
        int y;
        int x0;
        int x1; // exclusive
    };

    void rebuildGlyphCache(std::wstring const& text, std::wstring const& fontName, int resPx, int align);
    void rebuildTexturedCache(std::wstring const& text, std::wstring const& fontName, int resPx, int align,
                              void* textureGroup);
    void openFontPicker();
    void runFontPicker();
    void stopFontPicker();
    std::wstring activeFontName() const;

    EnumData mode;
    static constexpr int mode_2d = 0;
    static constexpr int mode_3d = 1;
    static constexpr int mode_3d_textured = 2;

    EnumData fontPreset;
    static constexpr int font_segoe = 0;
    static constexpr int font_consolas = 1;
    static constexpr int font_georgia = 2;
    static constexpr int font_impact = 3;
    static constexpr int font_custom = 4;

    EnumData resPreset;
    static constexpr int res_24 = 0;
    static constexpr int res_48 = 1;
    static constexpr int res_64 = 2;
    static constexpr int res_96 = 3;
    static constexpr int res_128 = 4;

    EnumData alignPreset;
    static constexpr int align_left = 0;
    static constexpr int align_center = 1;
    static constexpr int align_right = 2;

    ValueType customText = TextValue(L"Custom Font - #1");
    ValueType scale3d = FloatValue(0.03f);
    ValueType fontSize2d = FloatValue(24.f);
    ValueType drawBackground = BoolValue(true);
    ValueType renderThrough = BoolValue(false);
    ValueType faceCamera = BoolValue(true);
    ValueType textColor = ColorValue(1.f, 1.f, 1.f, 1.f);
    ValueType bgColor = ColorValue(0.f, 0.f, 0.f, 0.5f);

    Vec3 anchorPos { 0.f, 70.f, 0.f };
    float anchorYaw = 0.f;
    bool hasAnchor = false;

    // Live camera state captured in PreRenderLevelEvent for 2D projection
    bool hasCamera = false;
    Vec3 lastOrigin { 0.f, 0.f, 0.f };
    glm::mat4 lastViewProj { 1.f };

    // Cached 3D rasterized spans (GDI monochrome mask, RLE-merged per row)
    std::wstring cachedText;
    std::wstring cachedFontName;
    int cachedResPx = 0;
    int cachedAlign = -1;
    int cachedW = 0;
    int cachedH = 0;
    std::vector<Span> cachedSpans;

    // Cached 3D textured font (anti-aliased RGBA8 uploaded via TextureGroup::uploadTexture)
    std::wstring cachedTexText;
    std::wstring cachedTexFontName;
    int cachedTexResPx = 0;
    int cachedTexAlign = -1;
    int cachedTexW = 0;
    int cachedTexH = 0;
    std::vector<uint8_t> cachedRgba;
    void* cachedBedrockTex = nullptr;
    // PackChanger::resourceGeneration() observed when the texture was uploaded; a resource reload
    // rebuilds the texture groups and drops our upload, so it has to be re-uploaded.
    uint32_t cachedTexGeneration = 0;

    // Custom uploaded font (.ttf / .otf loaded privately via AddFontResourceExW)
    mutable std::mutex customFontMutex;
    std::wstring customFontPath;
    std::wstring customFontFamily;
    std::atomic<bool> fontPickerOpen { false };
    // Owned picker thread, joined in stopFontPicker()/destructor. A hidden window timer on the
    // picker thread polls fontPickerCancel and closes the modal IFileOpenDialog (see stopFontPicker).
    std::thread fontPickerThread;
    std::atomic<bool> fontPickerCancel { false };
    // Set by the picker worker on success; applied to fontPreset on the client thread in onUpdate.
    std::atomic<bool> pendingSelectCustom { false };

    // Cached D2D text format
    std::wstring cachedD2DFontName;
    float cachedD2DFontSize = 0.f;
    ComPtr<IDWriteTextFormat> cachedFormat;
};
