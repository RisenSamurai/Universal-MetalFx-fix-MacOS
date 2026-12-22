# MetalFX-Anywhere (Stage 1)

A lightweight, Universal (`x86_64 + arm64`) C++17 / Objective-C++ **Vulkan Layer + Drop-in MoltenVK Proxy** that transparently injects Apple's hardware **MetalFX Spatial Scaler (`MTLFXSpatialScaler`)** into:
- **DirectX 9 / 10 / 11 Windows games** via **DXVK / D9VK** under Wine / Sikarugir / CrossOver / Whisky (Rosetta 2)
- **Native Vulkan Windows games** under Wine / Sikarugir / CrossOver / Whisky
- **Native macOS Vulkan applications** via the standard Khronos Vulkan Loader (`VK_LAYER_MACOS_metalfx`)

**Zero non-system dependencies:** links exclusively against Apple system frameworks (`Metal`, `MetalFX`, `QuartzCore`, `AppKit`, `Foundation`, `CoreFoundation`, `libc++`, `libSystem`, `libobjc`).

---

## How It Works

Instead of replacing `VkSwapchainKHR` with a raw `CAMetalLayer.nextDrawable` loop (which breaks `winemac.drv`, `WindowServer` synchronization, and Apple's `libMTLHud`), **MetalFX-Anywhere** keeps a **real driver `VkSwapchainKHR`** and operates cleanly inside the Vulkan/Metal pipeline:

1. Hands the game offscreen render-resolution `VkImage`s exported via `VK_EXT_metal_objects`.
2. Scales `CAMetalLayer` (`contentsScale` + `drawableSize`) inside a non-animated `CATransaction` and creates the real MoltenVK `VkSwapchainKHR` at the Retina target resolution (default `1.5×`, ideal for base M1/M2/M3/M4 — 44% fewer pixels than `2.0×`, zero GPU starvation).
3. On `vkQueuePresentKHR`, encodes `MTLFXSpatialScaler` directly onto the driver's `MTLCommandQueue` (`src[slot] → upscaled_images[r]`, `MTLStorageModePrivate`), copies/blits to `real_images[real_idx]`, and calls native `vkQueuePresentKHR`.
4. Enforces **low-latency CPU/GPU frame pacing** (`max_frames_in_flight = 2` by default) in `vkAcquireNextImageKHR` / `vkAcquireNextImage2KHR` so `WindowServer` stays responsive with zero input lag.
5. Automatically exports `MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1` before loading MoltenVK to guarantee strict GPU command ordering, and absorbs spurious `winemac.drv` `VK_SUBOPTIMAL_KHR` returns when window bounds haven't changed (preventing DXVK swapchain recreation loops while preserving genuine resizes/Alt-Tab).

---

## Compatibility Matrix

| API / Path | Injection Mode | Status | Format Support | Notes |
| --- | --- | --- | --- | --- |
| **Native macOS Vulkan** (`libvulkan.1.dylib`) | Khronos Layer (`VK_LAYER_MACOS_metalfx`) | Verified (`vkcube`) | `BGRA8`/`RGBA8` (UNORM/sRGB), `RGB10A2`/`BGR10A2`, `RGBA16F` | 0 errors under `VK_LAYER_KHRONOS_validation`; supports `METALFX_RENDER_SCALE` |
| **Windows DX11 via DXVK** (Wine / Sikarugir / CrossOver / Whisky) | Drop-in `libMoltenVK.dylib` Proxy | Verified (*Dead Island: Riptide DE*) | `BGRA8`/`RGBA8` (UNORM/sRGB), `RGB10A2`/`BGR10A2`, `RGBA16F` | Non-destructive via `DYLD_FALLBACK_LIBRARY_PATH`; handles DXVK `SUBOPTIMAL` cleanly |
| **Windows DX9 / DX10 via D9VK / DXVK** | Drop-in `libMoltenVK.dylib` Proxy | Supported | Same as DX11 | Activate via `--d9vk` / `--dxvk` in launcher |
| **Windows Vulkan under Wine** | Drop-in `libMoltenVK.dylib` Proxy | Verified (*Detroit: Become Human*) | `BGRA8`/`RGBA8`, 10-bit, `RGBA16F` | Use `METALFX_FIX_HDR_FORMATS=1` for games with broken sRGB+HDR10 pairs |
| **Backends without `VK_EXT_metal_objects`** | Both | Safe passthrough | Any | Gracefully falls back to native `VkSwapchainKHR` — never crashes |

---

## Verified Test Results (Apple M3, 16 GB Unified Memory, macOS 27.3)

![MetalFX-Anywhere v0.1.0 Benchmarks on Apple M3](docs/benchmarks_m3.png)

All numbers below are directly measured via built-in `METALFX_TELEMETRY_DIR` (`summary.json` + `frametimes.csv`):

### Test 1 — Native macOS Vulkan (`vkcube` + `VK_LAYER_KHRONOS_validation`)
- **Layer mode (`VK_LAYER_KHRONOS_validation:VK_LAYER_MACOS_metalfx`, `METALFX_RENDER_SCALE=0.5`):**
  - Upscale: **`400×300 → 800×600`** (`MTLFXSpatialScaler`, `BGRA8Unorm`, Perceptual)
  - Validation Layers: **0 errors, 0 warnings**
  - Performance: **120.1 FPS avg** (`p50 = 8.33 ms`, `p99 = 9.17 ms`, `0` hitches, `120/120` frames upscaled)
- **Proxy mode (`METALFX_OUTPUT_SCALE=auto`, `METALFX_RENDER_SCALE=0.5`):**
  - Auto-detected `Apple M3` → `1.50×`, upscaled **`400×300 → 600×450`**, **0 validation errors**
- **Passthrough (`METALFX_ENABLED=0`):** cleanly bypasses to native `800×600`.

### Test 2 — Windows DX11 via DXVK in Sikarugir (*Dead Island: Riptide Definitive Edition*, warm shader cache, 3D menu)
| Run | Render → Output Resolution | Output Pixels | Swapchain Recreations | Steady-State Avg FPS | Median FPS (`p50`) | `p99` Frametime | Upscaled Frames |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **Native (MetalFX OFF)** | `1512×982 → 1512×982` (1× logical) | 1.48 MP (1.0×) | 2 | **70.1 FPS** (`14.26 ms`) | **68.4 FPS** (`14.63 ms`) | `21.42 ms` | 0 / 1695 |
| **MetalFX 1.5× (before DXVK fix)** | `1512×982 → 2268×1474` | 3.34 MP (2.25×) | **633** | 42.1 FPS (`23.74 ms`) | 31.7 FPS (`31.56 ms`) | `37.92 ms` | 632 / 632 |
| **MetalFX Spatial 1.5× (default)** | **`1512×982 → 2268×1473`** | **3.34 MP (2.25×)** | **2** | **83.4 FPS** (`11.99 ms`) | **115.9 FPS** (`8.63 ms`) | **`18.60 ms`** | 1963 / 1963 |
| **MetalFX Spatial 2.0× (Full Retina)** | **`1512×982 → 3024×1964`** | **5.94 MP (4.0×)** | **2** | **61.8 FPS** (`16.18 ms`) | **61.9 FPS** (`16.15 ms`) | `16.8–23.8 ms` | 1464 / 1464 |

### Test 3 — Windows Native Vulkan under Wine (*Detroit: Become Human*, `METALFX_FIX_HDR_FORMATS=1`, `METALFX_OUTPUT_SCALE=1.5`)
- Handled 3 surface/swapchain transitions cleanly (`1024×576 → 1536×864`, then `1512×982 → 2268×1473`), filtered broken HDR10 surface pairs (`60 → 50`), **19/19** post-load frames upscaled (`p50 = 52.6 FPS`), **0 crashes, 0 regressions**.

---

## Understanding DXVK & Real FPS Gains (DX9/DX10/DX11)

- **Why `METALFX_RENDER_SCALE` affects native Vulkan but not DXVK:**
  - Native Vulkan apps (`vkcube`, native Vulkan games) size their swapchain from `VkSurfaceCapabilitiesKHR.currentExtent`, so `METALFX_RENDER_SCALE=0.5..0.75` directly lowers internal render resolution.
  - Under Wine + DXVK, `winevulkan` overrides `SurfaceCaps.currentExtent` from the Win32 `HWND` rect, and the DX11 game creates its D3D11 backbuffer at its own configured resolution (`IDXGISwapChain::ResizeBuffers`).
- **Best workflow for DX11 games under Wine/DXVK:**
  1. **Default Retina Quality (`output_scale=1.5`, `render_scale=1.0`):** Wine runs games at macOS logical 1× resolution (e.g., `1512×982` or `1440×900` — already **4× fewer pixels** than native 2× Retina `3024×1964`). MetalFX-Anywhere transparently upscales that 1× frame to sharp `1.5×` Retina (`2268×1473`) on hardware Apple Silicon with low-latency frame pacing.
  2. **Maximum FPS Mode:** Lower the **in-game resolution** in the game's Video Settings (e.g., `1280×720` or `1280×800`) and keep `METALFX_OUTPUT_SCALE=1.5` (or `2.0` on Pro/Max/Ultra). DXVK renders at `1280×720`, and MetalFX Spatial upscales cleanly to `1920×1080` (`1.5×`) or `2560×1440` (`2.0×`).

---

## Quick Start

### 0. Download Prebuilt Universal Release (Fastest — 30 seconds)

```bash
tar -xzf MetalFX-Anywhere-v0.1.0-macos-universal.tar.gz
cd MetalFX-Anywhere-v0.1.0-macos-universal
./scripts/setup.sh   # clears macOS Gatekeeper quarantine & creates ~/.config/metalfx-anywhere/metalfx.ini
```

*(If downloading via Safari/Chrome, running `./scripts/setup.sh` or `xattr -dr com.apple.quarantine .` is required once so macOS allows loading unsigned `.dylib` files.)*

### 1. Build from Source (Universal `x86_64 + arm64`)

Requires Xcode Command Line Tools, CMake ≥ 3.20, Ninja, and Vulkan SDK headers in `/usr/local/include`.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/test_config
```

Artifacts produced:
- `build/proxy/libMoltenVK.dylib` — Universal Drop-in MoltenVK Proxy
- `build/layer/libVkLayer_metalfx.dylib` + `build/layer/VkLayer_MACOS_metalfx.json` — Universal Khronos Vulkan Layer

### 2. Run a Native macOS Vulkan App (Vulkan Layer)

```bash
./scripts/run_with_metalfx.sh \
  --mode layer \
  --render-scale 0.5 \
  -- /Applications/vkcube.app/Contents/MacOS/vkcube
```

### 3. Run Steam or Any Windows DX11/Vulkan Game in Sikarugir (Non-Destructive)

**Easiest — launch Steam itself with MetalFX** (all DX11/Vulkan games launched from Steam inherit MetalFX automatically):
```bash
./scripts/run_with_metalfx.sh --steam --dxvk --scale 1.5 --hud
```

**Or launch a specific game `.exe` directly:**
```bash
./scripts/run_with_metalfx.sh \
  --sikarugir "$HOME/Applications/Sikarugir/Steam.app" \
  --dxvk \
  --scale 1.5 \
  --hud \
  -- "$HOME/Applications/Sikarugir/Steam.app/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/DIRDE/DeadIslandRiptideGame.exe"
```

### 4. Generate a One-Click macOS `.app` Wrapper (with Game Mode)

```bash
# One-click Steam-MetalFX.app (double-click to play any game with MetalFX):
./scripts/create_wrapper_app.sh --name "Steam-MetalFX" -- --steam --dxvk --scale 1.5
```

### 5. CrossOver / Whisky Usage

Set these environment variables once in your Bottle configuration (no files inside CrossOver/Whisky are modified; the proxy auto-discovers the real `libMoltenVK.dylib` from CrossOver, Whisky, Homebrew, or Vulkan SDK):

```bash
export DYLD_FALLBACK_LIBRARY_PATH="/path/to/MetalFX-Anywhere/proxy:/usr/local/lib:${DYLD_FALLBACK_LIBRARY_PATH:-}"
export MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1
export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION=1
export DXVK_ASYNC=1
export METALFX_OUTPUT_SCALE=1.5
```

---

## Configuration (`metalfx.ini` + Environment Variables)

Priority: **Environment Variables (`METALFX_*`) > `metalfx.ini` > Built-in Defaults**.

Search order for `metalfx.ini`: `$METALFX_CONFIG` → `./metalfx.ini` → `<dylib_dir>/metalfx.ini` → `~/.config/metalfx-anywhere/metalfx.ini`. See [`metalfx.ini.example`](metalfx.ini.example).

| Environment Variable | INI Key | Default | Values / Description |
| --- | --- | --- | --- |
| `METALFX_ENABLED` | `enabled` | `1` | `1` = active, `0` = native passthrough |
| `METALFX_OUTPUT_SCALE` | `output_scale` | `1.5` | `1.0`..`2.0` or `auto` (`1.5` on base M-series, `2.0` on Pro/Max/Ultra) |
| `METALFX_RENDER_SCALE` | `render_scale` | `1.0` | `0.45`..`1.0` (experimental `SurfaceCaps` downscale for native Vulkan) |
| `METALFX_COLOR_MODE` | `color_mode` | `auto` | `auto` \| `perceptual` \| `linear` \| `hdr` |
| `METALFX_MAX_FRAMES_IN_FLIGHT` | `max_frames_in_flight` | `2` | `1`..`3` (low-latency CPU/GPU frame pacing ring size) |
| `METALFX_FIX_HDR_FORMATS` | `fix_hdr_formats` | `0` | `1` filters broken HDR10 PQ/HLG swapchain pairs |
| `METALFX_TELEMETRY_DIR` | `telemetry_dir` | *(empty)* | Directory for optional `summary.json` + `frametimes.csv` (off when empty) |
| `METALFX_DEBUG` | `debug` | `0` | `1` enables verbose diagnostics to `stderr` |
| `METALFX_REAL_ICD` | `real_icd` | *(auto)* | Explicit path to real `libMoltenVK.dylib` (proxy mode) |
| `METALFX_CONFIG` | — | *(auto)* | Explicit path to `metalfx.ini` |

---

## Packaging a Release

```bash
./scripts/package_release.sh 0.1.0
```

Produces `dist/MetalFX-Anywhere-v0.1.0-macos-universal.tar.gz` and `dist/SHA256SUMS.txt` after auditing Universal architectures (`x86_64 + arm64`), verifying zero non-system dependencies, and running all unit tests.

## License

MIT — see [`LICENSE`](LICENSE).
