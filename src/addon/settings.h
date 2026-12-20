#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

namespace openwarp {

struct AddonSettings {
    // Frame Warp core
    bool enabled = true;
    bool use_nvidia_latewarp = true; // Use real NVIDIA nvngx_latewarp.dll when available
    float draw_ahead = 0.70f;        // Prediction multiplier (PageUp / PageDown)
    float fov_degrees = 90.0f;       // Match in-game horizontal FOV
    float sensitivity_x = 1.00f;
    float sensitivity_y = 1.00f;
    float max_warp_px = 160.0f;
    bool invert_y = false;
    bool edge_blur = true;

    // Debug / Warp Inspector (inspired by chasmlol/reflex2-warp-lab)
    float zoom_out_pct = 100.0f;     // 100% = normal, 50%..95% = zoom out to inspect edges
    bool freeze_frame = false;       // Freeze scene while continuing to warp with mouse
    bool highlight_oob = false;      // Tint exposed out-of-bounds strip in magenta (HLSL mode)
    bool test_shift_80px = false;    // Force +80px warp shift for instant visual proof

    // Always-On In-Game OSD (top-left, draggable when Home is open)
    bool show_osd = true;
    bool show_frametime_graph = true;
};

struct Telemetry {
    static constexpr int kHistory = 120;
    std::array<float, kHistory> frametimes_ms{};
    int cursor = 0;

    float current_ms = 16.6f;
    float display_ms = 16.6f;        // 0.25s smoothed frametime
    float display_fps = 60.0f;
    float max_spike_ms = 16.6f;
    float turn_latency_ms = 0.0f;    // Estimated mouse-to-display turn latency
    float last_shift_x = 0.0f;
    float last_shift_y = 0.0f;

    uint64_t frames_warped = 0;
    bool using_latewarp = false;
    bool depth_captured = false;
    std::string gpu_status = "Waiting for DX12 frame...";
    std::string engine_name = "Initializing...";

    std::chrono::steady_clock::time_point last_present = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point last_ui_refresh = std::chrono::steady_clock::now();
    bool initialized = false;
};

}  // namespace openwarp
