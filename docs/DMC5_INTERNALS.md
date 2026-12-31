# Devil May Cry 5 (DX12) — Engine Internals Reference

Technical reference for updating or maintaining `dmc5_fsr2_bridge.dll` (`src/bridge/dmc5_engine.cpp`) if a future Devil May Cry 5 patch changes binary offsets or shader hashes.

- **Target binary:** `DevilMayCry5.exe` (Steam DirectX 12, x64)
- **Default ImageBase:** `0x140000000`

---

## 1. Pipeline Overview

Unlike RE4 Remake (native FSR 2) or RE2/RE3/RE7/RE8 (native FSR 1.0 / dormant DLSS), **Devil May Cry 5 has no built-in upscaler**. When `Image Quality < 100%`, the game runs Bloom, ToneMapping (including Lens Distortion), and FXAA at internal render resolution, then performs a bilinear `CopyImageWithDepth` blit to display resolution.

To match an official temporal upscaler implementation (like RE4 Remake) without disabling any post-processing effects:

```text
Render-Res GBuffer + Lighting (Linear HDR, full [-0.5, +0.5] Halton-32 jitter, auto MipLODBias)
  -> Native TAA skipped (TemporalAA = Disabled)
  -> BloomExtract (PSO VS=736, PS=4340): reads previous frame's clean DLSS-stabilized HDR (zero jitter flicker)
  -> Bloom Downsample/Upsample chain
  -> BloomComposite (PSO VS=736, PS=3016, additive ONE+ONE): DEFERRED
  -> ToneMapping (PSO VS=2948, PS=20032, Lens Distortion + CA + Film Grain + LUTs): DEFERRED
  -> Post-ToneMapping FXAA (PSO VS=668, PS=7832): BYPASSED
  -> [Bridge] At CopyImageWithDepth (PSO VS=668, PS=2184):
       1. GPU Compute (mv_convert.cpp, useYZChannels=true): Velocity .yz (R16G16B16A16_SNORM) -> R16G16_FLOAT + Unjitter
       2. ffxFsr2ContextDispatch -> Official OptiScaler (DLSS / XeSS / FSR 3/4 + FG)
            Input:  Clean pre-Bloom & pre-ToneMapping Linear HDR (R11G11B10_FLOAT)
            Output: Display-Res Linear HDR scratch target (g_upscaledHdr, R11G11B10_FLOAT)
       3. GPU CopyResource: g_upscaledHdr -> g_prevCleanHdr (feeds next frame's BloomExtract; zero feedback)
       4. Deferred BloomComposite runs at native Display-Res additively onto g_upscaledHdr
       5. Deferred ToneMapping runs at native Display-Res (with post-upscale SceneInfo CBV + Lens Distortion intact)
          directly into the game's final Display-Res output target
  -> Display-Res HUD / UI + OutputColorAdjustment (untouched)
```

> **Pause Menu (ESC) / Post-ToneMapping Intermediate Passes:** When DMC5 inserts an intermediate fullscreen pass between `ToneMapping` and `CopyImageWithDepth` (such as the ESC pause-menu background blur/darken pass), the bridge detects it automatically and keeps `BloomComposite` and `ToneMapping` in-place while that pass is active, then seamlessly restores native-resolution deferred Bloom/ToneMapping when gameplay resumes.

---

## 2. Hooked Functions & AOB Patterns (`dmc5_engine.cpp`)

### 2.1 `RenderOutput::ExecuteUpscalePass` (`0x1429f1560`)
```cpp
void __fastcall UpscalePass(uintptr_t renderOutput, uintptr_t renderCtx, uint8_t earlyFlag, uint32_t pingPongIdx);
```
```text
40 55 56 57 41 54 41 55 41 56 48 8D 6C 24 D1 48 81 EC F8 00 00 00 0F 29 B4 24 E0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4
```

### 2.2 `ToneMapping::TemporalAA` Pass (`0x142af80c0`)
```cpp
void __fastcall TaaPass(uintptr_t toneMapImpl, uintptr_t renderCtx, uint32_t* pingPongIdx, uint8_t param4);
```
```text
40 55 56 41 56 41 57 48 8D 6C 24 D8 48 81 EC 28 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 A8 F3 0F 10 44 24 30 4C
```

### 2.3 `ToneMapping::getTemporalJitterScale` (`0x142af7bf0`)
```cpp
float __fastcall GetJitterScale(uintptr_t toneMapComponent);
```
```text
40 53 48 83 EC 20 48 8B 41 30 48 8B D9 80 B8 FD 00 00 00 00 75 49 83 B8 8C 01 00 00 05 74 40 48 8B 05 ?? ?? ?? ?? 48 8B 88 D8 19 00
```

### 2.4 `RenderOutput::set_ImageQualityRate` (`0x1429f3250`)
Maps DMC5's 5 discrete `< 100%` menu slots (`50%..90%`) to standard DLSS/FSR 2 scaling ratios (`33.3%`, `50.0%`, `58.8%`, `66.7%`, `76.9%`), or to a custom percentage from `dmc5_fsr2_bridge.ini` `[Scaling] ImageQualityPercent`.
```cpp
void __fastcall SetImageQualityRate(uintptr_t renderOutput, float rate);
```
```text
F3 0F 10 81 BC 12 00 00 0F 2E C1 7A 02 74 19 F3 0F 11 89 BC 12 00 00 C7
```

