#include <windows.h>

#include <mutex>
#include <string>

// Lightweight standalone `version.dll` proxy loader for running
// `re4_fsr2_bridge.dll` without REFramework installed.
// Resolves the real `version.dll` from GetSystemDirectoryW() so it works on any
// Windows drive letter and never conflicts with dxgi.dll (OptiScaler) or dinput8.dll.

namespace
{
std::once_flag g_sysOnce;
HMODULE g_sysVersion = nullptr;

HMODULE RealVersion()
{
    std::call_once(g_sysOnce,
                   []()
                   {
                       wchar_t sysDir[MAX_PATH] {};
                       const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
                       if (len > 0 && len < MAX_PATH)
                       {
                           std::wstring path(sysDir, len);
                           path += L"\\version.dll";
                           g_sysVersion = LoadLibraryW(path.c_str());
                       }
                   });
    return g_sysVersion;
}

template <typename Fn>
Fn Resolve(const char* name)
{
    HMODULE mod = RealVersion();
    return mod ? reinterpret_cast<Fn>(GetProcAddress(mod, name)) : nullptr;
}

DWORD WINAPI LoadBridgeThread(LPVOID moduleParam)
{
    auto selfModule = reinterpret_cast<HMODULE>(moduleParam);
    wchar_t pathBuf[MAX_PATH] {};
    const DWORD len = GetModuleFileNameW(selfModule, pathBuf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return 0;

    std::wstring dir(pathBuf, len);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        dir.resize(slash + 1);

    wchar_t exeBuf[MAX_PATH] {};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    std::wstring exeName;
    if (exeLen > 0 && exeLen < MAX_PATH)
    {
        std::wstring exePath(exeBuf, exeLen);
        const size_t exeSlash = exePath.find_last_of(L"\\/");
        exeName = (exeSlash != std::wstring::npos) ? exePath.substr(exeSlash + 1) : exePath;
    }

    const wchar_t* bridgeDll = L"re4_fsr2_bridge.dll";
    if (_wcsicmp(exeName.c_str(), L"re2.exe") == 0)
        bridgeDll = L"re2_fsr2_bridge.dll";
    else if (_wcsicmp(exeName.c_str(), L"re3.exe") == 0)
        bridgeDll = L"re3_fsr2_bridge.dll";
    else if (_wcsicmp(exeName.c_str(), L"re7.exe") == 0)
        bridgeDll = L"re7_fsr2_bridge.dll";
    else if (_wcsicmp(exeName.c_str(), L"re8.exe") == 0)
        bridgeDll = L"re8_fsr2_bridge.dll";
    else if (_wcsicmp(exeName.c_str(), L"DevilMayCry5.exe") == 0)
        bridgeDll = L"dmc5_fsr2_bridge.dll";
    const std::wstring bridgePath = dir + bridgeDll;
    LoadLibraryW(bridgePath.c_str());
    return 0;
}
} // namespace

extern "C"
{
BOOL WINAPI Proxy_GetFileVersionInfoA(LPCSTR a, DWORD b, DWORD c, LPVOID d)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoA)>("GetFileVersionInfoA");
    return fn ? fn(a, b, c, d) : FALSE;
}
int WINAPI Proxy_GetFileVersionInfoByHandle(int a, LPCWSTR b, int c, int d)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoByHandle)>("GetFileVersionInfoByHandle");
    return fn ? fn(a, b, c, d) : 0;
}
BOOL WINAPI Proxy_GetFileVersionInfoExA(DWORD a, LPCSTR b, DWORD c, DWORD d, LPVOID e)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoExA)>("GetFileVersionInfoExA");
    return fn ? fn(a, b, c, d, e) : FALSE;
}
BOOL WINAPI Proxy_GetFileVersionInfoExW(DWORD a, LPCWSTR b, DWORD c, DWORD d, LPVOID e)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoExW)>("GetFileVersionInfoExW");
    return fn ? fn(a, b, c, d, e) : FALSE;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeA(LPCSTR a, LPDWORD b)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoSizeA)>("GetFileVersionInfoSizeA");
    return fn ? fn(a, b) : 0;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeExA(DWORD a, LPCSTR b, LPDWORD c)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoSizeExA)>("GetFileVersionInfoSizeExA");
    return fn ? fn(a, b, c) : 0;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeExW(DWORD a, LPCWSTR b, LPDWORD c)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoSizeExW)>("GetFileVersionInfoSizeExW");
    return fn ? fn(a, b, c) : 0;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeW(LPCWSTR a, LPDWORD b)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoSizeW)>("GetFileVersionInfoSizeW");
    return fn ? fn(a, b) : 0;
}
BOOL WINAPI Proxy_GetFileVersionInfoW(LPCWSTR a, DWORD b, DWORD c, LPVOID d)
{
    auto fn = Resolve<decltype(&Proxy_GetFileVersionInfoW)>("GetFileVersionInfoW");
    return fn ? fn(a, b, c, d) : FALSE;
}
DWORD WINAPI Proxy_VerFindFileA(DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPSTR e, PUINT f, LPSTR g, PUINT h)
{
    auto fn = Resolve<decltype(&Proxy_VerFindFileA)>("VerFindFileA");
    return fn ? fn(a, b, c, d, e, f, g, h) : 0;
}
DWORD WINAPI Proxy_VerFindFileW(DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPWSTR e, PUINT f, LPWSTR g, PUINT h)
{
    auto fn = Resolve<decltype(&Proxy_VerFindFileW)>("VerFindFileW");
    return fn ? fn(a, b, c, d, e, f, g, h) : 0;
}
DWORD WINAPI Proxy_VerInstallFileA(DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPCSTR f, LPSTR g, PUINT h)
{
    auto fn = Resolve<decltype(&Proxy_VerInstallFileA)>("VerInstallFileA");
    return fn ? fn(a, b, c, d, e, f, g, h) : 0;
}
DWORD WINAPI Proxy_VerInstallFileW(DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPCWSTR f, LPWSTR g, PUINT h)
{
    auto fn = Resolve<decltype(&Proxy_VerInstallFileW)>("VerInstallFileW");
    return fn ? fn(a, b, c, d, e, f, g, h) : 0;
}
DWORD WINAPI Proxy_VerLanguageNameA(DWORD a, LPSTR b, DWORD c)
{
    auto fn = Resolve<decltype(&Proxy_VerLanguageNameA)>("VerLanguageNameA");
    return fn ? fn(a, b, c) : 0;
}
DWORD WINAPI Proxy_VerLanguageNameW(DWORD a, LPWSTR b, DWORD c)
{
    auto fn = Resolve<decltype(&Proxy_VerLanguageNameW)>("VerLanguageNameW");
    return fn ? fn(a, b, c) : 0;
}
BOOL WINAPI Proxy_VerQueryValueA(LPCVOID a, LPCSTR b, LPVOID* c, PUINT d)
{
    auto fn = Resolve<decltype(&Proxy_VerQueryValueA)>("VerQueryValueA");
    return fn ? fn(a, b, c, d) : FALSE;
}
BOOL WINAPI Proxy_VerQueryValueW(LPCVOID a, LPCWSTR b, LPVOID* c, PUINT d)
{
    auto fn = Resolve<decltype(&Proxy_VerQueryValueW)>("VerQueryValueW");
    return fn ? fn(a, b, c, d) : FALSE;
}
} // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        HANDLE thread = CreateThread(nullptr, 0, LoadBridgeThread, instance, 0, nullptr);
        if (thread != nullptr)
            CloseHandle(thread);
    }
    return TRUE;
}
