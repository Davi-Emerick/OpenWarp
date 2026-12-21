# OpenWarp — Experimental NVIDIA Reflex 2 Frame Warp & Async Multi-Frame Generation for RTX 20 / 30 Series

> **Status: Active R&D Prototype (Paused / Open for Collaboration)**  
> **Target:** DirectX 12 ReShade 6.8.0 Add-on (`OpenWarp.addon64`) tested live on an **NVIDIA GeForce RTX 3080** (`3440×1440`, Driver `621.24`) in **Cyberpunk 2077 (PC 2.51)**.

---

## Project Vision

NVIDIA introduced **Reflex 2 (Frame Warp)** and **Multi-Frame Generation (`2x`–`4x`)** tied to newer RTX hardware generations, leaving **RTX 20-series (Turing)** and **RTX 30-series (Ampere)** GPUs without native access — even though NVIDIA's production `nvngx_latewarp.dll` (`v310.7.0`) reports `MinHWArchitecture = 0x160` (Turing+) and ships compiled CUDA kernels for `sm_75` and `sm_86`.

**OpenWarp** is an open-source C++ / DirectX 12 research prototype exploring whether we can bring:
1. **True 3D depth-aware NVIDIA Reflex 2 Frame Warp** (`nvngx_latewarp.dll`, NGX Feature 15),
2. **Asynchronous Multi-Frame Generation (`2x / 3x / 4x`)** for RTX 20/30 GPUs,
3. **In-game visual debugging tools** (Zoom-Out viewport, Freeze-Frame 3D inspection, disocclusion mask), and
4. An **OptiScaler-style in-game control panel & movable Frametime (`ms`) / Turn-Latency HUD**

into single-player DirectX 12 games like Cyberpunk 2077.

---

## What Has Been Done (Verified Working on RTX 3080)

All of the following were built, compiled (`0 warnings, 0 errors` with MSVC 19.44 / Windows SDK `10.0.26100.0`), and verified in live Cyberpunk 2077 gameplay on an **RTX 3080**:

- **Real NVIDIA Reflex 2 (`nvngx_latewarp.dll`) Execution on RTX 3080:**
  - Successfully initialized NGX Feature 15 on Turing/Ampere hardware by extracting the game's wrapped D3D12 device from Streamline's `slEvaluateFeature` command list and executing late-gated compute warps on the native queue.
  - Verified **`0.2 ms` GPU warp execution time** per frame.
  - Measured live mouse-to-photon **Turn Latency dropping from `58.65 ms` (OFF) down to `6.35 ms` (ON)** when GPU headroom was available (`60 FPS` base cap).
- **Sub-Frame Raw Mouse Input Pipeline:**
  - Replaced unsafe global low-level mouse hooks (`WH_MOUSE_LL`) with a dedicated `HWND_MESSAGE` raw-input thread + IAT hooks on `RegisterRawInputDevices` and `GetRawInputData`.
  - Captures every `1000 Hz` mouse report before the game's simulation loop reads it, measuring exact camera turn sensitivity (`-0.04000°/count`) with `0.0000°` prediction error during steady panning.
- **3D Camera Matrix & Walking Parallax Verification:**
  - Hooked Streamline (`slSetConstants`, `slSetTag`, `slEvaluateFeature`, `slReflexSleep`, `slPCLSetMarker`) and Cyberpunk's camera hand-off to capture per-frame 3D view/projection matrices, scene depth (`BUFFER_DEPTH`), and 3D world position.
  - Achieved **`60/60` matrix agreement (`0.00 px` error)** when 3D walking translation (`Movement`) is enabled (down from `40–72 px` mismatch without translation).
- **Runtime DXC HUD Shader Rebuilding:**
  - Automatically located Microsoft's `dxcompiler.dll` + `dxil.dll` from the Windows 10/11 SDK at runtime and rebuilt Cyberpunk's two HUD composition compute shaders (`A` and `B`) to output exact fractional HUD coverage in the alpha channel.
- **RTX 20/30 Streamline `FEATURE_DLSS_G` HUD-less Unlocker:**
  - Implemented virtual `slIsFeatureSupported(1000)`, `slIsFeatureLoaded`, `slSetFeatureLoaded`, `slDLSSGGetState`, and `slDLSSGSetOptions` stubs so RTX 20/30 cards can unlock Cyberpunk's in-game HUD-less tagging path without invoking native RTX 40/50 DLSS-G.
