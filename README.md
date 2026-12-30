# RE Engine FSR 2 -> OptiScaler Bridge (RE4 & RE2 Remake)

Bring **native DLSS, XeSS, FSR 3/4, and Frame Generation** to **Resident Evil 4 Remake** and **Resident Evil 2 Remake** using **official, unmodified [OptiScaler](https://github.com/optiscaler/OptiScaler)** — with a **razor-sharp HUD**, **Linear HDR pre-tonemapping upscaling**, and **virtually zero CPU overhead**.

## Highlights
- **Crisp, untouched HUD/UI:** Upscales *before* ToneMapping and HUD rendering, so menus, subtitles, and post-processing effects render at native display resolution.
- **Near-native performance:** Hooks directly into RE Engine's render pipeline with virtually zero CPU overhead compared to the unmodded game.
- **Works with official OptiScaler:** No custom OptiScaler fork required — drop in official `v0.9.5-final` or `v10 Nightly` (including FSR, XeSS, and DLSS Frame Generation).
- **Flexible installation:** Works **standalone** (no REFramework needed), as a **REFramework plugin**, or **standalone side-by-side with REFramework**.

---

## Supported Games
| Game | In-Game Trigger | Pipeline Point | Status |
|---|---|---|---|
| **Resident Evil 4 Remake** (DX12) | **FSR 2** ON (Quality / Balanced / Performance / Ultra Perf.) | Native FSR 2 pass (Pre-ToneMapping Linear HDR) | Verified |
| **Resident Evil 2 Remake** (DX12) | **FSR 1.0** ON (Ultra Quality / Quality / Balanced / Performance) | Native dormant DLSS pass (Pre-ToneMapping Linear HDR) | Verified |

---

## Requirements
- **Resident Evil 4 Remake** or **Resident Evil 2 Remake** (Steam, DirectX 12).
- **Official [OptiScaler](https://github.com/optiscaler/OptiScaler/releases)** (`v0.9.5-final` recommended for best FPS, or [`v10 Nightly`](https://github.com/optiscaler/OptiScaler-nightly/releases) for DLSS Frame Generation).
- **DLSS DLL (`nvngx_dlss.dll`):** OptiScaler does **not** bundle NVIDIA's DLSS DLL. To use DLSS, download `nvngx_dlss.dll` (e.g., from TechPowerUp or another DLSS game) and place it next to `re4.exe` / `re2.exe`.  
  *(For DLSS Frame Generation on OptiScaler v10 Nightly, also run `OptiScaler/Streamlined_fetcher_windows.bat` and place `nvngx_dlssg.dll` next to the game executable.)*

---

## Installation — Resident Evil 4 Remake

### Option A — Standalone (Easiest — works with or without REFramework)
1. Install official **OptiScaler** into your RE4 folder as **`dxgi.dll`** and set **`OverlayMenu=true`** in `OptiScaler.ini` *(plus `Dx12Upscaler=dlss` if you want DLSS)*.
   > **Important:** **`OverlayMenu=true` is required for RE4!** Official OptiScaler has a built-in `OldOverlayMenu` quirk for `re4.exe` that treats `OverlayMenu=auto` as `false` and tries to draw the old menu onto RE4's upscaler output texture, causing `DXGI_ERROR_DEVICE_HUNG`.
2. Download **`RE4-FSR2-OptiScaler-Bridge-Standalone.zip`** from Releases and extract all 3 files next to `re4.exe`:
   - `ffx_fsr2_api_x64.dll`
   - `re4_fsr2_bridge.dll`
   - `version.dll`
3. Launch the game and turn **FSR 2** ON in RE4's Graphics settings. Press **Insert** to open the OptiScaler menu.

### Option B — REFramework Plugin
1. Install official **OptiScaler** (`dxgi.dll`) with **`OverlayMenu=true`** in `OptiScaler.ini`, and a current **REFramework Nightly** (`dinput8.dll`) into your RE4 folder.
2. Download **`RE4-FSR2-OptiScaler-Bridge-REFramework.zip`** from Releases and extract it into the RE4 root folder:
   - `ffx_fsr2_api_x64.dll` -> RE4 root folder
   - `reframework\plugins\re4_fsr2_bridge.dll` -> REFramework plugins folder
3. Launch the game and turn **FSR 2** ON in RE4's Graphics settings.

---

## Installation — Resident Evil 2 Remake (DX12)

### Option A — Standalone (Recommended)
1. Install official **OptiScaler** into your RE2 folder as **`dxgi.dll`** and configure `OptiScaler.ini`:
   - `OverlayMenu=true`
   - `Dx12Upscaler=dlss` *(or `xess` / `fsr31`)*
   - `EnableFsr2Inputs=true`
   - `MipmapBiasOverride=-0.6` and `MipmapBiasOverrideAll=true` *(recommended so textures sample display-res mipmaps)*
   - **`ManualInputPolling=true`** *(under `[Hotfix]` — required on OptiScaler `v0.9.5-final` so `Insert` opens the menu in RE2; not needed on `v10 Nightly`)*
2. Download **`RE2-FSR2-OptiScaler-Bridge-Standalone.zip`** from Releases and extract all 3 files next to `re2.exe`:
   - `ffx_fsr2_api_x64.dll`
   - `re2_fsr2_bridge.dll`
   - `version.dll`
3. Launch the game and turn **FSR 1.0** ON in RE2's Graphics settings (Quality, Balanced, Performance, or Ultra Quality). Press **Insert** to open the OptiScaler menu.

### Option B — REFramework Plugin
1. Install official **OptiScaler** (`dxgi.dll`) with the `OptiScaler.ini` settings above, plus **REFramework Nightly** (`dinput8.dll`) in your RE2 folder.
2. Download **`RE2-FSR2-OptiScaler-Bridge-REFramework.zip`** from Releases and extract it into the RE2 root folder:
   - `ffx_fsr2_api_x64.dll` -> RE2 root folder
   - `reframework\plugins\re2_fsr2_bridge.dll` -> REFramework plugins folder
3. Launch the game and turn **FSR 1.0** ON in RE2's Graphics settings.

> **Tip:** Both REFramework and OptiScaler use the `Insert` key by default. You can rebind either menu key in their settings.

---

## Tested Setups
- **RE4 Remake:** Standalone + OptiScaler `v0.9.5-final` (DLSS) & `v10 Nightly` (DLSS + DLSS FG), REFramework plugin, and Standalone side-by-side with REFramework.
- **RE2 Remake (DX12):** Standalone + OptiScaler `v0.9.5-final` (DLSS + FSR/XeSS FG) & `v10 Nightly` (DLSS + DLSS FG).

---

## Troubleshooting & Logging
Logging is **disabled by default** so it never affects FPS.  
To generate a diagnostic log in the game folder:
- **RE4:** Create an empty file named **`re4_fsr2_bridge_log_enable.txt`** next to `re4.exe` (or set `RE4_FSR2_BRIDGE_LOG=1`).
- **RE2:** Create an empty file named **`re2_fsr2_bridge_log_enable.txt`** next to `re2.exe` (or set `RE2_FSR2_BRIDGE_LOG=1`).

---

<details>
<summary><b>How it works & Technical Docs</b></summary>

Both games compile their upscaling pipelines directly into the game executable with no external FSR 2 DLL, so official OptiScaler cannot detect them on its own.

- **RE4 Remake** already has a native FSR 2 pass; the bridge hooks it directly and forwards its live D3D12 textures and camera parameters to official OptiScaler via `ffx_fsr2_api_x64.dll`.
- **RE2 Remake** only exposes FSR 1.0 in the menu, but retains a dormant pre-ToneMapping Linear HDR DLSS path in the engine. The bridge activates that Linear HDR path, converts and unjitters RE2's velocity buffer on the GPU (`R16G16B16A16_SNORM -> R16G16_FLOAT`), expands camera jitter to the full `[-0.5, +0.5]` pixel Halton(2, 3) range, fixes two dormant engine bugs, and exposes standard FSR 2 inputs to official OptiScaler.

For full technical walkthroughs, see:
- [RE4 Architecture & How It Works](docs/ARCHITECTURE.md)
- [RE4 Engine Internals Reference](docs/RE4_INTERNALS.md)
- [RE2 Remake Architecture & Technical Guide](docs/RE2_ARCHITECTURE.md)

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
