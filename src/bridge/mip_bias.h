#pragma once

#include <d3d12.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bridge::mip_bias
{
// Official DLSS/FSR2 texture mipmap LOD bias formula: log2(renderWidth / displayWidth).
// Returns 0.0f when upscaling is inactive (renderWidth >= displayWidth or invalid).
inline float ComputeMipLODBias(uint32_t renderWidth, uint32_t displayWidth)
{
    if (renderWidth == 0 || displayWidth <= renderWidth)
        return 0.0f;
    return std::log2(static_cast<float>(renderWidth) / static_cast<float>(displayWidth));
}

// Combines a sampler's original MipLODBias with desiredBias without ever double-applying
// negative bias if a game already sets a negative native bias.
inline float CombineMipLODBias(float origBias, float desiredBias)
{
    if (desiredBias >= 0.0f)
        return origBias;
    const float combined = (origBias < 0.0f) ? std::min(origBias, desiredBias) : (origBias + desiredBias);
    return std::clamp(combined, -16.0f, 15.99f);
}

// Returns true only for 3D scene texture samplers (anisotropic or non-CLAMP trilinear),
// avoiding post-process, UI, shadow, and 3D LUT CLAMP/POINT samplers.
inline bool IsSceneTextureSampler(const D3D12_SAMPLER_DESC& d)
{
    if (d.Filter == D3D12_FILTER_ANISOTROPIC)
        return true;
    if (d.Filter == D3D12_FILTER_MIN_MAG_MIP_LINEAR && d.AddressU != D3D12_TEXTURE_ADDRESS_MODE_CLAMP &&
        d.AddressV != D3D12_TEXTURE_ADDRESS_MODE_CLAMP)
        return true;
    return false;
}

// Hooks d3d12.dll!D3D12CreateDevice and automatically calls HookDevice() on created devices.
// Use in engines that do not already install their own D3D12CreateDevice hook (e.g. RE2/RE3/RE7).
void InstallD3D12DeviceHook();

// Hooks ID3D12Device::CreateSampler, CopyDescriptors, and CopyDescriptorsSimple (idempotent).
// Use directly from engines that already hook D3D12CreateDevice (e.g. RE8, DMC5).
void HookDevice(ID3D12Device* dev);

// Updates MipLODBias on all tracked scene samplers (staging + shader-visible) when the
// computed bias changes. Lock-free fast path on steady-state frames (zero mutex overhead).
void Update(uint32_t renderWidth, uint32_t displayWidth);

// Resets MipLODBias back to 0.0f (native / upscaler disabled). Lock-free fast path if already 0.
void Reset();
} // namespace bridge::mip_bias
