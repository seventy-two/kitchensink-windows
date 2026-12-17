// The launcher's hold on the Windows key, as rules kept free of Windows
// headers so they can be tested anywhere (winkey_win.cpp hooks the keyboard
// and follows them).
//
// Tapping Win on its own opens the launcher instead of Start; Win with any
// other key (Win+E, Win+D, Win+Shift+S) is left to Windows. Ctrl+Esc, Start's
// other key, opens it too. Start is kept shut the way AutoHotkey and
// PowerToys do it: the Win key's release is held back and sent again behind
// a key no keyboard has, so Windows sees Win used with another key.
#pragma once

namespace ks {

namespace vk {
constexpr unsigned Shift = 0x10, Control = 0x11, Menu = 0x12, Escape = 0x1B;
constexpr unsigned LWin = 0x5B, RWin = 0x5C;
constexpr unsigned LShift = 0xA0, RShift = 0xA1, LControl = 0xA2, RControl = 0xA3, LMenu = 0xA4, RMenu = 0xA5;
// Mask is unassigned (0xE8), so it means nothing to any app.
constexpr unsigned Mask = 0xE8;
}  // namespace vk

// KeyAction is what the hook does with a key.
struct KeyAction {
    bool swallow = false;  // keep the key from Windows
    // Send the mask key, then this Win key's release again: Start stays
    // shut. Comes with swallow, as the real release is held back.
    bool maskThenRelease = false;
    bool open = false;  // toggle the launcher
};

class WinKeyTracker {
public:
    // Key takes one key from the keyboard. Keys the hook sent itself are
    // never given to it.
    KeyAction Key(unsigned code, bool down) {
        KeyAction a;
        bool win = code == vk::LWin || code == vk::RWin;
        if (win) {
            bool& held = code == vk::LWin ? lwin_ : rwin_;
            if (down) {
                // A second Win key while one is held counts as another key.
                if (!held && (lwin_ || rwin_)) other_ = true;
                if (!lwin_ && !rwin_) other_ = false;
                held = true;
                return a;
            }
            if (!held) return a;  // pressed before the hook started
            held = false;
            if (lwin_ || rwin_) return a;  // the other Win key's still down
            if (!other_) {
                a.swallow = a.maskThenRelease = a.open = true;
            }
            other_ = false;
            return a;
        }
        switch (code) {
        case vk::Control:
        case vk::LControl:
        case vk::RControl: ctrl_ = down; break;
        case vk::Shift:
        case vk::LShift:
        case vk::RShift: shift_ = down; break;
        case vk::Menu:
        case vk::LMenu:
        case vk::RMenu: alt_ = down; break;
        }
        if (down && (lwin_ || rwin_)) other_ = true;
        // Ctrl+Esc, but not Ctrl+Shift+Esc (Task Manager) or with Win/Alt.
        if (code == vk::Escape) {
            if (down && ctrl_ && !shift_ && !alt_ && !lwin_ && !rwin_) {
                if (!escHeld_) a.open = true;  // not again for each repeat
                escHeld_ = true;
                a.swallow = true;
            } else if (!down && escHeld_) {
                escHeld_ = false;
                a.swallow = true;
            }
        }
        return a;
    }

private:
    bool lwin_ = false, rwin_ = false;
    bool other_ = false;  // another key went down while Win was held
    bool ctrl_ = false, shift_ = false, alt_ = false;
    bool escHeld_ = false;  // Ctrl+Esc's Esc, held back
};

}  // namespace ks
