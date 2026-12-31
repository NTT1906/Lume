// sigscan.cpp - offline x64 PE signature scanner.
//
// Usage:
//   sigscan.exe <file> "<pattern>" [options]
//
// Pattern format: space-separated hex bytes, '?' wildcards.
//   "48 8D 05 ? ? ? ? 48 89 01 4C 8B 72 ? 48 B9"
//
// Options:
//   --all              print every match (default: first 50)
//   --limit N          stop after N matches
//   --align16          only report matches on 16-byte aligned RVAs (function starts)
//   --section NAME     scan only this section (default: all executable sections)
//   --start RVA        scan only from this RVA
//   --end RVA          scan only up to this RVA
//   --deref N          resolve the RIP-relative target of the instruction that starts
//                      at byte N of the match (e.g. 3 for "48 8D 05 ? ? ? ?")
//   --slot N           after --deref, read the function pointer at vtable slot N
//                      (e.g. --slot 180 reads *(target + 180 * 8))
//
// Exit codes: 0 = matches found, 1 = no matches, 2 = usage/parse error, 3 = IO error.
//
// Self-contained (no external headers), MSVC / std >= C++17.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct Section {
    char name[8];
    uint32_t virtualSize;
    uint32_t virtualAddress;
    uint32_t rawSize;
    uint32_t rawOffset;
    uint32_t characteristics;
};

struct PE {
    uint64_t imageBase = 0;
    std::vector<Section> sections;
    // Raw file offset of the base of each section.
    std::vector<size_t> fileBase;
};

static constexpr uint32_t IMAGE_SCN_MEM_EXECUTE = 0x20000000;
static constexpr uint32_t IMAGE_FILE_HEADER_SIZE = 20;

static bool parsePe(const std::vector<uint8_t>& data, PE& out) {
    if (data.size() < 0x40 || data[0] != 'M' || data[1] != 'Z')
        return false;

    uint32_t e_lfanew;
    std::memcpy(&e_lfanew, &data[0x3C], 4);
    if (e_lfanew + 4 + IMAGE_FILE_HEADER_SIZE > data.size())
        return false;
    if (data[e_lfanew] != 'P' || data[e_lfanew + 1] != 'E' || data[e_lfanew + 2] != 0 || data[e_lfanew + 3] != 0)
        return false;

    const size_t nh = e_lfanew + 4; // IMAGE_FILE_HEADER
    uint16_t numSections;
    std::memcpy(&numSections, &data[nh + 2], 2);

    uint16_t optMagic;
    const size_t noh = nh + IMAGE_FILE_HEADER_SIZE; // IMAGE_OPTIONAL_HEADER
    if (noh + 2 > data.size())
        return false;
    std::memcpy(&optMagic, &data[noh], 2);
    if (optMagic != 0x20B)
        return false;

    const size_t optSizeOff = nh + 16;
    uint16_t optSize;
    std::memcpy(&optSize, &data[optSizeOff], 2);

    std::memcpy(&out.imageBase, &data[noh + 24], 8);

    const size_t sectionTable = noh + optSize;
    out.sections.reserve(numSections);
    for (uint16_t i = 0; i < numSections; ++i) {
        const size_t off = sectionTable + i * 40;
        if (off + 40 > data.size())
            return false;
        Section s{};
        std::memcpy(s.name, &data[off], 8);
        std::memcpy(&s.virtualSize, &data[off + 8], 4);
        std::memcpy(&s.virtualAddress, &data[off + 12], 4);
        std::memcpy(&s.rawSize, &data[off + 16], 4);
        std::memcpy(&s.rawOffset, &data[off + 20], 4);
        std::memcpy(&s.characteristics, &data[off + 36], 4);
        out.sections.push_back(s);
    }
    return true;
}

struct PatternElement {
    uint8_t byte;
    uint8_t mask; // 0xFF = fixed, 0x00 = wildcard
};

