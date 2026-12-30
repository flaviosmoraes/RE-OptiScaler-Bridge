#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>

namespace bridge::re4
{
struct NativeFrameSnapshot
{
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    Microsoft::WRL::ComPtr<ID3D12Resource> motion;
    Microsoft::WRL::ComPtr<ID3D12Resource> depth;
    Microsoft::WRL::ComPtr<ID3D12Resource> reactive;
    Microsoft::WRL::ComPtr<ID3D12Resource> exposure;
    Microsoft::WRL::ComPtr<ID3D12Resource> output;
    UINT renderWidth = 0;
    UINT renderHeight = 0;
    UINT displayWidth = 0;
    UINT displayHeight = 0;
    float jitterX = 0.0f;
    float jitterY = 0.0f;
    float tanHalfFov = 0.57735027f;
    float deltaTimeSeconds = 0.0166667f;
    float sharpness = 0.0f;
    float cameraNear = 0.1f;
    float cameraFar = 1000.0f;
    float motionScaleX = 0.0f;
    float motionScaleY = 0.0f;
    bool hdr = true;
    bool mvJittered = false;
    bool reset = false;
};

// Scans a memory buffer for a masked AOB pattern (-1 = wildcard).
// Returns the unique matching offset, or nullptr if 0 or >1 matches.
const uint8_t* ScanUniqueAob(const uint8_t* data, size_t size, const int* pattern, size_t patternLen,
                             bool* multipleMatches = nullptr);

// Installs the Detours hook on RE4's internal FUN_1447eec50 (ExecuteFsr2Pass).
bool InstallEngineHook();
bool IsEngineHookActive();

// Pops the oldest captured frame snapshot (FIFO) for consumption on the D3D12 recording thread.
bool PopNativeFrame(NativeFrameSnapshot& out);
} // namespace bridge::re4
