#include "dmc5_engine.h"
#include "fsr2_client.h"
#include "log.h"

#include <windows.h>

#include <atomic>

namespace
{
struct REFrameworkPluginVersion
{
    int major;
    int minor;
    int patch;
    const char* game_name;
};

struct REFrameworkPluginInitializeParam
{
    void* reframework_module;
    const void* version;
    const void* functions;
    const void* renderer_data;
};

std::atomic<bool> g_initialized { false };

void InitializeBridgeOnce()
{
    if (g_initialized.exchange(true, std::memory_order_acq_rel))
        return;

    bridge::log::Init(L"dmc5");
    BRIDGE_LOG_INFO("Initializing DMC5 FSR2 -> Standard OptiScaler Bridge");
    bridge::dmc5::InstallEngineHooks();
}

DWORD WINAPI InitThreadProc(LPVOID)
{
    InitializeBridgeOnce();
    return 0;
}
} // namespace

extern "C" __declspec(dllexport) void reframework_plugin_required_version(REFrameworkPluginVersion* version)
{
    if (version == nullptr)
        return;
    version->major = 1;
    version->minor = 0;
    version->patch = 0;
    version->game_name = "DMC5";
}

extern "C" __declspec(dllexport) bool reframework_plugin_initialize(const REFrameworkPluginInitializeParam*)
{
    InitializeBridgeOnce();
    return true;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(module);
        HANDLE thread = CreateThread(nullptr, 0, InitThreadProc, nullptr, 0, nullptr);
        if (thread != nullptr)
            CloseHandle(thread);
    }
    return TRUE;
}
