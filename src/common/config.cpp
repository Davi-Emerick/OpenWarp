#include "config.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace openwarp {

namespace {

std::string Trim(std::string s) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

bool ParseBool(const std::string& v, bool fallback) {
    std::string lower = v;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return false;
    return fallback;
}

float ParseFloat(const std::string& v, float fallback) {
    try {
        return std::stof(v);
    } catch (...) {
        return fallback;
    }
}

int ParseInt(const std::string& v, int fallback) {
    try {
        return std::stoi(v);
    } catch (...) {
        return fallback;
    }
}

}  // namespace

WarpConfig LoadConfig(const std::wstring& directory) {
    WarpConfig cfg;
    std::wstring path = directory + L"\\openwarp.ini";
    std::ifstream file(path);
    if (!file.is_open()) {
        return cfg;
    }

    std::string line;
    while (std::getline(file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
            continue;
        }
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));

        if (key == "mfg_multiplier") cfg.mfg_multiplier = std::clamp(ParseInt(val, cfg.mfg_multiplier), 1, 4);
        else if (key == "enabled") cfg.enabled = ParseBool(val, cfg.enabled);
        else if (key == "status_indicator") cfg.status_indicator = ParseBool(val, cfg.status_indicator);
        else if (key == "verbose_logging") cfg.verbose_logging = ParseBool(val, cfg.verbose_logging);
        else if (key == "fov_degrees") cfg.fov_degrees = ParseFloat(val, cfg.fov_degrees);
        else if (key == "sensitivity_x") cfg.sensitivity_x = ParseFloat(val, cfg.sensitivity_x);
        else if (key == "sensitivity_y") cfg.sensitivity_y = ParseFloat(val, cfg.sensitivity_y);
        else if (key == "max_warp_pixels") cfg.max_warp_pixels = ParseFloat(val, cfg.max_warp_pixels);
        else if (key == "invert_y") cfg.invert_y = ParseBool(val, cfg.invert_y);
    }
    return cfg;
}

}  // namespace openwarp
