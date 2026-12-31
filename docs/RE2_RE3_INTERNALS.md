# Resident Evil 2, Resident Evil 3 & Resident Evil 7 (DX12) — Engine Internals Reference

Technical reference for updating or maintaining the shared `re_dx12` bridge (`src/bridge/re_dx12_engine.cpp`) if a future RE2 / RE3 / RE7 DX12 Next-Gen patch changes binary offsets.

- **Target binaries:** `re2.exe`, `re3.exe`, and `re7.exe` (Steam DirectX 12 Next-Gen builds, x64)
- **Default ImageBase:** `0x140000000`

---

## 1. Per-Game `GameProfile` Differences

All three games share the exact same `RenderOutput` layout, `SceneInfo` layout, `opcode 0x1d` payload, and 7 of 8 AOB signatures. Only three values differ between `re2.exe`, `re3.exe`, and `re7.exe`:

| Field | `re2.exe` (`GetRe2Profile()`) | `re3.exe` (`GetRe3Profile()`) | `re7.exe` (`GetRe7Profile()`) | Purpose |
|---|---:|---:|---:|---|
| `bindComputeDevOffset` | `0x30cbd0` | `0x30cbe0` | `0x30cbd0` | Offset of cached `ComputeRootSignature` inside `RenderDeviceDX12` (used in `BindComputePipeline` AOB) |
| `amdVtableRva` | `0x5A49920` | `0x5E94D10` | `0x5D72B80` | AMD `VendorExtension` vtable RVA (slot `[28]` / `+0xe0` patched for non-NVIDIA GPUs) |
| `intelVtableRva` | `0x5A20120` | `0x5E94EC0` | `0x5D72D30` | Intel `VendorExtension` vtable RVA (slot `[28]` / `+0xe0` patched for non-NVIDIA GPUs) |

---

## 2. Hooked Functions & AOB Patterns (`re_dx12_engine.cpp`)

Wildcard bytes (`??`) correspond to RIP-relative 32-bit displacements or the per-game `bindComputeDevOffset`.

### 2.1 `UpscalePass` (FSR 1.0 / Post-Tonemap DLSS Copy)
```cpp
uint8_t __fastcall UpscalePass(uintptr_t renderOutput, uintptr_t renderCtx, uint8_t earlyFlag, uint32_t pingPongIdx);
```
```text
40 55 56 57 41 54 41 55 41 57 48 8D AC 24 68 FF FF FF 48 81 EC 98 01 00 00 0F 29 BC 24 70 01 00
```

### 2.2 `QueueDlssCmd` (Queues `opcode 0x1d` onto `RenderContext`)
```cpp
void __fastcall QueueDlssCmd(uintptr_t renderCtx, uint32_t subCmd /* 2 = Eval */, const DlssEvalCmdInput* cmd);
```
```text
48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B F2 49 8B F8 BA 1D 00 00 00 48 8B D9 44 8D 42 33
```

### 2.3 `NvVendorExtDispatch` (`VendorExtension::vtable[28]`, offset `+0xe0`)
```cpp
void __fastcall VendorExtDispatch(void* self, int cmd /* 3 = Eval */, void* data, int dataSize /* 0x40 */, void* outResult);
```
```text
48 83 EC 28 4D 8B D0 85 D2 74 56 83 EA 01 74 36 83 EA 01 74 1B 83 FA 01 75 57 41 83 F9 40 75 51
```

### 2.4 `ToneMapping::TemporalAA` Pass
```cpp
uint32_t* __fastcall TaaPass(uintptr_t toneMapImpl, uint32_t* outFence, uintptr_t renderCtx, uint32_t* pingPongIdx);
```
```text
40 55 53 41 55 41 56 48 8D AC 24 68 FF FF FF 48 81 EC 98 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 00 C7 02 FE FF FF FF 48 8B DA F2 0F 10 05 ?? ?? ?? ?? 4D 8B E8 F2 0F 11 42 04 4C 8B F1 8B 05 ?? ?? ?? ?? 89 42
```

