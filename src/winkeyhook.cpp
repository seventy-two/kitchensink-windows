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
            // The keys as the keyboard has them, before this one: the
            // tracker trusts these over what it saw, as a key's release can
            // go missing (the secure desktop, an elevated window in front).
            auto held = [](int v) { return (GetAsyncKeyState(v) & 0x8000) != 0; };
            KeyState now;
            now.lwin = held(VK_LWIN);
            now.rwin = held(VK_RWIN);
            now.ctrl = held(VK_CONTROL);
            now.shift = held(VK_SHIFT);
            now.alt = held(VK_MENU);
            KeyAction a = tracker.Key(k->vkCode, down, now);
            // If kitchensink's window is stuck, Start opens as usual rather
            // than the key going nowhere.
            if (a.open && IsHungAppWindow(target)) return CallNextHookEx(nullptr, code, wParam, lParam);
            if (a.maskThenRelease) {
                // Windows sees Win, the mask, then Win's release: Win used
                // with another key, so Start stays shut. If they couldn't be
                // sent, the release goes through as it was.
                INPUT in[3] = {key(WORD(vk::Mask), false, false), key(WORD(vk::Mask), true, false),
                               key(WORD(k->vkCode), true, true)};
                if (SendInput(3, in, sizeof(INPUT)) != 3) return CallNextHookEx(nullptr, code, wParam, lParam);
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
