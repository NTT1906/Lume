#include "pch.h"
#include "signature.h"
#include "util/memory.h"
#include <mnemosyne/scan/scanner.hpp>

uintptr_t memory::signature_store::ref(int offset) {
    return memory::instructionToOffset(scan_result, offset);
}

uintptr_t memory::signature_store::deref(int offset) {
    return memory::instructionToAddress(scan_result, offset);
}

bool memory::signature_store::resolve() {
    if (!signature.has_value()) return true;

    auto* const scanBytes = reinterpret_cast<uint8_t*>(GetModuleHandleA(0));
    auto* const dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(GetModuleHandleA(0));
    auto* const ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(scanBytes + dosHeader->e_lfanew);
    const auto sizeOfCode = ntHeaders->OptionalHeader.SizeOfImage;

    mnem::scanner scanner { mnem::memory_span { (std::byte*)scanBytes, (size_t)sizeOfCode } };

    scan_result = reinterpret_cast<uintptr_t>(
        scanner.scan_signature(this->signature.value())); // memory::findSignature(this->signature, mod);
    if (!scan_result) return false;
    result = on_resolve(*this, scan_result);
    return true;
}

bool memory::signature_store::resolveFromCachedRva(uintptr_t rva) {
    if (!signature.has_value()) return true;
    if (rva == 0) return false;

    auto* const scanBytes = reinterpret_cast<uint8_t*>(GetModuleHandleA(0));
    auto* const dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(scanBytes);
    auto* const ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(scanBytes + dosHeader->e_lfanew);
    const size_t sizeOfImage = ntHeaders->OptionalHeader.SizeOfImage;
    const size_t sigSize = this->signature->size();

    if (sigSize == 0 || rva >= sizeOfImage || sigSize > sizeOfImage - rva) return false;

    uint8_t const* candidate = scanBytes + rva;
    for (size_t i = 0; i < sigSize; ++i) {
        if (!((*this->signature)[i] == static_cast<std::byte>(candidate[i]))) {
            return false;
        }
    }

    scan_result = reinterpret_cast<uintptr_t>(candidate);
    result = on_resolve(*this, scan_result);
    return true;
}