- **Async High-Priority Overlay Swapchain (`FrameWarpLayer`):**
  - Built a dedicated `D3D12_COMMAND_QUEUE_PRIORITY_HIGH` command queue and click-through `DXGI_SWAP_EFFECT_FLIP_DISCARD` tearing-enabled overlay swapchain (`~1.6–2.5 ms` warp-to-present latency) outputting `105–143 FPS` from `63–65 Base FPS`, with automatic conflict detection for RivaTuner (`RTSSHooks64.dll`) and OBS (`graphics-hook64.dll`).
- **OptiScaler-Style Control Panel & Unified Pixel-Sharp HUD:**
  - Built a structured `Home → Add-ons → OpenWarp` control panel with live status telemetry, Visual Inspector (`Zoom Out` `+0°` to `+70°`, `Freeze Current 3D Frame`, `Disocclusion Black Mask`), and a movable `316×158` top-left HUD card rendered with crisp `Segoe UI Semibold` glyphs and a clipped, auto-scaled Frametime (`ms`) graph.

---

## How It Was Done (Architecture)

```text
Raw Mouse (WM_INPUT thread, 1000 Hz) ──► Sub-frame report ring buffer
                                              │
Cyberpunk 2077 (DX12)                         ▼
  ├── sl.interposer.dll hooks ──► Camera matrices, Depth copy, PCL markers, Virtual DLSS-G stub
  ├── Game camera & look hooks ─► Clamped Draw Ahead (<= 20 ms horizon, <= 6.9° max), Weapon plane
  ├── DXC shader hook ──────────► Rebuilds Cyberpunk HUD compute shaders A & B for fractional alpha
  └── ReShade 6.8.0 Present ────► GPU Fence Gate ──► aim_again() (latest mouse report)
                                                         │
                                                         ▼
                                              nvngx_latewarp.dll (NGX Feature 15)
                                                ├── Reflex 2 Only: warps game backbuffer directly
                                                └── Async FG Overlay: high-priority D3D12 queue
                                                    + DXGI FLIP_DISCARD overlay + unified HUD card
```

### Core Source Files
- [`src/openwarp.cpp`](src/openwarp.cpp) — ReShade 6.8.0 add-on lifecycle, Streamline IAT/vtable hooks, raw mouse capture, DX12 depth/HUD capture, GPU fence-gated `nvngx_latewarp.dll` evaluation, async overlay thread, and ImGui control panel.
- [`src/openwarp_ui.h`](src/openwarp_ui.h) — Rolling frametime ring buffer (`avg`, `1% low`, auto-scaling graph ceiling), overlay turn-latency estimator, independent Frame Generation controller, and unified `Segoe UI Semibold` + per-pixel Frametime graph renderer.
- [`src/latewarp.h`](src/latewarp.h) / [`src/latewarp.cpp`](src/latewarp.cpp) — Dynamic loader and D3D12 NGX Feature 15 (`nvngx_latewarp.dll`) evaluation wrapper.
- [`src/hud_rebuild.h`](src/hud_rebuild.h) — Runtime DXIL disassembly, patching, reassembly, and signing of Cyberpunk's HUD compute shaders via `dxcompiler.dll` / `dxil.dll`.
- [`src/camera_profiles.h`](src/camera_profiles.h) / [`src/native_cameras.h`](src/native_cameras.h) — First-person and third-person camera profile resolution and displacement math.
- [`src/base_cap.h`](src/base_cap.h), [`src/pc_latency.h`](src/pc_latency.h), [`src/spaced_2x.h`](src/spaced_2x.h) — Reflex-aware base FPS pacing, mouse-to-display turn latency tracking, and frame-gen camera spacing utilities.

---

## What Got Us Stuck (Honest Root-Cause Analysis)

Although the core Reflex 2 runtime, latency reduction (`58.65 ms → 6.35 ms`), and UI all work without crashing, **real gameplay with Multi-Frame Generation + Reflex 2 on RTX 3080 is not yet playable** due to four concrete technical barriers we uncovered in live testing:

1. **Camera-Only Reprojection Is Not True Optical-Flow Frame Generation:**
   - `nvngx_latewarp.dll` only reprojects the **static 3D camera** using the depth buffer — it does **not** perform optical-flow motion interpolation on animated foreground objects, NPCs, cars, particles, or swinging weapons.
   - Running `nvngx_latewarp.dll` 2–4× per base frame on a separate topmost overlay window (`FrameWarpLayer`) makes the background update at `105–140 FPS` while animations and weapons still update at `63 FPS`, creating noticeable **desynchronization** between foreground and background and losing native VRR/G-Sync pacing.
