#pragma once

#include <string>

namespace openwarp {

class Logger {
public:
    static void Init(const std::wstring& directory, bool verbose);
    static void Info(const std::string& msg);
    static void Warn(const std::string& msg);
    static void Error(const std::string& msg);
    static void Shutdown();
};

}  // namespace openwarp
