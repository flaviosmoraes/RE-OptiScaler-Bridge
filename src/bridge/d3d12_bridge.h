#pragma once

#include <d3d12.h>

namespace bridge::d3d12
{
// Parses a D3D12 pipeline state stream to extract the compute shader bytecode
// and root signature (if present). Exposed for unit testing.
bool ParseComputePipelineStream(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, D3D12_SHADER_BYTECODE& outCs,
                                ID3D12RootSignature*& outRoot);

// Hooks D3D12CreateDevice so any newly created D3D12 device is automatically hooked.
bool InstallD3D12CreateDeviceHook();

// Hooks a live ID3D12Device (and its command list / allocator / pipeline library vtables).
// Safe to call multiple times; idempotent.
bool EnsureDeviceHooked(ID3D12Device* device);
} // namespace bridge::d3d12
