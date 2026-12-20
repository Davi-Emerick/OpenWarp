#include "raw_mouse.h"

#include "../common/logger.h"

namespace openwarp {

namespace {
RawMouseTracker* g_active_tracker = nullptr;
}

RawMouseTracker::~RawMouseTracker() {
    Stop();
}

bool RawMouseTracker::Start() {
    if (running_.exchange(true)) return true;
    g_active_tracker = this;
    worker_ = std::thread(&RawMouseTracker::ThreadMain, this);
    return true;
}

void RawMouseTracker::Stop() {
    if (!running_.exchange(false)) return;
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (g_active_tracker == this) {
        g_active_tracker = nullptr;
    }
    thread_id_ = 0;
    hook_ = nullptr;
}

MouseDelta RawMouseTracker::ConsumeDelta() {
    long dx = accum_dx_.exchange(0, std::memory_order_acq_rel);
    long dy = accum_dy_.exchange(0, std::memory_order_acq_rel);
    int64_t qpc = last_qpc_.load(std::memory_order_relaxed);
    return MouseDelta{static_cast<float>(dx), static_cast<float>(dy), qpc};
}

void RawMouseTracker::ThreadMain() {
    thread_id_ = GetCurrentThreadId();
    has_last_pt_ = false;

    hook_ = SetWindowsHookExW(WH_MOUSE_LL, &RawMouseTracker::LowLevelMouseProc, GetModuleHandleW(nullptr), 0);
    if (!hook_) {
        Logger::Error("RawMouseTracker: SetWindowsHookExW(WH_MOUSE_LL) failed.");
        return;
    }

    Logger::Info("RawMouseTracker started (WH_MOUSE_LL active — Cyberpunk-safe).");

    MSG msg{};
    while (running_.load(std::memory_order_relaxed) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hook_) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
}

LRESULT CALLBACK RawMouseTracker::LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && wParam == WM_MOUSEMOVE && g_active_tracker) {
        const auto* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        // Ignore synthetic SetCursorPos recenter calls from the game (LLMHF_INJECTED)
        if ((info->flags & LLMHF_INJECTED) == 0) {
            if (g_active_tracker->has_last_pt_) {
                LONG dx = info->pt.x - g_active_tracker->last_x_;
                LONG dy = info->pt.y - g_active_tracker->last_y_;
                // Filter out huge recenter jumps (> 300px in a single 1ms report)
                if (dx > -300 && dx < 300 && dy > -300 && dy < 300 && (dx != 0 || dy != 0)) {
                    g_active_tracker->accum_dx_.fetch_add(dx, std::memory_order_relaxed);
                    g_active_tracker->accum_dy_.fetch_add(dy, std::memory_order_relaxed);
                    LARGE_INTEGER now{};
                    QueryPerformanceCounter(&now);
                    g_active_tracker->last_qpc_.store(now.QuadPart, std::memory_order_relaxed);
                }
            }
            g_active_tracker->last_x_ = info->pt.x;
            g_active_tracker->last_y_ = info->pt.y;
            g_active_tracker->has_last_pt_ = true;
        } else {
            // Update anchor on synthetic recenter so next real move has clean delta
            g_active_tracker->last_x_ = info->pt.x;
            g_active_tracker->last_y_ = info->pt.y;
            g_active_tracker->has_last_pt_ = true;
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

}  // namespace openwarp