### 2.5 `ToneMapping::getJitterScale`
```cpp
float __fastcall GetJitterScale(uintptr_t toneMapComponent);
```
```text
40 53 48 83 EC 20 48 8B 41 30 48 8B D9 80 B8 62 01 00 00 00 75 49 83 B8 1C 02 00 00 05 74 40 48 8B 05 ?? ?? ?? ?? 48 8B 88 C8 4A 00 00 E8
```

### 2.6 `RenderOutput::setDlssMode`
```cpp
void __fastcall SetDlssMode(uintptr_t renderOutput, uint8_t isUseDlss, uint8_t isBeforePost);
```
```text
48 89 5C 24 08 57 48 83 EC 20 48 8B 81 88 00 00 00 48 8B D9 88 91 68 04 00 00 44 88 81 69 04 00 00 48 8B
```

### 2.7 `RenderOutput::executeDlssPass` (Pre-ToneMapping Linear HDR Entry)
```cpp
void __fastcall ExecuteDlssPass(uintptr_t renderOutput, uintptr_t renderCtx);
```
```text
40 53 55 57 48 81 EC 80 00 00 00 48 83 B9 80 17 00 00 00 48 8B EA 48 8B F9 0F 85 9D 00 00 00 48 8B 15
```

### 2.8 `BindComputePipeline` (DX12 Compute Pipeline State Cache)
```cpp
uint8_t __fastcall BindComputePipeline(uintptr_t device, uintptr_t stateCache, void* cmdList, uintptr_t shaderObj);
```
```text
48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 20 49 8B F1 4D 8B F0 48 8B FA 48 8B D9 4C 39 8A B0 02 00 00 74 7E 48 8B 81 <devOff:4 LE> 48 39 82 C0 02 00 00 74 22
```
Where `<devOff:4 LE>` is `D0 CB 30 00` for RE2/RE7 (`0x30cbd0`) and `E0 CB 30 00` for RE3 (`0x30cbe0`).

---

## 3. Struct Offsets

