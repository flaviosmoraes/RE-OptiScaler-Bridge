# Resident Evil 2, Resident Evil 3 & Resident Evil 7 (DX12) — Architecture & Technical Guide

Unlike **Resident Evil 4 Remake**, **Resident Evil 2 Remake**, **Resident Evil 3 Remake**, and **Resident Evil 7 Biohazard** (DirectX 12 Next-Gen updates) only ship with **AMD FSR 1.0** (a spatial, post-tonemapping upscaler) and **TAA** — none has a built-in FSR 2 or DLSS option in the graphics menu.

Despite that, all three RE Engine DX12 Next-Gen binaries still contain a **dormant pre-ToneMapping DLSS pipeline** that Capcom disabled before release (`IsDLSSSupported()` returns `false`). This document explains how the shared `re_dx12` core (`re2_fsr2_bridge.dll` / `re3_fsr2_bridge.dll` / `re7_fsr2_bridge.dll`) activates that native Linear HDR path, converts internal buffers to match the official **AMD FidelityFX FSR 2** contract, and hands them off to **official, unmodified OptiScaler**.

---

## 1. High-Level Pipeline Comparison

### Vanilla RE2 (FSR 1.0)
```
720p GBuffer + Lighting (Linear HDR)
  -> 720p TAA
  -> 720p ToneMapping + Bloom + Film Grain + Motion Blur
  -> 720p -> 1080p FSR 1.0 (spatial upscale of LDR + post-FX)
  -> 1080p HUD
```

### With `re2_fsr2_bridge.dll` (Pre-ToneMapping Linear HDR)
```
720p GBuffer + Lighting (Linear HDR, full [-0.5, +0.5] Halton jitter)
  -> [Bridge] GPU Compute: Velocity R16G16B16A16_SNORM -> R16G16_FLOAT + Unjitter
  -> [Bridge] ffxFsr2ContextDispatch -> Official OptiScaler (DLSS / XeSS / FSR 3/4 + FG)
  -> 1080p Linear HDR Output
  -> 1080p ToneMapping + Bloom + Film Grain + Motion Blur + Lens Effects
  -> 1080p HUD (untouched)
```

Running the temporal upscaler **before ToneMapping** in **Linear HDR** matches both RE4 Remake's native FSR 2 placement and NVIDIA's official DLSS integration guidelines:
- The upscaler sees clean, linear HDR radiance without 720p film grain, bloom, or gamma compression baked in.
- Every post-processing pass (ToneMapping, Bloom, Film Grain, Motion Blur, Lens Distortion, Chromatic Aberration) and the HUD render at **native display resolution**.

---

## 2. How the Bridge Works Step by Step

### 2.1 Activating Capcom's Dormant Pre-ToneMapping HDR Path
When the player enables **FSR 1.0** in RE2's Graphics menu (Quality, Balanced, Performance, or Ultra Quality), RE2 configures the render resolution scale automatically (e.g., `1280x720 -> 1920x1080` for Quality).

Our bridge hooks RE2's internal DLSS mode setter (`setDlssMode`) and, whenever FSR 1.0 is active, sets:
- `isUseDLSS = 1`
- `isDLSSBeforePostEffect = 1`

This instructs the RE Engine itself to:
1. Allocate the post-upscale HDR ping-pong buffers (`slot 0` / `slot 1`) at **native display resolution (`1920x1080`)**.
2. Automatically disable RE2's native low-resolution TAA pass.
3. Invoke the pre-ToneMapping upscaling hook (`executeDlssPass`) right before ToneMapping.

### 2.2 Zero-Overhead D3D12 Execution via Native `opcode 0x1d`
Instead of intercepting every D3D12 draw/dispatch call or tracking descriptors globally, the bridge reuses RE2's own **DX12 command-stream `opcode 0x1d`** (the engine's built-in upscaler evaluation command):

