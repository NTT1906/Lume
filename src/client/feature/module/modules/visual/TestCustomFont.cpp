#include "pch.h"
#include "TestCustomFont.h"
#include "client/Latite.h"
#include "client/event/events/PreRenderLevelEvent.h"
#include "client/event/events/RenderOverlayEvent.h"
#include "client/feature/module/modules/misc/PackChanger.h"
#include "client/render/Renderer.h"
#include "mc/common/client/game/ClientInstance.h"
#include "mc/common/client/game/FontRepository.h"
#include "mc/common/client/game/MinecraftGame.h"
#include "mc/common/client/player/LocalPlayer.h"
#include "mc/common/client/renderer/MaterialPtr.h"
#include "mc/common/client/renderer/MeshUtils.h"
#include "mc/common/client/renderer/Tessellator.h"
#include "mc/common/client/renderer/game/LevelRenderer.h"
#include "mc/common/client/renderer/screen/ScreenContext.h"
#include <algorithm>
#include <cmath>
#include <commdlg.h>
#include <fstream>
#include <glm/gtc/matrix_transform.hpp>
#include <thread>

namespace {
    uint16_t readBE16(const uint8_t* p) {
        return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
    }

    uint32_t readBE32(const uint8_t* p) {
        return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
               (static_cast<uint32_t>(p[2]) << 8) | p[3];
    }

    // Minimal OpenType/TrueType 'name' table parser to extract Font Family name (nameID == 1).
    std::wstring readFontFamilyFromFile(std::wstring const& path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return {};
        const auto fileSize = static_cast<size_t>(file.tellg());
        if (fileSize < 12) return {};
        file.seekg(0, std::ios::beg);
        std::vector<uint8_t> data(fileSize);
        if (!file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(fileSize))) return {};

        const uint16_t numTables = readBE16(data.data() + 4);
        if (12 + static_cast<size_t>(numTables) * 16 > fileSize) return {};

        size_t nameOffset = 0;
        size_t nameLength = 0;
        for (uint16_t i = 0; i < numTables; ++i) {
            const uint8_t* rec = data.data() + 12 + static_cast<size_t>(i) * 16;
            if (rec[0] == 'n' && rec[1] == 'a' && rec[2] == 'm' && rec[3] == 'e') {
                nameOffset = readBE32(rec + 8);
                nameLength = readBE32(rec + 12);
                break;
            }
        }
        if (nameOffset == 0 || nameLength < 6 || nameOffset + nameLength > fileSize) return {};

        const uint8_t* tbl = data.data() + nameOffset;
        const uint16_t count = readBE16(tbl + 2);
        const uint16_t stringStorageOff = readBE16(tbl + 4);
        if (6 + static_cast<size_t>(count) * 12 > nameLength) return {};

