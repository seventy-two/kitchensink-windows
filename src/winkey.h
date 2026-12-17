// The launcher's hold on the Windows key, as rules kept free of Windows
// headers so they can be tested anywhere (winkeyhook.cpp hooks the
// keyboard and follows them).
//
// Tapping Win on its own opens the launcher instead of Start; Win with any
// other key (Win+E, Win+D, Win+Shift+S) is left to Windows. Ctrl+Esc, Start's
// other key, opens it too. Start is kept shut the way AutoHotkey and
// PowerToys do it: the Win key's release is held back and sent again behind
// a key no keyboard has, so Windows sees Win used with another key.
#pragma once

namespace ks {

namespace vk {
constexpr unsigned Escape = 0x1B, L = 0x4C;
constexpr unsigned LWin = 0x5B, RWin = 0x5C;
// Mask is unassigned (0xE8), so it means nothing to any app.
constexpr unsigned Mask = 0xE8;
}  // namespace vk

// KeyState is the keyboard as it physically is, just before a key (the
// hook reads it): key-ups can go missing (Win+L, Ctrl+Alt+Del and UAC send
// them to the secure desktop), so held keys are checked against it.
struct KeyState {
    bool lwin = false, rwin = false;
    bool ctrl = false, shift = false, alt = false;
};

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
    // Key takes one key from the keyboard, with the keyboard's state just
    // before it. Keys the hook sent itself are never given to it.
    KeyAction Key(unsigned code, bool down, const KeyState& now) {
        KeyAction a;
        // A Win key the tracker thinks held that isn't: its release went
        // elsewhere (a lock screen, say). Start again.
        if (lwin_ && !now.lwin && !(code == vk::LWin && !down)) lwin_ = false;
        if (rwin_ && !now.rwin && !(code == vk::RWin && !down)) rwin_ = false;
        if (!lwin_ && !rwin_) other_ = false;
        bool win = code == vk::LWin || code == vk::RWin;
        if (win) {
            bool& held = code == vk::LWin ? lwin_ : rwin_;
            if (down) {
                // A second Win key while one is held counts as another key.
                if (!held && (lwin_ || rwin_)) other_ = true;
                held = true;
                return a;
            }
            if (!held) return a;  // pressed before the hook started
            held = false;
            if (lwin_ || rwin_) return a;  // the other Win key's still down
            if (!other_) a.swallow = a.maskThenRelease = a.open = true;
            other_ = false;
            return a;
        }
        if (down && (lwin_ || rwin_)) {
            other_ = true;
            // Win+L locks: the keys' releases go to the lock screen.
            if (code == vk::L) lwin_ = rwin_ = other_ = false;
        }
        // Ctrl+Esc, but not Ctrl+Shift+Esc (Task Manager) or with Win/Alt.
        if (code == vk::Escape) {
            if (down && escHeld_) {
                a.swallow = true;  // its repeats, whatever Ctrl is doing now
            } else if (down && now.ctrl && !now.shift && !now.alt && !lwin_ && !rwin_) {
                escHeld_ = true;
                a.swallow = a.open = true;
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
    bool escHeld_ = false;  // Ctrl+Esc's Esc, held back
};

}  // namespace ks
