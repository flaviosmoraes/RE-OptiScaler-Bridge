#include "dmc5_engine.h"

#include "frame_snapshot.h"
#include "fsr2_client.h"
#include "log.h"
#include "mv_convert.h"

#include <d3d12.h>
#include <detours.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace bridge::dmc5
{
using Microsoft::WRL::ComPtr;

namespace
{
struct Dmc5FrameEntry
{
    bridge::NativeFrameSnapshot snap {};
    ComPtr<ID3D12Resource> altColor; // Other ping-pong buffer (pre-FXAA ToneMapping output)
    float deltaJitterNdcX = 0.0f;
    float deltaJitterNdcY = 0.0f;
};

struct CmdListState
{
    ID3D12PipelineState* pso = nullptr;
    ID3D12RootSignature* graphicsRootSig = nullptr;
    std::array<ID3D12DescriptorHeap*, 2> heaps {};
    UINT heapCount = 0;
    bool fxaaSkipped = false;
};

// Stream subobject parser for ID3D12Device2::CreatePipelineState
template <typename T>
struct alignas(void*) StreamSubobject
{
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
    T inner;
};

size_t SubobjectStepSize(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type)
{
    switch (type)
    {
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
        return sizeof(StreamSubobject<ID3D12RootSignature*>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
        return sizeof(StreamSubobject<D3D12_SHADER_BYTECODE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
        return sizeof(StreamSubobject<D3D12_STREAM_OUTPUT_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
        return sizeof(StreamSubobject<D3D12_BLEND_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
        return sizeof(StreamSubobject<UINT>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:
        return sizeof(StreamSubobject<D3D12_RASTERIZER_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
        return sizeof(StreamSubobject<D3D12_DEPTH_STENCIL_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
        return sizeof(StreamSubobject<D3D12_INPUT_LAYOUT_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
        return sizeof(StreamSubobject<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
        return sizeof(StreamSubobject<D3D12_PRIMITIVE_TOPOLOGY_TYPE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
        return sizeof(StreamSubobject<D3D12_RT_FORMAT_ARRAY>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
        return sizeof(StreamSubobject<DXGI_FORMAT>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
        return sizeof(StreamSubobject<DXGI_SAMPLE_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:
        return sizeof(StreamSubobject<UINT>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
        return sizeof(StreamSubobject<D3D12_CACHED_PIPELINE_STATE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:
        return sizeof(StreamSubobject<D3D12_PIPELINE_STATE_FLAGS>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
        return sizeof(StreamSubobject<D3D12_DEPTH_STENCIL_DESC1>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
        return sizeof(StreamSubobject<D3D12_VIEW_INSTANCING_DESC>);
    default:
        return 0;
    }
}

bool ParseGraphicsStreamPS(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, D3D12_SHADER_BYTECODE& outVs,
                           D3D12_SHADER_BYTECODE& outPs, D3D12_RT_FORMAT_ARRAY& outRtv)
{
    outVs = {};
    outPs = {};
    outRtv = {};
    if (desc == nullptr || desc->pPipelineStateSubobjectStream == nullptr || desc->SizeInBytes < sizeof(void*))
        return false;

    const auto* cursor = static_cast<const uint8_t*>(desc->pPipelineStateSubobjectStream);
    const auto* end = cursor + desc->SizeInBytes;
    bool foundPs = false;
    while (cursor + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE) <= end)
    {
        const auto type = *reinterpret_cast<const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*>(cursor);
        const size_t step = SubobjectStepSize(type);
        if (step == 0 || cursor + step > end)
            break;

        if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS)
            outVs = reinterpret_cast<const StreamSubobject<D3D12_SHADER_BYTECODE>*>(cursor)->inner;
        else if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS)
        {
            outPs = reinterpret_cast<const StreamSubobject<D3D12_SHADER_BYTECODE>*>(cursor)->inner;
            foundPs = true;
        }
        else if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS)
            outRtv = reinterpret_cast<const StreamSubobject<D3D12_RT_FORMAT_ARRAY>*>(cursor)->inner;

        cursor += step;
    }
    return foundPs;
}

std::atomic<ID3D12PipelineState*> g_upscalePso { nullptr };
std::atomic<ID3D12PipelineState*> g_fxaaPso { nullptr };
std::atomic<ID3D12PipelineState*> g_toneMapPso { nullptr };
std::atomic<bool> g_hooksActive { false };
std::atomic<bool> g_upscalerActive { false };
std::atomic<bool> g_optiScalerFailed { false };
std::atomic<uint64_t> g_taaFrame { 0 };
std::atomic<uint64_t> g_lastUpscaleFrame { 0 };

std::mutex g_zeroCbvMutex;
ComPtr<ID3D12Resource> g_zeroCbvBuf;
std::atomic<D3D12_GPU_VIRTUAL_ADDRESS> g_zeroCbvGpuVa { 0 };

D3D12_GPU_VIRTUAL_ADDRESS EnsureZeroCbv(ID3D12Device* dev)
{
    D3D12_GPU_VIRTUAL_ADDRESS va = g_zeroCbvGpuVa.load(std::memory_order_acquire);
    if (va != 0 || dev == nullptr)
        return va;

    std::lock_guard lock(g_zeroCbvMutex);
    va = g_zeroCbvGpuVa.load(std::memory_order_relaxed);
    if (va != 0)
        return va;

    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ComPtr<ID3D12Resource> buf;
    if (SUCCEEDED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                               nullptr, IID_PPV_ARGS(&buf))) &&
        buf)
    {
        void* mapped = nullptr;
        D3D12_RANGE empty { 0, 0 };
        if (SUCCEEDED(buf->Map(0, &empty, &mapped)) && mapped != nullptr)
        {
            std::memset(mapped, 0, 256);
            buf->Unmap(0, nullptr);
        }
        va = buf->GetGPUVirtualAddress();
        g_zeroCbvBuf = std::move(buf);
        g_zeroCbvGpuVa.store(va, std::memory_order_release);
    }
    return va;
}

// DXBC container digest for DMC5 CopyImageWithDepth PS (2184 bytes).
constexpr std::array<uint8_t, 16> kCopyImageWithDepthPsDigest {
    0xb9, 0x8b, 0xdf, 0x35, 0x29, 0x16, 0xbc, 0x8d, 0xf1, 0x70, 0x00, 0x1d, 0xec, 0x32, 0xf1, 0x85,
};
// DXBC container digest for DMC5 post-ToneMapping FXAA 3.11 PS (7832 bytes).
constexpr std::array<uint8_t, 16> kFxaaPsDigest {
    0x63, 0xff, 0xc1, 0x60, 0x04, 0x54, 0xfd, 0x52, 0xeb, 0xb3, 0xc5, 0x40, 0xb1, 0x9b, 0x7a, 0x76,
};
// DXBC container digest for DMC5 ToneMapping PS (20032 bytes).
constexpr std::array<uint8_t, 16> kToneMapPsDigest {
    0xed, 0x34, 0xeb, 0xb9, 0xbc, 0xf4, 0xb2, 0xf6, 0xb6, 0xc3, 0x32, 0x99, 0xd2, 0xcf, 0xb5, 0xcc,
};

std::mutex g_queueMutex;
std::deque<Dmc5FrameEntry> g_frameQueue;
thread_local bool g_inBridgeEval = false;

LARGE_INTEGER g_lastFrameQpc {};
double g_secondsPerTick = 0.0;

std::shared_mutex g_cmdMutex;
std::unordered_map<ID3D12GraphicsCommandList*, std::unique_ptr<CmdListState>> g_cmdStates;

CmdListState* GetCmdStateFast(ID3D12GraphicsCommandList* list)
{
    static thread_local ID3D12GraphicsCommandList* cachedList = nullptr;
    static thread_local CmdListState* cachedState = nullptr;
    if (cachedList == list && cachedState != nullptr)
        return cachedState;

    {
        std::shared_lock lock(g_cmdMutex);
        if (const auto it = g_cmdStates.find(list); it != g_cmdStates.end())
        {
            cachedList = list;
            cachedState = it->second.get();
            return cachedState;
        }
    }

    std::unique_lock lock(g_cmdMutex);
    auto& ptr = g_cmdStates[list];
    if (!ptr)
        ptr = std::make_unique<CmdListState>();
    cachedList = list;
    cachedState = ptr.get();
    return cachedState;
}

// Engine hook typedefs
using UpscalePassFn = void(__fastcall*)(uintptr_t renderOutput, uintptr_t renderCtx, uint8_t earlyFlag,
                                        uint32_t pingPongIdx);
using TaaPassFn = void(__fastcall*)(uintptr_t toneMapImpl, uintptr_t renderCtx, uint32_t* pingPongIdx,
                                    uint8_t param4);
using GetJitterScaleFn = float(__fastcall*)(uintptr_t toneMapComponent);
using SetImageQualityRateFn = void(__fastcall*)(uintptr_t renderOutput, float rate);
using DeserializeMsgFn = uint64_t(__fastcall*)(uintptr_t msgResource, uintptr_t streamPtr);

UpscalePassFn g_origUpscalePass = nullptr;
TaaPassFn g_origTaaPass = nullptr;
GetJitterScaleFn g_origGetJitterScale = nullptr;
SetImageQualityRateFn g_origSetImageQualityRate = nullptr;
DeserializeMsgFn g_origDeserializeMsg = nullptr;

// Optional custom internal resolution scale (0.50..0.99) loaded once from dmc5_fsr2_bridge.ini [Scaling] ImageQualityPercent.
// 0.0f means automatic standard DLSS/FSR2 preset mapping (60%->58.8%, 70%->66.7%, 80%->76.9%).
float g_customImageQualityScale = 0.0f;

float LoadCustomImageQualityScale()
{
    wchar_t path[MAX_PATH] {};
    HMODULE selfMod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&LoadCustomImageQualityScale), &selfMod))
        return 0.0f;
    const DWORD len = GetModuleFileNameW(selfMod, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return 0.0f;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash == nullptr)
        return 0.0f;
    wcscpy_s(slash + 1, MAX_PATH - static_cast<size_t>(slash + 1 - path), L"dmc5_fsr2_bridge.ini");
    const UINT pct = GetPrivateProfileIntW(L"Scaling", L"ImageQualityPercent", 0, path);
    if (pct >= 33 && pct <= 99)
    {
        BRIDGE_LOG_INFO("Loaded custom DMC5 ImageQualityPercent=%u%% from dmc5_fsr2_bridge.ini", pct);
        return static_cast<float>(pct) / 100.0f;
    }
    return 0.0f;
}

float MapDmc5ImageQualityRate(float rate)
{
    if (!(rate > 0.1f && rate < 0.999f))
        return rate;
    if (g_customImageQualityScale >= 0.33f && g_customImageQualityScale <= 0.99f)
        return g_customImageQualityScale;
    // Map DMC5's 5 discrete 10% menu slots (<100%) to the 5 standard DLSS/FSR2 quality presets:
    //   50% -> 33.3% (Ultra Performance, 1/3.0)
    //   60% -> 50.0% (Performance,       1/2.0)
    //   70% -> 58.8% (Balanced,          1/1.7)
    //   80% -> 66.7% (Quality,           1/1.5 -> exact 1280x720 at 1080p)
    //   90% -> 76.9% (Ultra Quality,     1/1.3)
    if (std::fabs(rate - 0.50f) < 0.01f)
        return 1.0f / 3.0f;
    if (std::fabs(rate - 0.60f) < 0.01f)
        return 0.50f;
    if (std::fabs(rate - 0.70f) < 0.01f)
        return 1.0f / 1.7f;
    if (std::fabs(rate - 0.80f) < 0.01f)
        return 1.0f / 1.5f;
    if (std::fabs(rate - 0.90f) < 0.01f)
        return 1.0f / 1.3f;
    return rate;
}

void __fastcall Hook_SetImageQualityRate(uintptr_t renderOutput, float rate)
{
    const float mapped = MapDmc5ImageQualityRate(rate);
    if (std::fabs(mapped - rate) > 0.0001f)
    {
        static float lastLoggedIn = -1.0f;
        if (std::fabs(rate - lastLoggedIn) > 0.001f)
        {
            lastLoggedIn = rate;
            BRIDGE_LOG_INFO("Mapped DMC5 ImageQualityRate %.0f%% -> %.2f%%", rate * 100.0f, mapped * 100.0f);
        }
    }
    g_origSetImageQualityRate(renderOutput, mapped);
}

bool LooksLikeCanonicalPtr(uintptr_t p);

bool LooksLikeWStrPtr(uintptr_t p)
{
    return p >= 0x10000ull && p <= 0x00007FFFFFFFFFFFull && (p & 1ull) == 0;
}

bool GuidMatches(uintptr_t entry, uint32_t g0, uint32_t g1, uint32_t g2, uint32_t g3)
{
    const auto* g = reinterpret_cast<const uint32_t*>(entry);
    return g[0] == g0 && g[1] == g1 && g[2] == g2 && g[3] == g3;
}

const wchar_t* LocalizedPresetLabel(int32_t langId, int32_t presetIdx)
{
    // RE Engine via::Language enum:
    //   0=JP, 1=EN, 2=FR, 3=IT, 4=DE, 5=ES, 6=RU, 7=PL, 9=PT, 10=PT-BR, 11=KO, 12=ZH-TW, 13=ZH-CN
    static constexpr const wchar_t* kEn[5] = {
        L"Ultra Performance", L"Performance", L"Balanced", L"Quality", L"Ultra Quality",
    };
    static constexpr const wchar_t* kPt[5] = {
        L"Desempenho Ultra", L"Desempenho", L"Equilibrado", L"Qualidade", L"Qualidade Ultra",
    };
    static constexpr const wchar_t* kEs[5] = {
        L"Rendimiento Ultra", L"Rendimiento", L"Equilibrado", L"Calidad", L"Calidad Ultra",
    };
    static constexpr const wchar_t* kFr[5] = {
        L"Ultra Performance", L"Performance", L"\u00C9quilibr\u00E9", L"Qualit\u00E9", L"Ultra Qualit\u00E9",
    };
    static constexpr const wchar_t* kIt[5] = {
        L"Prestazioni Ultra", L"Prestazioni", L"Bilanciato", L"Qualit\u00E0", L"Qualit\u00E0 Ultra",
    };
    static constexpr const wchar_t* kDe[5] = {
        L"Ultra-Leistung", L"Leistung", L"Ausgeglichen", L"Qualit\u00E4t", L"Ultra-Qualit\u00E4t",
    };
    static constexpr const wchar_t* kRu[5] = {
        L"\u0423\u043B\u044C\u0442\u0440\u0430\u043F\u0440\u043E\u0438\u0437\u0432.",
        L"\u041F\u0440\u043E\u0438\u0437\u0432\u043E\u0434\u0438\u0442.",
        L"\u0411\u0430\u043B\u0430\u043D\u0441",
        L"\u041A\u0430\u0447\u0435\u0441\u0442\u0432\u043E",
        L"\u0423\u043B\u044C\u0442\u0440\u0430\u043A\u0430\u0447\u0435\u0441\u0442\u0432\u043E",
    };
    static constexpr const wchar_t* kPl[5] = {
        L"Ultra wydajno\u015B\u0107", L"Wydajno\u015B\u0107", L"Zr\u00F3wnowa\u017Cony", L"Jako\u015B\u0107",
        L"Ultra jako\u015B\u0107",
    };
    static constexpr const wchar_t* kJp[5] = {
        L"\u30A6\u30EB\u30C8\u30E9\u30D1\u30D5\u30A9\u30FC\u30DE\u30F3\u30B9",
        L"\u30D1\u30D5\u30A9\u30FC\u30DE\u30F3\u30B9",
        L"\u30D0\u30E9\u30F3\u30B9",
        L"\u30AF\u30AA\u30EA\u30C6\u30A3",
        L"\u30A6\u30EB\u30C8\u30E9\u30AF\u30AA\u30EA\u30C6\u30A3",
    };
    static constexpr const wchar_t* kKo[5] = {
        L"\uC6B8\uD2B8\uB77C \uC131\uB2A5", L"\uC131\uB2A5", L"\uADE0\uD615", L"\uD488\uC9C8",
        L"\uC6B8\uD2B8\uB77C \uD488\uC9C8",
    };
    static constexpr const wchar_t* kZhTw[5] = {
        L"\u6975\u81F4\u6548\u80FD", L"\u6548\u80FD", L"\u5E73\u8861", L"\u54C1\u8CEA", L"\u6975\u81F4\u54C1\u8CEA",
    };
    static constexpr const wchar_t* kZhCn[5] = {
        L"\u8D85\u9AD8\u6027\u80FD", L"\u6027\u80FD", L"\u5E73\u8861", L"\u8D28\u91CF", L"\u8D85\u9AD8\u8D28\u91CF",
    };

    switch (langId)
    {
    case 0:
        return kJp[presetIdx];
    case 2:
        return kFr[presetIdx];
    case 3:
        return kIt[presetIdx];
    case 4:
        return kDe[presetIdx];
    case 5:
        return kEs[presetIdx];
    case 6:
        return kRu[presetIdx];
    case 7:
        return kPl[presetIdx];
    case 9:
    case 10:
        return kPt[presetIdx];
    case 11:
        return kKo[presetIdx];
    case 12:
        return kZhTw[presetIdx];
    case 13:
        return kZhCn[presetIdx];
    default:
        return kEn[presetIdx];
    }
}

void PatchDmc5MessageTableSafe(uintptr_t msgResource)
{
    if (msgResource == 0 || (g_customImageQualityScale >= 0.33f && g_customImageQualityScale <= 0.99f))
        return;

    __try
    {
        const uintptr_t data = *reinterpret_cast<const uintptr_t*>(msgResource + 0x220);
        if (!LooksLikeCanonicalPtr(data))
            return;
        const auto* hdr = reinterpret_cast<const int32_t*>(data);
        if (hdr[0] != 0x0e || hdr[1] != 0x47534d47)
            return;
        const uintptr_t infoPtr = *reinterpret_cast<const uintptr_t*>(data + 0x08);
        if (!LooksLikeCanonicalPtr(infoPtr))
            return;
        const auto* info = reinterpret_cast<const int32_t*>(infoPtr);
        const int32_t entryCount = info[0];
        const int32_t langCount = info[2];
        if (entryCount <= 128 || entryCount > 200000 || langCount <= 0 || langCount > 64)
            return;

        const auto* entries = reinterpret_cast<const uintptr_t*>(info + 0x0e);
        // Verify exact DMC5 PC Graphics Options GMSG table (156 entries):
        //   [113] 50%  = B130D2C1-40E9938D-28AB0497-2315C78C
        //   [114] 60%  = DE9D2CD2-4C0DAB4F-F839BBB3-2DDA440E
        //   [115] 70%  = 6CEA903C-4A741FC1-9C9440AD-C2A147D0
        //   [116] 80%  = 2DDA60CD-44D0E16F-CCE00688-1F517073
        //   [117] 90%  = F5F36056-434A744E-00BDE3BA-D09382F2
        //   [128] 200% = 3CBBF269-4509EED7-DA6F01AE-8D13D53F
        if (!LooksLikeCanonicalPtr(entries[113]) || !LooksLikeCanonicalPtr(entries[114]) ||
            !LooksLikeCanonicalPtr(entries[115]) || !LooksLikeCanonicalPtr(entries[116]) ||
            !LooksLikeCanonicalPtr(entries[117]) || !LooksLikeCanonicalPtr(entries[128]))
            return;

        if (!GuidMatches(entries[113], 0xB130D2C1u, 0x40E9938Du, 0x28AB0497u, 0x2315C78Cu) ||
            !GuidMatches(entries[114], 0xDE9D2CD2u, 0x4C0DAB4Fu, 0xF839BBB3u, 0x2DDA440Eu) ||
            !GuidMatches(entries[115], 0x6CEA903Cu, 0x4A741FC1u, 0x9C9440ADu, 0xC2A147D0u) ||
            !GuidMatches(entries[116], 0x2DDA60CDu, 0x44D0E16Fu, 0xCCE00688u, 0x1F517073u) ||
            !GuidMatches(entries[117], 0xF5F36056u, 0x434A744Eu, 0x00BDE3BAu, 0xD09382F2u) ||
            !GuidMatches(entries[128], 0x3CBBF269u, 0x4509EED7u, 0xDA6F01AEu, 0x8D13D53Fu))
            return;

        const uintptr_t langIdsPtr = *reinterpret_cast<const uintptr_t*>(info + 8);
        const auto* langIds = LooksLikeCanonicalPtr(langIdsPtr) ? reinterpret_cast<const int32_t*>(langIdsPtr) : nullptr;

        for (int32_t k = 0; k < 5; ++k)
        {
            auto** langs = reinterpret_cast<const wchar_t**>(entries[113 + k] + 0x28);
            for (int32_t l = 0; l < langCount; ++l)
            {
                if (LooksLikeWStrPtr(reinterpret_cast<uintptr_t>(langs[l])))
                {
                    const int32_t langId = (langIds != nullptr) ? langIds[l] : l;
                    langs[l] = LocalizedPresetLabel(langId, k);
                }
            }
        }
        BRIDGE_LOG_INFO("Patched DMC5 ImageQuality GMSG menu labels across %d languages", langCount);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

uint64_t __fastcall Hook_DeserializeMsg(uintptr_t msgResource, uintptr_t streamPtr)
{
    const uint64_t ret = g_origDeserializeMsg(msgResource, streamPtr);
    if ((ret & 0xFFu) != 0)
        PatchDmc5MessageTableSafe(msgResource);
    return ret;
}

// D3D12 hook typedefs
using D3D12CreateDeviceFn = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using CreatePipelineStateFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*,
                                                          REFIID, void**);
using CreateCommandListFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, D3D12_COMMAND_LIST_TYPE,
                                                        ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void**);
using ResetFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
using DrawInstancedFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
using SetPipelineStateFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using SetDescriptorHeapsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
using SetGraphicsRootSignatureFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);

D3D12CreateDeviceFn o_D3D12CreateDevice = nullptr;
CreatePipelineStateFn o_CreatePipelineState = nullptr;
CreateCommandListFn o_CreateCommandList = nullptr;
ResetFn o_Reset = nullptr;
DrawInstancedFn o_DrawInstanced = nullptr;
SetPipelineStateFn o_SetPipelineState = nullptr;
SetDescriptorHeapsFn o_SetDescriptorHeaps = nullptr;
SetGraphicsRootSignatureFn o_SetGraphicsRootSignature = nullptr;

std::atomic<bool> g_deviceHooked { false };
std::atomic<bool> g_cmdListHooked { false };

const uint8_t* ScanUniqueAobLocal(const uint8_t* base, size_t size, const int* pattern, size_t patternLen, bool* multi)
{
    if (multi != nullptr)
        *multi = false;
    if (base == nullptr || pattern == nullptr || patternLen == 0 || size < patternLen)
        return nullptr;

    const uint8_t* match = nullptr;
    for (size_t i = 0; i + patternLen <= size; ++i)
    {
        bool ok = true;
        for (size_t j = 0; j < patternLen; ++j)
        {
            if (pattern[j] >= 0 && base[i + j] != static_cast<uint8_t>(pattern[j]))
            {
                ok = false;
                break;
            }
        }
        if (ok)
        {
            if (match != nullptr)
            {
                if (multi != nullptr)
                    *multi = true;
                return nullptr;
            }
            match = base + i;
        }
    }
    return match;
}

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
        bool multi = false;
        const uint8_t* hit =
            ScanUniqueAobLocal(base + sections[s].VirtualAddress, sections[s].Misc.VirtualSize, pattern, patternLen,
                               &multi);
        if (multi)
        {
            BRIDGE_LOG_WARN("Multiple AOB matches for DMC5 %s", label);
            return nullptr;
        }
        if (hit != nullptr)
        {
            if (found != nullptr)
                return nullptr;
            found = hit;
        }
    }
    return const_cast<uint8_t*>(found);
}

bool LooksLikeCanonicalPtr(uintptr_t p)
{
    return p >= 0x10000ull && p <= 0x00007FFFFFFFFFFFull && (p & 7ull) == 0;
}

ID3D12Resource* ExtractDmc5D3D12Resource(void* viewPtr, bool isUav)
{
    if (viewPtr == nullptr)
        return nullptr;

    __try
    {
        // Verified DMC5 SRV/UAV layout:
        //   SRV: view + 0x40 -> TextureDX12 + 0x98 -> holder + 0x18 -> ID3D12Resource*
        //   UAV: view + 0x38 -> TextureDX12 + 0x98 -> holder + 0x18 -> ID3D12Resource*
        const auto view = reinterpret_cast<uintptr_t>(viewPtr);
        const uintptr_t inner = *reinterpret_cast<const uintptr_t*>(view + (isUav ? 0x38u : 0x40u));
        if (!LooksLikeCanonicalPtr(inner))
            return nullptr;
        const uintptr_t holder = *reinterpret_cast<const uintptr_t*>(inner + 0x98u);
        if (!LooksLikeCanonicalPtr(holder))
            return nullptr;
        const uintptr_t resPtr = *reinterpret_cast<const uintptr_t*>(holder + 0x18u);
        return LooksLikeCanonicalPtr(resPtr) ? reinterpret_cast<ID3D12Resource*>(resPtr) : nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return nullptr;
    }
}

bool TryCaptureFrameSafe(uintptr_t renderOutput, uint32_t pingPongIdx, Dmc5FrameEntry& out)
{
    __try
    {
        if (renderOutput == 0)
            return false;

        // Only upscale when ImageQuality < 1.0 (e.g. 50%..90%) and not Interlaced
        const float imgQuality = *reinterpret_cast<const float*>(renderOutput + 0x12bc);
        if (!(imgQuality > 0.1f && imgQuality < 0.999f))
            return false;

        const float rw = *reinterpret_cast<const float*>(renderOutput + 0x12e0) -
                         *reinterpret_cast<const float*>(renderOutput + 0x12d8);
        const float rh = *reinterpret_cast<const float*>(renderOutput + 0x12e4) -
                         *reinterpret_cast<const float*>(renderOutput + 0x12dc);
        const float dw = *reinterpret_cast<const float*>(renderOutput + 0x12f0) -
                         *reinterpret_cast<const float*>(renderOutput + 0x12e8);
        const float dh = *reinterpret_cast<const float*>(renderOutput + 0x12f4) -
                         *reinterpret_cast<const float*>(renderOutput + 0x12ec);
        if (!(rw > 0.0f && rh > 0.0f && dw > rw && dh > rh))
            return false;

        void* colorSrv = *reinterpret_cast<void* const*>(renderOutput + 0x1a8 + static_cast<uintptr_t>(pingPongIdx & 1u) * 8);
        void* altColorSrv =
            *reinterpret_cast<void* const*>(renderOutput + 0x1a8 + static_cast<uintptr_t>((pingPongIdx ^ 1u) & 1u) * 8);
        void* outputUav = *reinterpret_cast<void* const*>(renderOutput + 0x128);
        // Active TAA velocity SRV is at +0x290 (verified in FUN_142af80c0 line 270; +0x350 is Interlaced-only).
        void* velocitySrv = *reinterpret_cast<void* const*>(renderOutput + 0x290);
        void* depthSrv = *reinterpret_cast<void* const*>(renderOutput + 0x3a8);

        ID3D12Resource* colorRes = ExtractDmc5D3D12Resource(colorSrv, false);
        ID3D12Resource* altColorRes = ExtractDmc5D3D12Resource(altColorSrv, false);
        ID3D12Resource* outputRes = ExtractDmc5D3D12Resource(outputUav, true);
        ID3D12Resource* depthRes = ExtractDmc5D3D12Resource(depthSrv, false);
        ID3D12Resource* velocityRes = ExtractDmc5D3D12Resource(velocitySrv, false);
        if (colorRes == nullptr || outputRes == nullptr || depthRes == nullptr || velocityRes == nullptr)
            return false;

        // Jittered SceneInfo at +0x3d0 (or +0xd90), post SceneInfo at +0xb20.
        const uintptr_t jitterSceneInfo = renderOutput + 0x3d0;
        const uintptr_t postSceneInfo = renderOutput + 0xb20;
        const float proj22 = *reinterpret_cast<const float*>(jitterSceneInfo + 0xd4);
        const float proj31 = *reinterpret_cast<const float*>(jitterSceneInfo + 0xe0);
        const float proj32 = *reinterpret_cast<const float*>(jitterSceneInfo + 0xe4);
        const float camNear = *reinterpret_cast<const float*>(postSceneInfo + 0x1cc);
        const float camFar = *reinterpret_cast<const float*>(postSceneInfo + 0x1dc);

        const float p31 = std::isfinite(proj31) ? proj31 : 0.0f;
        const float p32 = std::isfinite(proj32) ? proj32 : 0.0f;

        auto& s = out.snap;
        s.color = colorRes;
        out.altColor = altColorRes;
        s.output = outputRes;
        s.depth = depthRes;
        s.motion = velocityRes;
        s.renderWidth = static_cast<UINT>(rw);
        s.renderHeight = static_cast<UINT>(rh);
        s.displayWidth = static_cast<UINT>(dw);
        s.displayHeight = static_cast<UINT>(dh);
        s.tanHalfFov =
            (std::isfinite(proj22) && std::fabs(proj22) > 0.01f) ? (1.0f / std::fabs(proj22)) : 0.57735027f;
        // Verified via FillVelocityPS (PSO 1177), TAA PS (PSO 1194), and FUN_1429f3630 lines 308-371:
        //   - Velocity (R16G16B16A16_SNORM) stores (prevNDC - currNDC) in .yz (G, B), with .xw = (1, 1).
        //   - FUN_1429f3630 line 308 zeroes prevProj._31/_32 before computing prevViewProjMat (+0x550),
        //     so on a static camera FillVelocityPS outputs (+p31, +p32) — identical to RE2/RE3/RE7/RE8.
        //   - FUN_1429f3630 line 362 uses *(int32_t*)(renderOutput + 0x12fc) != 0 as camera-cut reset.
        //   - CopyImageWithDepth (PSO 1172) runs post-ToneMapping, but its R11G11B10_FLOAT buffer is still
        //     LINEAR (OutputColorAdjustment applies sRGB gamma at the end of the frame), so s.hdr = true is required.
        s.jitterX = -p31 * rw * 0.5f;
        s.jitterY = p32 * rh * 0.5f;
        out.deltaJitterNdcX = p31;
        out.deltaJitterNdcY = p32;
        s.cameraNear = (std::isfinite(camNear) && camNear > 0.0001f && camNear < 100.0f) ? camNear : 0.1f;
        s.cameraFar = (std::isfinite(camFar) && camFar > s.cameraNear && camFar < 100000.0f) ? camFar : 1000.0f;
        s.hdr = true;
        s.mvJittered = false;
        s.motionScaleX = 0.5f * rw;
        s.motionScaleY = -0.5f * rh;
        s.reset = (*reinterpret_cast<const int32_t*>(renderOutput + 0x12fc) != 0);

        float dt = 0.0166667f;
        LARGE_INTEGER now {};
        if (g_secondsPerTick > 0.0 && QueryPerformanceCounter(&now))
        {
            if (g_lastFrameQpc.QuadPart != 0 && now.QuadPart > g_lastFrameQpc.QuadPart)
            {
                dt = static_cast<float>(
                    std::clamp(static_cast<double>(now.QuadPart - g_lastFrameQpc.QuadPart) * g_secondsPerTick, 0.0001,
                               1.0));
            }
            g_lastFrameQpc = now;
        }
        s.deltaTimeSeconds = dt;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void __fastcall Hook_UpscalePass(uintptr_t renderOutput, uintptr_t renderCtx, uint8_t earlyFlag, uint32_t pingPongIdx)
{
    if (!g_optiScalerFailed.load(std::memory_order_acquire))
    {
        Dmc5FrameEntry entry {};
        if (TryCaptureFrameSafe(renderOutput, pingPongIdx, entry))
        {
            g_lastUpscaleFrame.store(g_taaFrame.load(std::memory_order_relaxed), std::memory_order_release);
            g_upscalerActive.store(true, std::memory_order_release);
            std::lock_guard lock(g_queueMutex);
            if (g_frameQueue.size() >= 8)
                g_frameQueue.pop_front();
            g_frameQueue.push_back(std::move(entry));
        }
    }
    g_origUpscalePass(renderOutput, renderCtx, earlyFlag, pingPongIdx);
}

void __fastcall Hook_TaaPass(uintptr_t toneMapImpl, uintptr_t renderCtx, uint32_t* pingPongIdx, uint8_t param4)
{
    const uint64_t frame = g_taaFrame.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t lastUp = g_lastUpscaleFrame.load(std::memory_order_acquire);
    if (frame > lastUp + 2)
        g_upscalerActive.store(false, std::memory_order_release);

    if (g_upscalerActive.load(std::memory_order_acquire) && !g_optiScalerFailed.load(std::memory_order_acquire) &&
        toneMapImpl != 0)
    {
        auto* taaMode = reinterpret_cast<int32_t*>(toneMapImpl + 0x18c);
        const int32_t savedMode = *taaMode;
        *taaMode = 5; // TemporalAA = Disabled
        g_origTaaPass(toneMapImpl, renderCtx, pingPongIdx, param4);
        *taaMode = savedMode;
        return;
    }
    g_origTaaPass(toneMapImpl, renderCtx, pingPongIdx, param4);
}

float __fastcall Hook_GetJitterScale(uintptr_t toneMapComponent)
{
    if (g_upscalerActive.load(std::memory_order_acquire) && !g_optiScalerFailed.load(std::memory_order_acquire))
        return 2.0f;
    return g_origGetJitterScale(toneMapComponent);
}

// ---------------------------------------------------------------------------
// Minimal zero-overhead D3D12 hooks for DMC5 CopyImageWithDepth interception
// ---------------------------------------------------------------------------
void STDMETHODCALLTYPE hkSetPipelineState(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso)
{
    if (!g_inBridgeEval && list != nullptr)
        GetCmdStateFast(list)->pso = pso;
    o_SetPipelineState(list, pso);
}

void STDMETHODCALLTYPE hkSetDescriptorHeaps(ID3D12GraphicsCommandList* list, UINT count,
                                            ID3D12DescriptorHeap* const* heaps)
{
    if (!g_inBridgeEval && list != nullptr)
    {
        auto* st = GetCmdStateFast(list);
        st->heapCount = std::min<UINT>(count, 2);
        for (UINT i = 0; i < st->heapCount; ++i)
            st->heaps[i] = (heaps != nullptr) ? heaps[i] : nullptr;
    }
    o_SetDescriptorHeaps(list, count, heaps);
}

void STDMETHODCALLTYPE hkSetGraphicsRootSignature(ID3D12GraphicsCommandList* list, ID3D12RootSignature* rootSig)
{
    if (!g_inBridgeEval && list != nullptr)
        GetCmdStateFast(list)->graphicsRootSig = rootSig;
    o_SetGraphicsRootSignature(list, rootSig);
}

HRESULT STDMETHODCALLTYPE hkReset(ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* alloc,
                                  ID3D12PipelineState* initPso)
{
    const HRESULT hr = o_Reset(list, alloc, initPso);
    if (SUCCEEDED(hr) && list != nullptr)
    {
        auto* st = GetCmdStateFast(list);
        st->pso = initPso;
        st->graphicsRootSig = nullptr;
        st->heapCount = 0;
        st->fxaaSkipped = false;
    }
    return hr;
}

void STDMETHODCALLTYPE hkDrawInstanced(ID3D12GraphicsCommandList* list, UINT vertexCount, UINT instanceCount,
                                       UINT startVertex, UINT startInstance)
{
    if (!g_inBridgeEval && list != nullptr && vertexCount == 3 && instanceCount == 1)
    {
        CmdListState* state = GetCmdStateFast(list);
        if (state->pso != nullptr && state->pso == g_toneMapPso.load(std::memory_order_relaxed) &&
            g_upscalerActive.load(std::memory_order_relaxed) && !g_optiScalerFailed.load(std::memory_order_relaxed))
        {
            // Zero LensDistortionParam (root param 5 / cb3) so ToneMapping takes its exact 1:1 `ld` branch
            // instead of bilinear-warping Color by 2.5-5px away from Depth & Motion Vectors!
            D3D12_GPU_VIRTUAL_ADDRESS zeroVa = g_zeroCbvGpuVa.load(std::memory_order_acquire);
            if (zeroVa == 0)
            {
                ComPtr<ID3D12Device> dev;
                if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&dev))) && dev)
                    zeroVa = EnsureZeroCbv(dev.Get());
            }
            if (zeroVa != 0)
            {
                list->SetGraphicsRootConstantBufferView(5, zeroVa);
                static std::atomic_flag loggedLd {};
                if (!loggedLd.test_and_set())
                    BRIDGE_LOG_INFO("Disabled DMC5 pre-upscale ToneMapping LensDistortion for 1:1 Color/Depth/MV alignment");
            }
        }
        if (state->pso != nullptr && state->pso == g_fxaaPso.load(std::memory_order_relaxed) &&
            g_upscalerActive.load(std::memory_order_relaxed) && !g_optiScalerFailed.load(std::memory_order_relaxed))
        {
            // Bypass post-ToneMapping FXAA so DLSS/FSR2/XeSS receives clean un-blurred sub-pixel jittered color.
            state->fxaaSkipped = true;
            static std::atomic_flag loggedFxaa {};
            if (!loggedFxaa.test_and_set())
                BRIDGE_LOG_INFO("Bypassing DMC5 post-ToneMapping FXAA pass before OptiScaler");
            return;
        }
        if (state->pso != nullptr && state->pso == g_upscalePso.load(std::memory_order_relaxed))
        {
            const bool useAltColor = state->fxaaSkipped;
            state->fxaaSkipped = false;
            Dmc5FrameEntry entry {};
            bool haveEntry = false;
            {
                std::lock_guard lock(g_queueMutex);
                if (!g_frameQueue.empty())
                {
                    entry = std::move(g_frameQueue.front());
                    g_frameQueue.pop_front();
                    haveEntry = true;
                }
            }

            if (haveEntry && useAltColor && entry.altColor)
                entry.snap.color = entry.altColor;

            if (haveEntry && entry.snap.color && entry.snap.output && entry.snap.depth && entry.snap.motion)
            {
                ComPtr<ID3D12Device> device;
                if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device))) && device)
                {
                    g_inBridgeEval = true;

                    // Transition Output (Res 266) from RENDER_TARGET -> UNORDERED_ACCESS for OptiScaler
                    D3D12_RESOURCE_BARRIER toUav {};
                    toUav.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    toUav.Transition.pResource = entry.snap.output.Get();
                    toUav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    toUav.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    toUav.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    list->ResourceBarrier(1, &toUav);

                    ID3D12Resource* rawVel = entry.snap.motion.Get();
                    ID3D12Resource* convVel = bridge::mv::ConvertVelocityToR16G16Float(
                        device.Get(), list, rawVel, entry.deltaJitterNdcX, entry.deltaJitterNdcY,
                        /*useYZChannels=*/true);
                    if (convVel != nullptr)
                        entry.snap.motion = convVel;

                    static std::atomic<uint32_t> loggedFrames { 0 };
                    const uint32_t idx = loggedFrames.fetch_add(1, std::memory_order_relaxed);
                    if (idx == 0)
                    {
                        const auto cd = entry.snap.color->GetDesc();
                        const auto od = entry.snap.output->GetDesc();
                        const auto dd = entry.snap.depth->GetDesc();
                        const auto vd = rawVel->GetDesc();
                        const auto cvd = entry.snap.motion->GetDesc();
                        BRIDGE_LOG_INFO("DMC5 Upscale->FSR2 resources: Color=%llux%u(fmt=%d) Output=%llux%u(fmt=%d) "
                                        "Depth=%llux%u(fmt=%d) RawVel=%llux%u(fmt=%d) ConvVel=%llux%u(fmt=%d)",
                                        static_cast<unsigned long long>(cd.Width), cd.Height,
                                        static_cast<int>(cd.Format), static_cast<unsigned long long>(od.Width),
                                        od.Height, static_cast<int>(od.Format),
                                        static_cast<unsigned long long>(dd.Width), dd.Height,
                                        static_cast<int>(dd.Format), static_cast<unsigned long long>(vd.Width),
                                        vd.Height, static_cast<int>(vd.Format),
                                        static_cast<unsigned long long>(cvd.Width), cvd.Height,
                                        static_cast<int>(cvd.Format));
                    }
                    if (idx < 8)
                    {
                        BRIDGE_LOG_INFO("DMC5 frame %u: render=%ux%u display=%ux%u jitter=(%.4f,%.4f) "
                                        "dJitterNdc=(%.6f,%.6f) tanHalfFov=%.4f near=%.4f far=%.1f",
                                        idx, entry.snap.renderWidth, entry.snap.renderHeight, entry.snap.displayWidth,
                                        entry.snap.displayHeight, entry.snap.jitterX, entry.snap.jitterY,
                                        entry.deltaJitterNdcX, entry.deltaJitterNdcY, entry.snap.tanHalfFov,
                                        entry.snap.cameraNear, entry.snap.cameraFar);
                    }

                    const bool ok = bridge::fsr2::Dispatch(device.Get(), list, entry.snap);

                    // Restore Output back to RENDER_TARGET so DMC5's next barrier (RENDER_TARGET -> SRV) matches!
                    D3D12_RESOURCE_BARRIER toRtv {};
                    toRtv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    toRtv.Transition.pResource = entry.snap.output.Get();
                    toRtv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    toRtv.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    toRtv.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    list->ResourceBarrier(1, &toRtv);

                    if (state->heapCount > 0)
                        o_SetDescriptorHeaps(list, state->heapCount, state->heaps.data());
                    if (state->graphicsRootSig != nullptr && o_SetGraphicsRootSignature != nullptr)
                        o_SetGraphicsRootSignature(list, state->graphicsRootSig);
                    if (state->pso != nullptr && o_SetPipelineState != nullptr)
                        o_SetPipelineState(list, state->pso);

                    g_inBridgeEval = false;

                    if (ok)
                        return;
                    g_optiScalerFailed.store(true, std::memory_order_release);
                }
            }
        }
    }
    o_DrawInstanced(list, vertexCount, instanceCount, startVertex, startInstance);
}

void EnsureCmdListHooked(ID3D12GraphicsCommandList* list)
{
    if (list == nullptr || g_cmdListHooked.exchange(true, std::memory_order_acq_rel))
        return;

    auto** vtbl = *reinterpret_cast<void***>(list);
    o_Reset = reinterpret_cast<ResetFn>(vtbl[10]);
    o_DrawInstanced = reinterpret_cast<DrawInstancedFn>(vtbl[12]);
    o_SetPipelineState = reinterpret_cast<SetPipelineStateFn>(vtbl[25]);
    o_SetDescriptorHeaps = reinterpret_cast<SetDescriptorHeapsFn>(vtbl[28]);
    o_SetGraphicsRootSignature = reinterpret_cast<SetGraphicsRootSignatureFn>(vtbl[30]);

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    DetourAttach(reinterpret_cast<PVOID*>(&o_Reset), hkReset);
    DetourAttach(reinterpret_cast<PVOID*>(&o_DrawInstanced), hkDrawInstanced);
    DetourAttach(reinterpret_cast<PVOID*>(&o_SetPipelineState), hkSetPipelineState);
    DetourAttach(reinterpret_cast<PVOID*>(&o_SetDescriptorHeaps), hkSetDescriptorHeaps);
    DetourAttach(reinterpret_cast<PVOID*>(&o_SetGraphicsRootSignature), hkSetGraphicsRootSignature);
    if (DetourTransactionCommit() == NO_ERROR)
        BRIDGE_LOG_INFO("Hooked DMC5 ID3D12GraphicsCommandList vtable");
    else
        g_cmdListHooked.store(false, std::memory_order_release);
}

HRESULT STDMETHODCALLTYPE hkCreatePipelineState(ID3D12Device2* dev, const D3D12_PIPELINE_STATE_STREAM_DESC* desc,
                                                REFIID riid, void** ppPipelineState)
{
    const HRESULT hr = o_CreatePipelineState(dev, desc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && desc != nullptr && ppPipelineState != nullptr && *ppPipelineState != nullptr)
    {
        D3D12_SHADER_BYTECODE vs {}, ps {};
        D3D12_RT_FORMAT_ARRAY rtv {};
        if (ParseGraphicsStreamPS(desc, vs, ps, rtv) && rtv.NumRenderTargets == 1 &&
            rtv.RTFormats[0] == DXGI_FORMAT_R11G11B10_FLOAT && ps.pShaderBytecode != nullptr)
        {
            const auto* b = static_cast<const uint8_t*>(ps.pShaderBytecode);
            if (vs.BytecodeLength == 668 && ps.BytecodeLength == 2184 && std::memcmp(b, "DXBC", 4) == 0 &&
                std::memcmp(b + 4, kCopyImageWithDepthPsDigest.data(), 16) == 0)
            {
                ComPtr<ID3D12PipelineState> pso;
                if (riid == __uuidof(ID3D12PipelineState))
                    pso = static_cast<ID3D12PipelineState*>(*ppPipelineState);
                else
                    static_cast<IUnknown*>(*ppPipelineState)->QueryInterface(IID_PPV_ARGS(&pso));
                if (pso)
                {
                    g_upscalePso.store(pso.Get(), std::memory_order_release);
                    BRIDGE_LOG_INFO("Recognized DMC5 CopyImageWithDepth PSO (%p)", pso.Get());
                }
            }
            else if (vs.BytecodeLength == 668 && ps.BytecodeLength == 7832 && std::memcmp(b, "DXBC", 4) == 0 &&
                     std::memcmp(b + 4, kFxaaPsDigest.data(), 16) == 0)
            {
                ComPtr<ID3D12PipelineState> pso;
                if (riid == __uuidof(ID3D12PipelineState))
                    pso = static_cast<ID3D12PipelineState*>(*ppPipelineState);
                else
                    static_cast<IUnknown*>(*ppPipelineState)->QueryInterface(IID_PPV_ARGS(&pso));
                if (pso)
                {
                    g_fxaaPso.store(pso.Get(), std::memory_order_release);
                    BRIDGE_LOG_INFO("Recognized DMC5 post-ToneMapping FXAA PSO (%p)", pso.Get());
                }
            }
            else if (vs.BytecodeLength == 2948 && ps.BytecodeLength == 20032 && std::memcmp(b, "DXBC", 4) == 0 &&
                     std::memcmp(b + 4, kToneMapPsDigest.data(), 16) == 0)
            {
                ComPtr<ID3D12PipelineState> pso;
                if (riid == __uuidof(ID3D12PipelineState))
                    pso = static_cast<ID3D12PipelineState*>(*ppPipelineState);
                else
                    static_cast<IUnknown*>(*ppPipelineState)->QueryInterface(IID_PPV_ARGS(&pso));
                if (pso)
                {
                    g_toneMapPso.store(pso.Get(), std::memory_order_release);
                    BRIDGE_LOG_INFO("Recognized DMC5 ToneMapping PSO (%p)", pso.Get());
                }
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hkCreateCommandList(ID3D12Device* dev, UINT nodeMask, D3D12_COMMAND_LIST_TYPE type,
                                              ID3D12CommandAllocator* alloc, ID3D12PipelineState* initPso, REFIID riid,
                                              void** ppCmdList)
{
    const HRESULT hr = o_CreateCommandList(dev, nodeMask, type, alloc, initPso, riid, ppCmdList);
    if (SUCCEEDED(hr) && type == D3D12_COMMAND_LIST_TYPE_DIRECT && ppCmdList != nullptr && *ppCmdList != nullptr)
    {
        ComPtr<ID3D12GraphicsCommandList> cl;
        if (riid == __uuidof(ID3D12GraphicsCommandList))
            cl = static_cast<ID3D12GraphicsCommandList*>(*ppCmdList);
        else
            static_cast<IUnknown*>(*ppCmdList)->QueryInterface(IID_PPV_ARGS(&cl));
        if (cl)
            EnsureCmdListHooked(cl.Get());
    }
    return hr;
}

void EnsureDeviceHooked(ID3D12Device* dev)
{
    if (dev == nullptr || g_deviceHooked.exchange(true, std::memory_order_acq_rel))
        return;

    auto** vtbl = *reinterpret_cast<void***>(dev);
    o_CreateCommandList = reinterpret_cast<CreateCommandListFn>(vtbl[12]);

    ComPtr<ID3D12Device2> dev2;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dev2))) && dev2)
    {
        auto** vtbl2 = *reinterpret_cast<void***>(dev2.Get());
        o_CreatePipelineState = reinterpret_cast<CreatePipelineStateFn>(vtbl2[47]);
    }

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    DetourAttach(reinterpret_cast<PVOID*>(&o_CreateCommandList), hkCreateCommandList);
    if (o_CreatePipelineState != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&o_CreatePipelineState), hkCreatePipelineState);
    if (DetourTransactionCommit() == NO_ERROR)
        BRIDGE_LOG_INFO("Hooked DMC5 ID3D12Device/Device2 vtable");
    else
        g_deviceHooked.store(false, std::memory_order_release);
}