        std::wstring fallback;
        for (uint16_t i = 0; i < count; ++i) {
            const uint8_t* nr = tbl + 6 + static_cast<size_t>(i) * 12;
            const uint16_t platformID = readBE16(nr + 0);
            const uint16_t nameID = readBE16(nr + 6);
            const uint16_t len = readBE16(nr + 8);
            const uint16_t off = readBE16(nr + 10);
            if (nameID != 1) continue;
            if (static_cast<size_t>(stringStorageOff) + off + len > nameLength) continue;

            const uint8_t* strPtr = tbl + stringStorageOff + off;
            if (platformID == 3 || platformID == 0) {
                std::wstring result;
                result.reserve(len / 2);
                for (uint16_t j = 0; j + 1 < len; j += 2) {
                    result.push_back(static_cast<wchar_t>(readBE16(strPtr + j)));
                }
                if (!result.empty()) return result;
            } else if (platformID == 1 && fallback.empty()) {
                fallback.reserve(len);
                for (uint16_t j = 0; j < len; ++j) {
                    fallback.push_back(static_cast<wchar_t>(strPtr[j]));
                }
            }
        }
        return fallback;
    }

    std::wstring getFontName(int preset) {
        switch (preset) {
        case 1:
            return L"Consolas";
        case 2:
            return L"Georgia";
        case 3:
            return L"Impact";
        default:
            return L"Segoe UI";
        }
    }

    std::wstring expandNewlines(std::wstring const& input) {
        std::wstring out;
        out.reserve(input.size());
        for (size_t i = 0; i < input.size(); ++i) {
            if (input[i] == L'\\' && i + 1 < input.size() && input[i + 1] == L'n') {
                out.push_back(L'\n');
                ++i;
            } else {
                out.push_back(input[i]);
            }
        }
        // GDI's DrawTextW does not compose combining marks; normalize so Vietnamese (and other
        // decomposable scripts) use precomposed glyphs in the 3D rasterized/spans paths too.
        return util::NormalizeWideNfc(out);
    }

    UINT getGdiAlign(int preset) {
        switch (preset) {
        case 0:
            return DT_LEFT;
        case 2:
            return DT_RIGHT;
        default:
            return DT_CENTER;
        }
    }

    DWRITE_TEXT_ALIGNMENT getDWriteAlign(int preset) {
        switch (preset) {
        case 0:
            return DWRITE_TEXT_ALIGNMENT_LEADING;
        case 2:
            return DWRITE_TEXT_ALIGNMENT_TRAILING;
        default:
            return DWRITE_TEXT_ALIGNMENT_CENTER;
        }
    }

    int getResPx(int preset) {
        switch (preset) {
        case 1:
            return 48;
        case 2:
            return 64;
        case 3:
            return 96;
        case 4:
            return 128;
        default:
            return 24;
        }
    }

    void noOpImageDeleter(void*) {}

    struct CgImageBuffer {
        void (*deleter)(void*) = nullptr;
        uint8_t* data = nullptr;
        size_t byteSize = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 28; // DXGI_FORMAT_R8G8B8A8_UNORM (qword_150386808[3])
        uint8_t colorSpace = 1;
        uint8_t pad[3] {};
        uint32_t mipLevels = 1;
        uint32_t pad2 = 0;
    };
    static_assert(sizeof(CgImageBuffer) == 0x30);

    glm::mat4 buildBillboard(Vec3 const& relPos, float scale, bool faceCamera, float fixedYawDeg) {
        glm::vec3 forward;
        if (faceCamera) {
            glm::vec3 toCam(-relPos.x, -relPos.y, -relPos.z);
            float lenSq = toCam.x * toCam.x + toCam.y * toCam.y + toCam.z * toCam.z;
            forward = (lenSq > 1e-6f) ? (toCam / std::sqrt(lenSq)) : glm::vec3(0.f, 0.f, 1.f);
        } else {
            constexpr float kDegToRad = 3.14159265f / 180.f;
            float yawRad = fixedYawDeg * kDegToRad;
            forward = glm::vec3(std::sin(yawRad), 0.f, -std::cos(yawRad));
        }

        glm::vec3 worldUp(0.f, 1.f, 0.f);
        glm::vec3 right = glm::cross(worldUp, forward);
        float rightLenSq = right.x * right.x + right.y * right.y + right.z * right.z;
        if (rightLenSq < 1e-6f) {
            right = glm::vec3(1.f, 0.f, 0.f);
        } else {
            right /= std::sqrt(rightLenSq);
        }
        glm::vec3 up = glm::cross(forward, right);

        glm::mat4 m(1.f);
        m[0] = glm::vec4(right * scale, 0.f);
        m[1] = glm::vec4(-up * scale, 0.f);
        m[2] = glm::vec4(forward * scale, 0.f);
        m[3] = glm::vec4(relPos.x, relPos.y, relPos.z, 1.f);
        return m;
    }
}

