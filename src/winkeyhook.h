// The keyboard hook that gives the launcher the Windows key (the rules are
// winkey.h's). Windows only.
#pragma once

#include <windows.h>

#include <thread>

namespace ks {

class WinKeyHook {
public:
    ~WinKeyHook() { Stop(); }
    // Start hooks the keyboard on a thread of its own (a hook on the UI
    // thread would be dropped by Windows whenever a frame ran long), posting
    // msg to target each time the launcher should open or close.
    void Start(HWND target, UINT msg);
    void Stop();
    bool Running() const { return thread_.joinable(); }

private:
    std::thread thread_;
    DWORD threadId_ = 0;
};

}  // namespace ks