2. **GPU Render Queue Saturation (`48–60 ms` at `3440×1440`):**
   - When an RTX 3080 runs uncapped at 99% load, Cyberpunk's D3D12 render queue stretches to `48–60 ms` (`3+` frames in flight). Reprojecting frames that old causes visible disocclusion artifacts and makes camera tracking feel sluggish compared to `~18 ms` GPU completion under a base FPS cap.
3. **HUD & Minimap Duplication Without Game-Tagged `BUFFER_HUDLESS`:**
   - Cyberpunk only tags `sl::BUFFER_HUDLESS` when its own in-game **DLSS Frame Generation** setting is active. Whenever `BUFFER_HUDLESS` is absent (`the HUD was left out of the warp for 0`), the minimap, crosshair, and UI are baked onto 3D scene depth and get warped/duplicated during every camera turn. Relying on per-game shader digests or Streamline spoofing is fragile across games and patches.
4. **Fixed-Depth Weapon Masking Slices Long Weapons in Half:**
   - Excluding first-person viewmodels via a fixed depth threshold (`0.75 m`) protects hands/hilts (`< 0.75 m`) while leaving the blade of a katana or barrel of a rifle (`> 0.75 m`) unmasked — visibly cutting long weapons in half during rapid turns.
5. **Minor Remaining UI Coupling:**
   - Enabling Frame Generation currently still leaves Reflex 2 active in some toggle sequences; full strict decoupling of the two toggles remains a small cleanup item.

---

## Hopes & Roadmap for the Future

This project proved that **NVIDIA Reflex 2 (`nvngx_latewarp.dll`) genuinely runs on RTX 30-series hardware** and delivers dramatic mouse-to-photon latency drops (`~58 ms → ~6.3 ms`). Making the full **Reflex 2 + Multi-Frame Gen** vision truly playable on RTX 20/30 cards will likely come from:

1. **Pairing Reflex 2 with True Optical-Flow Frame Generation (FSR 3.1 / OptiScaler / `dlssg-to-fsr3`):**
   - Instead of re-warping a single frame on an external overlay window, using an in-engine optical-flow frame generator (like AMD FSR 3.1 via OptiScaler) to interpolate animations/objects *and* applying `nvngx_latewarp.dll` right before scanout on the real swapchain.
2. **Official NVIDIA Reflex 2 SDK & Driver Expansion:**
   - Waiting for NVIDIA to release the public Reflex 2 Streamline plugin/SDK and official RTX 20/30/40 driver support, giving engines native HUD-free buffers, proper separate viewmodel depth/stencil masks, and official camera hand-off without per-game binary hooks.
3. **Engine-Level Viewmodel & HUD Separation:**
   - Masking the entire first-person weapon render pass (rather than a fixed meter cutoff) and capturing HUD layers cleanly without needing per-game DXIL shader patching.

---

## Building from Source (For Researchers & Contributors)

Requires **Windows 10/11 x64**, **Visual Studio 2022** (or Build Tools with Desktop C++ & Windows 10/11 SDK), and **CMake 3.20+**.

1. Stage headers in `deps/`:
   - `deps/reshade/include/` (ReShade 6.8.0 API headers)
   - `deps/imgui/` (Dear ImGui matching ReShade 6.8.0)
   - `deps/ngx-sdk/include/` (NVIDIA NGX SDK headers)
2. Run:
   ```bat
   build.bat
   ```
3. Output binary: `build\bin\Release\OpenWarp.addon64`.

Place `OpenWarp.addon64`, **ReShade 6.8.0 (Full Add-on Support)** (`dxgi.dll`), and your own user-supplied `nvngx_latewarp.dll` next to `Cyberpunk2077.exe`.

> **Safety Notice:** Strictly for offline, single-player games. Never load memory-hooking add-ons into multiplayer or anti-cheat-protected titles.

---

## Credits & License

- **Author:** **Davi Emerick Colli** — [GitHub](https://github.com/Davi-Emerick) · [LinkedIn](https://www.linkedin.com/in/daviemerickcolli/)
- **Core Streamline, NGX Latewarp, DXC HUD & Overlay Foundation:** [chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade) & [chasmlol/reflex2-warp-lab](https://github.com/chasmlol/reflex2-warp-lab) (MIT License, Copyright (c) 2026 chasmlol)
- **Add-on API & UI:** [crosire/reshade](https://github.com/crosire/reshade) (BSD 3-Clause) and [ocornut/imgui](https://github.com/ocornut/imgui) (MIT License)
- Licensed under the [MIT License](LICENSE). Proprietary NVIDIA binaries (`nvngx_latewarp.dll`) are never included or redistributed in this repository.