TestCustomFont::TestCustomFont()
    : Module("test_custom_font", L"Test Custom Font",
             L"Tests custom Windows fonts in 2D (DirectWrite overlay) and 3D (depth-tested rasterized quads).", GAME) {
    mode.addEntry({ mode_2d, L"2D", L"DirectWrite overlay projected from 3D world position." });
    mode.addEntry({ mode_3d, L"3D", L"Depth-tested 3D rasterized spans using name_tag materials." });
    mode.addEntry({ mode_3d_textured, L"3D Textured",
                    L"Single smooth anti-aliased RGBA textured quad uploaded to TextureGroup." });
    addEnumSetting("mode", L"Mode", L"Choose 2D overlay or 3D world rendering.", mode);

    fontPreset.addEntry({ font_segoe, L"Segoe UI", L"Use Segoe UI." });
    fontPreset.addEntry({ font_consolas, L"Consolas", L"Use Consolas." });
    fontPreset.addEntry({ font_georgia, L"Georgia", L"Use Georgia." });
    fontPreset.addEntry({ font_impact, L"Impact", L"Use Impact." });
    fontPreset.addEntry({ font_custom, L"Custom (.ttf/.otf)", L"Use the uploaded custom font file." });
    addEnumSetting("fontPreset", L"Font", L"System or uploaded custom font to render.", fontPreset);

    addActionSetting("uploadFont", LocalizedString("uploadFont.name", L"Upload Font (.ttf/.otf)"),
                     LocalizedString("uploadFont.desc", L"Pick a .ttf or .otf font file from disk."),
                     [this]() { openFontPicker(); });
    addSetting("customText", L"Text", L"Custom text to display (use \\n for new lines).", customText);

    alignPreset.addEntry({ align_left, L"Left", L"Align text to the left." });
    alignPreset.addEntry({ align_center, L"Center", L"Center each line horizontally." });
    alignPreset.addEntry({ align_right, L"Right", L"Align text to the right." });
    std::get<EnumValue>(*alignPreset.getValue()).val = align_center;
    addEnumSetting("alignPreset", L"Alignment", L"Horizontal text alignment for multi-line text.", alignPreset);

    resPreset.addEntry({ res_24, L"24px", L"Low resolution (fewest quads)." });
    resPreset.addEntry({ res_48, L"48px", L"Medium resolution." });
    resPreset.addEntry({ res_64, L"64px", L"High resolution." });
    resPreset.addEntry({ res_96, L"96px", L"Very high resolution." });
    resPreset.addEntry({ res_128, L"128px", L"Ultra resolution (most quads)." });
    std::get<EnumValue>(*resPreset.getValue()).val = res_64;
    addEnumSetting("resPreset", L"3D Resolution", L"Rasterization height in 3D mode (same world size).", resPreset);

    addSliderSetting("scale3d", L"3D Scale", L"World scale in 3D mode.", scale3d, FloatValue(0.005f), FloatValue(0.08f),
                     FloatValue(0.005f));
    addSliderSetting("fontSize2d", L"2D Font Size", L"Font size in pixels for 2D mode.", fontSize2d, FloatValue(10.f),
                     FloatValue(64.f), FloatValue(2.f));
    addSetting("drawBackground", L"Draw Background", L"Render a dark quad behind the text.", drawBackground);
    addSetting("renderThrough", L"Render Through", L"In 3D mode, render through blocks.", renderThrough);
    addSetting("faceCamera", L"Face Player", L"In 3D mode, rotate toward the camera.", faceCamera);
    addSetting("textColor", L"Text Color", L"Foreground text color.", textColor);
    addSetting("bgColor", L"Background Color", L"Background color.", bgColor);

    listen<PreRenderLevelEvent>(static_cast<EventListenerFunc>(&TestCustomFont::onRender3d));
    listen<RenderOverlayEvent>(static_cast<EventListenerFunc>(&TestCustomFont::onRenderOverlay));
}

TestCustomFont::~TestCustomFont() {
    std::lock_guard<std::mutex> lock(customFontMutex);
    if (!customFontPath.empty()) {
        RemoveFontResourceExW(customFontPath.c_str(), FR_PRIVATE, nullptr);
    }
}

void TestCustomFont::onEnable() {
    hasAnchor = false;
    hasCamera = false;
}

std::wstring TestCustomFont::activeFontName() const {
    if (fontPreset.getSelectedKey() == font_custom) {
        std::lock_guard<std::mutex> lock(customFontMutex);
        if (!customFontFamily.empty()) return customFontFamily;
    }
    return getFontName(fontPreset.getSelectedKey());
}

