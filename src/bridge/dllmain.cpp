#include "d3d12_bridge.h"
#include "fsr2_client.h"
#include "log.h"
#include "re4_engine.h"
#include "reframework_abi.h"

#include <windows.h>

#include <mutex>
#include <string>

namespace
{
std::once_flag g_initOnce;

bool IsRE4Process()
{
    wchar_t path[MAX_PATH] {};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return false;

    std::wstring exe(path, len);
    const size_t slash = exe.find_last_of(L"\\/");
    const std::wstring name = (slash != std::wstring::npos) ? exe.substr(slash + 1) : exe;
    return _wcsicmp(name.c_str(), L"re4.exe") == 0;
}

void InitializeCore(ID3D12Device* knownDevice)
{
    std::call_once(g_initOnce,
                   [knownDevice]()
                   {
                       if (!IsRE4Process())
                           return;

                       bridge::log::Init();
                       BRIDGE_LOG_INFO("Initializing RE4 FSR2 -> Standard OptiScaler Bridge");

                       bridge::re4::InstallEngineHook();
                       if (knownDevice != nullptr)
                           bridge::d3d12::EnsureDeviceHooked(knownDevice);
                       else
                           bridge::d3d12::InstallD3D12CreateDeviceHook();
                   });

    if (knownDevice != nullptr)
        bridge::d3d12::EnsureDeviceHooked(knownDevice);
}

DWORD WINAPI StandaloneInitThread(LPVOID)
{
    InitializeCore(nullptr);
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
    version->game_name = "RE4";
}

__declspec(dllexport) bool reframework_plugin_initialize(const REFrameworkPluginInitializeParam* param)
{
    ID3D12Device* device = nullptr;
    if (param != nullptr && param->renderer_data != nullptr &&
        param->renderer_data->renderer_type == REFRAMEWORK_RENDERER_D3D12)
    {
        device = static_cast<ID3D12Device*>(param->renderer_data->device);
    }

    InitializeCore(device);
    return true;
}

__declspec(dllexport) void InitializeBridge()
{
    InitializeCore(nullptr);
}
} // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        // Safe deferred init so the DLL works both as a REFramework plugin AND
        // when loaded standalone via `version.dll` or any DLL injector.
        HANDLE thread = CreateThread(nullptr, 0, StandaloneInitThread, nullptr, 0, nullptr);
        if (thread != nullptr)
            CloseHandle(thread);
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        // Only tear down D3D12/FSR2 state on explicit FreeLibrary (reserved == nullptr).
        // During process termination (reserved != nullptr), D3D12/NVNGX DLLs may already be torn down.
        if (reserved == nullptr)
            bridge::fsr2::Shutdown();
        bridge::log::Shutdown();
    }
    return TRUE;
}
