// Part of KiwiSDR FreeDV, GPL-2.0-or-later.
#include "freedv_dll.h"
#include <string>

HMODULE loadFreeDVDll(const wchar_t* name) {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring dir(p);
    dir.resize(dir.rfind(L'\\') + 1);
    // Full paths only, so no other folder can slip in a different DLL.
    if (HMODULE h = LoadLibraryExW((dir + name).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) return h;
    wchar_t pf[MAX_PATH];
    if (!GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH)) return nullptr;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((std::wstring(pf) + L"\\FreeDV*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    HMODULE h = nullptr;
    do h = LoadLibraryExW((std::wstring(pf) + L"\\" + fd.cFileName + L"\\bin\\" + name).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    while (!h && FindNextFileW(f, &fd));
    FindClose(f);
    return h;
}
