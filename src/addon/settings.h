#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

namespace openwarp {

struct AddonSettings {
    // Frame Warp core
    bool enabled = true;
    float draw_ahead = 0.70f;        // Prediction multiplier (PageUp / PageDown)
    float fov_degrees = 90.0f;       // Match in-game horizontal FOV
    float sensitivity_x = 1.00f;
    float sensitivity_y = 1.00f;
    float max_warp_px = 120.0f;
    bool invert_y = false;
    bool edge_blur = true;

    // Debug / Warp Inspector (inspired by chasmlol/reflex2-warp-lab)
    float zoom_out = 1.00f;          // 1.00 = normal, 0.50..0.95 = zoom out to inspect edges
    bool freeze_frame = false;       // Freeze scene while continuing to warp with mouse
    bool highlight_oob = false;      // Tint exposed out-of-bounds strip in magenta

    // Always-On In-Game OSD (visible without pressing Home when enabled)
    bool show_osd = true;
    bool show_frametime_graph = true;
};

struct Telemetry {
    static constexpr int kHistory = 120;
    std::array<float, kHistory> frametimes_ms{};
    int cursor = 0;

    float current_ms = 16.6f;
    float display_ms = 16.6f;        // 0.25s smoothed frametime (matches Afterburner)
    float display_fps = 60.0f;
    float max_spike_ms = 16.6f;
    float last_shift_x = 0.0f;
    float last_shift_y = 0.0f;

    uint64_t frames_warped = 0;
    std::string gpu_status = "Waiting for DX12 frame...";

    std::chrono::steady_clock::time_point last_present = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point last_ui_refresh = std::chrono::steady_clock::now();
    bool initialized = false;
};

}  // namespace openwarp
