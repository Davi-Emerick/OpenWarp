#pragma once

#include <string>

namespace openwarp {

struct WarpConfig {
    bool enabled = true;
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
