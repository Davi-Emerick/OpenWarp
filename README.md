# OpenWarp — Open-Source DX12 Frame Warp for Any GPU

> GPU-agnostic late-stage **Frame Warp / Low-Latency Rotational Reprojection** for DirectX 12 singleplayer games — inspired by NVIDIA Reflex 2, designed to run on **RTX 20 / 30 / 40 / 50 and AMD GPUs**.

## What Problem Does OpenWarp Solve?
In demanding singleplayer games (like *Cyberpunk 2077* with heavy RT/Path Tracing or Frame Generation), the GPU takes 25–65ms to finish rendering a frame. By the time that frame reaches your monitor, your mouse has already moved—creating sluggish "floaty" aim.

**OpenWarp** intercepts the DirectX 12 backbuffer **immediately before `IDXGISwapChain::Present()`**, reads the **fresh raw mouse delta** accumulated while the GPU was rendering, and executes a custom **HLSL Compute Shader** to reproject the frame to your *current* camera orientation before scanout.

```
Game renders frame (35-65ms in flight)
        │
        ▼  (Meanwhile: RawMouseTracker captures fresh sub-frame WM_INPUT deltas)
IDXGISwapChain::Present()  ──▶  OpenWarp dxgi.dll Proxy
                                   ├── Copy backbuffer → SRV
                                   ├── Dispatch HLSL Frame Warp Compute Shader (perspective ray rotation + edge inpaint)
                                   └── Copy warped UAV → backbuffer → Real Present()
```

---

## Features (v0.1 — Milestone 1–3)
* **Drop-in `dxgi.dll` DX12 Proxy:** Clean COM wrapper (`IDXGIFactory7` + `IDXGISwapChain4`) forwarding to `System32\dxgi.dll`.
* **Sub-Millisecond Raw Input Capture:** Dedicated `RIDEV_INPUTSINK` message-only thread (never hooks or breaks a game's `WndProc`).
* **Perspective-Accurate HLSL Compute Shader (`cs_5_1`):** Rotates view rays using configured FOV + edge-inpainting falloff on disoccluded borders.
* **Live In-Game Hotkeys:**
  * `F9` — Toggle Frame Warp ON / OFF live (instant A/B comparison)
  * `F10` — Toggle subtle top-left status indicator (Green = Active, Gold = Paused)
  * `PageUp` / `PageDown` — Tune warp sensitivity live
* **Built-in 0.5s-Boot DX12 3D Sandbox (`OpenWarpSandbox.exe`):** Includes a toggleable artificial GPU lag simulator (`F8`: `0ms / 35ms / 65ms`) so you can feel Frame Warp immediately.

---

## Building from Source (Windows + MSVC + CMake)

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Outputs in `build\bin\Release\`:
* `dxgi.dll` + `openwarp.ini` (drop into any **offline singleplayer** DX12 game folder, e.g. `Cyberpunk 2077\bin\x64\`)
* `OpenWarpSandbox.exe` (automatically loads the local `dxgi.dll` right next to it!)

> **Safety Notice:** Strictly for **offline singleplayer games with no anti-cheat**. Never place DLL proxies in online/anti-cheat games.

---

## Roadmap
- [x] DX12 `dxgi.dll` COM proxy (`IDXGIFactory7` / `IDXGISwapChain4`)
- [x] Isolated Win32 Raw Input mouse delta tracker
- [x] Perspective-aware HLSL Frame Warp compute shader + edge-inpaint falloff
- [x] DX12 3D test sandbox with simulated render lag
- [ ] Depth-buffer capture & 3D parallax-aware reprojection
- [ ] Disocclusion hole-filling pass & ImGui live telemetry overlay (latency ms graph)

---

## Author
**Davi Emerick Colli** — [GitHub](https://github.com/Davi-Emerick) · [LinkedIn](https://www.linkedin.com/in/daviemerickcolli/)
