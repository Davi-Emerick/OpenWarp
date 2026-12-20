# OpenWarp v2.0 — Architecture & Fix Plan

## 1. Root Causes of Every Bug We Hit in v1.0–v1.3

| Problem | Root Cause | Exact Fix in v2.0 |
|---|---|---|
| **HUD / Graph drawing outside the box** | We drew onto `ImGui::GetBackgroundDrawList()` and opened a second `ImGui::Begin()` inside ReShade's `"OSD"` callback, which *already* owns an ImGui window. | Draw the FPS/Frametime text + custom Frametime graph **inside ReShade's `"OSD"` window** using `ImGui::Dummy(...)` + `ImGui::GetWindowDrawList()` clipped to the item rect. Zero overflow, ever. |
| **Zoom-Out & Frame Warp not visibly working** | Our compute shader ran on `addon_event::present` *without* verifying whether the backbuffer was actually modified before scanout or whether ReShade's own overlay overwrote/skipped it. | Hook **`reshade_present`** (fires every frame *before* ReShade draws its ImGui overlay, even with 0 `.fx` shaders) and log exact DX12 HRESULTs to `ReShade.log` so every pass is 100% verified. |
| **Instant Freeze on Launch when FG = ON** | Calling `dxgi_sc->Present(0, 0)` recursively *inside* ReShade's `OnPresent` callback deadlocks Cyberpunk's DXGI swapchain (and conflicts with MSI Afterburner/RTSS). | **Never** call `Present()` recursively on the game's swapchain. Use a **separate click-through DX12 overlay window/swapchain on its own thread** (the exact method used by `chasmlol`'s *Extra frames* and *Lossless Scaling*). |
| **Frametime `ms` looked off** | Displaying raw single-frame `dt_ms` flickers wildly; empty startup ring slots caused fake 0ms drops. | Pre-fill the 140-frame ring buffer, show **0.25s-smoothed Frametime (ms)** + **1% Low (ms)** + **Base vs. Output FPS**, and auto-clamp the graph cleanly (`0–33.3 ms`). |

---

## 2. Huge Discovery from `chasmlol/reflex2-warp-lab`
* **NVIDIA's real `nvngx_latewarp.dll` (Reflex 2 Frame Warp) actually supports RTX 20 and RTX 30 series GPUs** (including your **RTX 3080**)!
* The only reason `chasmlol/reflex2-framewarp-reshade` didn't work out-of-the-box on RTX 3080 is that it relies on Cyberpunk's built-in **DLSS Frame Generation** switch (RTX 40/50 only) to grab a HUD-free frame.
* That gives **OpenWarp v2.0** a massive, unique selling point:
  1. **Built-in Open-Source HLSL Frame Warp** (works on **any GPU**: RTX 20/30/40/50 & AMD, zero proprietary files needed, any DX12 singleplayer game).
  2. **Clean Separate-Swapchain Multi Frame Gen (`2x / 3x / 4x`)** (Borderless Windowed click-through DX12 overlay thread — zero DXGI deadlock, works on RTX 20/30/40/50 & AMD!).
  3. *(Optional Phase 3)* Support loading **`nvngx_latewarp.dll`** directly on RTX 20/30/40/50 when present, for true depth-aware Reflex 2 reprojection!

---

## 3. Clean Step-by-Step Build Plan (Test & Verify Each Step Before Moving On!)

### Step 1 — Rock-Solid Core + Verified HUD & Zoom-Out Inspector (No FG yet)
* Clean `OpenWarp.addon64` with **only**:
  * **Always-On ReShade `"OSD"`** (toggleable ON/OFF cleanly, sleek clipped Frametime ms graph inside the OSD window, zero overflow).
  * **Verified DX12 Frame Warp Compute Shader** with **Zoom Out (`50%–100%`)**, **Freeze Frame**, **Highlight Disoccluded Edges**, **Edge Blur**, **Draw Ahead**, and **FOV**.
  * **Strict verification test in Cyberpunk 2077:** Confirm `Zoom Out 75% + Freeze Frame` visibly shrinks and warps Night City with zero glitches, zero freezes, and crisp Frametime ms graph.

### Step 2 — Separate Click-Through Overlay SwapChain for Real Multi Frame Gen (`2x / 3x / 4x`)
* Build `src/overlay/mfg_presenter.h/.cpp` (inspired by `chasmlol`'s *Extra frames* & Lossless Scaling):
  * Game renders normally in **Borderless Windowed** at full native speed.
  * `OpenWarp.addon64` copies each finished frame to a shared DX12 texture (`prev_tex` / `curr_tex`) with zero stall.
  * Dedicated presentation thread runs its **own** click-through DX12 swapchain at `2x / 3x / 4x` (up to monitor Hz), executing **GPU Optical Flow interpolation + Late-Stage Frame Warp** on every generated frame!
  * Automatically detects and warns if RTSS / MSI Afterburner is hooked to prevent crashes.

### Step 3 — Depth Buffer & Polish (Portfolio / GitHub Release)
* Hook ReShade's generic depth buffer for 3D parallax-aware reprojection (and optional `nvngx_latewarp.dll` backend on RTX 20/30+).
* Record a clean A/B demo video in Cyberpunk 2077 on your RTX 3080 (showing Zoom-Out Warp Inspector + 2x/3x/4x MFG + Frametime graph) and publish **`OpenWarp`** to GitHub + add it to your resumes & LinkedIn!
