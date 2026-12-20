# OpenWarp — GPU-Agnostic DX12 Frame Warp (ReShade Add-on)

> Open-source **ReShade 6.8.0 Add-on (`OpenWarp.addon64`)** that brings late-stage **Frame Warp**, a live **Frametime (ms) HUD**, and a **Zoom-Out Warp Edge Inspector** to **RTX 20 / 30 / 40 / 50 and AMD GPUs** in DirectX 12 singleplayer games — with **zero FPS locking** and **no proprietary `nvngx_latewarp.dll` required**.

## Features (v1.0 — ReShade Add-on)
* **In-Band DX12 Compute Execution (`<0.2ms` overhead):** Hooks `reshade_finish_effects` directly inside ReShade's command list—zero `WaitForGpu()` stalls, zero FPS cap, plays nicely with **OptiScaler**, **DLSS Enabler**, and **FSR 3 Frame Generation**.
* **Dear ImGui Menu (`Home` → Add-ons → OpenWarp):**
  * **Frame Warp ON/OFF (`F10`)** + **Draw Ahead (`PageUp` / `PageDown`)**
  * **FOV**, **Sensitivity X/Y**, **Max Warp (px)**, **Invert Y**, and **Edge Blur / Inpaint**
  * **Zoom-Out Warp Inspector (`50%–100%`):** Shrinks the warped viewport inside a gold frame so you can visually inspect disoccluded borders live.
  * **Freeze Frame Mode:** Freezes the current game frame so you can pan your mouse around and inspect reprojection + edge behavior in real time.
  * **Highlight Disoccluded Edges:** Optional magenta tint on out-of-bounds strips.
* **Live Corner Performance HUD:** Real-time **FPS**, **Frametime (ms)**, **Max spike (ms)**, **Warp shift (px)**, and a rolling 120-frame **Frametime (ms) graph**.

---

## Install (Cyberpunk 2077 or Any Offline DX12 Singleplayer Game)
1. Install **ReShade 6.8.0 with Full Add-on Support** for DirectX 12 into the game's binary folder (e.g., `Cyberpunk 2077\bin\x64\`).
2. Copy **`OpenWarp.addon64`** into that same folder (next to `Cyberpunk2077.exe` and ReShade's `dxgi.dll`).
3. Launch the game → press **`Home`** → **Add-ons** → **OpenWarp**.

> **Safety Notice:** Strictly for **offline singleplayer games with no anti-cheat**. Never use ReShade add-ons in online/anti-cheat games.

---

## Credits & Acknowledgements
* **[chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade)** & **[chasmlol/reflex2-warp-lab](https://github.com/chasmlol/reflex2-warp-lab)** (MIT License) — Inspiration for the ReShade add-on architecture, Draw Ahead / Edge Blur controls, and Zoom-Out / Freeze-Frame Warp Inspector workflow.
* **[crosire/reshade](https://github.com/crosire/reshade)** (BSD 3-Clause) — ReShade 6.8.0 Add-on API.
* **[ocornut/imgui](https://github.com/ocornut/imgui)** (MIT License) — Dear ImGui 1.92.5.

---

## Author
**Davi Emerick Colli** — [GitHub](https://github.com/Davi-Emerick) · [LinkedIn](https://www.linkedin.com/in/daviemerickcolli/)
