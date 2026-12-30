# RE4 FSR 2 -> OptiScaler Bridge

Bring **native DLSS, XeSS, FSR 3/4, and Frame Generation** to **Resident Evil 4 Remake** using **official, unmodified [OptiScaler](https://github.com/optiscaler/OptiScaler)** — with a **razor-sharp HUD** and **virtually zero CPU overhead**.

## Highlights
- **Crisp, untouched HUD/UI:** Replaces RE4's built-in FSR 2 pass *before* the HUD is drawn, so menus, subtitles, and UI elements are never blurred or jittered.
- **Near-native performance:** Runs with virtually zero CPU overhead compared to the unmodded game.
- **Works with official OptiScaler:** No custom OptiScaler fork required — drop in official `v0.9.5-final` or `v10 Nightly` (including DLSS Frame Generation).
- **Flexible installation:** Works **standalone** (no REFramework needed), as a **REFramework plugin**, or **standalone side-by-side with REFramework**.

---

## Requirements
- **Resident Evil 4 Remake** (Steam, DirectX 12 — tested on Steam build `22377325` / `v1.5.9.0`).
- **Official [OptiScaler](https://github.com/optiscaler/OptiScaler/releases)** (`v0.9.5-final` recommended for best FPS, or `v10 Nightly` if you want DLSS Frame Generation).
- **DLSS DLL (`nvngx_dlss.dll`):** OptiScaler does **not** bundle NVIDIA's DLSS DLL. To use DLSS, you must download `nvngx_dlss.dll` (e.g., from TechPowerUp or another DLSS game) and place it in the RE4 root folder next to `re4.exe`. *(For DLSS Frame Generation on OptiScaler v10 Nightly, you also need `nvngx_dlssg.dll` / Streamline DLLs.)*

---

## Installation

### Option A — Standalone (Easiest — works with or without REFramework)
1. Install official **OptiScaler** into your RE4 folder as **`dxgi.dll`** and set **`OverlayMenu=true`** in `OptiScaler.ini` *(plus `Dx12Upscaler=dlss` if you want DLSS)*.
   > **Important:** **`OverlayMenu=true` is required!** Official OptiScaler has a built-in `OldOverlayMenu` quirk for `re4.exe` that treats `OverlayMenu=auto` as `false` and tries to draw the old menu onto RE4's upscaler output texture, causing `DXGI_ERROR_DEVICE_HUNG`.
2. Download **`RE4-FSR2-OptiScaler-Bridge-Standalone.zip`** from Releases and extract all 3 files into the RE4 root folder (next to `re4.exe`):
   - `ffx_fsr2_api_x64.dll`
   - `re4_fsr2_bridge.dll`
   - `version.dll`
3. Launch the game and turn **FSR 2** ON in RE4's Graphics settings (Quality, Balanced, Performance, or Ultra Performance). Press **Insert** to open the OptiScaler menu.

### Option B — REFramework Plugin
1. Install official **OptiScaler** (`dxgi.dll`) with **`OverlayMenu=true`** in `OptiScaler.ini`, and a current **REFramework Nightly** (`dinput8.dll`) into your RE4 folder.
2. Download **`RE4-FSR2-OptiScaler-Bridge-REFramework.zip`** from Releases and extract it into the RE4 root folder:
   - `ffx_fsr2_api_x64.dll` -> RE4 root folder
   - `reframework\plugins\re4_fsr2_bridge.dll` -> REFramework plugins folder
3. Launch the game and turn **FSR 2** ON in RE4's Graphics settings.

> **Tip:** Both REFramework and OptiScaler use the `Insert` key by default. You can rebind either menu key in their settings.

---

## Tested Setups
- Standalone + Official OptiScaler `v0.9.5-final` (DLSS Super Resolution)
- Standalone + Official OptiScaler `v10 Nightly` (DLSS Super Resolution + DLSS Frame Generation)
- REFramework Nightly plugin + Official OptiScaler `v0.9.5-final`
- Standalone side-by-side with REFramework Nightly + Official OptiScaler `v0.9.5-final`

---

## Troubleshooting & Logging
Logging is **disabled by default** so it never affects FPS.  
If something isn't working and you want to generate `re4_fsr2_bridge.log` in the game folder:
- Create an empty text file named **`re4_fsr2_bridge_log_enable.txt`** next to `re4.exe` (or set the environment variable `RE4_FSR2_BRIDGE_LOG=1`).

---

<details>
<summary><b>How it works (Quick Overview)</b></summary>

Resident Evil 4 Remake compiles FSR 2 directly into `re4.exe` with no external FSR 2 DLL, so official OptiScaler cannot detect it on its own.

Instead of upscaling the final swapchain backbuffer (which affects the HUD) or tracking every D3D12 descriptor globally (which adds heavy CPU overhead), this bridge hooks RE4's internal FSR 2 render pass directly, reads the live `ID3D12Resource*` textures and frame parameters on the CPU, and exposes them to official OptiScaler via a lightweight `ffx_fsr2_api_x64.dll` shim — skipping native FSR 2 accumulation and RCAS on the GPU.

For a full walkthrough and technical reference, see:
- [Architecture & How It Works](docs/ARCHITECTURE.md)
- [RE4 Engine Internals Reference](docs/RE4_INTERNALS.md)

</details>

---

## Building from Source (Windows x64 / MSVC)
Microsoft Detours is downloaded automatically by CMake via `FetchContent`:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## License
[MIT](LICENSE) — uses [Microsoft Detours](https://github.com/microsoft/Detours) (MIT License).