static bool parsePattern(const std::string& text, std::vector<PatternElement>& out) {
    const char* p = text.c_str();
    while (*p) {
        while (*p == ' ')
            ++p;
        if (!*p)
            break;

        PatternElement el{0, 0x00};
        int nib = 0;
        while (nib < 2 && *p && *p != ' ') {
            const char c = *p;
            if (c == '?') {
                ++p;
            } else {
                uint8_t v = 0;
                if (c >= '0' && c <= '9')
                    v = static_cast<uint8_t>(c - '0');
                else if (c >= 'a' && c <= 'f')
                    v = static_cast<uint8_t>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    v = static_cast<uint8_t>(c - 'A' + 10);
                else
                    return false;
                el.byte |= v << ((1 - nib) * 4);
                el.mask |= static_cast<uint8_t>(0x0F << ((1 - nib) * 4));
                ++p;
            }
            ++nib;
        }
        if (*p && *p != ' ')
            return false;
        out.push_back(el);
    }
    return !out.empty();
}

// Resolve a RIP-relative target in RVA space. `matchRva` is the RVA of the match
// start and `dispOff` is the byte offset of the 4-byte relative displacement
// (matching the signature_store::deref(offset) convention in the codebase, e.g.
// offset 3 for "48 8D 05 ? ? ? ?" and offset 1 for "E8 ? ? ? ?"). `ok` is false
// if the bytes preceding the displacement don't form a supported RIP-relative
// instruction. Returns the target RVA.
static int64_t resolveRipRelative(uint32_t matchRva, const uint8_t* base, int dispOff, bool& ok) {
    ok = false;
    const uint8_t* m = base + dispOff;

    bool isRipRel = false;
    if (dispOff >= 3) {
        isRipRel = ((m[-3] == 0x48 && m[-2] == 0x8D && (m[-1] & 0xC7) == 0x05) ||
                    (m[-2] == 0x8D && (m[-1] & 0xC7) == 0x05) ||
                    (m[-2] == 0xFF && (m[-1] & 0xC7) == 0x05));
    } else if (dispOff >= 1) {
        isRipRel = (m[-1] == 0xE8 || m[-1] == 0xE9);
    }
    if (!isRipRel)
        return 0;

    int32_t disp;
    std::memcpy(&disp, m, 4);
    // The instruction that follows the displacement is at RVA + dispOff + 4.
    const int64_t nextRva = static_cast<int64_t>(matchRva) + dispOff + 4;
    const int64_t targetRva = nextRva + static_cast<int64_t>(disp);
    ok = true;
    return targetRva;
}

static uint64_t rvaToVa(const PE& pe, uint32_t rva) {
    return pe.imageBase + rva;
}

