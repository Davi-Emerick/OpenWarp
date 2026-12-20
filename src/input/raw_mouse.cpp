#include "raw_mouse.h"

#include "../common/logger.h"

#include <vector>

namespace openwarp {

namespace {
constexpr wchar_t kRawWindowClass[] = L"OpenWarpRawInputSink";
}

RawMouseTracker::~RawMouseTracker() {
    Stop();
}

bool RawMouseTracker::Start() {
    if (running_.exchange(true)) return true;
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
    hwnd_ = nullptr;
    thread_id_ = 0;
}

MouseDelta RawMouseTracker::ConsumeDelta() {
    long dx = accum_dx_.exchange(0, std::memory_order_acq_rel);
    long dy = accum_dy_.exchange(0, std::memory_order_acq_rel);
    return MouseDelta{static_cast<float>(dx), static_cast<float>(dy)};
}

void RawMouseTracker::ThreadMain() {
    thread_id_ = GetCurrentThreadId();
    HINSTANCE hinst = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &RawMouseTracker::HiddenWndProc;
    wc.hInstance = hinst;
    wc.lpszClassName = kRawWindowClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        0, kRawWindowClass, L"OpenWarpInput", 0,
        0, 0, 0, 0,
        HWND_MESSAGE, nullptr, hinst, this);

    if (!hwnd_) {
        Logger::Error("RawMouseTracker: failed to create message-only window.");
        return;
    }

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;  // Generic Desktop Controls
    rid.usUsage = 0x02;      // Mouse
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = hwnd_;

    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
        Logger::Error("RawMouseTracker: RegisterRawInputDevices failed.");
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return;
    }

    Logger::Info("RawMouseTracker started (RIDEV_INPUTSINK active).");

    MSG msg{};
    while (running_.load(std::memory_order_relaxed) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

LRESULT CALLBACK RawMouseTracker::HiddenWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }

    auto* self = reinterpret_cast<RawMouseTracker*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_INPUT && self) {
        UINT size = 0;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size,
                            sizeof(RAWINPUTHEADER)) == 0 &&
            size > 0 && size <= 1024) {
            BYTE buffer[1024];
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buffer, &size,
                                sizeof(RAWINPUTHEADER)) == size) {
                auto* raw = reinterpret_cast<RAWINPUT*>(buffer);
                if (raw->header.dwType == RIM_TYPEMOUSE &&
                    (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                    self->accum_dx_.fetch_add(raw->data.mouse.lLastX, std::memory_order_relaxed);
                    self->accum_dy_.fetch_add(raw->data.mouse.lLastY, std::memory_order_relaxed);
                }
            }
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace openwarp