### 2.5 `MessageResource::deserialize` (`0x142740610`)
Runs once per `GMSG` v14 message table at startup (zero gameplay overhead). Verifies the 6 exact GUIDs of DMC5's 156-entry PC Graphics Options table and replaces entries `[113..117]` (`50%..90%`) with localized quality preset labels across all 12 supported languages (JP, EN, FR, IT, DE, ES, RU, PL, PT/PT-BR, KO, ZH-TW, ZH-CN).
```cpp
uint64_t __fastcall DeserializeMsg(uintptr_t msgResource, uintptr_t streamPtr);
```
```text
48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 20 48 8B F1 48 8B DA 48 8B 0A 48 8B 01 FF
```

---

## 3. Struct Offsets

### 3.1 `RenderOutput`
| Offset | Type | Meaning |
|---:|---|---|
| `+0x128` | `void*` | Display-Res Output UAV (`DXGI_FORMAT_R11G11B10_FLOAT`) |
| `+0x1a8` | `void*[2]` | Render-Res Color ping-pong SRVs (`DXGI_FORMAT_R11G11B10_FLOAT`) |
| `+0x290` | `void*` | Active TAA Velocity SRV (`DXGI_FORMAT_R16G16B16A16_SNORM`, velocity stored in `.yz`, `.xw = (1, 1)`) |
| `+0x3a8` | `void*` | Depth SRV (`DXGI_FORMAT_R32G8X24_TYPELESS`, reversed-Z) |
| `+0x3d0` | `SceneInfo` | Jittered `SceneInfo` (`+0xd4` = `proj._22`, `+0xe0` = `proj._31`, `+0xe4` = `proj._32`) |
| `+0xb20` | `SceneInfo` | Post-upscale `SceneInfo` (`+0x1cc` = `cameraNear`, `+0x1dc` = `cameraFar`) |
| `+0x12bc` | `float` | `ImageQualityRate` (`< 1.0` activates upscaling) |
| `+0x12d8..0x12e4` | `float[4]` | Render rect (`width = [0x12e0] - [0x12d8]`, `height = [0x12e4] - [0x12dc]`) |
| `+0x12e8..0x12f4` | `float[4]` | Display rect (`width = [0x12f0] - [0x12e8]`, `height = [0x12f4] - [0x12ec]`) |
| `+0x12fc` | `int32_t` | Camera-cut history reset flag (`!= 0` resets upscaler temporal history) |

### 3.2 `ToneMappingImpl` (`Hook_TaaPass`)
| Offset | Type | Meaning |
|---:|---|---|
| `+0x18c` | `int32_t` | Temporal AA mode (`5` = Disabled) |

### 3.3 Extracting `ID3D12Resource*` From DMC5 Views
```cpp
// SRV (color, depth, velocity): view + 0x40 -> TextureDX12 + 0x98 -> holder + 0x18
// UAV (output):                 view + 0x38 -> TextureDX12 + 0x98 -> holder + 0x18
uintptr_t inner  = *(const uintptr_t*)(view + (isUav ? 0x38 : 0x40));
uintptr_t holder = *(const uintptr_t*)(inner + 0x98);
ID3D12Resource* resource = *(ID3D12Resource* const*)(holder + 0x18);
```

---

## 4. Velocity, Jitter & Automatic Mipmap LOD Bias

- **Velocity channels (`.yz`):** Verified via `FillVelocityPS` and `TAA PS`: DMC5 stores `(prevNDC - currNDC)` in **`.yz` (G, B)** and `1.0` in `.xw`. `mv_convert.cpp` reads `.yz` at zero extra ALU cost using hardware SRV swizzle `D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(1, 2, 0, 3)`.
- **Unjittering:** DMC5 zeroes `prevProj._31/_32` before computing `prevViewProjMat`, so static geometry outputs `(+proj._31, +proj._32)` in NDC. Subtracting `(+p31, +p32)` in `mv_convert.cpp` yields `~0.002 px` static error, with `motionVectorScale = (+0.5 * rw, -0.5 * rh)` and `mvJittered = false`.
- **Automatic Mipmap LOD Bias:** Hooks `ID3D12Device::CreateSampler` (`vtbl[22]`), `CopyDescriptors` (`vtbl[23]`), and `CopyDescriptorsSimple` (`vtbl[24]`) to track 3D scene samplers (`ANISOTROPIC` and non-`CLAMP` trilinear `MIN_MAG_MIP_LINEAR`) across both CPU staging and shader-visible sampler heaps. Updates `MipLODBias = origBias + log2(renderWidth / displayWidth)` only when render/display resolution changes (lock-free fast path on steady-state frames, resets to `0.0` at `100%+`).

---

## 5. Recognized Graphics PSOs (`ID3D12Device2::CreatePipelineState`)

All matched on `RTVFormats[0] == DXGI_FORMAT_R11G11B10_FLOAT` (`NumRenderTargets == 1`):

| Pass | VS Size | PS Size | Blend State | DXBC Digest (bytes 4..19) |
|---|---:|---:|---|---|
| `CopyImageWithDepth` | `668` | `2184` | Opaque | `b9 8b df 35 29 16 bc 8d f1 70 00 1d ec 32 f1 85` |
| `Post-ToneMapping FXAA` | `668` | `7832` | Opaque | `63 ff c1 60 04 54 fd 52 eb b3 c5 40 b1 9b 7a 76` |
| `ToneMapping` | `2948` | `20032` | Opaque | `ed 34 eb b9 bc f4 b2 f6 b6 c3 32 99 d2 cf b5 cc` |
| `BloomComposite` | `736` | `3016` | Additive (`ONE + ONE`) | Matched by VS/PS size + additive blend + `R11G11B10_FLOAT` |
| `BloomExtract` | `736` | `4340` | Opaque | Matched by VS/PS size + opaque blend + `R11G11B10_FLOAT` |
