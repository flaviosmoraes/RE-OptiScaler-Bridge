#include "mv_convert.h"

#include "log.h"

#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <mutex>

namespace bridge::mv
{
namespace
{
using Microsoft::WRL::ComPtr;

// Tiny compute shader: reads RE Engine's R16G16B16A16_SNORM velocity (hardware unpacks SNORM -> [-1, 1]),
// subtracts camera jitter in NDC space so MVs are clean & unjittered, and writes .xy to R16G16_FLOAT.
constexpr const char* kMvConvertHlsl = R"(
cbuffer Params : register(b0)
{
    float2 g_deltaJitterNdc;
};
Texture2D<float4> g_srcVel : register(t0);
RWTexture2D<float2> g_dstVel : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint w, h;
    g_dstVel.GetDimensions(w, h);
    if (tid.x >= w || tid.y >= h)
        return;
    float2 v = g_srcVel.Load(int3(tid.xy, 0)).xy;
    g_dstVel[tid.xy] = v - g_deltaJitterNdc;
}
)";

std::mutex g_mvMutex;
ID3D12Device* g_device = nullptr;
ComPtr<ID3D12RootSignature> g_rootSig;
ComPtr<ID3D12PipelineState> g_pso;
ComPtr<ID3D12DescriptorHeap> g_srvUavHeap;
ComPtr<ID3D12Resource> g_dstTex;
UINT g_dstWidth = 0;
UINT g_dstHeight = 0;
D3D12_RESOURCE_STATES g_dstState = D3D12_RESOURCE_STATE_COMMON;
bool g_initFailed = false;

bool EnsurePipelineLocked(ID3D12Device* device)
{
    if (g_initFailed)
        return false;
    if (g_device == device && g_rootSig && g_pso && g_srvUavHeap)
        return true;

    g_rootSig.Reset();
    g_pso.Reset();
    g_srvUavHeap.Reset();
    g_dstTex.Reset();
    g_dstWidth = 0;
    g_dstHeight = 0;
    g_dstState = D3D12_RESOURCE_STATE_COMMON;
    g_device = device;

    HMODULE compilerMod = LoadLibraryW(L"d3dcompiler_47.dll");
    if (compilerMod == nullptr)
    {
        BRIDGE_LOG_ERROR("MV converter: failed to load d3dcompiler_47.dll");
        g_initFailed = true;
        return false;
    }

    auto pfnCompile = reinterpret_cast<pD3DCompile>(GetProcAddress(compilerMod, "D3DCompile"));
    if (pfnCompile == nullptr)
    {
        BRIDGE_LOG_ERROR("MV converter: D3DCompile export not found");
        g_initFailed = true;
        return false;
    }

    ComPtr<ID3DBlob> csBlob;
    ComPtr<ID3DBlob> errBlob;
    HRESULT hr = pfnCompile(kMvConvertHlsl, strlen(kMvConvertHlsl), "re_mv_convert.hlsl", nullptr, nullptr, "main",
                            "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &csBlob, &errBlob);
    if (FAILED(hr) || !csBlob)
    {
        BRIDGE_LOG_ERROR("MV converter: D3DCompile failed (0x%08X): %s", static_cast<unsigned>(hr),
                         errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "");
        g_initFailed = true;
        return false;
    }

    D3D12_DESCRIPTOR_RANGE ranges[2] {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 1;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;

    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = 1;

    D3D12_ROOT_PARAMETER params[2] {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable.NumDescriptorRanges = 2;
    params[0].DescriptorTable.pDescriptorRanges = ranges;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants.ShaderRegister = 0;
    params[1].Constants.RegisterSpace = 0;
    params[1].Constants.Num32BitValues = 2;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc {};
    rsDesc.NumParameters = 2;
    rsDesc.pParameters = params;

    ComPtr<ID3DBlob> rsBlob;
    hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
    if (FAILED(hr) || !rsBlob)
    {
        BRIDGE_LOG_ERROR("MV converter: D3D12SerializeRootSignature failed (0x%08X)", static_cast<unsigned>(hr));
        g_initFailed = true;
        return false;
    }

    hr = device->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                     IID_PPV_ARGS(&g_rootSig));
    if (FAILED(hr))
    {
        BRIDGE_LOG_ERROR("MV converter: CreateRootSignature failed (0x%08X)", static_cast<unsigned>(hr));
        g_initFailed = true;
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc {};
    psoDesc.pRootSignature = g_rootSig.Get();
    psoDesc.CS = { csBlob->GetBufferPointer(), csBlob->GetBufferSize() };
    hr = device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&g_pso));
    if (FAILED(hr))
    {
        BRIDGE_LOG_ERROR("MV converter: CreateComputePipelineState failed (0x%08X)", static_cast<unsigned>(hr));
        g_initFailed = true;
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc {};
    heapDesc.NumDescriptors = 2;
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&g_srvUavHeap));
    if (FAILED(hr))
    {
        BRIDGE_LOG_ERROR("MV converter: CreateDescriptorHeap failed (0x%08X)", static_cast<unsigned>(hr));
        g_initFailed = true;
        return false;
    }

    BRIDGE_LOG_INFO("Initialized R16G16B16A16_SNORM -> R16G16_FLOAT MV converter compute pipeline");
    return true;
}