void TestCustomFont::openFontPicker() {
    bool expected = false;
    if (!fontPickerOpen.compare_exchange_strong(expected, true)) return;

    std::thread([this]() {
        std::vector<wchar_t> selectedFile(32768);
        constexpr wchar_t fontFilter[] = L"Font Files (*.ttf;*.otf)\0*.ttf;*.otf\0All Files (*.*)\0*.*\0\0";

        OPENFILENAMEW dialog {};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = nullptr;
        dialog.lpstrFilter = fontFilter;
        dialog.lpstrFile = selectedFile.data();
        dialog.nMaxFile = static_cast<DWORD>(selectedFile.size());
        dialog.lpstrTitle = L"Choose a font file";
        dialog.Flags = OFN_DONTADDTORECENT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR |
                       OFN_PATHMUSTEXIST;

        if (GetOpenFileNameW(&dialog)) {
            std::wstring path(selectedFile.data());
            std::wstring family = readFontFamilyFromFile(path);
            int added = AddFontResourceExW(path.c_str(), FR_PRIVATE, nullptr);
            if (added > 0 && !family.empty()) {
                {
                    std::lock_guard<std::mutex> lock(customFontMutex);
                    if (!customFontPath.empty() && customFontPath != path) {
                        RemoveFontResourceExW(customFontPath.c_str(), FR_PRIVATE, nullptr);
                    }
                    customFontPath = std::move(path);
                    customFontFamily = family;
                }
                std::get<EnumValue>(*fontPreset.getValue()).val = font_custom;
                Logger::Info("TestCustomFont: loaded custom font '{}'", util::WStrToStr(family));
            } else {
                Logger::Warn("TestCustomFont: failed to load font '{}' (added={}, family='{}')",
                             util::WStrToStr(path), added, util::WStrToStr(family));
            }
        }
        fontPickerOpen.store(false);
    }).detach();
}

void TestCustomFont::rebuildGlyphCache(std::wstring const& text, std::wstring const& fontName, int resPx, int align) {
    cachedText = text;
    cachedFontName = fontName;
    cachedResPx = resPx;
    cachedAlign = align;
    cachedSpans.clear();
    cachedW = 0;
    cachedH = 0;
    if (text.empty()) return;

    HDC hdc = CreateCompatibleDC(nullptr);
    if (!hdc) return;

    HFONT hFont = CreateFontW(-resPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                              fontName.c_str());
    if (!hFont) {
        DeleteDC(hdc);
        return;
    }

    HGDIOBJ oldFont = SelectObject(hdc, hFont);
    RECT measureRc { 0, 0, 0, 0 };
    DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &measureRc, DT_CALCRECT | DT_NOPREFIX);
    const int w = std::clamp(static_cast<int>(measureRc.right - measureRc.left) + 4, 1, 4096);
    const int h = std::clamp(static_cast<int>(measureRc.bottom - measureRc.top) + 4, 1, 2048);

    BITMAPINFO bmi {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        HGDIOBJ oldBmp = SelectObject(hdc, dib);
        RECT rc { 0, 0, w, h };
        SetBkColor(hdc, 0x00000000);
        SetTextColor(hdc, 0x00FFFFFF);
        ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, &rc, nullptr, 0, nullptr);
        DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &rc, DT_NOPREFIX | getGdiAlign(align) | DT_TOP);

        const auto* pixels = static_cast<const uint32_t*>(bits);
        for (int y = 0; y < h; ++y) {
            int x = 0;
            while (x < w) {
                while (x < w && (pixels[y * w + x] & 0xFF) < 128) ++x;
                if (x >= w) break;
                int x0 = x;
                while (x < w && (pixels[y * w + x] & 0xFF) >= 128) ++x;
                cachedSpans.push_back({ y, x0, x });
            }
        }
        cachedW = w;
        cachedH = h;

        SelectObject(hdc, oldBmp);
        DeleteObject(dib);
    }

    SelectObject(hdc, oldFont);
    DeleteObject(hFont);
    DeleteDC(hdc);
}