1. On the **Render Thread**, `Hook_ExecuteDlssPass` collects the engine texture handles (`Color`, `Output`, `Depth`, `Velocity`), camera projection/FOV/near/far, and frame timing, stores them in a 64-entry lock-free ring buffer keyed by a monotonic token, and queues `opcode 0x1d`.
2. On the **DX12 Worker Thread**, RE2's command executor resolves all `ID3D12Resource*` pointers, flushes all required `D3D12_RESOURCE_BARRIER` transitions automatically (`Color`/`Depth`/`Velocity` -> `SHADER_RESOURCE`, `Output` -> `UNORDERED_ACCESS`), and invokes `VendorExtension::vtable[28](self, 3, &evalParams, 0x40, ...)`.
3. Our hook on `VendorExtension::vtable[28]` (hooked for NVIDIA via Detours and patched in vtables for AMD/Intel so all GPU vendors work identically) receives the live `ID3D12GraphicsCommandList*` and all `ID3D12Resource*` pointers with **zero CPU tracking overhead**.

### 2.3 Fixing Two Bugs in Capcom's Dormant Code
Activating RE2's unfinished DLSS code exposed two real engine bugs that the bridge fixes cleanly:

1. **Stale Compute Pipeline Cache (`nvwgf2umx.dll` crash):**  
   RE2's `opcode 0x1d` executor restores D3D12 descriptor heaps after returning from `VendorExtension::vtable[28]`, but **does not invalidate** the engine's cached `ComputeRootSignature`, `PipelineState`, or root constants. Because our MV converter and OptiScaler/DLSS bind their own compute root signatures, the very next RE2 compute pass (Auto-Exposure histogram) skipped `SetComputeRootSignature` and wrote root CBVs into an incompatible root signature, crashing the NVIDIA driver (`0xC0000005`).  
   **Fix:** `Hook_BindComputePipeline` invalidates the worker thread's cached compute shader, compute root signature, PSO, and root constant immediately after `opcode 0x1d`, forcing RE2 to re-bind cleanly on the next compute dispatch.

2. **Hardcoded Ping-Pong Buffer Copy (Blown-Out Brightness):**  
   After 1080p ToneMapping and Post-FX finish, RE2's dormant post-tonemap branch copies the finished 1080p image to the display target — but Capcom hardcoded **`slot 0`** instead of indexing by `pingPongIdx & 1`. Whenever Motion Blur was turned off (or on menus like Load Game), ToneMapping ended on **`slot 1`** while `slot 0` still held raw, pre-tonemapped Linear HDR, causing severely blown-out brightness.  
   **Fix:** `Hook_UpscalePass` temporarily routes the copy to the active `pingPongIdx & 1` slot before calling the original copy path.

---

## 3. Motion Vectors & Jitter Math (Right-Handed RE Engine)

Getting crisp, artifact-free temporal upscaling required matching RE2's exact GPU math rather than guessing signs:

### 3.1 Velocity Format & Direction
RE2 renders velocity into a `DXGI_FORMAT_R16G16B16A16_SNORM` target, which DLSS/XeSS/FSR 2 cannot sample directly as motion vectors. Disassembling RE2's `FillVelocityPS` DXIL shader showed:
- The shader computes `prevNDC.xy - currNDC.xy` directly into `.xy`.
- Converting NDC deltas to FSR 2 pixel deltas (`prevPixel - currPixel`, where `u = +0.5*x + 0.5` and `v = -0.5*y + 0.5`):
  - `motionVectorScale.x = +0.5 * renderWidth`
  - `motionVectorScale.y = -0.5 * renderHeight`

### 3.2 GPU Motion Vector Conversion & Unjittering (`mv_convert.cpp`)
Inspection of the `SceneInfo` builder revealed two critical facts:
1. RE Engine uses a **right-handed view space** (`proj[2][3] = -1.0`, so `clip.w = -z_view`), which means dividing by `w` flips the sign of projection jitter in NDC: `ndc.xy = ndc0.xy - proj._31/_32`.
2. Before building `prevViewProjMat`, the engine explicitly **zeroes** the previous frame's jitter (`prevProj31 = prevProj32 = 0`), while `viewProjInvMat` **includes** the current frame's jitter. As a result, `FillVelocityPS` outputs `(+currProj31, +currProj32)` on a static camera (no `prevProj` term).

