// OpenWarp v2.0 (Step 1) — Clean Modular ReShade 6.8.0 Add-on
// Credits: Inspired by chasmlol/reflex2-framewarp-reshade (MIT) & reflex2-warp-lab.

#define IMGUI_DISABLE_INCLUDE_IMCONFIG_H
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <chrono>

#include "../input/raw_mouse.h"
#include "dx12_warp.h"
#include "hud_ui.h"
#include "settings.h"

namespace {

openwarp::AddonSettings g_cfg;
openwarp::Telemetry g_stats;
openwarp::RawMouseTracker g_mouse;
openwarp::Dx12WarpEngine g_warp;

void LoadConfig(reshade::api::effect_runtime* rt) {
    reshade::get_config_value(rt, "OpenWarp", "Enabled", g_cfg.enabled);
    reshade::get_config_value(rt, "OpenWarp", "DrawAhead", g_cfg.draw_ahead);
    reshade::get_config_value(rt, "OpenWarp", "FovDegrees", g_cfg.fov_degrees);
    reshade::get_config_value(rt, "OpenWarp", "SensitivityX", g_cfg.sensitivity_x);
    reshade::get_config_value(rt, "OpenWarp", "SensitivityY", g_cfg.sensitivity_y);
    reshade::get_config_value(rt, "OpenWarp", "MaxWarpPx", g_cfg.max_warp_px);
    reshade::get_config_value(rt, "OpenWarp", "InvertY", g_cfg.invert_y);
    reshade::get_config_value(rt, "OpenWarp", "EdgeBlur", g_cfg.edge_blur);
    reshade::get_config_value(rt, "OpenWarp", "ShowOsd", g_cfg.show_osd);
    reshade::get_config_value(rt, "OpenWarp", "ShowFrametimeGraph", g_cfg.show_frametime_graph);
}

void SaveConfig(reshade::api::effect_runtime* rt) {
    reshade::set_config_value(rt, "OpenWarp", "Enabled", g_cfg.enabled);
    reshade::set_config_value(rt, "OpenWarp", "DrawAhead", g_cfg.draw_ahead);
    reshade::set_config_value(rt, "OpenWarp", "FovDegrees", g_cfg.fov_degrees);
    reshade::set_config_value(rt, "OpenWarp", "SensitivityX", g_cfg.sensitivity_x);
    reshade::set_config_value(rt, "OpenWarp", "SensitivityY", g_cfg.sensitivity_y);
    reshade::set_config_value(rt, "OpenWarp", "MaxWarpPx", g_cfg.max_warp_px);
    reshade::set_config_value(rt, "OpenWarp", "InvertY", g_cfg.invert_y);
    reshade::set_config_value(rt, "OpenWarp", "EdgeBlur", g_cfg.edge_blur);
    reshade::set_config_value(rt, "OpenWarp", "ShowOsd", g_cfg.show_osd);
    reshade::set_config_value(rt, "OpenWarp", "ShowFrametimeGraph", g_cfg.show_frametime_graph);
}

void PollHotkeys() {
    static bool prev_f10 = false, prev_pgup = false, prev_pgdn = false;
    bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    bool pgup = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
    bool pgdn = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;

    if (f10 && !prev_f10) {
        g_cfg.enabled = !g_cfg.enabled;
        SaveConfig(nullptr);
    }
    if (pgup && !prev_pgup) {
        g_cfg.draw_ahead = std::min(2.0f, g_cfg.draw_ahead + 0.10f);
        SaveConfig(nullptr);
    }
    if (pgdn && !prev_pgdn) {
        g_cfg.draw_ahead = std::max(0.0f, g_cfg.draw_ahead - 0.10f);
        SaveConfig(nullptr);
    }
    prev_f10 = f10;
    prev_pgup = pgup;
    prev_pgdn = pgdn;
}

void UpdateTelemetry() {
    auto now = std::chrono::steady_clock::now();
    if (!g_stats.initialized) {
        g_stats.last_present = now;
        g_stats.last_ui_refresh = now;
        g_stats.frametimes_ms.fill(16.6f);
        g_stats.initialized = true;
        return;
    }

    float dt_ms = std::clamp(std::chrono::duration<float, std::milli>(now - g_stats.last_present).count(), 1.0f, 150.0f);
    g_stats.last_present = now;
    g_stats.current_ms = dt_ms;
    g_stats.frametimes_ms[g_stats.cursor] = dt_ms;
    g_stats.cursor = (g_stats.cursor + 1) % openwarp::Telemetry::kHistory;

    float since_ui = std::chrono::duration<float, std::milli>(now - g_stats.last_ui_refresh).count();
    if (since_ui >= 250.0f) {
        g_stats.last_ui_refresh = now;
        float sum = 0.0f, worst = 0.0f;
        for (float v : g_stats.frametimes_ms) {
            sum += v;
            if (v > worst) worst = v;
        }
        float avg_ms = sum / static_cast<float>(openwarp::Telemetry::kHistory);
        g_stats.display_ms = avg_ms;
        g_stats.display_fps = (avg_ms > 0.01f) ? (1000.0f / avg_ms) : 0.0f;
        g_stats.max_spike_ms = worst;
    }
}

void OnInitRuntime(reshade::api::effect_runtime* rt) { LoadConfig(rt); }
void OnDestroyDevice(reshade::api::device*) { g_warp.Reset(); }

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
    PollHotkeys();
    UpdateTelemetry();

    if (!queue || !swapchain) return;
    auto* device = swapchain->get_device();
    if (!device || device->get_api() != reshade::api::device_api::d3d12) return;

    openwarp::MouseDelta delta = g_mouse.ConsumeDelta();
    bool need_pass = g_cfg.enabled || g_cfg.zoom_out < 0.995f || g_cfg.freeze_frame;
    if (!need_pass) {
        g_warp.ClearFrozenState();
        g_stats.last_shift_x = 0.0f;
        g_stats.last_shift_y = 0.0f;
        return;
    }

    auto* d3d_dev = reinterpret_cast<ID3D12Device*>(device->get_native());
    auto* d3d_q = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    auto* bb = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle);

    bool first_run = (g_stats.frames_warped == 0);
    if (g_warp.ExecuteOnBackbuffer(d3d_dev, d3d_q, bb, delta.dx, delta.dy, g_cfg, g_stats) && first_run) {
        reshade::log::message(reshade::log::level::info, ("OpenWarp v2.0 -> " + g_stats.gpu_status).c_str());
    }
}

void OnDrawOsd(reshade::api::effect_runtime*) {
    openwarp::DrawOsdOverlay(g_cfg, g_stats);
}

void OnDrawSettings(reshade::api::effect_runtime* rt) {
    if (openwarp::DrawSettingsPanel(g_cfg, g_stats, g_warp)) {
        SaveConfig(rt);
    }
}

}  // namespace

extern "C" __declspec(dllexport) const char* NAME = "OpenWarp";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "GPU-agnostic DX12 Frame Warp with Always-On Frametime OSD & Zoom-Out Warp Inspector (RTX 20/30/40/50 & AMD).";

BOOL APIENTRY DllMain(HMODULE hModule, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(hModule))
            return FALSE;
        g_mouse.Start();
        reshade::register_event<reshade::addon_event::init_effect_runtime>(OnInitRuntime);
        reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
        reshade::register_event<reshade::addon_event::present>(OnPresent);
        reshade::register_overlay("OSD", OnDrawOsd);
        reshade::register_overlay(nullptr, OnDrawSettings);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        g_mouse.Stop();
        g_warp.Reset();
        reshade::unregister_addon(hModule);
    }
    return TRUE;
}