void TestCustomFont::rebuildTexturedCache(std::wstring const& text, std::wstring const& fontName, int resPx, int align,
                                          void* textureGroup) {
    const auto t0 = std::chrono::steady_clock::now();
    cachedTexText = text;
    cachedTexFontName = fontName;
    cachedTexResPx = resPx;
    cachedTexAlign = align;
    cachedTexW = 0;
    cachedTexH = 0;
    cachedBedrockTex = nullptr;
    cachedRgba.clear();

    if (!textureGroup || text.empty()) return;
    if (!Signatures::TextureGroup_uploadTexture.result || !Signatures::ResourceLocation_ctor.result) {
        Logger::Warn("TestCustomFont: missing TextureGroup_uploadTexture or ResourceLocation_ctor signature");
        return;
    }

    HDC hdc = CreateCompatibleDC(nullptr);
    if (!hdc) return;

    HFONT hFont = CreateFontW(-resPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, fontName.c_str());
    if (!hFont) {
        DeleteDC(hdc);
        return;
    }

    HGDIOBJ oldFont = SelectObject(hdc, hFont);
    RECT measureRc { 0, 0, 0, 0 };
    DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &measureRc, DT_CALCRECT | DT_NOPREFIX);
    const int w = std::clamp(static_cast<int>(measureRc.right - measureRc.left) + 8, 1, 4096);
    const int h = std::clamp(static_cast<int>(measureRc.bottom - measureRc.top) + 4, 1, 2048);

    BITMAPINFO bmi {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        HGDIOBJ oldBmp = SelectObject(hdc, dib);
        RECT rc { 4, 2, w - 4, h - 2 };
        RECT fullRc { 0, 0, w, h };
        SetBkColor(hdc, 0x00000000);
        SetTextColor(hdc, 0x00FFFFFF);
        ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, &fullRc, nullptr, 0, nullptr);
        DrawTextW(hdc, text.c_str(), static_cast<int>(text.size()), &rc, DT_NOPREFIX | getGdiAlign(align) | DT_TOP);

        cachedRgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        const auto* src = static_cast<const uint32_t*>(bits);
        for (int i = 0; i < w * h; ++i) {
            const uint8_t alpha = static_cast<uint8_t>(src[i] & 0xFF);
            cachedRgba[static_cast<size_t>(i) * 4 + 0] = 255;
            cachedRgba[static_cast<size_t>(i) * 4 + 1] = 255;
            cachedRgba[static_cast<size_t>(i) * 4 + 2] = 255;
            cachedRgba[static_cast<size_t>(i) * 4 + 3] = alpha;
        }
        cachedTexW = w;
        cachedTexH = h;

        SelectObject(hdc, oldBmp);
        DeleteObject(dib);
    }

    SelectObject(hdc, oldFont);
    DeleteObject(hFont);
    DeleteDC(hdc);

    if (cachedRgba.empty()) return;

    // Reuse a single SSO-sized ResourceLocation name so TextureGroup::uploadTexture calls sub_144B48110 to release
    // the previous GPU texture in-place (prevents map/GPU texture leaks and avoids heap allocation in resLoc).
    constexpr std::string_view resName { "lume/cfont" };
    std::string_view resView { resName };
    alignas(8) uint8_t resLoc[0x38] {};
    using ResCtorFn = void (*)(void*, std::string_view*);
    reinterpret_cast<ResCtorFn>(Signatures::ResourceLocation_ctor.result)(resLoc, &resView);

    CgImageBuffer img {};
    img.deleter = &noOpImageDeleter;
    img.data = cachedRgba.data();
    img.byteSize = cachedRgba.size();
    img.width = static_cast<uint32_t>(cachedTexW);
    img.height = static_cast<uint32_t>(cachedTexH);
    img.format = 28; // DXGI_FORMAT_R8G8B8A8_UNORM
    img.colorSpace = 1;
    img.mipLevels = 1;

    using UploadFn = void* (*)(void*, void*, CgImageBuffer*);
    cachedBedrockTex = reinterpret_cast<UploadFn>(Signatures::TextureGroup_uploadTexture.result)(textureGroup, resLoc,
                                                                                                 &img);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    Logger::Info("TestCustomFont: uploaded '{}' ({}x{}) -> {} ({} ms)", resName, cachedTexW, cachedTexH,
                 cachedBedrockTex ? "OK" : "NULL", ms);
}