bool EnsureDstTextureLocked(ID3D12Device* device, UINT width, UINT height)
{
    if (g_dstTex && g_dstWidth == width && g_dstHeight == height)
        return true;

    g_dstTex.Reset();
    g_dstWidth = 0;
    g_dstHeight = 0;
    g_dstState = D3D12_RESOURCE_STATE_COMMON;

    D3D12_HEAP_PROPERTIES heapProps {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R16G16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    const HRESULT hr = device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                       IID_PPV_ARGS(&g_dstTex));
    if (FAILED(hr))
    {
        BRIDGE_LOG_ERROR("MV converter: CreateCommittedResource(%ux%u) failed (0x%08X)", width, height,
                         static_cast<unsigned>(hr));
        return false;
    }

    g_dstWidth = width;
    g_dstHeight = height;
    g_dstState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    return true;
}
} // namespace

ID3D12Resource* ConvertVelocityToR16G16Float(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList,
                                             ID3D12Resource* srcVelocity, float deltaJitterNdcX,
                                             float deltaJitterNdcY, bool useYZChannels)
{
    if (device == nullptr || cmdList == nullptr || srcVelocity == nullptr)
        return nullptr;

    const D3D12_RESOURCE_DESC srcDesc = srcVelocity->GetDesc();

    std::lock_guard lock(g_mvMutex);
    if (!EnsurePipelineLocked(device))
        return nullptr;

    const UINT w = static_cast<UINT>(srcDesc.Width);
    const UINT h = srcDesc.Height;
    if (w == 0 || h == 0 || !EnsureDstTextureLocked(device, w, h))
        return nullptr;

    const UINT inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = g_srvUavHeap->GetCPUDescriptorHandleForHeapStart();

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc {};
    srvDesc.Format = srcDesc.Format;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = useYZChannels ? D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(1, 2, 0, 3)
                                                    : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(srcVelocity, &srvDesc, cpuStart);

    D3D12_CPU_DESCRIPTOR_HANDLE uavHandle = cpuStart;
    uavHandle.ptr += inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc {};
    uavDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
    uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(g_dstTex.Get(), nullptr, &uavDesc, uavHandle);

    if (g_dstState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
    {
        D3D12_RESOURCE_BARRIER b {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = g_dstTex.Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = g_dstState;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        cmdList->ResourceBarrier(1, &b);
        g_dstState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    ID3D12DescriptorHeap* heaps[] = { g_srvUavHeap.Get() };
    const float deltaConsts[2] { deltaJitterNdcX, deltaJitterNdcY };
    cmdList->SetDescriptorHeaps(1, heaps);
    cmdList->SetComputeRootSignature(g_rootSig.Get());
    cmdList->SetPipelineState(g_pso.Get());
    cmdList->SetComputeRootDescriptorTable(0, g_srvUavHeap->GetGPUDescriptorHandleForHeapStart());
    cmdList->SetComputeRoot32BitConstants(1, 2, deltaConsts, 0);
    cmdList->Dispatch((w + 7u) / 8u, (h + 7u) / 8u, 1u);

    D3D12_RESOURCE_BARRIER barriers[2] {};
    barriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barriers[0].UAV.pResource = g_dstTex.Get();

    barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[1].Transition.pResource = g_dstTex.Get();
    barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    cmdList->ResourceBarrier(2, barriers);
    g_dstState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    return g_dstTex.Get();
}

void ShutdownMvConverter()
{
    std::lock_guard lock(g_mvMutex);
    g_dstTex.Reset();
    g_srvUavHeap.Reset();
    g_pso.Reset();
    g_rootSig.Reset();
    g_device = nullptr;
    g_dstWidth = 0;
    g_dstHeight = 0;
    g_dstState = D3D12_RESOURCE_STATE_COMMON;
}
} // namespace bridge::mv
