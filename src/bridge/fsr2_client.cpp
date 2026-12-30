#include "fsr2_client.h"

#include "ffx_fsr2_abi.h"
#include "log.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <mutex>
#include <string>

namespace bridge::fsr2
{
namespace
{
using PFN_ffxFsr2ContextCreate = ffx_abi::FfxErrorCode (*)(ffx_abi::FfxFsr2Context*,
                                                           const ffx_abi::FfxFsr2ContextDescription*);
using PFN_ffxFsr2ContextDispatch = ffx_abi::FfxErrorCode (*)(ffx_abi::FfxFsr2Context*,
                                                             const ffx_abi::FfxFsr2DispatchDescription*);
using PFN_ffxFsr2ContextDestroy = ffx_abi::FfxErrorCode (*)(ffx_abi::FfxFsr2Context*);

std::mutex g_clientMutex;
HMODULE g_shimModule = nullptr;
bool g_shimLoadAttempted = false;
PFN_ffxFsr2ContextCreate g_pfnCreate = nullptr;
PFN_ffxFsr2ContextDispatch g_pfnDispatch = nullptr;
PFN_ffxFsr2ContextDestroy g_pfnDestroy = nullptr;

ffx_abi::FfxFsr2Context g_context {};
bool g_contextCreated = false;
ID3D12Device* g_contextDevice = nullptr;
std::array<UINT, 4> g_contextSize {}; // renderW, renderH, displayW, displayH
bool g_forceReset = true;

std::wstring GetExeDir()
{
    wchar_t buf[MAX_PATH] {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return L"";
    std::wstring path(buf, len);
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        path.resize(slash + 1);
    return path;
}

bool EnsureShimLoadedLocked()
{
    if (g_pfnCreate != nullptr && g_pfnDispatch != nullptr && g_pfnDestroy != nullptr)
        return true;
    if (g_shimLoadAttempted)
        return false;
    g_shimLoadAttempted = true;

    // Load `ffx_fsr2_api_x64.dll` via LoadLibraryW so standard unmodified
    // OptiScaler's LibraryLoadHooks intercepts it and hooks all 5 FSR 2 exports.
    const std::wstring shimPath = GetExeDir() + L"ffx_fsr2_api_x64.dll";
    g_shimModule = LoadLibraryW(shimPath.c_str());
    if (g_shimModule == nullptr)
        g_shimModule = LoadLibraryW(L"ffx_fsr2_api_x64.dll");

    if (g_shimModule == nullptr)
    {
        BRIDGE_LOG_ERROR("Failed to load ffx_fsr2_api_x64.dll (err=%lu). Place it next to the game executable!",
                         GetLastError());
        return false;
    }

    g_pfnCreate = reinterpret_cast<PFN_ffxFsr2ContextCreate>(GetProcAddress(g_shimModule, "ffxFsr2ContextCreate"));
    g_pfnDispatch =
        reinterpret_cast<PFN_ffxFsr2ContextDispatch>(GetProcAddress(g_shimModule, "ffxFsr2ContextDispatch"));
    g_pfnDestroy = reinterpret_cast<PFN_ffxFsr2ContextDestroy>(GetProcAddress(g_shimModule, "ffxFsr2ContextDestroy"));

    if (g_pfnCreate == nullptr || g_pfnDispatch == nullptr || g_pfnDestroy == nullptr)
    {
        BRIDGE_LOG_ERROR("ffx_fsr2_api_x64.dll is missing required FSR 2 exports");
        g_pfnCreate = nullptr;
        g_pfnDispatch = nullptr;
        g_pfnDestroy = nullptr;
        return false;
    }

    BRIDGE_LOG_INFO("Loaded ffx_fsr2_api_x64.dll at %p (ready for standard OptiScaler)", g_shimModule);
    return true;
}

ffx_abi::FfxSurfaceFormat DxgiToFfxFormat(DXGI_FORMAT fmt)
{
    switch (fmt)
    {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return ffx_abi::FFX_SURFACE_FORMAT_R32G32B32A32_TYPELESS;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return ffx_abi::FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return ffx_abi::FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return ffx_abi::FFX_SURFACE_FORMAT_R16G16B16A16_UNORM;
    case DXGI_FORMAT_R32G32_FLOAT:
        return ffx_abi::FFX_SURFACE_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R32_UINT:
        return ffx_abi::FFX_SURFACE_FORMAT_R32_UINT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return ffx_abi::FFX_SURFACE_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return ffx_abi::FFX_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return ffx_abi::FFX_SURFACE_FORMAT_R11G11B10_FLOAT;
    case DXGI_FORMAT_R16G16_FLOAT:
        return ffx_abi::FFX_SURFACE_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R16G16_UINT:
        return ffx_abi::FFX_SURFACE_FORMAT_R16G16_UINT;
    case DXGI_FORMAT_R16_FLOAT:
        return ffx_abi::FFX_SURFACE_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R16_UINT:
        return ffx_abi::FFX_SURFACE_FORMAT_R16_UINT;
    case DXGI_FORMAT_R16_UNORM:
        return ffx_abi::FFX_SURFACE_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R16_SNORM:
        return ffx_abi::FFX_SURFACE_FORMAT_R16_SNORM;
    case DXGI_FORMAT_R8_UNORM:
        return ffx_abi::FFX_SURFACE_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R8G8_UNORM:
        return ffx_abi::FFX_SURFACE_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return ffx_abi::FFX_SURFACE_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return ffx_abi::FFX_SURFACE_FORMAT_R8G8B8A8_UNORM;
    default:
        return ffx_abi::FFX_SURFACE_FORMAT_UNKNOWN;
    }
}

ffx_abi::FfxResource MakeFfxResource(ID3D12Resource* res, const wchar_t* name, ffx_abi::FfxResourceStates state,
                                     bool isDepth = false)
{
    ffx_abi::FfxResource out {};
    if (res == nullptr)
        return out;

    const D3D12_RESOURCE_DESC desc = res->GetDesc();
    out.resource = res;
    if (name != nullptr)
        wcsncpy_s(out.name, name, _TRUNCATE);
    out.description.type = ffx_abi::FFX_RESOURCE_TYPE_TEXTURE2D;
    out.description.format = DxgiToFfxFormat(desc.Format);
    out.description.width = static_cast<uint32_t>(desc.Width);
    out.description.height = desc.Height;
    out.description.depth = desc.DepthOrArraySize;
    out.description.mipCount = desc.MipLevels;
    out.description.flags = ffx_abi::FFX_RESOURCE_FLAGS_NONE;
    out.state = state;
    out.isDepth = isDepth;
    return out;
}

bool EnsureContextLocked(ID3D12Device* device, const bridge::re4::NativeFrameSnapshot& snap)
{
    const std::array<UINT, 4> desiredSize { snap.renderWidth, snap.renderHeight, snap.displayWidth,
                                            snap.displayHeight };
    if (g_contextCreated && g_contextDevice == device && g_contextSize == desiredSize)
        return true;

    if (g_contextCreated)
    {
        g_pfnDestroy(&g_context);
        g_contextCreated = false;
    }

    ffx_abi::FfxFsr2ContextDescription desc {};
    desc.flags = ffx_abi::FFX_FSR2_ENABLE_DEPTH_INVERTED | ffx_abi::FFX_FSR2_ENABLE_AUTO_EXPOSURE;
    if (snap.hdr)
        desc.flags |= ffx_abi::FFX_FSR2_ENABLE_HIGH_DYNAMIC_RANGE;
    if (snap.mvJittered)
        desc.flags |= ffx_abi::FFX_FSR2_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION;
    desc.maxRenderSize = { snap.renderWidth, snap.renderHeight };
    desc.displaySize = { snap.displayWidth, snap.displayHeight };
    desc.device = device;

    const auto rc = g_pfnCreate(&g_context, &desc);
    if (rc != ffx_abi::FFX_OK)
    {
        BRIDGE_LOG_WARN("ffxFsr2ContextCreate failed: 0x%08X", static_cast<unsigned>(rc));
        return false;
    }

    g_contextCreated = true;
    g_contextDevice = device;
    g_contextSize = desiredSize;
    g_forceReset = true;
    BRIDGE_LOG_INFO("Created FSR 2 bridge context for %ux%u -> %ux%u", snap.renderWidth, snap.renderHeight,
                    snap.displayWidth, snap.displayHeight);
    return true;
}
} // namespace

bool Dispatch(ID3D12Device* device, ID3D12GraphicsCommandList* commandList, const bridge::re4::NativeFrameSnapshot& snap)
{
    if (device == nullptr || commandList == nullptr)
        return false;

    std::lock_guard lock(g_clientMutex);
    if (!EnsureShimLoadedLocked())
        return false;
    if (!EnsureContextLocked(device, snap))
        return false;

    ffx_abi::FfxFsr2DispatchDescription dd {};
    dd.commandList = commandList;
    dd.color = MakeFfxResource(snap.color.Get(), L"RE4_Color", ffx_abi::FFX_RESOURCE_STATE_COMPUTE_READ);
    dd.depth = MakeFfxResource(snap.depth.Get(), L"RE4_Depth", ffx_abi::FFX_RESOURCE_STATE_COMPUTE_READ, true);
    dd.motionVectors = MakeFfxResource(snap.motion.Get(), L"RE4_Motion", ffx_abi::FFX_RESOURCE_STATE_COMPUTE_READ);
    // AutoExposure flag is enabled (matches proven RE4 DLSS setup); leave exposure null.
    dd.reactive = MakeFfxResource(snap.reactive.Get(), L"RE4_Reactive", ffx_abi::FFX_RESOURCE_STATE_COMPUTE_READ);
    dd.output = MakeFfxResource(snap.output.Get(), L"RE4_Output", ffx_abi::FFX_RESOURCE_STATE_UNORDERED_ACCESS);

    dd.jitterOffset = { snap.jitterX, snap.jitterY };
    const float mvScaleX = (snap.motionScaleX != 0.0f) ? snap.motionScaleX : static_cast<float>(snap.renderWidth);
    const float mvScaleY = (snap.motionScaleY != 0.0f) ? snap.motionScaleY : static_cast<float>(snap.renderHeight);
    dd.motionVectorScale = { mvScaleX, mvScaleY };
    dd.renderSize = { snap.renderWidth, snap.renderHeight };
    dd.enableSharpening = false;
    dd.sharpness = 0.0f;
    dd.frameTimeDelta = snap.deltaTimeSeconds * 1000.0f;
    dd.preExposure = 1.0f;
    dd.reset = g_forceReset || snap.reset;
    dd.cameraNear = snap.cameraNear;
    dd.cameraFar = snap.cameraFar;
    dd.cameraFovAngleVertical = 2.0f * std::atan(snap.tanHalfFov);

    const auto rc = g_pfnDispatch(&g_context, &dd);
    if (rc == ffx_abi::FFX_OK)
    {
        g_forceReset = false;
        static std::atomic_flag loggedOk {};
        if (!loggedOk.test_and_set())
            BRIDGE_LOG_INFO("Standard OptiScaler evaluated %ux%u -> %ux%u via ffxFsr2ContextDispatch!",
                            snap.renderWidth, snap.renderHeight, snap.displayWidth, snap.displayHeight);
        return true;
    }

    g_forceReset = true;
    static std::atomic_flag loggedFail {};
    if (!loggedFail.test_and_set())
        BRIDGE_LOG_WARN("ffxFsr2ContextDispatch returned 0x%08X (OptiScaler inactive or failed); keeping native FSR 2",
                        static_cast<unsigned>(rc));
    return false;
}

void Shutdown()
{
    std::lock_guard lock(g_clientMutex);
    if (g_contextCreated && g_pfnDestroy != nullptr)
    {
        g_pfnDestroy(&g_context);
        g_contextCreated = false;
    }
}
} // namespace bridge::fsr2
