#pragma once

#include <atomic>
#include <thread>
#include <windows.h>

namespace openwarp {

struct MouseDelta {
    float dx = 0.0f;
    float dy = 0.0f;
};

// Captures high-frequency Win32 Raw Input mouse deltas on an isolated
// message-only window so we never hook or break a game's own WndProc.
class RawMouseTracker {
public:
    RawMouseTracker() = default;
    ~RawMouseTracker();

    bool Start();
    void Stop();

    // Atomically consumes accumulated mouse delta since the last Present().
    MouseDelta ConsumeDelta();

private:
    void ThreadMain();
    static LRESULT CALLBACK HiddenWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::atomic<bool> running_{false};
    std::thread worker_;
    HWND hwnd_ = nullptr;
    DWORD thread_id_ = 0;

    std::atomic<long> accum_dx_{0};
    std::atomic<long> accum_dy_{0};
};

}  // namespace openwarp
