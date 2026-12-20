#pragma once

#include <atomic>
#include <cstdint>
#include <thread>
#include <windows.h>

namespace openwarp {

struct MouseDelta {
    float dx = 0.0f;
    float dy = 0.0f;
    int64_t last_event_qpc = 0;  // QueryPerformanceCounter timestamp of most recent mouse report
};

// Captures mouse deltas & high-res QPC timestamps via WH_MOUSE_LL on a dedicated
// message-pump thread. Unlike RegisterRawInputDevices, games like Cyberpunk 2077
// CANNOT overwrite or steal this hook.
class RawMouseTracker {
public:
    RawMouseTracker() = default;
    ~RawMouseTracker();

    bool Start();
    void Stop();

    MouseDelta ConsumeDelta();

private:
    void ThreadMain();
    static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam);

    std::atomic<bool> running_{false};
    std::thread worker_;
    DWORD thread_id_ = 0;
    HHOOK hook_ = nullptr;

    std::atomic<long> accum_dx_{0};
    std::atomic<long> accum_dy_{0};
    std::atomic<int64_t> last_qpc_{0};

    bool has_last_pt_ = false;
    LONG last_x_ = 0;
    LONG last_y_ = 0;
};

}  // namespace openwarp