void TestCustomFont::onRender3d(Event& evG) {
    auto& ev = reinterpret_cast<PreRenderLevelEvent&>(evG);
    auto* client = SDK::ClientInstance::get();
    auto* screenCtx = ev.getScreenContext();
    auto* renderer = ev.getLevelRenderer();
    auto* lrp = renderer ? renderer->getLevelRendererPlayer() : nullptr;
    if (!client || !screenCtx || !screenCtx->matrix || !lrp) return;

    Vec3 const& origin = lrp->getOrigin();
    if (!hasAnchor) {
        if (auto* player = client->getLocalPlayer()) {
            constexpr float kPi = 3.14159265f;
            float yawDeg = player->getRot().y;
            float yawRad = yawDeg * (kPi / 180.f);
            anchorPos = { origin.x - std::sin(yawRad) * 3.f, origin.y, origin.z + std::cos(yawRad) * 3.f };
            anchorYaw = yawDeg;
            hasAnchor = true;
        }
    }

    auto* matrixPtr = screenCtx->matrix;
    auto* viewTop = matrixPtr->getViewMatrixTop();
    auto* projTop = matrixPtr->getProjectionMatrixTop();
    if (viewTop && projTop) {
        lastOrigin = origin;
        lastViewProj = (*projTop) * (*viewTop);
        hasCamera = true;
    }

    const int selectedMode = mode.getSelectedKey();
    if (selectedMode != mode_3d && selectedMode != mode_3d_textured) return;

    const std::wstring text = expandNewlines(std::get<TextValue>(customText).str);
    const std::wstring fontName = activeFontName();
    const int resPx = getResPx(resPreset.getSelectedKey());
    const int align = alignPreset.getSelectedKey();

    glm::mat4* worldTop = matrixPtr->getWorldMatrixTop();
    if (!worldTop || !screenCtx->tess || text.empty()) return;

    Color savedShader { 1.f, 1.f, 1.f, 1.f };
    const bool hasShader = (screenCtx->shaderColor != nullptr);
    if (hasShader) savedShader = *screenCtx->shaderColor;

    auto bgZFor = [&](int res) -> float {
        const float sep = 0.5f * (static_cast<float>(res) / 24.f);
        if (!std::get<BoolValue>(faceCamera)) {
            constexpr float kDegToRad = 3.14159265f / 180.f;
            const float yawRad = anchorYaw * kDegToRad;
            const float fwdX = std::sin(yawRad);
            const float fwdZ = -std::cos(yawRad);
            const Vec3 rel = anchorPos - origin;
            if (rel.x * fwdX + rel.z * fwdZ > 0.f) return sep;
        }
        return -sep;
    };

    if (selectedMode == mode_3d_textured) {
        auto* fontRepo = client->minecraftGame ? client->minecraftGame->getFontRepository() : nullptr;
        auto* font = fontRepo ? fontRepo->getMinecraftFont() : nullptr;
        void* texGroup = font ? *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(font) + 0x238) : nullptr;
        if (!texGroup) return;

        if (cachedTexText != text || cachedTexFontName != fontName || cachedTexResPx != resPx ||
            cachedTexAlign != align || !cachedBedrockTex ||
            cachedTexGeneration != PackChanger::resourceGeneration()) {
            rebuildTexturedCache(text, fontName, resPx, align, texGroup);
            cachedTexGeneration = PackChanger::resourceGeneration();
        }
        if (!cachedBedrockTex || cachedTexW <= 0 || cachedTexH <= 0) return;

        SDK::MaterialPtr* bgMat = std::get<BoolValue>(renderThrough) ? SDK::MaterialPtr::getNameTag()
                                                                     : SDK::MaterialPtr::getNameTagDepthTested();
        SDK::MaterialPtr* textMat = std::get<BoolValue>(renderThrough) ? SDK::MaterialPtr::getNameTagText()
                                                                       : SDK::MaterialPtr::getNameTagTextDepthTested();
        if (!bgMat || !textMat) return;

        const float normScale = std::get<FloatValue>(scale3d) * (24.f / static_cast<float>(cachedTexResPx));
        const glm::mat4 saved = *worldTop;
        *worldTop = saved * buildBillboard(anchorPos - origin, normScale, std::get<BoolValue>(faceCamera), anchorYaw);
        matrixPtr->markWorldMatrixDirty();

        auto* tess = screenCtx->tess;
        const float halfW = static_cast<float>(cachedTexW) * 0.5f;
        const float halfH = static_cast<float>(cachedTexH) * 0.5f;

        if (std::get<BoolValue>(drawBackground)) {
            auto bg = std::get<ColorValue>(bgColor).getMainColor();
            if (bg.a > 0.f) {
                if (hasShader) *screenCtx->shaderColor = { bg.r, bg.g, bg.b, bg.a };
                const float pad = 4.f * (static_cast<float>(cachedTexResPx) / 24.f);
                const float bgZ = bgZFor(cachedTexResPx);
                tess->begin(SDK::Primitive::Quad, 4);
                tess->color(bg.r, bg.g, bg.b, bg.a);
                tess->vertex(-halfW - pad, -halfH - pad, bgZ);
                tess->vertex(halfW + pad, -halfH - pad, bgZ);
                tess->vertex(halfW + pad, halfH + pad, bgZ);
                tess->vertex(-halfW - pad, halfH + pad, bgZ);
                SDK::MeshHelpers::renderMeshImmediately(screenCtx, tess, bgMat);
            }
        }

        auto fg = std::get<ColorValue>(textColor).getMainColor();
        if (hasShader) *screenCtx->shaderColor = { fg.r, fg.g, fg.b, fg.a };
        tess->begin(SDK::Primitive::Quad, 4);
        tess->color(fg.r, fg.g, fg.b, fg.a);
        tess->tex(0.f, 0.f);
        tess->vertex(-halfW, -halfH, 0.f);
        tess->tex(1.f, 0.f);
        tess->vertex(halfW, -halfH, 0.f);
        tess->tex(1.f, 1.f);
        tess->vertex(halfW, halfH, 0.f);
        tess->tex(0.f, 1.f);
        tess->vertex(-halfW, halfH, 0.f);
        SDK::MeshHelpers::renderMeshImmediately(screenCtx, tess, textMat, cachedBedrockTex);

        if (hasShader) *screenCtx->shaderColor = savedShader;
        *worldTop = saved;
        matrixPtr->markWorldMatrixDirty();
        return;
    }

    if (cachedText != text || cachedFontName != fontName || cachedResPx != resPx || cachedAlign != align) {
        rebuildGlyphCache(text, fontName, resPx, align);
    }
    if (cachedSpans.empty()) return;

    SDK::MaterialPtr* bgMat =
        std::get<BoolValue>(renderThrough) ? SDK::MaterialPtr::getNameTag() : SDK::MaterialPtr::getNameTagDepthTested();
    if (!bgMat) return;

    // Normalize scale so higher rasterization resolutions keep the same world size.
    const float normScale = std::get<FloatValue>(scale3d) * (24.f / static_cast<float>(cachedResPx));
    const glm::mat4 saved = *worldTop;
    *worldTop = saved * buildBillboard(anchorPos - origin, normScale, std::get<BoolValue>(faceCamera), anchorYaw);
    matrixPtr->markWorldMatrixDirty();

    auto* tess = screenCtx->tess;
    const float halfW = static_cast<float>(cachedW) * 0.5f;
    const float halfH = static_cast<float>(cachedH) * 0.5f;

    if (std::get<BoolValue>(drawBackground)) {
        auto bg = std::get<ColorValue>(bgColor).getMainColor();
        if (bg.a > 0.f) {
            if (hasShader) *screenCtx->shaderColor = { bg.r, bg.g, bg.b, bg.a };
            const float pad = 4.f * (static_cast<float>(cachedResPx) / 24.f);
            const float bgZ = bgZFor(cachedResPx);
            tess->begin(SDK::Primitive::Quad, 4);
            tess->color(bg.r, bg.g, bg.b, bg.a);
            tess->vertex(-halfW - pad, -halfH - pad, bgZ);
            tess->vertex(halfW + pad, -halfH - pad, bgZ);
            tess->vertex(halfW + pad, halfH + pad, bgZ);
            tess->vertex(-halfW - pad, halfH + pad, bgZ);
            SDK::MeshHelpers::renderMeshImmediately(screenCtx, tess, bgMat);
        }
    }

    auto fg = std::get<ColorValue>(textColor).getMainColor();
    if (hasShader) *screenCtx->shaderColor = { fg.r, fg.g, fg.b, fg.a };
    tess->begin(SDK::Primitive::Quad, static_cast<int>(cachedSpans.size() * 4));
    tess->color(fg.r, fg.g, fg.b, fg.a);
    for (auto const& s : cachedSpans) {
        float x0 = static_cast<float>(s.x0) - halfW;
        float x1 = static_cast<float>(s.x1) - halfW;
        float y0 = static_cast<float>(s.y) - halfH;
        float y1 = y0 + 1.f;
        tess->vertex(x0, y0, 0.f);
        tess->vertex(x1, y0, 0.f);
        tess->vertex(x1, y1, 0.f);
        tess->vertex(x0, y1, 0.f);
    }
    SDK::MeshHelpers::renderMeshImmediately(screenCtx, tess, bgMat);

    if (hasShader) *screenCtx->shaderColor = savedShader;
    *worldTop = saved;
    matrixPtr->markWorldMatrixDirty();
}

