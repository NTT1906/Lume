#include "pch.h"
#include "Text3D.h"
#include "mc/common/client/gui/Font.h"
#include "mc/common/client/renderer/MaterialPtr.h"
#include "mc/common/client/renderer/MeshUtils.h"
#include "mc/common/client/renderer/Tessellator.h"
#include "mc/common/client/renderer/screen/ScreenContext.h"
#include <algorithm>
#include <cmath>
#include <glm/gtc/matrix_transform.hpp>

namespace {
    glm::vec3 crossSafe(glm::vec3 const& a, glm::vec3 const& b) {
        return glm::cross(a, b);
    }

    glm::mat4 buildBillboardMatrix(Vec3 const& relPos, float scale, bool faceCamera, float fixedYawDeg) {
        glm::vec3 forward;
        if (faceCamera) {
            glm::vec3 toCam(-relPos.x, -relPos.y, -relPos.z);
            float lenSq = toCam.x * toCam.x + toCam.y * toCam.y + toCam.z * toCam.z;
            forward = (lenSq > 1e-6f) ? (toCam / std::sqrt(lenSq)) : glm::vec3(0.f, 0.f, 1.f);
        } else {
            // Fixed upright orientation facing opposite the player's look yaw so text reads cleanly when placed.
            constexpr float kDegToRad = 3.14159265f / 180.f;
            float yawRad = fixedYawDeg * kDegToRad;
            forward = glm::vec3(std::sin(yawRad), 0.f, -std::cos(yawRad));
        }

        glm::vec3 worldUp(0.f, 1.f, 0.f);
        glm::vec3 right = crossSafe(worldUp, forward);
        float rightLenSq = right.x * right.x + right.y * right.y + right.z * right.z;
        if (rightLenSq < 1e-6f) {
            right = glm::vec3(1.f, 0.f, 0.f);
        } else {
            right /= std::sqrt(rightLenSq);
        }
        glm::vec3 up = crossSafe(forward, right);

        // Negate Y so Font's downward pixel coordinates map upright in world space.
        glm::mat4 model(1.f);
        model[0] = glm::vec4(right * scale, 0.f);
        model[1] = glm::vec4(-up * scale, 0.f);
        model[2] = glm::vec4(forward * scale, 0.f);
        model[3] = glm::vec4(relPos.x, relPos.y, relPos.z, 1.f);
        return model;
    }
}

void Text3D::draw(SDK::ScreenContext* screenContext, SDK::Font* font, Vec3 const& worldPos, Vec3 const& cameraOrigin,
                  std::vector<std::string_view> const& lines, Options const& options) {
    if (!screenContext || !font || !screenContext->matrix || lines.empty()) return;

    auto* matrixPtr = screenContext->matrix;
    glm::mat4* top = matrixPtr->getWorldMatrixTop();
    if (!top) return;

    SDK::MaterialPtr* textMat = options.renderThrough ? SDK::MaterialPtr::getNameTagText()
                                                      : SDK::MaterialPtr::getNameTagTextDepthTested();
    if (!textMat) return;

    const glm::mat4 saved = *top;
    const Vec3 relPos = worldPos - cameraOrigin;
    *top = saved * buildBillboardMatrix(relPos, options.scale, options.faceCamera, options.fixedYawDeg);
    matrixPtr->markWorldMatrixDirty();

    Color savedShaderColor { 1.f, 1.f, 1.f, 1.f };
    const bool hasShaderColor = (screenContext->shaderColor != nullptr);
    if (hasShaderColor) {
        savedShaderColor = *screenContext->shaderColor;
        *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    }

    // BitmapFont has no OpenType shaping/combining-mark placement. NFD text (e.g. Vietnamese
    // typed with decomposed accents) renders the base letters but silently drops combining marks.
    // Normalize to NFC so precomposed glyphs from the glyph pages are used instead.
    std::vector<std::string> ownedLines;
    std::vector<std::string_view> normalizedLines;
    ownedLines.reserve(lines.size());
    normalizedLines.reserve(lines.size());
    for (auto const& line : lines) {
        const bool ascii = std::all_of(line.begin(), line.end(), [](unsigned char ch) { return ch < 0x80; });
        if (ascii) {
            normalizedLines.push_back(line);
        } else {
            ownedLines.push_back(util::NormalizeUtf8Nfc(line));
            normalizedLines.push_back(ownedLines.back());
        }
    }

    const float lineHeight = font->getLineHeight() * options.lineSpacing;
    float maxWidth = 0.f;
    std::vector<float> widths;
    widths.reserve(normalizedLines.size());
    for (auto const& line : normalizedLines) {
        float w = static_cast<float>(font->getLineLength(line, 1.f, false));
        widths.push_back(w);
        maxWidth = std::max(maxWidth, w);
    }

    const float totalHeight = static_cast<float>(lines.size()) * lineHeight;
    const float startY = -totalHeight * 0.5f;

    if (options.drawBackground && screenContext->tess && options.bgColor.a > 0.f) {
        SDK::MaterialPtr* bgMat =
            options.renderThrough ? SDK::MaterialPtr::getNameTag() : SDK::MaterialPtr::getNameTagDepthTested();
        if (bgMat) {
            if (hasShaderColor) {
                *screenContext->shaderColor = options.bgColor;
            }

            const float left = (options.centered ? -maxWidth * 0.5f : 0.f) - options.paddingX;
            const float right = (options.centered ? maxWidth * 0.5f : maxWidth) + options.paddingX;
            const float topY = startY - options.paddingY;
            const float bottomY = startY + totalHeight + options.paddingY;

            // Keep the background behind the text from both front and back views, with enough separation
            // in world units to prevent depth-buffer z-fighting.
            float z = -0.5f;
            if (!options.faceCamera) {
                constexpr float kDegToRad = 3.14159265f / 180.f;
                const float yawRad = options.fixedYawDeg * kDegToRad;
                const float fwdX = std::sin(yawRad);
                const float fwdZ = -std::cos(yawRad);
                if (relPos.x * fwdX + relPos.z * fwdZ > 0.f) z = 0.5f;
            }

            auto* tess = screenContext->tess;
            tess->begin(SDK::Primitive::Quad, 4);
            tess->color(options.bgColor.r, options.bgColor.g, options.bgColor.b, options.bgColor.a);
            tess->vertex(left, topY, z);
            tess->vertex(right, topY, z);
            tess->vertex(right, bottomY, z);
            tess->vertex(left, bottomY, z);
            SDK::MeshHelpers::renderMeshImmediately(screenContext, tess, bgMat);

            if (hasShaderColor) {
                *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
            }
        }
    }

    for (size_t i = 0; i < normalizedLines.size(); ++i) {
        const float x = options.centered ? -widths[i] * 0.5f : 0.f;
        const float y = startY + static_cast<float>(i) * lineHeight;
        font->drawTransformed(screenContext, normalizedLines[i], x, y, options.textColor, false, options.shadow, false,
                              textMat);
    }

    if (hasShaderColor) {
        *screenContext->shaderColor = savedShaderColor;
    }

    *top = saved;
    matrixPtr->markWorldMatrixDirty();
}

void Text3D::draw(SDK::ScreenContext* screenContext, SDK::Font* font, Vec3 const& worldPos, Vec3 const& cameraOrigin,
                  std::string_view text, Options const& options) {
    draw(screenContext, font, worldPos, cameraOrigin, std::vector<std::string_view> { text }, options);
}