int main(int argc, char** argv) {
    std::string file, pattern;
    bool all = false;
    size_t limit = 50;
    bool align16 = false;
    std::string section;
    uint32_t startRva = 0;
    uint32_t endRva = 0;
    int derefByte = -1;
    int slot = -1;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--all") {
            all = true;
        } else if (a == "--limit" && i + 1 < argc) {
            limit = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (a == "--align16") {
            align16 = true;
        } else if (a == "--section" && i + 1 < argc) {
            section = argv[++i];
        } else if (a == "--start" && i + 1 < argc) {
            startRva = static_cast<uint32_t>(std::strtoull(argv[++i], nullptr, 0));
        } else if (a == "--end" && i + 1 < argc) {
            endRva = static_cast<uint32_t>(std::strtoull(argv[++i], nullptr, 0));
        } else if (a == "--deref" && i + 1 < argc) {
            derefByte = static_cast<int>(std::atoi(argv[++i]));
        } else if (a == "--slot" && i + 1 < argc) {
            slot = static_cast<int>(std::atoi(argv[++i]));
        } else if (file.empty()) {
            file = a;
        } else if (pattern.empty()) {
            pattern = a;
        } else {
            std::fprintf(stderr, "error: unexpected argument '%s'\n", a.c_str());
            return 2;
        }
    }

    if (file.empty() || pattern.empty()) {
        std::fprintf(stderr,
                     "usage: sigscan.exe <file> \"<pattern>\" [--all] [--limit N] [--align16] [--section NAME]\n"
                     "       [--start RVA] [--end RVA] [--deref N] [--slot N]\n");
        return 2;
    }

    FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "error: cannot open '%s'\n", file.c_str());
        return 3;
    }
    std::fseek(f, 0, SEEK_END);
    const long len = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data(static_cast<size_t>(len));
    if (!data.empty() && std::fread(data.data(), 1, data.size(), f) != data.size()) {
        std::fprintf(stderr, "error: short read\n");
        std::fclose(f);
        return 3;
    }
    std::fclose(f);

    PE pe;
    if (!parsePe(data, pe)) {
        std::fprintf(stderr, "error: not a PE32+ image\n");
        return 3;
    }

    std::vector<PatternElement> pat;
    if (!parsePattern(pattern, pat)) {
        std::fprintf(stderr, "error: bad pattern\n");
        return 2;
    }
    const size_t patLen = pat.size();

    std::fprintf(stderr, "pattern: %zu bytes, image base 0x%llX, %zu sections\n", patLen,
                 static_cast<unsigned long long>(pe.imageBase), pe.sections.size());

    size_t matchCount = 0;
    for (const Section& s : pe.sections) {
        const bool exec = (s.characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        if (!exec)
            continue;
        if (!section.empty() && std::string(s.name, strnlen(s.name, 8)) != section)
            continue;

        if (s.rawOffset > data.size() || s.rawSize == 0)
            continue;
        const size_t begin = static_cast<size_t>(s.rawOffset);
        const size_t end = std::min(static_cast<size_t>(s.rawOffset) + s.rawSize, data.size());
        if (begin + patLen > end)
            continue;

        const uint32_t secRva = s.virtualAddress;
        for (size_t i = begin; i + patLen <= end; ++i) {
            bool match = true;
            for (size_t j = 0; j < patLen; ++j) {
                if ((data[i + j] & pat[j].mask) != pat[j].byte) {
                    match = false;
                    break;
                }
            }
            if (!match)
                continue;

            const uint32_t rva = secRva + static_cast<uint32_t>(i - begin);
            if (startRva && rva < startRva)
                continue;
            if (endRva && rva > endRva)
                continue;
            if (align16 && (rva & 0xF) != 0)
                continue;

            const uint64_t va = rvaToVa(pe, rva);
            std::printf("match #%zu  RVA 0x%08X  VA 0x%llX  file 0x%zX\n", ++matchCount, rva,
                        static_cast<unsigned long long>(va), i);

            if (derefByte >= 0) {
                const size_t rel = static_cast<size_t>(derefByte);
                const uint8_t* matchPtr = data.data() + i;
                if (rel >= patLen || i + rel + 8 > end) {
                    std::printf("  (--deref %d out of range for this match)\n", derefByte);
                } else {
                    bool ok = false;
                    const int64_t targetRva = resolveRipRelative(rva, matchPtr, derefByte, ok);
                    if (!ok) {
                        std::printf("  (instruction at byte %d is not a supported RIP-relative form)\n", derefByte);
                    } else {
                        const uint64_t target = pe.imageBase + static_cast<uint64_t>(targetRva);
                        std::printf("  lea/call target: VA 0x%llX (RVA 0x%08llX)\n",
                                    static_cast<unsigned long long>(target),
                                    static_cast<unsigned long long>(targetRva));
                        if (slot >= 0) {
                            const uint32_t slotRva = static_cast<uint32_t>(targetRva) + static_cast<uint32_t>(slot) * 8;
                            // find raw offset for the slot RVA
                            for (const Section& ss : pe.sections) {
                                if (slotRva >= ss.virtualAddress && slotRva < ss.virtualAddress + ss.virtualSize) {
                                    const size_t raw = static_cast<size_t>(ss.rawOffset) + (slotRva - ss.virtualAddress);
                                    if (raw + 8 <= data.size()) {
                                        uint64_t ptr;
                                        std::memcpy(&ptr, &data[raw], 8);
                                        std::printf("  vtable[%d] (slot RVA 0x%08X): 0x%llX\n", slot, slotRva,
                                                    static_cast<unsigned long long>(ptr));
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }
            }

            if (!all && matchCount >= limit) {
                std::fprintf(stderr, "reached limit of %zu matches; use --all for the rest\n", limit);
                return 0;
            }
        }
    }

    std::fprintf(stderr, "done, %zu match(es)\n", matchCount);
    return matchCount > 0 ? 0 : 1;
}
