#pragma once

#include "frame_snapshot.h"

#include <cstdint>

namespace bridge::re4
{
using NativeFrameSnapshot = bridge::NativeFrameSnapshot;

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
