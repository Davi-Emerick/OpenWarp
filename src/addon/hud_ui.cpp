#include "hud_ui.h"

#define IMGUI_DISABLE_INCLUDE_IMCONFIG_H
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include <algorithm>
#include <cstdio>

namespace openwarp {

void DrawOsdOverlay(const AddonSettings& cfg, const Telemetry& stats) {
    if (!cfg.show_osd) return;

    // Everything below draws cleanly INSIDE ReShade's own "OSD" ImGui window!
    // Impossible to spill or glitch outside the HUD bounds.
    ImGui::TextColored(ImVec4(0.92f, 0.75f, 0.36f, 1.0f), "OPENWARP");
    ImGui::SameLine();
    if (cfg.enabled)
        ImGui::TextColored(ImVec4(0.20f, 0.90f, 0.45f, 1.0f), "ON (F10)");
    else
        ImGui::TextColored(ImVec4(0.95f, 0.58f, 0.20f, 1.0f), "OFF (F10)");

    ImGui::Text("%.0f FPS  |  %.1f ms  (Peak %.1f ms)",
                stats.display_fps, stats.display_ms, stats.max_spike_ms);
    ImGui::TextDisabled("Warp: (%+.1f, %+.1f) px  |  Ahead %.2f",
                        stats.last_shift_x, stats.last_shift_y, cfg.draw_ahead);

    if (cfg.zoom_out < 0.995f || cfg.freeze_frame) {
        ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "INSPECTOR: Zoom %.0f%% %s",
                           cfg.zoom_out * 100.0f, cfg.freeze_frame ? "| FROZEN" : "");
    }

    if (cfg.show_frametime_graph) {
        const ImVec2 graph_size(250.0f, 56.0f);
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1(p0.x + graph_size.x, p0.y + graph_size.y);

        // Reserve exact layout space inside the OSD window so nothing can ever overlap!
        ImGui::Dummy(graph_size);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, IM_COL32(10, 14, 22, 235), 4.0f);
        dl->AddRect(p0, p1, IM_COL32(55, 66, 86, 220), 4.0f);

        dl->PushClipRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f), true);

        const float max_ms = 33.33f;  // 30 FPS ceiling
        const float y60 = p0.y + graph_size.y * (1.0f - 16.66f / max_ms);
        const float y120 = p0.y + graph_size.y * (1.0f - 8.33f / max_ms);
        dl->AddLine(ImVec2(p0.x + 1.0f, y60), ImVec2(p1.x - 1.0f, y60), IM_COL32(215, 175, 85, 85), 1.0f);
        dl->AddLine(ImVec2(p0.x + 1.0f, y120), ImVec2(p1.x - 1.0f, y120), IM_COL32(46, 224, 118, 75), 1.0f);
        dl->AddText(ImVec2(p1.x - 36.0f, y60 - 13.0f), IM_COL32(215, 175, 85, 160), "16ms");
        dl->AddText(ImVec2(p1.x - 30.0f, y120 - 13.0f), IM_COL32(46, 224, 118, 150), "8ms");

        ImVec2 prev{};
        for (int i = 0; i < Telemetry::kHistory; ++i) {
            int idx = (stats.cursor + i) % Telemetry::kHistory;
            float ms = std::clamp(stats.frametimes_ms[idx], 1.0f, max_ms);
            float x = p0.x + 2.0f + (static_cast<float>(i) / static_cast<float>(Telemetry::kHistory - 1)) * (graph_size.x - 4.0f);
            float y = std::clamp(p1.y - 2.0f - (ms / max_ms) * (graph_size.y - 6.0f), p0.y + 3.0f, p1.y - 3.0f);
            ImVec2 pt(x, y);

            if (i > 0) {
                ImU32 col = (ms < 12.0f) ? IM_COL32(46, 224, 118, 255)
                          : (ms < 20.0f) ? IM_COL32(235, 190, 75, 255)
                                         : IM_COL32(240, 78, 78, 255);
                ImU32 fill = (col & 0x00FFFFFF) | (38u << 24);
                dl->AddQuadFilled(prev, pt, ImVec2(pt.x, p1.y - 2.0f), ImVec2(prev.x, p1.y - 2.0f), fill);
                dl->AddLine(prev, pt, col, 1.8f);
            }
            prev = pt;
        }

        dl->PopClipRect();
    }
}

bool DrawSettingsPanel(AddonSettings& cfg, const Telemetry& stats, Dx12WarpEngine& engine) {
    bool changed = false;

    ImGui::TextColored(ImVec4(0.92f, 0.75f, 0.36f, 1.0f), "OpenWarp v2.0 (Step 1 — Verified Core)");
    ImGui::TextColored(ImVec4(0.25f, 0.90f, 0.50f, 1.0f), "GPU Pipeline: %s | Warped Frames: %llu",
                       stats.gpu_status.c_str(), static_cast<unsigned long long>(stats.frames_warped));
    ImGui::TextDisabled("Works on RTX 20/30/40/50 & AMD | Credits: chasmlol/reflex2-framewarp-reshade");
    ImGui::Separator();

    changed |= ImGui::Checkbox("Enable Frame Warp (F10)", &cfg.enabled);
    changed |= ImGui::SliderFloat("Draw Ahead (PgUp / PgDn)", &cfg.draw_ahead, 0.0f, 2.0f, "%.2f");
    changed |= ImGui::SliderFloat("FOV (Degrees)", &cfg.fov_degrees, 60.0f, 120.0f, "%.0f deg");
    changed |= ImGui::SliderFloat("Sensitivity X", &cfg.sensitivity_x, 0.10f, 3.0f, "%.2f");
    changed |= ImGui::SliderFloat("Sensitivity Y", &cfg.sensitivity_y, 0.10f, 3.0f, "%.2f");
    changed |= ImGui::SliderFloat("Max Warp (px)", &cfg.max_warp_px, 16.0f, 250.0f, "%.0f px");
    changed |= ImGui::Checkbox("Invert Y", &cfg.invert_y);
    changed |= ImGui::Checkbox("Edge Blur / Inpaint", &cfg.edge_blur);

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "Warp Inspector (Zoom Out & Freeze Test)");
    ImGui::SliderFloat("Zoom Out (Inspect Edges)", &cfg.zoom_out, 0.50f, 1.00f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::Checkbox("Freeze Frame (Pan Mouse to Test Warp)", &cfg.freeze_frame)) {
        if (!cfg.freeze_frame) engine.ClearFrozenState();
    }
    ImGui::Checkbox("Highlight Disoccluded Edges (Magenta)", &cfg.highlight_oob);
    if (ImGui::Button("Reset Inspector")) {
        cfg.zoom_out = 1.0f;
        cfg.freeze_frame = false;
        cfg.highlight_oob = false;
        engine.ClearFrozenState();
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "In-Game HUD (Always-On OSD)");
    changed |= ImGui::Checkbox("Show In-Game HUD (without pressing Home)", &cfg.show_osd);
    changed |= ImGui::Checkbox("Show Frametime (ms) Graph", &cfg.show_frametime_graph);

    return changed;
}

}  // namespace openwarp
