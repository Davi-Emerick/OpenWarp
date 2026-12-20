#pragma once

#include "dx12_warp.h"
#include "settings.h"

namespace reshade::api {
struct effect_runtime;
}

namespace openwarp {

// Renders strictly INSIDE ReShade's always-on "OSD" window (visible in-game
// without pressing Home when cfg.show_osd is true; hidden when false).
void DrawOsdOverlay(const AddonSettings& cfg, const Telemetry& stats);

// Renders interactive settings INSIDE ReShade's Home -> Add-ons -> OpenWarp tab.
// Returns true if any persistent setting changed.
bool DrawSettingsPanel(AddonSettings& cfg, const Telemetry& stats, Dx12WarpEngine& engine);

}  // namespace openwarp
