# Third-Party Notices & Credits

OpenWarp builds upon and integrates open-source work from the following projects:

1. **chasmlol/reflex2-framewarp-reshade** & **chasmlol/reflex2-warp-lab** (MIT License, Copyright (c) 2026 chasmlol)
   - Streamline (`sl.interposer.dll`) camera/depth interception, raw mouse input synchronization, NGX Feature 15 (`nvngx_latewarp.dll`) D3D12 evaluation wrapper, DXC HUD coverage rebuild, PC turn-latency estimator, base FPS pacer, and asynchronous D3D12 overlay swapchain foundation.
   - Repository: https://github.com/chasmlol/reflex2-framewarp-reshade

2. **ReShade 6.8.0 Add-on SDK** (BSD 3-Clause License, Copyright (c) 2014 Patrick Mours)
   - Repository: https://github.com/crosire/reshade

3. **Dear ImGui 1.92.5** (MIT License, Copyright (c) 2014-2026 Omar Cornut)
   - Repository: https://github.com/ocornut/imgui

4. **NVIDIA NGX SDK Headers & Import Library** (via NVIDIA-RTX/Streamline)
   - Fetched locally for compilation under NVIDIA's NGX SDK license. Proprietary runtime binaries (`nvngx_latewarp.dll`) are never committed or redistributed.
