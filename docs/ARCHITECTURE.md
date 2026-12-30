# Architecture & How It Works

This document explains how **RE4 FSR 2 -> OptiScaler Bridge** works from top to bottom. It is written for Computer Engineering / Computer Science readers who know C++, pointers, and OS fundamentals, and want to understand how DirectX 12 hooking, game-engine reverse engineering, and upscaler bridges work in practice.

---

## 1. The Big Picture

Resident Evil 4 Remake (RE4) compiles AMD's **FSR 2** directly into `re4.exe` instead of shipping an external `ffx_fsr2_api_x64.dll`. Because there is no external DLL to intercept, official **OptiScaler** cannot detect FSR 2 in RE4 on its own.

Our bridge solves this by sitting between **RE4's internal FSR 2 pass** and **official, unmodified OptiScaler**:

```mermaid
flowchart LR
    A["re4.exe<br/>(Internal FSR 2 Pass)"] -->|"1. AOB hook captures<br/>ID3D12Resource* + camera/jitter"| B["re4_fsr2_bridge.dll<br/>(FIFO Queue + D3D12 Hook)"]
    B -->|"2. At RCAS Dispatch,<br/>calls ffxFsr2ContextDispatch()"| C["ffx_fsr2_api_x64.dll<br/>(Tiny C ABI Shim)"]
    C -->|"3. Auto-hooked via LoadLibraryW"| D["dxgi.dll<br/>(Official Unmodified OptiScaler)"]
    D -->|"4. Runs DLSS / XeSS / FSR 3-4<br/>into RE4's pre-HUD output UAV"| E["RE4 Post-Processing<br/>& Crisp HUD"]
```

---

## 2. Why DirectX 12 Descriptor Tracking Is Slow (and How We Avoid It)

In **DirectX 12**, when a game runs a compute shader (`ID3D12GraphicsCommandList::Dispatch`), the shader does not receive `ID3D12Resource*` texture pointers directly. Instead, it receives a **GPU descriptor table handle** — an index into a huge array of descriptors (`ID3D12DescriptorHeap`).

Crucially, **D3D12 has no API to ask "which `ID3D12Resource*` is stored at this descriptor handle?"**.

- **The generic approach (slow):** Intercept *every* `CreateShaderResourceView`, `CreateUnorderedAccessView`, `CopyDescriptors`, and `CopyDescriptorsSimple` call across the entire game (thousands of calls per frame) to maintain a shadow map of `DescriptorHandle -> ID3D12Resource*`. In RE4, this costs roughly **~0.9 ms of CPU time per frame**.
- **Our approach (near-zero overhead):** Hook RE4's own C++ FSR 2 render pass function directly. At that point on the CPU, the RE Engine *already holds* its texture wrapper objects for Color, Depth, Motion Vectors, Reactive Mask, and Output — plus the exact jitter, resolution, FOV, and reset flags. We simply follow the pointers in memory to grab the 5 `ID3D12Resource*` pointers once per frame (**~0.01 ms**).

---

## 3. Component Breakdown

The project compiles into **three small DLLs**:

| DLL | Role |
|---|---|
| **`re4_fsr2_bridge.dll`** | Core bridge. Hooks RE4's internal FSR 2 pass, tracks the 4 FSR 2 compute shaders in D3D12, calls `ffx_fsr2_api_x64.dll`, restores scoped compute state, and skips native FSR 2 accumulation/RCAS on the GPU. Also exports the **REFramework C++ Plugin API**. |
| **`ffx_fsr2_api_x64.dll`** | Minimal C ABI shim exporting the 5 standard AMD FSR 2.1.2 functions. Official OptiScaler automatically detects this exact filename during `LoadLibraryW` and detours its exports. |
| **`version.dll`** *(optional)* | Lightweight Win32 proxy loader (forwards all 17 `version.dll` calls to `System32\version.dll` and loads `re4_fsr2_bridge.dll`). Used in **Standalone** mode so REFramework is not required, and never conflicts with `dxgi.dll` (OptiScaler) or `dinput8.dll` (REFramework). |

---

## 4. Deep Dive Into Each Mechanism

### 4.1 Finding & Hooking RE4's FSR 2 Pass (AOB Scan + Detours)
Windows loads executables with **ASLR** (Address Space Layout Randomization), so function addresses change on every launch. Instead of hardcoding an address, `re4_engine.cpp` scans the executable's code sections for an **Array of Bytes (AOB)** matching the function prologue of RE4's FSR 2 pass, with RIP-relative displacement bytes masked as wildcards (`-1`).

Once a **unique** match is found, we use **Microsoft Detours** (`DetourAttach`) to patch the first 5+ bytes of the function with a jump to our `ExecuteFsr2PassHook`. Detours builds a trampoline containing the overwritten instructions so we can call the original function (`g_originalExecuteFsr2`) cleanly.

### 4.2 Extracting `ID3D12Resource*` Safely (Pointer Chain + SEH)
RE4 wraps D3D12 textures in engine objects (`ShaderResourceView` / `UnorderedAccessView` -> `TextureDX12` -> resource holder -> `ID3D12Resource*`).

One subtle detail we found in the engine's D3D12 backend:
- **SRV views** (Color, Motion Vectors, Depth, Reactive Mask) store their type and inner texture pointer at **`+0x20` / `+0x28`**.
- **UAV views** (Upscaled Output) store them at **`+0x40` / `+0x48`**.

Because we are reading raw engine memory, `ReadNativeFrameSafe()` wraps all pointer dereferences in Windows **Structured Exception Handling (`__try / __except`)** inside a plain-data (POD) helper function. If any pointer is null or invalid during a loading screen or menu transition, the hook cleanly returns `false` and lets native FSR 2 run instead of crashing.

