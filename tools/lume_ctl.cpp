#include <windows.h>
#include <tlhelp32.h>
#include <aclapi.h>
#include <sddl.h>
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace {
    std::wstring toLower(std::wstring s) {
        std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
        return s;
    }

    DWORD findMinecraftPid() {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return 0;

        PROCESSENTRY32W entry {};
        entry.dwSize = sizeof(entry);
        DWORD pid = 0;

        if (Process32FirstW(snap, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, L"Minecraft.Windows.exe") == 0) {
                    pid = entry.th32ProcessID;
                    break;
                }
            } while (Process32NextW(snap, &entry));
        }

        CloseHandle(snap);
        return pid;
    }

    bool grantAllAppPackagesReadExecute(std::wstring const& path) {
        PSID appPackagesSid = nullptr;
        if (!ConvertStringSidToSidW(L"S-1-15-2-1", &appPackagesSid)) {
            return false;
        }

        PACL oldAcl = nullptr;
        PSECURITY_DESCRIPTOR sd = nullptr;
        DWORD res = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                          &oldAcl, nullptr, &sd);
        if (res != ERROR_SUCCESS) {
            LocalFree(appPackagesSid);
            return false;
        }

        EXPLICIT_ACCESSW ea {};
        ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = static_cast<LPWSTR>(appPackagesSid);

        PACL newAcl = nullptr;
        res = SetEntriesInAclW(1, &ea, oldAcl, &newAcl);
        if (res == ERROR_SUCCESS) {
            res = SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                        nullptr, nullptr, newAcl, nullptr);
            LocalFree(newAcl);
        }

        if (sd) LocalFree(sd);
        LocalFree(appPackagesSid);
        return res == ERROR_SUCCESS;
    }

    int injectDll(DWORD pid, std::wstring const& dllPath) {
        std::error_code ec;
        auto fullPath = std::filesystem::weakly_canonical(dllPath, ec);
        if (ec || !std::filesystem::exists(fullPath)) {
            fwprintf(stderr, L"DLL not found: %ls\n", dllPath.c_str());
            return 2;
        }

        std::wstring fullStr = fullPath.wstring();
        grantAllAppPackagesReadExecute(fullStr);

        HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                       PROCESS_VM_WRITE | PROCESS_VM_READ,
                                   FALSE, pid);
        if (!hProc) {
            fwprintf(stderr, L"OpenProcess(%lu) failed: %lu\n", pid, GetLastError());
            return 3;
        }

        SIZE_T bytes = (fullStr.size() + 1) * sizeof(wchar_t);
        void* remoteMem = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!remoteMem) {
            fwprintf(stderr, L"VirtualAllocEx failed: %lu\n", GetLastError());
            CloseHandle(hProc);
            return 4;
        }

        if (!WriteProcessMemory(hProc, remoteMem, fullStr.c_str(), bytes, nullptr)) {
            fwprintf(stderr, L"WriteProcessMemory failed: %lu\n", GetLastError());
            VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
            CloseHandle(hProc);
            return 5;
        }

        auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
        HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, loadLib, remoteMem, 0, nullptr);
        if (!hThread) {
            fwprintf(stderr, L"CreateRemoteThread failed: %lu\n", GetLastError());
            VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
            CloseHandle(hProc);
            return 6;
        }

        DWORD waitRes = WaitForSingleObject(hThread, 15000);
        DWORD exitCode = 0;
        if (waitRes == WAIT_OBJECT_0) {
            GetExitCodeThread(hThread, &exitCode);
        }

        CloseHandle(hThread);
        VirtualFreeEx(hProc, remoteMem, 0, MEM_RELEASE);
        CloseHandle(hProc);

        if (waitRes != WAIT_OBJECT_0) {
            fwprintf(stderr, L"LoadLibraryW timed out (%lu).\n", waitRes);
            return 7;
        }
        if (exitCode == 0) {
            fwprintf(stderr, L"LoadLibraryW returned NULL inside target process.\n");
            return 7;
        }

        wprintf(L"Injected %ls into Minecraft.Windows.exe (PID %lu)\n", fullStr.c_str(), pid);
        return 0;
    }

    struct LoadedMod {
        HMODULE handle;
        std::wstring name;
        std::wstring path;
    };

    uintptr_t findExportRva(std::wstring const& dllPath, char const* exportName) {
        HMODULE local = LoadLibraryExW(dllPath.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        if (!local) return 0;
        auto* proc = reinterpret_cast<uint8_t const*>(GetProcAddress(local, exportName));
        uintptr_t rva = proc ? static_cast<uintptr_t>(proc - reinterpret_cast<uint8_t const*>(local)) : 0;
        FreeLibrary(local);
        return rva;
    }

    std::vector<LoadedMod> findMatchingModules(DWORD pid, std::wstring const& filterLower) {
        std::vector<LoadedMod> result;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap == INVALID_HANDLE_VALUE) return result;

        MODULEENTRY32W me {};
        me.dwSize = sizeof(me);
        if (Module32FirstW(snap, &me)) {
            do {
                std::wstring modLower = toLower(me.szModule);
                if (modLower.find(filterLower) != std::wstring::npos) {
                    result.push_back({ me.hModule, me.szModule, me.szExePath });
                }
            } while (Module32NextW(snap, &me));
        }
        CloseHandle(snap);
        return result;
    }

    int ejectDll(DWORD pid, std::wstring const& filter) {
        std::wstring filterLower = toLower(filter);
        auto matches = findMatchingModules(pid, filterLower);
        if (matches.empty()) {
            wprintf(L"No loaded module matching '%ls' in PID %lu.\n", filter.c_str(), pid);
            return 0;
        }

        HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                       PROCESS_VM_READ,
                                   FALSE, pid);
        if (!hProc) {
            fwprintf(stderr, L"OpenProcess(%lu) failed: %lu\n", pid, GetLastError());
            return 3;
        }

        auto freeLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibrary"));

        int unloaded = 0;
        for (auto const& mod : matches) {
            auto isStillLoaded = [&]() {
                auto remaining = findMatchingModules(pid, filterLower);
                return std::any_of(remaining.begin(), remaining.end(),
                                   [&](LoadedMod const& m) { return m.handle == mod.handle; });
            };

            if (uintptr_t rva = findExportRva(mod.path, "LumeQueueEject")) {
                auto remoteEject = reinterpret_cast<LPTHREAD_START_ROUTINE>(
                    reinterpret_cast<uintptr_t>(mod.handle) + rva);
                HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, remoteEject, nullptr, 0, nullptr);
                if (hThread) {
                    WaitForSingleObject(hThread, 5000);
                    CloseHandle(hThread);
                    for (int i = 0; i < 60; ++i) {
                        if (!isStillLoaded()) {
                            wprintf(L"Ejected %ls from PID %lu\n", mod.name.c_str(), pid);
                            ++unloaded;
                            break;
                        }
                        Sleep(50);
                    }
                    if (!isStillLoaded()) continue;
                }
            }

            for (int attempt = 0; attempt < 8; ++attempt) {
                HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, freeLib, mod.handle, 0, nullptr);
                if (!hThread) {
                    fwprintf(stderr, L"CreateRemoteThread(FreeLibrary) failed for %ls: %lu\n", mod.name.c_str(),
                             GetLastError());
                    break;
                }
                DWORD waitRes = WaitForSingleObject(hThread, 5000);
                DWORD freeOk = 0;
                if (waitRes == WAIT_OBJECT_0) {
                    GetExitCodeThread(hThread, &freeOk);
                }
                CloseHandle(hThread);

                if (waitRes != WAIT_OBJECT_0) {
                    fwprintf(stderr, L"FreeLibrary timed out for %ls.\n", mod.name.c_str());
                    break;
                }
                if (!isStillLoaded()) {
                    wprintf(L"Ejected %ls from PID %lu\n", mod.name.c_str(), pid);
                    ++unloaded;
                    break;
                }
                if (!freeOk) break;
            }
        }

        CloseHandle(hProc);
        return unloaded > 0 ? 0 : 8;
    }
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        wprintf(L"Usage:\n"
                L"  lume_ctl inject <dllPath> [pid]\n"
                L"  lume_ctl eject [moduleSubstring=lume] [pid]\n");
        return 1;
    }

    std::wstring cmd = toLower(argv[1]);
    if (cmd == L"inject") {
        if (argc < 3) {
            fwprintf(stderr, L"Missing <dllPath>\n");
            return 1;
        }
        DWORD pid = (argc >= 4) ? static_cast<DWORD>(_wtoi(argv[3])) : findMinecraftPid();
        if (!pid) {
            fwprintf(stderr, L"Minecraft.Windows.exe is not running.\n");
            return 1;
        }
        return injectDll(pid, argv[2]);
    }

    if (cmd == L"eject") {
        std::wstring filter = (argc >= 3) ? argv[2] : L"lume";
        DWORD pid = (argc >= 4) ? static_cast<DWORD>(_wtoi(argv[3])) : findMinecraftPid();
        if (!pid) {
            fwprintf(stderr, L"Minecraft.Windows.exe is not running.\n");
            return 1;
        }
        return ejectDll(pid, filter);
    }

    fwprintf(stderr, L"Unknown command: %ls\n", argv[1]);
    return 1;
}
