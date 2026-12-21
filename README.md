# OpenWarp

**C++20 / DirectX 12 ReShade Add-on** exploring **NVIDIA Reflex 2 Frame Warp** and **Async Frame Pacing** on RTX 20/30 GPUs.  
*Status: Experimental R&D Prototype · Tested on RTX 3080 (`3440×1440`) in Cyberpunk 2077.*

---

## Overview

NVIDIA tied **Reflex 2 (Frame Warp)** to newer RTX generations, even though `nvngx_latewarp.dll` compiles kernels compatible with Turing (`sm_75`) and Ampere (`sm_86`). **OpenWarp** (`OpenWarp.addon64`) investigates running late-stage 3D depth reprojection directly on RTX 20/30 hardware inside DirectX 12 games, paired with an in-game frametime HUD and 3D warp inspector.

## Verified Results on RTX 3080

- **Hardware Late-Warp Execution:** Initialized NGX Feature 15 on Ampere via wrapped D3D12 command lists, running compute warps in **`0.2 ms` GPU time**.
- **89% Turn-Latency Reduction (Capped Load):** Cut measured mouse-to-display turn latency from **`58.65 ms` → `6.35 ms`** at a `60 FPS` base cap.
- **1000 Hz Sub-Frame Mouse Pipeline:** Dedicated `WM_INPUT` thread + IAT hooks capturing raw mouse deltas ahead of the game loop (`0.0000°` steady-pan prediction error).
- **Exact 3D Camera & Depth Alignment:** Streamline (`sl.interposer.dll`) hooks achieving `0.00 px` matrix reprojection agreement with 3D translation enabled, plus runtime DXIL HUD shader patching via `dxcompiler.dll`.
- **In-Game Inspector & Telemetry HUD:** ImGui control panel (`Zoom Out`, `Freeze 3D Frame`, `Disocclusion Mask`) and movable `Segoe UI` frametime (`ms`) graph.

## Architecture

```text
1000 Hz Raw Mouse (WM_INPUT) ──► Sub-Frame Delta Ring Buffer
                                           │
DirectX 12 Game + Streamline               ▼
  ├── sl.interposer hooks ─────► View/Proj Matrices + Scene Depth Copy
  ├── Runtime DXC patcher ─────► Rebuilds HUD Compute Shaders (Fractional Alpha)
  └── ReShade 6.8 Present ─────► GPU Fence Gate ──► nvngx_latewarp.dll (0.2 ms)
                                                      ├── Direct Backbuffer Warp
                                                      └── High-Priority Async Overlay + HUD
```

| File | Responsibility |
|---|---|
| [`src/openwarp.cpp`](src/openwarp.cpp) | ReShade 6.8 lifecycle, Streamline/IAT hooks, DX12 depth capture, fence-gated warp, async overlay |
| [`src/openwarp_ui.h`](src/openwarp_ui.h) | Rolling frametime stats (`avg`, `1% low`), turn-latency estimator, pixel-sharp OSD graph |
| [`src/latewarp.h`](src/latewarp.h) / [`.cpp`](src/latewarp.cpp) | Dynamic loader and D3D12 NGX Feature 15 (`nvngx_latewarp.dll`) evaluation wrapper |
| [`src/hud_rebuild.h`](src/hud_rebuild.h) | Runtime DXIL disassembly, alpha patching, and re-signing via Windows SDK `dxcompiler.dll` |
| [`src/camera_profiles.h`](src/camera_profiles.h) | First/third-person camera matrix resolution and displacement math |

## Current Limitations (Why R&D Is Paused)

While the Reflex 2 compute kernel and telemetry HUD run stably on RTX 3080, **combining camera-only warp with multi-frame pacing is not yet gameplay-ready** due to four architectural constraints identified during testing:

| Limitation | Root Cause Observed in Live Testing |
|---|---|
| **Foreground / Animation Desync** | `nvngx_latewarp.dll` only reprojects the static 3D camera from depth—unlike optical-flow FG (DLSS-G / FSR 3), it cannot interpolate animated NPCs, vehicles, or weapons. |
| **Uncapped GPU Queue Lag** | At 99% GPU load (`3440×1440`), D3D12 queues `48–60 ms` of work (`3+` frames in flight), causing disocclusion artifacts when warping stale frames. |
| **HUD Duplication Without `BUFFER_HUDLESS`** | Without native engine HUD-less buffers, UI/minimaps bake into scene depth and ghost during fast camera turns. |
| **Viewmodel Depth Clipping** | Fixed-distance weapon masking (`0.75 m`) protects hands/hilts but slices longer meshes (rifles/katanas) across the depth threshold. |

**Next Step for Future Work:** Pair late-stage camera warp right before scanout with true in-engine optical-flow frame generation (such as FSR 3.1 / OptiScaler) once official Reflex 2 Streamline SDK hooks expand to older RTX architectures.

## Build from Source

Requires **Windows 10/11 x64**, **Visual Studio 2022 (Desktop C++ & Windows SDK)**, and **CMake 3.20+**.

1. Place SDK headers in `deps/reshade/include/`, `deps/imgui/`, and `deps/ngx-sdk/include/`.
2. Run `build.bat` → outputs `build\bin\Release\OpenWarp.addon64`.

> **Single-Player Only:** Never load graphics or input-hooking add-ons into multiplayer or anti-cheat-protected games.

## Credits & License

- **Author:** [Davi Emerick Colli](https://github.com/Davi-Emerick) ([LinkedIn](https://www.linkedin.com/in/daviemerickcolli/))
- **Research Foundation:** Builds upon [chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade) & [chasmlol/reflex2-warp-lab](https://github.com/chasmlol/reflex2-warp-lab) (MIT), [ReShade SDK](https://github.com/crosire/reshade) (BSD-3), and [Dear ImGui](https://github.com/ocornut/imgui) (MIT).
- **License:** [MIT](LICENSE). No proprietary NVIDIA binaries (`nvngx_latewarp.dll`) are included in this repository.
