#pragma once

#include <d3d12.h>

namespace bridge::mv
{
// Converts RE Engine's raw R16G16B16A16_SNORM velocity buffer into a standard
// DXGI_FORMAT_R16G16_FLOAT texture on the given command list, optionally subtracting
// deltaJitterNdc so the resulting MVs are 100% unjittered.
// When useYZChannels is true (DMC5), hardware-swizzles .yz (G, B) into .xy (R, G).
// Returns the converted ID3D12Resource* (in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
// or nullptr on failure.
ID3D12Resource* ConvertVelocityToR16G16Float(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList,
                                             ID3D12Resource* srcVelocity, float deltaJitterNdcX,
                                             float deltaJitterNdcY, bool useYZChannels = false);

void ShutdownMvConverter();
} // namespace bridge::mv
