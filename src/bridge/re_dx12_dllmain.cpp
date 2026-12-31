#include "fsr2_client.h"
#include "log.h"
#include "mv_convert.h"
#include "re_dx12_engine.h"
#include "reframework_abi.h"

#include <windows.h>

#include <mutex>
#include <string>

namespace
{
std::once_flag g_initOnce;

const bridge::re_dx12::GameProfile& ActiveProfile()
{
#if defined(RE_BRIDGE_GAME_RE3)
    return bridge::re_dx12::GetRe3Profile();
#elif defined(RE_BRIDGE_GAME_RE7)
    return bridge::re_dx12::GetRe7Profile();
#else
    return bridge::re_dx12::GetRe2Profile();
#endif
}

bool IsExpectedGameProcess(const wchar_t* expectedExe)
{
    wchar_t path[MAX_PATH] {};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return false;

    std::wstring exe(path, len);
    const size_t slash = exe.find_last_of(L"\\/");
    const std::wstring name = (slash != std::wstring::npos) ? exe.substr(slash + 1) : exe;
    return _wcsicmp(name.c_str(), expectedExe) == 0;
}

void InitializeCore()
{
    std::call_once(g_initOnce,
                   []()
                   {
                       const auto& profile = ActiveProfile();
                       if (!IsExpectedGameProcess(profile.exeName))
                           return;

                       bridge::log::Init(profile.logPrefix);
                       BRIDGE_LOG_INFO("Initializing %s FSR2 -> Standard OptiScaler Bridge", profile.name);
                       bridge::re_dx12::InstallEngineHooks(profile);
                   });
}

DWORD WINAPI StandaloneInitThread(LPVOID)
{
    InitializeCore();
    return 0;
}
} // namespace

// ---------------------------------------------------------------------------
// REFramework C++ Plugin API exports
// ---------------------------------------------------------------------------
extern "C"
{
__declspec(dllexport) void reframework_plugin_required_version(REFrameworkPluginVersion* version)
{
    if (version == nullptr)
        return;
    version->major = REFRAMEWORK_PLUGIN_VERSION_MAJOR;
    version->minor = REFRAMEWORK_PLUGIN_VERSION_MINOR;
    version->patch = REFRAMEWORK_PLUGIN_VERSION_PATCH;
    version->game_name = ActiveProfile().name;
}

__declspec(dllexport) bool reframework_plugin_initialize(const REFrameworkPluginInitializeParam* /*param*/)
{
    InitializeCore();
    return true;
}

__declspec(dllexport) void InitializeBridge()
{
    InitializeCore();
}
} // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        HANDLE thread = CreateThread(nullptr, 0, StandaloneInitThread, nullptr, 0, nullptr);
        if (thread != nullptr)
            CloseHandle(thread);
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        if (reserved == nullptr)
        {
            bridge::fsr2::Shutdown();
            bridge::mv::ShutdownMvConverter();
        }
        bridge::log::Shutdown();
    }
    return TRUE;
}
