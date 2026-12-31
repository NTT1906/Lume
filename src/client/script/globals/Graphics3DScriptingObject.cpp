#include "pch.h"
#include "Graphics3DScriptingObject.h"
#include <mc/common/client/renderer/MeshUtils.h>
#include <mc/common/client/renderer/MaterialPtr.h>
#include <client/script/class/classes/JsColor.h>
#include <client/script/class/classes/JsVec3.h>

namespace {
    constexpr float kDefaultRibbonThickness = 0.04f;

    Vec3 crossVec3(Vec3 const& a, Vec3 const& b) {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    void emitRibbonQuad(SDK::Tessellator* tess, Vec3 const& p0, Vec3 const& p1, Vec3 const& p2, Vec3 const& p3,
                        Color const& startCol, Color const& endCol) {
        // Submit both sides so the ribbon remains visible regardless of back-face culling.
        tess->color(startCol);
        tess->vertex(p0.x, p0.y, p0.z);
        tess->color(startCol);
        tess->vertex(p1.x, p1.y, p1.z);
        tess->color(endCol);
        tess->vertex(p2.x, p2.y, p2.z);
        tess->color(endCol);
        tess->vertex(p3.x, p3.y, p3.z);

        tess->color(endCol);
        tess->vertex(p3.x, p3.y, p3.z);
        tess->color(endCol);
        tess->vertex(p2.x, p2.y, p2.z);
        tess->color(startCol);
        tess->vertex(p1.x, p1.y, p1.z);
        tess->color(startCol);
        tess->vertex(p0.x, p0.y, p0.z);
    }
}

void Graphics3DScriptingObject::initialize(JsContextRef ctx, JsValueRef parentObj) {
    Chakra::DefineFunc(object, setColorCallback, L"setColor", this);
    Chakra::DefineFunc(object, setColorsCallback, L"setColors", this);
    Chakra::DefineFunc(object, drawLineCallback, L"drawLine", this);
    Chakra::DefineFunc(object, drawTriangleCallback, L"drawTriangle", this);
    Chakra::DefineFunc(object, drawQuadCallback, L"drawQuad", this);
    Chakra::DefineFunc(object, drawRibbonCallback, L"drawRibbon", this);
    Chakra::DefineFunc(object, finishCallback, L"finish", this);
}

void Graphics3DScriptingObject::onRenderLevel(Event& evG) {
    auto& ev = reinterpret_cast<RenderLevelEvent&>(evG);

    screenContext = ev.getScreenContext();
    levelRenderer = ev.getLevelRenderer();

    *screenContext->shaderColor = { 1.f, 1.f, 1.f, 1.f };
    auto origin = levelRenderer->getLevelRendererPlayer()->getOrigin();
    auto tess = screenContext->tess;

    for (auto& command : commands) {
        auto* material = command.renderThrough ? SDK::MaterialPtr::getSelectionBoxMaterial()
                                               : SDK::MaterialPtr::getUIColor();

        if (!command.vertexBuffer.empty()) {
            tess->begin(command.primitive, command.vertexBuffer.size());

            for (auto& vertex : command.vertexBuffer) {
                tess->color(vertex.color);
                tess->vertex(vertex.position.x - origin.x, vertex.position.y - origin.y, vertex.position.z - origin.z);
            }

            SDK::MeshHelpers::renderMeshImmediately(screenContext, tess, material);
        }

        if (!command.ribbons.empty()) {
            tess->begin(SDK::Primitive::Quad, command.ribbons.size() * 8);

            for (auto& ribbon : command.ribbons) {
                Vec3 a = ribbon.start - origin;
                Vec3 b = ribbon.end - origin;
                Vec3 delta = b - a;
                float length = delta.magnitude();
                if (length <= 0.0001f) continue;

                Vec3 dir = delta * (1.f / length);
                Vec3 midpoint = (a + b) * 0.5f;
                Vec3 side = crossVec3(dir, midpoint);
                float sideLength = side.magnitude();

                if (sideLength <= 0.0001f) {
                    side = crossVec3(dir, { 0.f, 1.f, 0.f });
                    sideLength = side.magnitude();
                    if (sideLength <= 0.0001f) {
                        side = crossVec3(dir, { 1.f, 0.f, 0.f });
                        sideLength = side.magnitude();
                        if (sideLength <= 0.0001f) continue;
                    }
                }

                side = side * (ribbon.halfThickness / sideLength);
                Vec3 extension = dir * ribbon.halfThickness;

                Vec3 startExt = a - extension;
                Vec3 endExt = b + extension;

                emitRibbonQuad(tess, startExt + side, startExt - side, endExt - side, endExt + side,
                               ribbon.startColor, ribbon.endColor);
            }

            SDK::MeshHelpers::renderMeshImmediately(screenContext, tess, material);
        }
    }

    commands.clear();
}

JsValueRef Graphics3DScriptingObject::drawLineCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                       unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyArgCount(argCount, 3)) return JS_INVALID_REFERENCE;
    if (!Chakra::VerifyParameters({ { arguments[1], JsObject }, { arguments[2], JsObject } }))
        return JS_INVALID_REFERENCE;
    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);
    obj->currentCommand.primitive = SDK::Primitive::LineList;

    auto p1 = JsVec3::ToVec3(arguments[1]);
    auto p2 = JsVec3::ToVec3(arguments[2]);

    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[0]), p1 });
    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[1]), p2 });

    return Chakra::GetUndefined();
}

