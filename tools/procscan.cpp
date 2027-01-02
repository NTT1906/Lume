// procscan - scan a live Minecraft.Windows.exe process (or any pid) for byte
// patterns, resolve RIP-relative lea/call targets, and read vtable slots.
//
// Usage:
//   procscan --pid <pid> --pattern "48 8D 05 ? ? ? ? 48 89 07" [options]
//
// Options:
//   --deref N   resolve the RIP-relative displacement at byte N of the match
//               (3 for "48 8D 05 ? ? ? ?", 1 for "E8 ? ? ? ?", ...)
//   --slot N    read the 8-byte pointer at target + N*8 (vtable entry)
//   --align16   only report matches whose RVA is 16-byte aligned
//   --all       report every match (default limit 1)
//   --limit N   stop after N matches (default 1)
//   --start RVA --end RVA   restrict the RVA window
//   --section NAME  only scan the named section (default: executable sections)
//
// Exit codes: 0 = found, 1 = not found, 2 = process error, 3 = pattern error.

#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <optional>
#include <algorithm>

namespace {

    struct PatternByte {
        uint8_t byte;
        uint8_t mask;
    };

    struct Section {
        char name[9] = {};
        uint32_t virtualAddress = 0;
        uint32_t virtualSize = 0;
        uint32_t rawOffset = 0;
        uint32_t rawSize = 0;
        uint32_t characteristics = 0;
    };

    bool parsePattern(const std::string& s, std::vector<PatternByte>& out, std::string& err) {
        std::vector<std::string> toks;
        std::string cur;
        for (char c : s) {
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                if (!cur.empty()) {
                    toks.push_back(cur);
                    cur.clear();
                }
            } else {
                cur += c;
            }
        }
        if (!cur.empty()) toks.push_back(cur);

        for (const std::string& t : toks) {
            if (t == "?" || t == "??" || t == "? ?") {
                out.push_back({ 0, 0 });
            } else if (t.size() == 2 && t[0] == '?' && isxdigit((unsigned char)t[1])) {
                out.push_back({ (uint8_t)(strtol(t.c_str() + 1, nullptr, 16)), 0x0F });
            } else if (t.size() == 2 && isxdigit((unsigned char)t[0]) && t[1] == '?') {
                out.push_back({ (uint8_t)(strtol(t.c_str(), nullptr, 16) & 0xF0), 0xF0 });
            } else if (t.size() == 2 && isxdigit((unsigned char)t[0]) && isxdigit((unsigned char)t[1])) {
                out.push_back({ (uint8_t)strtol(t.c_str(), nullptr, 16), 0xFF });
            } else {
                err = "bad token \"" + t + "\"";
                return false;
            }
        }
        if (out.empty()) {
            err = "empty pattern";
            return false;
        }
        return true;
    }

    bool readMemory(HANDLE h, uint64_t va, void* dst, size_t len) {
        size_t done = 0;
        while (done < len) {
            SIZE_T read = 0;
            if (!ReadProcessMemory(h, reinterpret_cast<LPCVOID>(va + done), (BYTE*)dst + done, len - done, &read))
                return false;
            if (read == 0) return false;
            done += read;
        }
        return true;
    }

    // Resolve a RIP-relative target in RVA space; returns false if the bytes at
    // the dispOff position don't form a supported RIP-relative instruction.
    bool resolveRipRelative(uint32_t matchRva, const uint8_t* base, int dispOff, uint64_t& outTargetRva) {
        const uint8_t* m = base + dispOff;
        bool ok = false;
        if (dispOff >= 3) {
            ok = ((m[-3] == 0x48 && m[-2] == 0x8D && (m[-1] & 0xC7) == 0x05) ||
                  (m[-2] == 0x8D && (m[-1] & 0xC7) == 0x05) || (m[-2] == 0xFF && (m[-1] & 0xC7) == 0x05));
        } else if (dispOff >= 1) {
            ok = (m[-1] == 0xE8 || m[-1] == 0xE9);
        }
        if (!ok) return false;
        int32_t disp;
        std::memcpy(&disp, m, 4);
        outTargetRva = (uint64_t)((int64_t)matchRva + dispOff + 4 + disp);
        return true;
    }

    void printUsage() {
        std::fprintf(stderr,
                     "usage: procscan --pid <pid> --pattern \"<hex ? wildcards>\" [--deref N] [--slot N]\n"
                     "               [--align16] [--all] [--limit N] [--start RVA] [--end RVA] [--section NAME]\n");
    }

} // namespace