HRESULT WINAPI hkD3D12CreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL minLevel, REFIID riid, void** ppDevice)
{
    const HRESULT hr = o_D3D12CreateDevice(adapter, minLevel, riid, ppDevice);
    if (SUCCEEDED(hr) && ppDevice != nullptr && *ppDevice != nullptr)
    {
        ComPtr<ID3D12Device> dev;
        if (riid == __uuidof(ID3D12Device))
            dev = static_cast<ID3D12Device*>(*ppDevice);
        else
            static_cast<IUnknown*>(*ppDevice)->QueryInterface(IID_PPV_ARGS(&dev));
        if (dev)
            EnsureDeviceHooked(dev.Get());
    }
    return hr;
}
} // namespace

bool InstallEngineHooks()
{
    if (g_hooksActive.load(std::memory_order_acquire))
        return true;

    constexpr std::array<int, 40> kUpscaleAob {
        0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24, 0xD1, 0x48,
        0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00, 0x0F, 0x29, 0xB4, 0x24, 0xE0, 0x00, 0x00, 0x00, 0x48, 0x8B,
        0x05, -1,   -1,   -1,   -1,   0x48, 0x33, 0xC4,
    };
    constexpr std::array<int, 40> kTaaPassAob {
        0x40, 0x55, 0x56, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD8, 0x48, 0x81, 0xEC, 0x28,
        0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1,   -1,   -1,   -1,   0x48, 0x33, 0xC4, 0x48, 0x89, 0x45,
        0xA8, 0xF3, 0x0F, 0x10, 0x44, 0x24, 0x30, 0x4C,
    };
    constexpr std::array<int, 44> kGetJitterScaleAob {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x41, 0x30, 0x48, 0x8B, 0xD9, 0x80, 0xB8, 0xFD,
        0x00, 0x00, 0x00, 0x00, 0x75, 0x49, 0x83, 0xB8, 0x8C, 0x01, 0x00, 0x00, 0x05, 0x74, 0x40, 0x48,
        0x8B, 0x05, -1,   -1,   -1,   -1,   0x48, 0x8B, 0x88, 0xD8, 0x19, 0x00,
    };
    constexpr std::array<int, 24> kSetImageQualityRateAob {
        0xF3, 0x0F, 0x10, 0x81, 0xBC, 0x12, 0x00, 0x00, 0x0F, 0x2E, 0xC1, 0x7A, 0x02, 0x74, 0x19, 0xF3,
        0x0F, 0x11, 0x89, 0xBC, 0x12, 0x00, 0x00, 0xC7,
    };
    constexpr std::array<int, 28> kDeserializeMsgAob {
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x48, 0x83, 0xEC,
        0x20, 0x48, 0x8B, 0xF1, 0x48, 0x8B, 0xDA, 0x48, 0x8B, 0x0A, 0x48, 0x8B, 0x01, 0xFF,
    };

    void* upscaleTarget = ScanExecSectionUnique(kUpscaleAob.data(), kUpscaleAob.size(), "UpscalePass");
    void* taaTarget = ScanExecSectionUnique(kTaaPassAob.data(), kTaaPassAob.size(), "TaaPass");
    void* jitterTarget = ScanExecSectionUnique(kGetJitterScaleAob.data(), kGetJitterScaleAob.size(), "GetJitterScale");
    void* setQualityTarget =
        ScanExecSectionUnique(kSetImageQualityRateAob.data(), kSetImageQualityRateAob.size(), "SetImageQualityRate");
    void* deserializeMsgTarget =
        ScanExecSectionUnique(kDeserializeMsgAob.data(), kDeserializeMsgAob.size(), "DeserializeMsg");

    if (upscaleTarget == nullptr)
    {
        BRIDGE_LOG_ERROR("Failed to locate DMC5 UpscalePass hook");
        return false;
    }

    g_customImageQualityScale = LoadCustomImageQualityScale();

    LARGE_INTEGER freq {};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0)
        g_secondsPerTick = 1.0 / static_cast<double>(freq.QuadPart);

    g_origUpscalePass = reinterpret_cast<UpscalePassFn>(upscaleTarget);
    g_origTaaPass = reinterpret_cast<TaaPassFn>(taaTarget);
    g_origGetJitterScale = reinterpret_cast<GetJitterScaleFn>(jitterTarget);
    g_origSetImageQualityRate = reinterpret_cast<SetImageQualityRateFn>(setQualityTarget);
    g_origDeserializeMsg = reinterpret_cast<DeserializeMsgFn>(deserializeMsgTarget);

    HMODULE d3d12Mod = GetModuleHandleW(L"d3d12.dll");
    if (d3d12Mod == nullptr)
        d3d12Mod = LoadLibraryW(L"d3d12.dll");
    if (d3d12Mod != nullptr)
        o_D3D12CreateDevice = reinterpret_cast<D3D12CreateDeviceFn>(GetProcAddress(d3d12Mod, "D3D12CreateDevice"));

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    DetourAttach(reinterpret_cast<PVOID*>(&g_origUpscalePass), Hook_UpscalePass);
    if (g_origTaaPass != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&g_origTaaPass), Hook_TaaPass);
    if (g_origGetJitterScale != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&g_origGetJitterScale), Hook_GetJitterScale);
    if (g_origSetImageQualityRate != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&g_origSetImageQualityRate), Hook_SetImageQualityRate);
    if (g_origDeserializeMsg != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&g_origDeserializeMsg), Hook_DeserializeMsg);
    if (o_D3D12CreateDevice != nullptr)
        DetourAttach(reinterpret_cast<PVOID*>(&o_D3D12CreateDevice), hkD3D12CreateDevice);
    if (const auto err = DetourTransactionCommit(); err != NO_ERROR)
    {
        BRIDGE_LOG_ERROR("DetourTransactionCommit failed for DMC5 hooks: %ld", err);
        return false;
    }

    g_hooksActive.store(true, std::memory_order_release);
    BRIDGE_LOG_INFO("Installed DMC5 hooks: UpscalePass=%p, TaaPass=%p, JitterScale=%p, SetImageQuality=%p, "
                    "DeserializeMsg=%p, D3D12CreateDevice=%p",
                    upscaleTarget, taaTarget, jitterTarget, setQualityTarget, deserializeMsgTarget,
                    reinterpret_cast<void*>(o_D3D12CreateDevice));
    return true;
}

bool IsEngineHookActive()
{
    return g_hooksActive.load(std::memory_order_acquire);
}
} // namespace bridge::dmc5