### 4.3 Bridging Two Threads With a FIFO Queue
The RE Engine uses a **deferred render context**:
1. The **render-graph thread** runs `ExecuteFsr2Pass`, writing high-level command packets into an internal command buffer.
2. Slightly later, the **D3D12 translation thread** replays those packets onto a real `ID3D12GraphicsCommandList*`, firing `Dispatch()`.

Because frame `N+1` can be recorded on the render-graph thread while frame `N` is still being translated to D3D12, storing a single global snapshot would risk overwriting jitter or ping-pong textures mid-frame. Instead, `ExecuteFsr2PassHook` pushes each frame snapshot into a small thread-safe **FIFO queue** (`std::deque`, capped at 4 frames), and `hkDispatch` pops the oldest snapshot when `PrepareColor` begins on the command list.

Also, RE4 toggles its ping-pong buffer index (`*pingPongIdx ^= 1`) right before returning `1` from `ExecuteFsr2Pass`, so we save `*pingPongIdx` **before** calling the original function and use that saved index **after** it returns.

### 4.4 Recognizing the 4 FSR 2 Compute Shaders
RE4 loads its shaders from a `ID3D12PipelineLibrary` (or via `CreateComputePipelineState` / `CreatePipelineState`). Each compiled DXBC shader starts with `"DXBC"` followed by a **16-byte container digest (hash)**.

When `d3d12_bridge.cpp` sees a compute PSO created with one of the 4 known FSR 2 digests (`PrepareColor`, `ReconstructDepth`, `Accumulate`, `RCAS`), it tags the `ID3D12PipelineState` object using D3D12's built-in `SetPrivateData()` API — and also tags its `ID3D12RootSignature`.

> **Late-loading protection for REFramework:** If REFramework loads our plugin *after* `re4.exe` has already created its `ID3D12PipelineLibrary`, hooking `CreatePipelineLibrary` alone would be too late. To guarantee it always works, `EnsureDeviceHooked()` creates a tiny temporary empty `ID3D12PipelineLibrary` on the live `ID3D12Device*` to read its vtable and hook `LoadComputePipeline` / `LoadPipeline` immediately.

### 4.5 Skipping Native FSR 2 on the GPU (`SetPredication`)
In RE4's FSR 2 pipeline, `Accumulate` runs *before* `RCAS` on the same command list:
- When `Accumulate` is recorded, we don't yet know if OptiScaler's evaluation at `RCAS` will succeed.
- So we allocate a tiny 8-byte slot in an upload buffer (owned by the `ID3D12CommandAllocator`), initialize it to **`1`**, and wrap the game's `Accumulate` `Dispatch` with `SetPredication(buf, offset, D3D12_PREDICATION_OP_EQUAL_ZERO)`.
  - If the value remains `1`, the GPU executes native `Accumulate` normally.
  - When `RCAS` arrives a moment later and OptiScaler succeeds (`FFX_OK`), we overwrite that CPU-mapped slot with **`0`** (before the command list is submitted to the GPU!) and skip calling the original `RCAS` `Dispatch`.
  - When the GPU finally executes the command list, it reads `0` at `Accumulate` and skips it automatically, then runs OptiScaler's DLSS/XeSS/FSR3/4 pass directly into the output texture!

### 4.6 Scoped D3D12 Compute State Restore
Running DLSS/XeSS/FSR3/4 inside OptiScaler changes the command list's active descriptor heaps, compute root signature, root arguments, and pipeline state.

Instead of enabling global `RestoreComputeSignature=true` in `OptiScaler.ini` (which tracks every compute pass in the entire game), `d3d12_bridge.cpp` **only tracks compute root arguments when the active root signature is one of the tagged FSR 2 root signatures**. Immediately after `ffxFsr2ContextDispatch` returns, we restore the exact descriptor heaps, root signature, root arguments, and PSO before returning control to RE4.

### 4.7 How `ffx_fsr2_api_x64.dll` Connects to Official OptiScaler
Official OptiScaler hooks `LoadLibraryW` and watches for known upscaler DLL names — including **`ffx_fsr2_api_x64.dll`**.

1. When our bridge lazily calls `LoadLibraryW("<gameDir>\\ffx_fsr2_api_x64.dll")`, OptiScaler intercepts the load and automatically detours all 5 exported FSR 2.1.2 functions.
2. **Linker detail (`/OPT:NOICF` + `noinline`):** Detours needs at least 5 bytes of unique machine code per function to patch a jump. Without `/OPT:NOICF`, MSVC's Identical COMDAT Folding could merge small stubs onto the same address and break Detours. Each stub in `ffx_fsr2_api_x64.cpp` is marked `__declspec(noinline)` and updates its own `volatile` counter so all 5 exports have distinct addresses and safe bodies.
3. **Fallback sentinel:** Our unhooked `ffxFsr2ContextDispatch` stub returns `FFX_ERROR_BACKEND_API_ERROR`. When OptiScaler hooks it and runs DLSS/XeSS/FSR3/4 successfully, OptiScaler returns `FFX_OK` directly without calling the original stub. That lets our bridge tell with 100% certainty whether OptiScaler ran or if it should leave native FSR 2 active.

### 4.8 Why `OverlayMenu=true` Is Required in `OptiScaler.ini`
Official OptiScaler includes a built-in per-game default for `re4.exe` (`OverlayMenu = false`) originally added for older post-HUD upscaler mods. When `OverlayMenu` is `false` (or `auto` on `re4.exe`), after 30 frames OptiScaler tries to draw its legacy ImGui menu directly onto the upscaler's output texture (`R11G11B10_FLOAT` UAV), causing **`DXGI_ERROR_DEVICE_HUNG`**. Setting `OverlayMenu=true` switches OptiScaler to its modern swapchain overlay, which draws cleanly on the backbuffer with zero issues.
