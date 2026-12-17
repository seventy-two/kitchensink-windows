#include "winkeyhook.h"

#include <atomic>

#include "winkey.h"

namespace ks {

namespace {

// Marks the keys the hook sends itself, so it lets them by.
constexpr ULONG_PTR kOurs = 0x6B730001;  // "ks", 1

HWND target = nullptr;
UINT message = 0;
WinKeyTracker tracker;  // only touched on the hook's thread

INPUT key(WORD vk, bool up, bool extended) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    in.ki.dwExtraInfo = kOurs;
    return in;
}

LRESULT CALLBACK hook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (k->dwExtraInfo != kOurs) {
            bool down = wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN;
            KeyAction a = tracker.Key(k->vkCode, down);
            if (a.maskThenRelease) {
                // Windows sees Win, the mask, then Win's release: Win used
                // with another key, so Start stays shut.
                INPUT in[3] = {key(WORD(vk::Mask), false, false), key(WORD(vk::Mask), true, false),
                               key(WORD(k->vkCode), true, true)};
                SendInput(3, in, sizeof(INPUT));
            }
            if (a.open) PostMessageW(target, message, 0, 0);
            if (a.swallow) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

}  // namespace

void WinKeyHook::Start(HWND t, UINT msg) {
    if (thread_.joinable()) return;
    target = t;
    message = msg;
    std::atomic<DWORD> id{0};
    thread_ = std::thread([&id] {
        tracker = WinKeyTracker();
        MSG m;
        PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);  // so it has a queue before Stop can post
        // The hook runs on this thread, so it must never wait on anything.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HHOOK h = SetWindowsHookExW(WH_KEYBOARD_LL, hook, GetModuleHandleW(nullptr), 0);
        id = GetCurrentThreadId();
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (h) UnhookWindowsHookEx(h);
    });
    while (id == 0) Sleep(1);
    threadId_ = id;
}

void WinKeyHook::Stop() {
    if (!thread_.joinable()) return;
    PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    thread_.join();
    threadId_ = 0;
}

}  // namespace ks
