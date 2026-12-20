#include "logger.h"

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace openwarp {

namespace {
std::mutex g_log_mutex;
std::ofstream g_log_file;
bool g_verbose = true;

void WriteLine(const char* level, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!g_log_file.is_open()) return;

    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_local{};
    localtime_s(&tm_local, &tt);

    g_log_file << "[" << std::put_time(&tm_local, "%H:%M:%S") << "] [" << level << "] " << msg << "\n";
    g_log_file.flush();
}
}  // namespace

void Logger::Init(const std::wstring& directory, bool verbose) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_verbose = verbose;
    if (g_log_file.is_open()) return;
    g_log_file.open(directory + L"\\OpenWarp.log", std::ios::out | std::ios::trunc);
    if (g_log_file.is_open()) {
        g_log_file << "=== OpenWarp DX12 Frame Warp Log ===\n";
        g_log_file.flush();
    }
}

void Logger::Info(const std::string& msg) {
    if (g_verbose) WriteLine("INFO", msg);
}

void Logger::Warn(const std::string& msg) {
    WriteLine("WARN", msg);
}

void Logger::Error(const std::string& msg) {
    WriteLine("ERR ", msg);
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file.is_open()) {
        g_log_file << "=== OpenWarp Shutdown ===\n";
        g_log_file.close();
    }
}

}  // namespace openwarp
