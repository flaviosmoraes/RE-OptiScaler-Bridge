# Resident Evil 4 Remake — Engine Internals Reference

Technical reference for updating or maintaining the bridge if a future RE4 Remake patch changes binary offsets or shader hashes.

- **Target binary:** `re4.exe` (Steam build `22377325`, v1.5.9.0, DirectX 12, x64)
- **Default ImageBase:** `0x140000000`

---

## 1. FSR 2 Pass Function (AOB Pattern)

- **RVA:** `0x047eec50`
- **Signature:**
  ```cpp
  uint64_t __fastcall ExecuteFsr2Pass(
      uintptr_t passObj,       // param_1: FSR 2 pass object
      uintptr_t frameCtx,      // param_2: per-frame render context
      uintptr_t renderContext, // param_3: RE Engine deferred command buffer
      uint32_t* pingPongIdx    // param_4: ping-pong index (0 or 1), toggled before returning 1
  );
  ```
- **Prologue AOB** (`??` = RIP-relative 32-bit displacement):
  ```text
  40 55 41 54 41 55 41 57 48 8D 6C 24 E8 48 81 EC 18 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 D0 4C 8B EA 4C 89 4C 24 48 48 8B 15 ?? ??
  ```

---

## 2. Struct Offsets Used by `re4_engine.cpp`

### `passObj` (`param_1`)
| Offset | Type | Meaning |
|---:|---|---|
| `+0x30` | `uint8_t` | Local history reset flag |
| `+0x48` | `float` | Sharpness value |
| `+0x50` | `uintptr_t` | `cbFSR2` constant buffer wrapper |

### `frameCtx` (`param_2`)
| Offset | Type | Meaning |
|---:|---|---|
| `+0x88` | `uintptr_t` | Camera struct (`+0x38` base vertical FOV in degrees, `+0x40` multiplier flag, `+0x44` FOV multiplier) |
| `+0x228 + idx * 8` | `uintptr_t` | Jittered HDR input color SRV (`r_input_color_jittered`) |
| `+0x2d0 + (idx ^ 1) * 8` | `uintptr_t` | Pre-HUD upscaled output UAV (`rw_upscaled_output`) |
| `+0x478` | `float[2]` | Current subpixel jitter (`jitterX`, `jitterY`) |
| `+0x488` | `uintptr_t` | `fsr2Res` table of internal FSR 2 resource entries |
| `+0x490` | `int32_t` | Active upscaling mode (`0x16` == FSR 2) |
| `+0x4a5` | `uint8_t` | Frame history reset flag |
| `+0x185c..0x1868` | `float[4]` | Render rect (`width = [0x1864] - [0x185c]`, `height = [0x1868] - [0x1860]`) |
| `+0x186c..0x1878` | `float[4]` | Display rect (`width = [0x1874] - [0x186c]`, `height = [0x1878] - [0x1870]`) |

### `fsr2Res` Table (`*(frameCtx + 0x488)`)
Each entry points to a pair where `+0x10` is the **SRV** view and `+0x18` is the **UAV** view:

| Offset | Resource | Format |
|---:|---|---|
| `+0x00` -> `+0x10` | Translated Motion Vectors (`r_motion_vectors`, unjittered UV-space) | `DXGI_FORMAT_R16G16_FLOAT` |
| `+0x08` -> `+0x10` | Converted Depth (`r_depth`, inverted `[1..0]`) | `DXGI_FORMAT_R32_FLOAT` |
| `+0x10` -> `+0x10` | Reactive Mask (`r_reactive_mask`) | `DXGI_FORMAT_R8_UNORM` |
| `+0x20` -> `+0x10` | Exposure (`r_exposure`) | 1x1 |

---

## 3. Extracting `ID3D12Resource*` From RE Engine Views

```cpp
// isUav = true  for UAVs (e.g., rw_upscaled_output)
// isUav = false for SRVs (e.g., color, motion vectors, depth, reactive)
const size_t typeOffset  = isUav ? 0x40 : 0x20;
const size_t innerOffset = isUav ? 0x48 : 0x28;

int resourceType = *(const int*)(view + typeOffset);   // 0 = TextureDX12, 1 = BufferDX12
uintptr_t inner  = *(const uintptr_t*)(view + innerOffset);
uintptr_t holder = (resourceType == 0)
    ? *(const uintptr_t*)(inner + 0xb8)   // TextureDX12
    : *(const uintptr_t*)(inner + 0x88);  // BufferDX12
ID3D12Resource* resource = *(ID3D12Resource* const*)(holder + 0x18);
```

---

## 4. Recognized FSR 2 Compute Shaders (DXBC Container Digests)

Checked on `CreateComputePipelineState`, `CreatePipelineState`, `LoadComputePipeline`, and `LoadPipeline`:

| Pass | Bytecode Size | DXBC Digest (bytes 4..19) |
|---|---:|---|
| `PrepareColor` | `6784` | `1f 60 37 39 29 c7 e9 f8 1f 0e 67 75 7f c9 0f 41` |
| `ReconstructDepth` | `8640` | `46 a7 dd e6 b2 91 57 2f 35 1b a3 80 a7 ae 51 80` |
| `Accumulate` | `16316` | `0a 82 8d 5a 32 9f d2 66 43 f5 b7 97 3c 63 85 a3` |
| `RCAS` (Sharpen) | `11640` | `f7 0b f9 76 79 8a ba 9c 7b ba f6 70 10 19 84 49` |
