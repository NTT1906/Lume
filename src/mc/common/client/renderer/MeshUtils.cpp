#include "pch.h"
#include "MeshUtils.h"
#include "mc/Addresses.h"
#include <cstdint>
#include <cstring>

namespace {
    uintptr_t resolveRelCall(uintptr_t fnBase, size_t callOff) {
        if (!fnBase) return 0;
        const auto callAddr = fnBase + callOff;
        if (*reinterpret_cast<const uint8_t*>(callAddr) != 0xE8) return 0;
        int32_t rel = 0;
        std::memcpy(&rel, reinterpret_cast<const void*>(callAddr + 1), sizeof(rel));
        return callAddr + 5 + rel;
    }

    struct MeshTextureSlot {
        void* texPtr = nullptr;
        void* texCtrl = nullptr;
        uint8_t pad[0x10] {};
        uint8_t slotType = 0;
        uint8_t pad2[0x07] {};
    };
    static_assert(sizeof(MeshTextureSlot) == 0x28);

    struct MeshTextureList {
        MeshTextureSlot slots[8] {};
        size_t count = 0;
    };
    static_assert(sizeof(MeshTextureList) == 0x148);
}

void SDK::MeshHelpers::renderMeshImmediately(class ScreenContext* scn, class Tessellator* tess,
                                             class MaterialPtr* material) {
    char pad[0x58] {};
    using func_t = void (*)(ScreenContext*, Tessellator*, MaterialPtr*, char*);
    return reinterpret_cast<func_t>(Signatures::MeshHelpers_renderMeshImmediately.result)(scn, tess, material, pad);
}

void SDK::MeshHelpers::renderMeshImmediately(class ScreenContext* scn, class Tessellator* tess,
                                             class MaterialPtr* material, void* textureSharedPtr) {
    if (!scn || !tess || !material || !textureSharedPtr) return;
    const uintptr_t base = Signatures::MeshHelpers_renderMeshImmediately.result;
    if (!base) return;

    // Offsets verified in MeshHelpers::renderMeshImmediately (1.26.70 @ 0x145DF4B80).
    static const uintptr_t fnEnd = resolveRelCall(base, 0x7A);
    static const uintptr_t fnRender = resolveRelCall(base, 0xBC);
    static const uintptr_t fnMeshDtor = resolveRelCall(base, 0xC9);
    static const uintptr_t fnClear = resolveRelCall(base, 0xF1);
    if (!fnEnd || !fnRender || !fnMeshDtor || !fnClear) return;

    // mce::Tessellator::mIsFormatFixed / mNoColor / mMeshData reset
    auto* tessBytes = reinterpret_cast<uint8_t*>(tess);
    if (tessBytes[597] != 0) return;

    alignas(16) uint8_t meshBuf[664] {};
    std::string_view label { "RenderMeshImmediately" };
    using EndFn = void (*)(Tessellator*, void*, int, std::string_view*, uint16_t);
    reinterpret_cast<EndFn>(fnEnd)(tess, meshBuf, 2, &label, 0);
    meshBuf[656] = 0;

    MeshTextureList texList {};
    auto* bedrockTex = reinterpret_cast<void**>(textureSharedPtr);
    if (!bedrockTex[0]) return;
    // BedrockTextureData::+0x00 is std::shared_ptr<mce::ClientTexture>; inside that, +0x00/+0x08 is the
    // std::shared_ptr<mce::Texture> that Mesh::renderMesh (slotType = 2) expects (verified in sub_144B48110).
    auto* innerShared = reinterpret_cast<void**>(bedrockTex[0]);
    if (!innerShared[0]) return;

    texList.slots[0].texPtr = innerShared[0];
    texList.slots[0].texCtrl = innerShared[1];
    // mce::Mesh::renderMesh takes ownership of MeshTextureList and decrements the strong refcount on exit (sub_144B5FB70).
    if (innerShared[1]) {
        _InterlockedIncrement(reinterpret_cast<volatile long*>(reinterpret_cast<uintptr_t>(innerShared[1]) + 8));
    }
    texList.slots[0].slotType = 2;
    texList.count = 1;

    char pad[0x58] {};
    uint8_t optOut[0x38] {}; // v23[48] == 0
    using RenderFn = void (*)(void*, uintptr_t, MaterialPtr*, MeshTextureList*, uint64_t, uint64_t, void*, uint64_t,
                              void*);
    reinterpret_cast<RenderFn>(fnRender)(meshBuf, reinterpret_cast<uintptr_t>(scn) + 16, material, &texList, 0, 0, pad,
                                         0, optOut);

    using DtorFn = void (*)(void*);
    reinterpret_cast<DtorFn>(fnMeshDtor)(meshBuf);

    // Match Tessellator state reset performed by MeshHelpers::renderMeshImmediately
    *reinterpret_cast<uint32_t*>(tessBytes + 664) = 0;
    tessBytes[597] = 0;
    tessBytes[672] = 0;
    tessBytes[458] = 0;
    using ClearFn = void (*)(void*);
    reinterpret_cast<ClearFn>(fnClear)(tessBytes + 8);
    tessBytes[0] = 0;
    *reinterpret_cast<uint64_t*>(tessBytes + 368) = 0;
    tessBytes[436] = 0;
    tessBytes[392] = 0;
    tessBytes[442] = 0;
    tessBytes[360] = 0;
    tessBytes[404] = 0;
    tessBytes[416] = 0;
    tessBytes[428] = 0;
    tessBytes[446] = 0;
    tessBytes[457] = 0;
}