Our lightweight 8x8 D3D12 compute shader (`mv_convert.cpp`) runs right before `ffxFsr2ContextDispatch`:
- Reads `R16G16B16A16_SNORM` (hardware unpacks SNORM to `[-1, 1]`).
- Subtracts `(currProj31, currProj32)` via 32-bit root constants, yielding **100% unjittered motion vectors** (`(0, 0)` on a static camera).
- Writes `.xy` to a cached `DXGI_FORMAT_R16G16_FLOAT` UAV, allowing us to pass `mvJittered = false` to OptiScaler — identical to RE4 Remake.

### 3.3 Full-Pixel Halton(2, 3) Jitter & FSR 2 Sign Convention
- RE2's camera code applies `proj._31 += jitterScale * (halton[-0.5..+0.5] / renderWidth)`. Because 1 pixel in DirectX NDC is `2.0 / renderWidth`, RE2's default `jitterScale = 1.0` only covers `[-0.25, +0.25]` pixels (25% of pixel area), starving DLSS of subpixel samples.
- `Hook_GetJitterScale` returns `2.0f` when the bridge is active, expanding RE2's 16-phase Halton(2, 3) sequence to the full **`[-0.5, +0.5]` pixel range** (and keeping jitter active even if the player disables TAA in the menu).
- Matching AMD FidelityFX FSR 2's official convention (`ndcShiftX = +2 * jitterOffset.x / W`, `ndcShiftY = -2 * jitterOffset.y / H`) with RE Engine's `ndcShift = (-proj31, -proj32)`:
  - `jitterOffset.x = -proj31 * renderWidth * 0.5f`
  - `jitterOffset.y = +proj32 * renderHeight * 0.5f`

---

## 4. Shared `re_dx12` Core & Per-Game Profiles (`re_dx12_engine.cpp`)

Because RE2 Remake, RE3 Remake, and RE7 Biohazard (DX12) share the same RE Engine DX12 Next-Gen generation, `re2_fsr2_bridge.dll`, `re3_fsr2_bridge.dll`, and `re7_fsr2_bridge.dll` all compile from a single shared core (`src/bridge/re_dx12_engine.cpp`, `src/bridge/mv_convert.cpp`, `src/bridge/re_dx12_dllmain.cpp`) parameterized by a `GameProfile`:

- **Identical across RE2, RE3 & RE7:** All 14 `RenderOutput` struct offsets (`0x140`..`0x17f0`), 7 of 8 AOB hook signatures, velocity format (`R16G16B16A16_SNORM`), `FillVelocityPS` math, right-handed Halton(2, 3) jitter, compute cache invalidation offsets, and ping-pong buffer fix.
- **Game-specific fields in `GameProfile`:**
  - `RenderDeviceDX12` compute root signature offset (`0x30cbd0` in RE2/RE7 vs `0x30cbe0` in RE3).
  - Non-NVIDIA `VendorExtension` vtable RVAs (AMD / Intel fallback patch so non-NVIDIA GPUs also dispatch `opcode 0x1d`).

---

## 5. OptiScaler Configuration Notes for RE2, RE3 & RE7

- **`OverlayMenu=true`**: Required for the modern ImGui overlay and Frame Generation support.
- **`ManualInputPolling=true`** *(OptiScaler `v0.9.5-final` only)*: All three games consume keyboard input outside standard `WndProc`, so enabling `ManualInputPolling=true` in `[Hotfix]` allows the `Insert` key to open the OptiScaler menu. *(OptiScaler `v10 Nightly` uses a new input system where `Insert` works out of the box.)*
- **DLSS Frame Generation (`OptiScaler v10 Nightly`)**: Requires running `OptiScaler/Streamlined_fetcher_windows.bat`, placing `nvngx_dlssg.dll` next to `re2.exe` / `re3.exe` / `re7.exe`, and selecting `FGInput=upscaler`, `FGOutput=dlssg`, `FGNvngxReplacement=None`.