### 3.1 `RenderOutput` (`param1` in `UpscalePass` / `SetDlssMode` / `ExecuteDlssPass`)
| Offset | Type | Meaning |
|---:|---|---|
| `+0x140` | `void*` | Post-tonemap LDR output texture (fallback path) |
| `+0x170` | `uintptr_t` | FSR 1.0 pass object pointer (non-null when FSR 1.0 is active) |
| `+0x218` | `void*` | Render-resolution **Linear HDR** input color (`DXGI_FORMAT_R11G11B10_FLOAT`, pre-ToneMapping) |
| `+0x298` | `void*` | Display-resolution HDR/post ping-pong **slot 0** (Pre-ToneMapping DLSS output) |
| `+0x2a0` | `void*` | Display-resolution HDR/post ping-pong **slot 1** (used to fix Capcom's hardcoded slot-0 copy) |
| `+0x458` | `void*` | Auto-exposure texture (may be null; bridge falls back to velocity pointer so `opcode 0x1d` never dereferences null) |
| `+0x468` | `uint8_t` | `isUseDLSS` flag |
| `+0x469` | `uint8_t` | `isDLSSBeforePostEffect` flag (`1` = Pre-ToneMapping Linear HDR) |
| `+0x485` | `uint8_t` | Camera cut / history reset flag |
| `+0x488` | `void*` | Raw velocity texture (`DXGI_FORMAT_R16G16B16A16_SNORM`) |
| `+0x4e0` | `void*` | Depth texture (`DXGI_FORMAT_R32_TYPELESS` / reversed-Z) |
| `+0x540` | `SceneInfo` | Jittered `SceneInfo` block (contains current projection matrix) |
| `+0xf40` | `SceneInfo` | Post `SceneInfo` block (contains `cameraNear` / `cameraFar`) |
| `+0x1718..0x1724` | `float[4]` | Render rect (`width = [0x1720] - [0x1718]`, `height = [0x1724] - [0x171c]`) |
| `+0x1738..0x1744` | `float[4]` | Display rect (`width = [0x1740] - [0x1738]`, `height = [0x1744] - [0x173c]`) |
| `+0x17f0` | `int32_t` | Active FSR 1.0 quality mode (`0` = Off, non-zero = Ultra Quality / Quality / Balanced / Performance) |

### 3.2 `SceneInfo` Offsets
| Base | Offset | Type | Meaning |
|---|---:|---|---|
| `param1 + 0x540` (jittered) | `+0xd4` | `float` | `proj._22` (`tanHalfFov = 1.0f / fabsf(proj22)`) |
| `param1 + 0x540` (jittered) | `+0xe0` | `float` | `proj._31` (current horizontal projection jitter in NDC) |
| `param1 + 0x540` (jittered) | `+0xe4` | `float` | `proj._32` (current vertical projection jitter in NDC) |
| `param1 + 0xf40` (post) | `+0x1cc` | `float` | `cameraNear` |
| `param1 + 0xf40` (post) | `+0x1dc` | `float` | `cameraFar` |

### 3.3 `ToneMappingImpl` (`Hook_TaaPass`)
| Offset | Type | Meaning |
|---:|---|---|
| `+0x21c` | `int32_t` | Temporal AA mode (`5` = Disabled) |

### 3.4 DX12 Compute Pipeline State Cache (`Hook_BindComputePipeline`)
Invalidated on the worker thread right after `opcode 0x1d` returns so RE Engine re-binds `ComputeRootSignature` and `PSO` before Auto-Exposure:

| Offset | Type | Value Written | Meaning |
|---:|---|---|---|
| `+0x138` | `uint64_t` | `~0ull` | Cached root constant value |
| `+0x2a8` | `uintptr_t` | `0` | Cached `ID3D12PipelineState*` |
| `+0x2b0` | `uintptr_t` | `0` | Cached compute shader object |
| `+0x2c0` | `uintptr_t` | `0` | Cached `ID3D12RootSignature*` |

---

## 4. `opcode 0x1d` Command Payloads

### 4.1 `DlssEvalCmdInput` (`sizeof == 0x38`, passed to `QueueDlssCmd`)
```cpp
struct DlssEvalCmdInput
{
    uint8_t  reset;
    uint8_t  pad[3];
    uint32_t token;        // engine sharpness slot, repurposed as FrameMeta ring-buffer token
    uint32_t renderWidth;
    uint32_t renderHeight;
    void*    colorTex;
    void*    outputTex;
    void*    depthTex;
    void*    velocityTex;
    void*    exposureTex;
};
```

### 4.2 `DlssEvalParams` (`sizeof == 0x40`, passed to `VendorExtension::vtable[28]` with `cmd == 3`)
RE Engine's deferred command worker resolves the engine texture handles into live `ID3D12Resource*` pointers and attaches the active `ID3D12GraphicsCommandList*`:

```cpp
struct DlssEvalParams
{
    uint8_t                    reset;
    uint8_t                    pad[3];
    uint32_t                   renderWidth;
    uint32_t                   renderHeight;
    uint32_t                   token;
    ID3D12Resource*            color;
    ID3D12Resource*            output;
    ID3D12Resource*            depth;
    ID3D12Resource*            velocity;
    ID3D12Resource*            exposure;
    ID3D12GraphicsCommandList* cmdList;
};
```

---

## 5. Resource Formats Observed in `opcode 0x1d`

| Input / Output | `DXGI_FORMAT` | Notes |
|---|---|---|
| `color` (Pre-ToneMapping) | `DXGI_FORMAT_R11G11B10_FLOAT` (`26`) | Linear HDR, render resolution |
| `output` (Pre-ToneMapping) | `DXGI_FORMAT_R11G11B10_FLOAT` (`26`) | Linear HDR, display resolution |
| `depth` | `DXGI_FORMAT_R32_TYPELESS` (`19`) | Reversed-Z (`[1..0]`) |
| `velocity` (raw engine) | `DXGI_FORMAT_R16G16B16A16_SNORM` (`13`) | `prevNDC - currNDC` with `(+proj31, +proj32)` static jitter |
| `velocity` (converted by `mv_convert.cpp`) | `DXGI_FORMAT_R16G16_FLOAT` (`34`) | Unjittered (`raw.xy - float2(proj31, proj32)`), `mvJittered = false`, `motionScale = (+0.5*W, -0.5*H)` |
