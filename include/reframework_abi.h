#pragma once

// Minimal binary-compatible subset of the official REFramework C Plugin API
// (https://github.com/praydog/REFramework/blob/master/include/reframework/API.h)
// so re4_fsr2_bridge.dll loads seamlessly from `reframework/plugins/`.

#include <cstdint>

extern "C"
{
    constexpr int REFRAMEWORK_PLUGIN_VERSION_MAJOR = 1;
    constexpr int REFRAMEWORK_PLUGIN_VERSION_MINOR = 0;
    constexpr int REFRAMEWORK_PLUGIN_VERSION_PATCH = 8;

    constexpr int REFRAMEWORK_RENDERER_D3D11 = 0;
    constexpr int REFRAMEWORK_RENDERER_D3D12 = 1;

    struct REFrameworkPluginVersion
    {
        int major;
        int minor;
        int patch;
        const char* game_name;
    };

    struct REFrameworkRendererData
    {
        int renderer_type;
        void* device;
        void* swapchain;
        void* command_queue;
    };

    struct REFrameworkPluginInitializeParam
    {
        void* reframework_module;
        const REFrameworkPluginVersion* version;
        const void* functions;
        const REFrameworkRendererData* renderer_data;
    };
}
