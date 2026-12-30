#pragma once

namespace bridge::re2
{
// Installs RE2 Remake hooks on:
//  1) UpscalePass (FUN_14285b710) — intercepts FSR 1.0 and queues RE2's native
//     opcode 0x1d (DLSS Evaluate) command with Color/Output/Depth/Velocity.
//  2) VendorExtension vtable[28] (offset 0xe0, NVIDIA/AMD/Intel) — executes on
//     RE2's DX12 worker thread with live ID3D12GraphicsCommandList* and all
//     resolved ID3D12Resource* pointers, dispatching directly to standard
//     unmodified OptiScaler via ffx_fsr2_api_x64.dll.
bool InstallEngineHooks();
bool IsEngineHookActive();
} // namespace bridge::re2