int wmain(int argc, wchar_t** argv) {
    DWORD pid = 0;
    std::string pattern;
    int derefByte = -1;
    int slot = -1;
    bool all = false;
    size_t limit = 1;
    bool align16 = false;
    uint32_t startRva = 0, endRva = 0;
    std::string sectionName;
    uint64_t dumpVa = 0;
    size_t dumpLen = 64;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&](const wchar_t* name) -> std::wstring {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %ls\n", name);
                exit(3);
            }
            return argv[++i];
        };
        if (a == L"--pid") {
            pid = (DWORD)_wtoi(next(L"--pid").c_str());
        } else if (a == L"--pattern") {
            std::wstring v = next(L"--pattern");
            pattern.assign(v.begin(), v.end());
        } else if (a == L"--deref") {
            derefByte = _wtoi(next(L"--deref").c_str());
        } else if (a == L"--slot") {
            slot = _wtoi(next(L"--slot").c_str());
        } else if (a == L"--all") {
            all = true;
        } else if (a == L"--limit") {
            limit = (size_t)_wtoi(next(L"--limit").c_str());
            if (limit == 0) limit = 1;
        } else if (a == L"--align16") {
            align16 = true;
        } else if (a == L"--start") {
            startRva = (uint32_t)_wtoi(next(L"--start").c_str());
        } else if (a == L"--end") {
            endRva = (uint32_t)_wtoi(next(L"--end").c_str());
        } else if (a == L"--section") {
            std::wstring v = next(L"--section");
            sectionName.assign(v.begin(), v.end());
        } else if (a == L"--dump") {
            dumpVa = _wcstoui64(next(L"--dump").c_str(), nullptr, 0);
        } else if (a == L"--len") {
            dumpLen = (size_t)_wtoi(next(L"--len").c_str());
            if (dumpLen == 0) dumpLen = 64;
        } else if (a == L"--help" || a == L"-h") {
            printUsage();
            return 3;
        } else {
            std::fprintf(stderr, "unknown option %ls\n", a.c_str());
            return 3;
        }
    }

    if (!pid || (pattern.empty() && !dumpVa)) {
        printUsage();
        return 3;
    }

    std::vector<PatternByte> pat;
    if (!pattern.empty()) {
        std::string err;
        if (!parsePattern(pattern, pat, err)) {
            std::fprintf(stderr, "pattern error: %s\n", err.c_str());
            return 3;
        }
    }

    HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!hProc) {
        std::fprintf(stderr, "OpenProcess failed: %lu\n", GetLastError());
        return 2;
    }

    // Find the main module base (first entry from EnumProcessModulesEx).
    uint64_t imageBase = 0;
    {
        std::vector<HMODULE> mods(256);
        DWORD needed = 0;
        if (!EnumProcessModulesEx(hProc, mods.data(), (DWORD)(mods.size() * sizeof(HMODULE)), &needed,
                                  LIST_MODULES_ALL) ||
            needed == 0) {
            std::fprintf(stderr, "EnumProcessModulesEx failed: %lu\n", GetLastError());
            CloseHandle(hProc);
            return 2;
        }
        imageBase = (uint64_t)mods[0];
    }

    // Read PE headers.
    IMAGE_DOS_HEADER dos;
    if (!readMemory(hProc, imageBase, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        std::fprintf(stderr, "cannot read DOS header at base 0x%llX\n", (unsigned long long)imageBase);
        CloseHandle(hProc);
        return 2;
    }
    IMAGE_NT_HEADERS64 nt;
    if (!readMemory(hProc, imageBase + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) {
        std::fprintf(stderr, "cannot read NT headers\n");
        CloseHandle(hProc);
        return 2;
    }

    std::vector<Section> sections(nt.FileHeader.NumberOfSections);
    {
        const uint64_t secTable = imageBase + dos.e_lfanew + sizeof(IMAGE_NT_HEADERS64);
        std::vector<IMAGE_SECTION_HEADER> raw(nt.FileHeader.NumberOfSections);
        if (!raw.empty() && !readMemory(hProc, secTable, raw.data(), sizeof(IMAGE_SECTION_HEADER) * raw.size())) {
            std::fprintf(stderr, "cannot read section table\n");
            CloseHandle(hProc);
            return 2;
        }
        for (size_t i = 0; i < sections.size(); ++i) {
            std::memcpy(sections[i].name, raw[i].Name, 8);
            sections[i].name[8] = 0;
            sections[i].virtualAddress = raw[i].VirtualAddress;
            sections[i].virtualSize = raw[i].Misc.VirtualSize ? raw[i].Misc.VirtualSize : raw[i].SizeOfRawData;
            sections[i].rawOffset = raw[i].PointerToRawData;
            sections[i].rawSize = raw[i].SizeOfRawData;
            sections[i].characteristics = raw[i].Characteristics;
        }
    }

    std::printf("pid=%lu image base 0x%llX, %u sections, pattern %zu bytes\n", pid, (unsigned long long)imageBase,
                sections.size(), pat.size());

    if (dumpVa) {
        std::vector<uint8_t> buf(dumpLen);
        uint64_t va = dumpVa;
        if (dumpVa < 0x100000000ull) va = imageBase + dumpVa; // treat < 4GB as RVA
        if (!readMemory(hProc, va, buf.data(), buf.size())) {
            std::fprintf(stderr, "cannot read 0x%llX (%lu bytes)\n", (unsigned long long)va, (unsigned long)buf.size());
            CloseHandle(hProc);
            return 2;
        }
        for (size_t i = 0; i < buf.size(); ++i) {
            if (i && i % 16 == 0) std::printf("\n");
            std::printf("%02X ", buf[i]);
        }
        std::printf("\n");
        CloseHandle(hProc);
        return 0;
    }

    size_t matchCount = 0;
    for (const Section& s : sections) {
        if (!(s.characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        if (!sectionName.empty() && std::string(s.name) != sectionName) continue;
        if (s.virtualSize == 0 || s.virtualAddress == 0) continue;

        std::vector<uint8_t> buf(s.virtualSize);
        if (!readMemory(hProc, imageBase + s.virtualAddress, buf.data(), buf.size())) continue;

        const size_t patLen = pat.size();
        if (buf.size() < patLen) continue;
        for (size_t i = 0; i + patLen <= buf.size(); ++i) {
            bool match = true;
            for (size_t j = 0; j < patLen; ++j) {
                if ((buf[i + j] & pat[j].mask) != pat[j].byte) {
                    match = false;
                    break;
                }
            }
            if (!match) continue;

            const uint32_t rva = s.virtualAddress + (uint32_t)i;
            if (startRva && rva < startRva) continue;
            if (endRva && rva > endRva) continue;
            if (align16 && (rva & 0xF) != 0) continue;

            const uint64_t va = imageBase + rva;
            std::printf("match #%zu  RVA 0x%08X  VA 0x%llX\n", ++matchCount, rva, (unsigned long long)va);

            if (derefByte >= 0) {
                const size_t rel = (size_t)derefByte;
                if (rel >= patLen || i + rel + 8 > buf.size()) {
                    std::printf("  (--deref %d out of range for this match)\n", derefByte);
                } else {
                    uint64_t targetRva = 0;
                    if (!resolveRipRelative(rva, buf.data() + i, (int)rel, targetRva)) {
                        std::printf("  (instruction at byte %d is not a supported RIP-relative form)\n", derefByte);
                    } else {
                        std::printf("  lea/call target: VA 0x%llX (RVA 0x%08llX)\n",
                                    (unsigned long long)(imageBase + targetRva), (unsigned long long)targetRva);
                        if (slot >= 0) {
                            const uint64_t slotVa = imageBase + targetRva + (uint64_t)slot * 8;
                            uint64_t ptr = 0;
                            if (readMemory(hProc, slotVa, &ptr, 8))
                                std::printf("  vtable[%d]: 0x%llX\n", slot, (unsigned long long)ptr);
                            else
                                std::printf("  vtable[%d]: <unreadable>\n", slot);
                        }
                    }
                }
            }

            if (!all && matchCount >= limit) {
                std::fprintf(stderr, "reached limit of %zu matches; use --all for the rest\n", limit);
                CloseHandle(hProc);
                return 0;
            }
        }
    }

    CloseHandle(hProc);
    if (matchCount == 0) return 1;
    return 0;
}
