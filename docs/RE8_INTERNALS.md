# Resident Evil Village (RE8) — Engine Internals Reference

Technical reference for updating or maintaining `re8_fsr2_bridge.dll` (`src/bridge/re8_engine.cpp`) if a future RE Village patch changes binary offsets or shader hashes.

- **Target binary:** `re8.exe` (Steam DirectX 12, x64)
- **Default ImageBase:** `0x140000000`

---

## 1. Pipeline Overview

Unlike RE2 and RE3 Remake (where FSR 1.0 runs post-ToneMapping in LDR and requires activating a dormant DLSS path), **Resident Evil Village already places its native FSR 1.0 pass (EASU + RCAS) before ToneMapping in Linear HDR (`DXGI_FORMAT_R11G11B10_FLOAT`)**:

```text
Render-Res GBuffer + Lighting (Linear HDR, full [-0.5, +0.5] Halton jitter)
  -> Native TAA skipped (TemporalAA = Disabled)
  -> Render-Res Bloom (Linear HDR, R11G11B10_FLOAT)
  -> [Bridge] Native FSR 1.0 EASU skipped; at RCAS dispatch:
       1. GPU Compute (mv_convert.cpp): Velocity R16G16B16A16_SNORM -> R16G16_FLOAT + Unjitter
       2. ffxFsr2ContextDispatch -> Official OptiScaler (DLSS / XeSS / FSR 3/4 + FG)
       3. Writes directly into Display-Res Linear HDR output (R11G11B10_FLOAT)
  -> Display-Res ToneMapping + Gamma Blit
  -> Display-Res HUD (untouched)
```

---

## 2. Hooked Functions & AOB Patterns (`re8_engine.cpp`)

### 2.1 `RenderOutput::ExecuteFsr1Easu` (RVA `0x49ac940`)
```cpp
void __fastcall ExecuteFsr1Easu(uintptr_t renderOutput, uintptr_t renderCtx, void* inputSrv, void* outputUav, uint8_t isHdr10);
```
```text
48 89 6C 24 18 56 57 41 56 48 83 EC 50 48 8B F2 49 8B E8 48 8B 91 F8 14 00 00 48 8B F9 48 8B CE 45 33 C0 4D 8B F1
```

### 2.2 `RenderOutput::ExecuteFsr1Rcas` (RVA `0x49acbb0`)
```cpp
void __fastcall ExecuteFsr1Rcas(uintptr_t renderOutput, uintptr_t renderCtx, void* inputSrv, void* outputUav, float sharpness, uint8_t isHdr10);
```
```text
48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 48 8B FA 49 8B E8 48 8B 91 F0 14 00 00 48 8B F1 48
```

### 2.3 `ToneMapping::TemporalAA` Pass (RVA `0x4aeae10`)
```cpp
uint32_t* __fastcall TaaPass(uintptr_t toneMapImpl, uint32_t* outFence, uintptr_t renderCtx, uint32_t* pingPongIdx);
```
```text
40 55 53 41 56 41 57 48 8D AC 24 48 FF FF FF 48 81 EC B8 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 28 C7 02 FE FF FF FF 48 8B DA F2 0F 10
```

### 2.4 `ToneMapping::getTemporalJitterScale` (RVA `0x4aea8d0`)
```cpp
float __fastcall GetJitterScale(uintptr_t toneMapComponent);
```
```text
40 53 48 83 EC 20 48 8B 41 30 48 8B D9 80 B8 5A 01 00 00 00 75 49 83 B8 F8 01 00 00 05 74 40 48 8B 05 ?? ?? ?? ?? 48 8B 88 C8 4A 00 00 E8
```

---

## 3. Struct Offsets

### 3.1 `RenderOutput`
| Offset | Type | Meaning |
|---:|---|---|
| `+0x430` | `void*` | Velocity SRV (`DXGI_FORMAT_R16G16B16A16_SNORM`) |
| `+0x488` | `void*` | Depth SRV (`DXGI_FORMAT_R32G8X24_TYPELESS`, reversed-Z) |
| `+0x4d0` | `SceneInfo[4]` | Jittered `SceneInfo` ring (`+0xd4` = `proj._22`, `+0xe0` = `proj._31`, `+0xe4` = `proj._32`) |
| `+0xed0` | `SceneInfo` | Post `SceneInfo` (`+0x1cc` = `cameraNear`, `+0x1dc` = `cameraFar`) |
| `+0x1438..0x1444` | `float[4]` | Render rect (`width = [0x1440] - [0x1438]`, `height = [0x1444] - [0x143c]`) |
| `+0x1448..0x1454` | `float[4]` | Display rect (`width = [0x1450] - [0x1448]`, `height = [0x1454] - [0x144c]`) |
| `+0x1500` | `int32_t` | Active FSR 1.0 quality mode (`0` = Off) |

### 3.2 `ToneMappingImpl` (`Hook_TaaPass`)
| Offset | Type | Meaning |
|---:|---|---|
| `+0x1f8` | `int32_t` | Temporal AA mode (`5` = Disabled) |
| `+0x22b` | `uint8_t` | History reset flag (resets TAA frame counter on camera cuts / scene transitions) |

### 3.3 Extracting `ID3D12Resource*` From RE8 Views
```cpp
// SRV (color, depth, velocity): view + 0x20 -> TextureDX12 + 0x98 -> holder + 0x10
// UAV (output):                 view + 0x30 -> TextureDX12 + 0x98 -> holder + 0x10
uintptr_t inner  = *(const uintptr_t*)(view + (isUav ? 0x30 : 0x20));
uintptr_t holder = *(const uintptr_t*)(inner + 0x98);
ID3D12Resource* resource = *(ID3D12Resource* const*)(holder + 0x10);
```

---

## 4. Recognized FSR 1.0 Compute Shaders (DXBC Container Digests)

Checked on `ID3D12Device::CreateComputePipelineState`:

| Pass | Shader Variant | Bytecode Size | DXBC Digest (bytes 4..19) |
|---|---|---:|---|
| `FSR1 EASU` | `FSR_HDR10_FP16` | `19292` | `d0 63 97 d3 fb 87 90 07 e4 b9 6d b5 46 67 98 59` |
| `FSR1 RCAS` | `RCAS_FP32` | `6812` | `5a 5b 79 34 5f 13 77 c6 65 51 4e 3b 84 a3 80 17` |
