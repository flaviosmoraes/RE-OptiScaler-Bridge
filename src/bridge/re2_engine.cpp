#include "re2_engine.h"

#include "fsr2_client.h"
#include "log.h"
#include "re4_engine.h"

#include <d3d12.h>
#include <detours.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace bridge::re2
{
namespace
{
// Command input struct passed to FUN_142a35090(renderCtx, 2, &cmd).
// Exact layout verified from FUN_142855a20 (lines 154-167) and FUN_142a35090.
struct DlssEvalCmdInput
{
    uint8_t reset;
    uint8_t pad[3];
    uint32_t token; // engine's sharpness slot, repurposed as ring-buffer token
    uint32_t renderWidth;
    uint32_t renderHeight;
    void* colorTex;
    void* outputTex;
    void* depthTex;
    void* velocityTex;
    void* exposureTex;
};
static_assert(sizeof(DlssEvalCmdInput) == 0x38);

// Runtime payload built by RE2's DX12 command executor (case 0x1d in
// FUN_142a8c230 / FUN_142a87590 / FUN_142a91900 / FUN_142a8ed80) and passed to
// VendorExtension::vtable[28](self, 3, &params, 0x40, ...).
struct DlssEvalParams
{
    uint8_t reset;
    uint8_t pad[3];
    uint32_t renderWidth;
    uint32_t renderHeight;
    uint32_t token;
    ID3D12Resource* color;
    ID3D12Resource* output;
    ID3D12Resource* depth;
    ID3D12Resource* velocity;
    ID3D12Resource* exposure;
    ID3D12GraphicsCommandList* cmdList;
};
static_assert(sizeof(DlssEvalParams) == 0x40);

struct FrameMeta
{
    uint32_t token = 0;
    UINT renderWidth = 0;
    UINT renderHeight = 0;
    UINT displayWidth = 0;
    UINT displayHeight = 0;
    float jitterX = 0.0f;
    float jitterY = 0.0f;
    float tanHalfFov = 0.57735027f;
    float cameraNear = 0.1f;
    float cameraFar = 1000.0f;
    float deltaTimeSeconds = 0.0166667f;
    bool reset = false;
};

constexpr size_t kRingSize = 64;
std::array<FrameMeta, kRingSize> g_metaRing {};
std::atomic<uint32_t> g_nextToken { 1 };
std::atomic<bool> g_hooksActive { false };
std::atomic<bool> g_optiScalerFailed { false };

LARGE_INTEGER g_lastFrameQpc {};
double g_secondsPerTick = 0.0;

using UpscalePassFn = uint8_t(__fastcall*)(uintptr_t param1, uintptr_t renderCtx, uint8_t earlyFlag,
                                           uint32_t pingPongIdx);
using QueueDlssCmdFn = void(__fastcall*)(uintptr_t renderCtx, uint32_t subCmd, const DlssEvalCmdInput* cmd);
using VendorExtDispatchFn = void(__fastcall*)(void* self, int cmd, void* data, int dataSize, void* outResult);

UpscalePassFn g_originalUpscalePass = nullptr;
QueueDlssCmdFn g_queueDlssCmd = nullptr;
VendorExtDispatchFn g_originalNvVendorDispatch = nullptr;

void* ScanExecSectionUnique(const int* pattern, size_t patternLen, const char* label)
{
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (base == nullptr)
        return nullptr;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return nullptr;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return nullptr;

    const auto* sections = IMAGE_FIRST_SECTION(nt);
    const uint8_t* found = nullptr;
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections; ++s)
    {
        if ((sections[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
            continue;
        const auto* start = base + sections[s].VirtualAddress;
        const size_t size = sections[s].Misc.VirtualSize;

        bool multi = false;
        const uint8_t* hit = bridge::re4::ScanUniqueAob(start, size, pattern, patternLen, &multi);
        if (multi)
        {
            BRIDGE_LOG_WARN("Multiple AOB matches for %s in section %u", label, s);
            return nullptr;
        }
        if (hit != nullptr)
        {
            if (found != nullptr)
            {
                BRIDGE_LOG_WARN("%s AOB matched across multiple sections", label);
                return nullptr;
            }
            found = hit;
        }
    }
    return const_cast<uint8_t*>(found);
}

void HandleEvaluateUpscaler(const DlssEvalParams* params)
{
    if (params == nullptr || params->cmdList == nullptr || params->color == nullptr || params->output == nullptr ||
        params->depth == nullptr || params->velocity == nullptr)
    {
        return;
    }

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(params->color->GetDevice(IID_PPV_ARGS(&device))) || !device)
        return;

    const FrameMeta& meta = g_metaRing[params->token & (kRingSize - 1)];

    const D3D12_RESOURCE_DESC colorDesc = params->color->GetDesc();
    const D3D12_RESOURCE_DESC outputDesc = params->output->GetDesc();
    const D3D12_RESOURCE_DESC depthDesc = params->depth->GetDesc();
    const D3D12_RESOURCE_DESC velDesc = params->velocity->GetDesc();

    static std::atomic_flag loggedDescs {};
    if (!loggedDescs.test_and_set())
    {
        BRIDGE_LOG_INFO("RE2 case 0x1d resources: Color=%llux%u(fmt=%d) Output=%llux%u(fmt=%d) "
                        "Depth=%llux%u(fmt=%d) Vel=%llux%u(fmt=%d)",
                        static_cast<unsigned long long>(colorDesc.Width), colorDesc.Height,
                        static_cast<int>(colorDesc.Format), static_cast<unsigned long long>(outputDesc.Width),
                        outputDesc.Height, static_cast<int>(outputDesc.Format),
                        static_cast<unsigned long long>(depthDesc.Width), depthDesc.Height,
                        static_cast<int>(depthDesc.Format), static_cast<unsigned long long>(velDesc.Width),
                        velDesc.Height, static_cast<int>(velDesc.Format));
        BRIDGE_LOG_INFO("RE2 meta: render=%ux%u display=%ux%u jitter=(%.4f,%.4f) tanHalfFov=%.4f near=%.4f far=%.1f",
                        meta.renderWidth, meta.renderHeight, meta.displayWidth, meta.displayHeight, meta.jitterX,
                        meta.jitterY, meta.tanHalfFov, meta.cameraNear, meta.cameraFar);
    }

    bridge::re4::NativeFrameSnapshot snap {};
    snap.color = params->color;
    snap.output = params->output;
    snap.depth = params->depth;
    snap.motion = params->velocity;
    snap.renderWidth = (meta.renderWidth > 0) ? meta.renderWidth : params->renderWidth;
    snap.renderHeight = (meta.renderHeight > 0) ? meta.renderHeight : params->renderHeight;
    snap.displayWidth = (meta.displayWidth > 0) ? meta.displayWidth : static_cast<UINT>(outputDesc.Width);
    snap.displayHeight = (meta.displayHeight > 0) ? meta.displayHeight : outputDesc.Height;
    snap.jitterX = meta.jitterX;
    snap.jitterY = meta.jitterY;
    snap.tanHalfFov = meta.tanHalfFov;
    snap.cameraNear = meta.cameraNear;
    snap.cameraFar = meta.cameraFar;
    snap.deltaTimeSeconds = meta.deltaTimeSeconds;
    snap.reset = meta.reset || (params->reset != 0);
    // Detect HDR vs SDR automatically from color buffer format (R16G16B16A16_FLOAT / R11G11B10_FLOAT = HDR).
    snap.hdr = (colorDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || colorDesc.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
                colorDesc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT);
    // RE Engine raw velocity is in UV space; scale to pixels.
    snap.motionScaleX = -static_cast<float>(snap.renderWidth);
    snap.motionScaleY = -static_cast<float>(snap.renderHeight);

    if (!bridge::fsr2::Dispatch(device.Get(), params->cmdList, snap))
    {
        g_optiScalerFailed.store(true, std::memory_order_release);
    }
}

void __fastcall Hook_NvVendorExtDispatch(void* self, int cmd, void* data, int dataSize, void* outResult)
{
    if (cmd == 3 && data != nullptr)
    {
        HandleEvaluateUpscaler(reinterpret_cast<const DlssEvalParams*>(data));
        return;
    }
    if (g_originalNvVendorDispatch != nullptr)
        g_originalNvVendorDispatch(self, cmd, data, dataSize, outResult);
}

void __fastcall Hook_GenericVendorExtDispatch(void* /*self*/, int cmd, void* data, int /*dataSize*/, void* /*out*/)
{
    if (cmd == 3 && data != nullptr)
        HandleEvaluateUpscaler(reinterpret_cast<const DlssEvalParams*>(data));
}

bool TryBuildDlssCommandSafe(uintptr_t param1, uint32_t pingPongIdx, DlssEvalCmdInput& outCmd, FrameMeta& outMeta)
{
    __try
    {
        if (param1 == 0)
            return false;

        // Exact FSR 1.0 active check from FUN_14285b710 line 555.
        if (*reinterpret_cast<const int32_t*>(param1 + 0x17f0) == 0)
            return false;
        if (*reinterpret_cast<const uintptr_t*>(param1 + 0x170) == 0)
            return false;

        const float rw = *reinterpret_cast<const float*>(param1 + 0x1730) -
                         *reinterpret_cast<const float*>(param1 + 0x1728);
        const float rh = *reinterpret_cast<const float*>(param1 + 0x1734) -
                         *reinterpret_cast<const float*>(param1 + 0x172c);
        const float dw = *reinterpret_cast<const float*>(param1 + 0x1740) -
                         *reinterpret_cast<const float*>(param1 + 0x1738);
        const float dh = *reinterpret_cast<const float*>(param1 + 0x1744) -
                         *reinterpret_cast<const float*>(param1 + 0x173c);
        if (!(rw > 0.0f && rh > 0.0f && dw > 0.0f && dh > 0.0f))
            return false;

        const uint64_t idx = pingPongIdx & 1u;
        void* colorTex = *reinterpret_cast<void* const*>(param1 + 0x298 + idx * 8);
        if (colorTex == nullptr)
            colorTex = *reinterpret_cast<void* const*>(param1 + 0x218);
        void* outputTex = *reinterpret_cast<void* const*>(param1 + 0x140);
        void* depthTex = *reinterpret_cast<void* const*>(param1 + 0x4e0);
        void* velocityTex = *reinterpret_cast<void* const*>(param1 + 0x488);
        void* exposureTex = *reinterpret_cast<void* const*>(param1 + 0x458);
        if (exposureTex == nullptr)
            exposureTex = velocityTex; // non-null dummy so case 0x1d never dereferences null

        if (colorTex == nullptr || outputTex == nullptr || depthTex == nullptr || velocityTex == nullptr)
            return false;

        // Read SceneInfo at param1 + 0xf40 (verified from FUN_142a323d0).
        const uintptr_t sceneInfo = param1 + 0xf40;
        const float proj22 = *reinterpret_cast<const float*>(sceneInfo + 0xd4);
        const float proj31 = *reinterpret_cast<const float*>(sceneInfo + 0xe0);
        const float proj32 = *reinterpret_cast<const float*>(sceneInfo + 0xe4);
        const float camNear = *reinterpret_cast<const float*>(sceneInfo + 0x1cc);
        const float camFar = *reinterpret_cast<const float*>(sceneInfo + 0x1dc);

        outMeta.renderWidth = static_cast<UINT>(rw);
        outMeta.renderHeight = static_cast<UINT>(rh);
        outMeta.displayWidth = static_cast<UINT>(dw);
        outMeta.displayHeight = static_cast<UINT>(dh);
        outMeta.tanHalfFov =
            (std::isfinite(proj22) && std::fabs(proj22) > 0.01f) ? (1.0f / std::fabs(proj22)) : 0.57735027f;
        outMeta.jitterX = std::isfinite(proj31) ? (proj31 * rw * 0.5f) : 0.0f;
        outMeta.jitterY = std::isfinite(proj32) ? (-proj32 * rh * 0.5f) : 0.0f;
        outMeta.cameraNear = (std::isfinite(camNear) && camNear > 0.0001f && camNear < 100.0f) ? camNear : 0.1f;
        outMeta.cameraFar = (std::isfinite(camFar) && camFar > outMeta.cameraNear && camFar < 100000.0f) ? camFar
                                                                                                         : 1000.0f;
        outMeta.reset = (*reinterpret_cast<const uint8_t*>(param1 + 0x485) != 0);

        outCmd = {};
        outCmd.reset = outMeta.reset ? 1u : 0u;
        outCmd.renderWidth = outMeta.renderWidth;
        outCmd.renderHeight = outMeta.renderHeight;
        outCmd.colorTex = colorTex;
        outCmd.outputTex = outputTex;
        outCmd.depthTex = depthTex;
        outCmd.velocityTex = velocityTex;
        outCmd.exposureTex = exposureTex;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

uint8_t __fastcall Hook_UpscalePass(uintptr_t param1, uintptr_t renderCtx, uint8_t earlyFlag, uint32_t pingPongIdx)
{
    if (!g_optiScalerFailed.load(std::memory_order_acquire) && g_queueDlssCmd != nullptr && renderCtx != 0)
    {
        DlssEvalCmdInput cmd {};
        FrameMeta meta {};
        if (TryBuildDlssCommandSafe(param1, pingPongIdx, cmd, meta))
        {
            float dt = 0.0166667f;
            LARGE_INTEGER now {};
            if (g_secondsPerTick > 0.0 && QueryPerformanceCounter(&now))
            {
                if (g_lastFrameQpc.QuadPart != 0 && now.QuadPart > g_lastFrameQpc.QuadPart)
                {
                    const double elapsed =
                        static_cast<double>(now.QuadPart - g_lastFrameQpc.QuadPart) * g_secondsPerTick;
                    dt = static_cast<float>(std::clamp(elapsed, 0.0001, 1.0));
                }
                g_lastFrameQpc = now;
            }
            meta.deltaTimeSeconds = dt;

            const uint32_t token = g_nextToken.fetch_add(1, std::memory_order_relaxed);
            meta.token = token;
            cmd.token = token;
            g_metaRing[token & (kRingSize - 1)] = meta;

            static std::atomic_flag loggedHook {};
            if (!loggedHook.test_and_set())
            {
                BRIDGE_LOG_INFO("Intercepted RE2 FSR 1.0 pass (early=%u, idx=%u): %ux%u -> %ux%u, queuing opcode 0x1d",
                                static_cast<unsigned>(earlyFlag), pingPongIdx, meta.renderWidth, meta.renderHeight,
                                meta.displayWidth, meta.displayHeight);
            }

            g_queueDlssCmd(renderCtx, 2, &cmd);
            return 1;
        }
    }
    return g_originalUpscalePass(param1, renderCtx, earlyFlag, pingPongIdx);
}

void PatchVendorVtableSlot(uintptr_t imageBase, size_t imageSize, uintptr_t vtableRva, const char* vendorName)
{
    if (vtableRva + 0xe8 > imageSize)
        return;

    auto** vtable = reinterpret_cast<void**>(imageBase + vtableRva);
    const auto slot0 = reinterpret_cast<uintptr_t>(vtable[0]);
    const auto slot28 = reinterpret_cast<uintptr_t>(vtable[28]);
    if (slot0 < imageBase || slot0 >= imageBase + imageSize || slot28 < imageBase || slot28 >= imageBase + imageSize)
        return;

    DWORD oldProt = 0;
    if (VirtualProtect(&vtable[28], sizeof(void*), PAGE_READWRITE, &oldProt))
    {
        vtable[28] = reinterpret_cast<void*>(&Hook_GenericVendorExtDispatch);
        VirtualProtect(&vtable[28], sizeof(void*), oldProt, &oldProt);
        BRIDGE_LOG_INFO("Patched %s VendorExtension vtable[28] at %p", vendorName, &vtable[28]);
    }
}
} // namespace

bool InstallEngineHooks()
{
    if (g_hooksActive.load(std::memory_order_acquire))
        return true;

    // 1. FUN_14285b710 — RE2 Upscaling pass (FSR 1.0 / Deinterlace / DLSS)
    constexpr std::array<int, 32> kUpscaleAob {
        0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0x68, 0xFF,
        0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x98, 0x01, 0x00, 0x00, 0x0F, 0x29, 0xBC, 0x24, 0x70, 0x01, 0x00,
    };

    // 2. FUN_142a35090 — Queue opcode 0x1d (DLSS Evaluate) onto RenderContext
    constexpr std::array<int, 32> kQueueDlssAob {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B,
        0xF2, 0x49, 0x8B, 0xF8, 0xBA, 0x1D, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0x44, 0x8D, 0x42, 0x33,
    };

    // 3. FUN_142baea30 — NVIDIA VendorExtension::vtable[28] (offset 0xe0)
    constexpr std::array<int, 32> kNvVendorAob {
        0x48, 0x83, 0xEC, 0x28, 0x4D, 0x8B, 0xD0, 0x85, 0xD2, 0x74, 0x56, 0x83, 0xEA, 0x01, 0x74, 0x36,
        0x83, 0xEA, 0x01, 0x74, 0x1B, 0x83, 0xFA, 0x01, 0x75, 0x57, 0x41, 0x83, 0xF9, 0x40, 0x75, 0x51,
    };

    void* upscaleTarget = ScanExecSectionUnique(kUpscaleAob.data(), kUpscaleAob.size(), "RE2_UpscalePass");
    void* queueDlssTarget = ScanExecSectionUnique(kQueueDlssAob.data(), kQueueDlssAob.size(), "RE2_QueueDlssCmd");
    void* nvVendorTarget = ScanExecSectionUnique(kNvVendorAob.data(), kNvVendorAob.size(), "RE2_NvVendorExtDispatch");

    if (upscaleTarget == nullptr || queueDlssTarget == nullptr)
    {
        BRIDGE_LOG_ERROR("Failed to locate RE2 hooks (upscale=%p, queueDlss=%p)", upscaleTarget, queueDlssTarget);
        return false;
    }

    LARGE_INTEGER freq {};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0)
        g_secondsPerTick = 1.0 / static_cast<double>(freq.QuadPart);

    g_originalUpscalePass = reinterpret_cast<UpscalePassFn>(upscaleTarget);
    g_queueDlssCmd = reinterpret_cast<QueueDlssCmdFn>(queueDlssTarget);
    g_originalNvVendorDispatch = reinterpret_cast<VendorExtDispatchFn>(nvVendorTarget);

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    DetourAttach(reinterpret_cast<PVOID*>(&g_originalUpscalePass), Hook_UpscalePass);
    if (g_originalNvVendorDispatch != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&g_originalNvVendorDispatch), Hook_NvVendorExtDispatch);
    if (const auto err = DetourTransactionCommit(); err != NO_ERROR)
    {
        g_originalUpscalePass = nullptr;
        g_originalNvVendorDispatch = nullptr;
        BRIDGE_LOG_ERROR("DetourTransactionCommit failed for RE2 hooks: %ld", err);
        return false;
    }

    // Also patch AMD and Intel VendorExtension vtable[28] (offset 0xe0) so non-NVIDIA GPUs work seamlessly.
    const auto imageBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imageBase);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(imageBase + dos->e_lfanew);
    const size_t imageSize = nt->OptionalHeader.SizeOfImage;
    PatchVendorVtableSlot(imageBase, imageSize, 0x5A49920, "AMD");
    PatchVendorVtableSlot(imageBase, imageSize, 0x5A20120, "Intel");

    g_hooksActive.store(true, std::memory_order_release);
    BRIDGE_LOG_INFO("Installed RE2 hooks: UpscalePass=%p, QueueDlssCmd=%p, NvVendorDispatch=%p", upscaleTarget,
                    queueDlssTarget, nvVendorTarget);
    return true;
}

bool IsEngineHookActive()
{
    return g_hooksActive.load(std::memory_order_acquire);
}
} // namespace bridge::re2
