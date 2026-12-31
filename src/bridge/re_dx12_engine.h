#pragma once

#include <cstdint>

namespace bridge::re_dx12
{
struct GameProfile
{
    const char* name = nullptr;
    const wchar_t* logPrefix = nullptr;
    const wchar_t* exeName = nullptr;
    uint32_t bindComputeDevOffset = 0;
    uintptr_t amdVtableRva = 0;
    uintptr_t intelVtableRva = 0;
};

const GameProfile& GetRe2Profile();
const GameProfile& GetRe3Profile();
const GameProfile& GetRe7Profile();

// Installs Detours hooks for RE Engine DX12 games (RE2 / RE3 Remake) using the
// dormant pre-ToneMapping Linear HDR DLSS path + opcode 0x1d execution.
bool InstallEngineHooks(const GameProfile& profile);
bool IsEngineHookActive();
} // namespace bridge::re_dx12