void TestCustomFont::onRenderOverlay(Event& evG) {
    if (mode.getSelectedKey() != mode_2d || !hasAnchor || !hasCamera) return;

    auto& ev = reinterpret_cast<RenderOverlayEvent&>(evG);
    auto* ctx = ev.getDeviceContext();
    if (!ctx) return;

    const D2D1_SIZE_F size = ctx->GetSize();
    const Vec3 rel = anchorPos - lastOrigin;
    const glm::vec4 clip = lastViewProj * glm::vec4(rel.x, rel.y, rel.z, 1.f);
    if (clip.w < 0.1f) return;

    const float ndcX = clip.x / clip.w;
    const float ndcY = clip.y / clip.w;
    const float sx = (ndcX + 1.f) * 0.5f * size.width;
    const float sy = (1.f - ndcY) * 0.5f * size.height;

    const std::wstring text = expandNewlines(std::get<TextValue>(customText).str);
    if (text.empty()) return;

    const std::wstring fontName = activeFontName();
    const float fontSize = std::get<FloatValue>(fontSize2d);
    if (!cachedFormat || cachedD2DFontName != fontName || std::fabs(cachedD2DFontSize - fontSize) > 0.01f) {
        cachedFormat.Reset();
        auto* dwrite = Latite::getRenderer().getDWriteFactory();
        if (!dwrite) return;
        dwrite->CreateTextFormat(fontName.c_str(), nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, fontSize, L"en-us", &cachedFormat);
        if (!cachedFormat) return;
        cachedFormat->SetTextAlignment(getDWriteAlign(alignPreset.getSelectedKey()));
        cachedFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        cachedD2DFontName = fontName;
        cachedD2DFontSize = fontSize;
    } else {
        cachedFormat->SetTextAlignment(getDWriteAlign(alignPreset.getSelectedKey()));
    }

    ComPtr<ID2D1SolidColorBrush> brush;
    const auto fg = std::get<ColorValue>(textColor).getMainColor();
    size_t lineCount = 1;
    size_t maxLineLen = 0;
    size_t curLen = 0;
    for (wchar_t ch : text) {
        if (ch == L'\n') {
            ++lineCount;
            maxLineLen = std::max(maxLineLen, curLen);
            curLen = 0;
        } else {
            ++curLen;
        }
    }
    maxLineLen = std::max(maxLineLen, curLen);
    const float halfW = std::max(fontSize * 2.f, fontSize * 0.35f * static_cast<float>(maxLineLen));
    const float halfH = fontSize * 0.75f * static_cast<float>(lineCount) + fontSize * 0.25f;
    const D2D1_RECT_F rc = D2D1::RectF(sx - halfW, sy - halfH, sx + halfW, sy + halfH);

    if (std::get<BoolValue>(drawBackground)) {
        const auto bg = std::get<ColorValue>(bgColor).getMainColor();
        if (bg.a > 0.f && SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(bg.r, bg.g, bg.b, bg.a), &brush))) {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(rc, 4.f, 4.f), brush.Get());
            brush.Reset();
        }
    }

    if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(fg.r, fg.g, fg.b, fg.a), &brush))) {
        ctx->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), cachedFormat.Get(), rc, brush.Get());
    }
}
