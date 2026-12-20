#pragma once

#include <string>

namespace openwarp {

struct WarpConfig {
    int mfg_multiplier = 3;  // 1 = OFF, 2 = 2x, 3 = 3x, 4 = 4x
    bool enabled = true;     // Late-stage Frame Warp ON/OFF
    bool status_indicator = true;
    bool verbose_logging = true;

    float fov_degrees = 90.0f;
    float sensitivity_x = 0.85f;
    float sensitivity_y = 0.85f;
    float max_warp_pixels = 64.0f;
    bool invert_y = false;
};

WarpConfig LoadConfig(const std::wstring& directory);

}  // namespace openwarp