JsValueRef Graphics3DScriptingObject::drawTriangleCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                           unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyArgCount(argCount, 4)) return JS_INVALID_REFERENCE;
    if (!Chakra::VerifyParameters(
            { { arguments[1], JsObject }, { arguments[2], JsObject }, { arguments[3], JsObject } }))
        return JS_INVALID_REFERENCE;
    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);
    obj->currentCommand.primitive = SDK::Primitive::Trianglestrip;

    auto p1 = JsVec3::ToVec3(arguments[1]);
    auto p2 = JsVec3::ToVec3(arguments[2]);
    auto p3 = JsVec3::ToVec3(arguments[3]);

    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[0]), p1 });
    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[1]), p2 });
    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[2]), p3 });

    return Chakra::GetUndefined();
}

JsValueRef Graphics3DScriptingObject::drawQuadCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                       unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyArgCount(argCount, 5)) return JS_INVALID_REFERENCE;
    if (!Chakra::VerifyParameters(
            { { arguments[1], JsObject }, { arguments[2], JsObject }, { arguments[3], JsObject } }))
        return JS_INVALID_REFERENCE;
    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);
    obj->currentCommand.primitive = SDK::Primitive::Quad;

    auto p1 = JsVec3::ToVec3(arguments[1]);
    auto p2 = JsVec3::ToVec3(arguments[2]);
    auto p3 = JsVec3::ToVec3(arguments[3]);
    auto p4 = JsVec3::ToVec3(arguments[4]);

    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[0]), p1 });
    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[1]), p2 });
    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[2]), p3 });
    obj->currentCommand.vertexBuffer.push_back(Vertex { obj->primaryColor.value_or(obj->colors[3]), p4 });

    return Chakra::GetUndefined();
}

JsValueRef Graphics3DScriptingObject::drawRibbonCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                         unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyArgCount(argCount, 3, true, true)) return JS_INVALID_REFERENCE;
    if (!Chakra::VerifyParameters({ { arguments[1], JsObject },
                                    { arguments[2], JsObject },
                                    { Chakra::TryGet(arguments, argCount, 3), JsNumber, true } }))
        return JS_INVALID_REFERENCE;

    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);
    auto start = JsVec3::ToVec3(arguments[1]);
    auto end = JsVec3::ToVec3(arguments[2]);

    float thickness = kDefaultRibbonThickness;
    if (auto val = Chakra::TryGet(arguments, argCount, 3)) {
        thickness = Chakra::GetNumber(val);
    }
    if (thickness <= 0.f) return Chakra::GetUndefined();

    obj->currentCommand.ribbons.push_back(Ribbon {
        start,
        end,
        obj->primaryColor.value_or(obj->colors[0]),
        obj->primaryColor.value_or(obj->colors[1]),
        thickness * 0.5f,
    });

    return Chakra::GetUndefined();
}

JsValueRef Graphics3DScriptingObject::finishCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                     unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyParameters({ { Chakra::TryGet(arguments, argCount, 1), JsBoolean, true } }))
        return JS_INVALID_REFERENCE;

    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);
    auto val = Chakra::TryGet(arguments, argCount, 1);

    if (val) {
        obj->currentCommand.renderThrough = !Chakra::GetBool(val);
    }
    obj->commands.push_back(obj->currentCommand);
    obj->currentCommand.reset();

    return Chakra::GetUndefined();
}

JsValueRef Graphics3DScriptingObject::setColorCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                       unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyArgCount(argCount, 2)) return JS_INVALID_REFERENCE;
    if (!Chakra::VerifyParameters({ { arguments[1], JsObject } })) return JS_INVALID_REFERENCE;
    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);

    auto col = JsColor::ToColor(arguments[1]);
    obj->primaryColor = col;

    return Chakra::GetUndefined();
}

JsValueRef Graphics3DScriptingObject::setColorsCallback(JsValueRef callee, bool isConstructor, JsValueRef* arguments,
                                                        unsigned short argCount, void* callbackState) {
    if (!Chakra::VerifyArgCount(argCount, 5)) return JS_INVALID_REFERENCE;
    if (!Chakra::VerifyParameters({ { arguments[1], JsObject } })) return JS_INVALID_REFERENCE;

    auto obj = reinterpret_cast<Graphics3DScriptingObject*>(callbackState);

    auto col = JsColor::ToColor(arguments[1]);
    auto col1 = JsColor::ToColor(arguments[2]);
    auto col2 = JsColor::ToColor(arguments[3]);
    auto col3 = JsColor::ToColor(arguments[4]);
    obj->primaryColor = std::nullopt;
    obj->colors = { col, col1, col2, col3 };

    return Chakra::GetUndefined();
}
