#include "../viewer/keymap.h"
#include "../viewer/layout.h"
#include <iostream>
#include <set>
static int fails = 0, passes = 0;
#define CHECK(c, name)                                                                                                 \
    do {                                                                                                               \
        bool ok_ = (c);                                                                                                \
        (ok_ ? passes : fails)++;                                                                                      \
        if (!ok_) std::cout << "FAIL  " << name << "\n";                                                               \
    } while (0)

static bool is(MacKey k, int hid, int mods) {
    return k.hid == hid && k.mods == mods;
}

int main() {
    auto H = [](int s, bool e = false) { return hidFromScancode((uint8_t)s, e); };
    CHECK(H(0x1E) == 0x04 && H(0x30) == 0x05 && H(0x2C) == 0x1D && H(0x15) == 0x1C, "letters A B Z Y");
    CHECK(H(0x02) == 0x1E && H(0x0B) == 0x27, "digits 1 and 0");
    CHECK(H(0x1C) == 0x28 && H(0x1C, true) == 0x58, "Enter and keypad Enter");
    CHECK(H(0x4B, true) == 0x50 && H(0x4D, true) == 0x4F && H(0x48, true) == 0x52 && H(0x50, true) == 0x51,
          "arrow keys");
    CHECK(H(0x4B) == 0x5C && H(0x53) == 0x63 && H(0x37) == 0x55, "keypad 4, dot, star");
    CHECK(H(0x3B) == 0x3A && H(0x44) == 0x43 && H(0x57) == 0x44 && H(0x58) == 0x45, "F1 F10 F11 F12");
    CHECK(H(0xFF) == 0 && H(0x00) == 0 && H(0x5B, true) == 0xE3 && H(0x5C, true) == 0xE7,
          "unknown keys are ignored, both Windows keys are known");
    std::set<int> seen;
    bool dup = false;
    for (int e = 0; e < 2; e++)
        for (int s = 0; s < 0x60; s++)
            if (int h = H(s, e))
                if (h != 0x53) dup |= !seen.insert(h).second;
    CHECK(!dup, "no two keys share a code");

    CHECK(is(translateKey(0x06, PC_LCTRL, false, KEYS_WINDOWS), 0x06, MOD_COMMAND), "Ctrl+C -> Cmd+C");
    CHECK(is(translateKey(0x1D, PC_LCTRL | PC_SHIFT, false, KEYS_WINDOWS), 0x1D, MOD_COMMAND | MOD_SHIFT),
          "Ctrl+Shift+Z -> Cmd+Shift+Z");
    CHECK(is(translateKey(0x1C, PC_LCTRL, false, KEYS_WINDOWS), 0x1D, MOD_COMMAND | MOD_SHIFT), "Ctrl+Y -> redo");
    CHECK(is(translateKey(0x50, PC_LCTRL, false, KEYS_WINDOWS), 0x50, MOD_OPTION), "Ctrl+Left -> word left");
    CHECK(is(translateKey(0x4F, PC_LCTRL | PC_SHIFT, false, KEYS_WINDOWS), 0x4F, MOD_OPTION | MOD_SHIFT),
          "Ctrl+Shift+Right -> select word");
    CHECK(is(translateKey(0x4A, 0, false, KEYS_WINDOWS), 0x50, MOD_COMMAND) &&
              is(translateKey(0x4D, PC_SHIFT, false, KEYS_WINDOWS), 0x4F, MOD_COMMAND | MOD_SHIFT),
          "Home, Shift+End");
    CHECK(is(translateKey(0x4A, PC_LCTRL, false, KEYS_WINDOWS), 0x52, MOD_COMMAND), "Ctrl+Home -> top of document");
    CHECK(is(translateKey(0x2B, PC_LCTRL, false, KEYS_WINDOWS), 0x2B, MOD_CONTROL), "Ctrl+Tab -> next tab");
    CHECK(is(translateKey(0x04, 0, false, KEYS_WINDOWS), 0x04, 0) &&
              is(translateKey(0x04, PC_SHIFT, false, KEYS_WINDOWS), 0x04, MOD_SHIFT),
          "plain typing untouched");
    CHECK(is(translateKey(0x04, PC_LALT, false, KEYS_WINDOWS), 0x04, MOD_OPTION), "Alt -> Option");
    CHECK(is(translateKey(0xE0, PC_LCTRL, false, KEYS_WINDOWS), 0xE3, MOD_COMMAND) &&
              is(translateKey(0xE4, PC_RCTRL, false, KEYS_WINDOWS), 0xE0, MOD_CONTROL),
          "Ctrl keys themselves");
    CHECK(is(translateKey(0x06, PC_LCTRL, true, KEYS_WINDOWS), 0x06, MOD_CONTROL), "Terminal: Ctrl+C stays Ctrl+C");
    CHECK(is(translateKey(0x06, PC_LCTRL | PC_SHIFT, true, KEYS_WINDOWS), 0x06, MOD_COMMAND),
          "Terminal: Ctrl+Shift+C copies");
    CHECK(is(translateKey(0x4A, 0, true, KEYS_WINDOWS), 0x4A, 0), "Terminal: Home stays Home");
    CHECK(!translateKey(0xE3, PC_LWIN, false, KEYS_WINDOWS).hid, "Windows style: the Windows key stays with Windows");
    CHECK(is(translateKey(0x06, PC_LALT, false, KEYS_MAC), 0x06, MOD_COMMAND) &&
              is(translateKey(0x06, PC_LCTRL, false, KEYS_MAC), 0x06, MOD_CONTROL) &&
              is(translateKey(0x06, PC_LWIN, false, KEYS_MAC), 0x06, MOD_OPTION),
          "Mac style: Alt, Ctrl, Win are Command, Control, Option");
    CHECK(is(translateKey(0xE2, PC_LALT, false, KEYS_MAC), 0xE3, MOD_COMMAND) &&
              is(translateKey(0xE3, PC_LWIN, false, KEYS_MAC), 0xE2, MOD_OPTION) &&
              is(translateKey(0xE0, PC_LCTRL, false, KEYS_MAC), 0xE0, MOD_CONTROL),
          "Mac style: the modifier keys themselves");
    CHECK(is(translateKey(0xE6, PC_RALT, false, KEYS_MAC), 0xE7, MOD_COMMAND) &&
              is(translateKey(0xE7, PC_RWIN, false, KEYS_MAC), 0xE6, MOD_OPTION) &&
              is(translateKey(0xE4, PC_RCTRL, false, KEYS_MAC), 0xE4, MOD_CONTROL),
          "Mac style: and the ones on the right");
    CHECK(is(translateKey(0x50, PC_LWIN | PC_SHIFT, false, KEYS_MAC), 0x50, MOD_OPTION | MOD_SHIFT) &&
              is(translateKey(0x4A, 0, false, KEYS_MAC), 0x4A, 0) &&
              is(translateKey(0x1C, PC_LCTRL, true, KEYS_MAC), 0x1C, MOD_CONTROL),
          "Mac style: nothing else is changed");
    CHECK(is(translateKey(0x06, PC_LWIN, false, KEYS_MAC_WIN), 0x06, MOD_COMMAND) &&
              is(translateKey(0x06, PC_RALT, false, KEYS_MAC_WIN), 0x06, MOD_OPTION) &&
              is(translateKey(0xE3, PC_LWIN, false, KEYS_MAC_WIN), 0xE3, MOD_COMMAND),
          "Mac style with the Windows key as Command");
    {
        WinKey k;
        auto M = KEYS_MAC, W = KEYS_MAC_WIN;
        const int WIN = 0x5B, LEFT = 0x25, TAB = 9;
        CHECK(k.on(LEFT, true, false, M, 0) == WinKey::PASS && k.on(WIN, false, false, M, 0) == WinKey::PASS,
              "Windows key: other keys pass when it isn't held");
        k.on(WIN, true, false, M, 100);
        CHECK(k.on(WIN, false, false, M, 200) == WinKey::START_MENU, "Windows key: a quick tap still opens Start");
        k.on(WIN, true, false, M, 100);
        k.on(WIN, true, false, M, 600);
        CHECK(k.on(WIN, false, false, M, 1200) == WinKey::SWALLOW, "Windows key: holding it alone does nothing");
        k.on(WIN, true, false, M, 0);
        CHECK(k.on(LEFT, true, false, M, 50) == WinKey::PASS && k.on(LEFT, false, false, M, 60) == WinKey::PASS &&
                  k.on(WIN, false, false, M, 90) == WinKey::SWALLOW,
              "Windows key: with an arrow it goes to the Mac and Start stays shut");
        k.on(WIN, true, false, M, 0);
        CHECK(k.on('L', true, false, M, 1) == WinKey::LOCK && k.on(TAB, true, false, M, 1) == WinKey::TO_WINDOWS &&
                  k.on('S', true, true, M, 1) == WinKey::TO_WINDOWS && k.on('S', true, false, M, 1) == WinKey::PASS,
              "Windows key: lock, Win+Tab and the snipping tool stay with Windows");
        k.on(WIN, false, false, M, 2);
        k.on(WIN, true, false, W, 0);
        CHECK(k.on('L', true, false, W, 1) == WinKey::PASS && k.on('S', true, true, W, 1) == WinKey::PASS &&
                  k.on(TAB, true, false, W, 1) == WinKey::TO_WINDOWS,
              "Windows key as Command: Command-L and Command-Shift-S reach the Mac");
    }
    CHECK(isTerminalApp("com.apple.Terminal") && !isTerminalApp("com.apple.Notes"), "terminal detection");

    RectI r = placePicture(1200, 800, 800, 533.5f, 1.5f, false);
    CHECK(r.x == 0 && r.y == 0 && r.w == 1200 && r.h == 800, "off-by-one sizes fill the window");
    r = placePicture(1232, 984, 1231, 983, 1, false);
    CHECK(r.x == 0 && r.y == 0 && r.w == 1231 && r.h == 983, "a window one pixel too big does not stretch the picture");
    r = placePicture(1000, 800, 500, 400, 1, false);
    CHECK(r.w == 500 && r.h == 400 && r.x == 250 && r.y == 200, "fixed-size window is centred, not blown up");
    r = placePicture(500, 800, 1000, 800, 1, false);
    CHECK(r.w == 500 && r.h == 400 && r.y == 200, "too-big window shrinks to fit");
    r = placePicture(900, 700, 800, 600, 1, true);
    CHECK(r.x == 0 && r.y == 0 && r.w == 800 && r.h == 600, "while dragging an edge the picture stays put");
    PointF2 p = toMac(750, 300, {0, 0, 1500, 1200}, 1000, 800);
    CHECK(std::abs(p.x - 500) < 1 && std::abs(p.y - 200) < 1, "clicks map to points at 150%");
    p = toMac(250, 200, {250, 200, 500, 400}, 500, 400);
    CHECK(p.x < 1 && p.y < 1, "clicks map inside a centred picture");
    p = toMac(-50, 9999, {0, 0, 500, 400}, 500, 400);
    CHECK(p.x == 0 && p.y == 399, "dragging outside clamps to the edge");
    p = toMac(5, 5, {}, 0, 0);
    CHECK(p.x == 0 && p.y == 0, "empty window is safe");
    {
        RectI area{0, 0, 1920, 1040};
        auto p = besideAnchor({1700, 1048, 24, 24}, area, 384, 650, 8);
        CHECK(p.x == 1520 && p.y == 390 && p.w == 384, "a panel opens above a tray icon");
        p = besideAnchor({1900, 100, 20, 30}, area, 300, 200, 8);
        CHECK(p.x == 1620 && p.y == 138, "below a button near the top, kept on the screen");
        p = besideAnchor({-1000, 1200, 24, 24}, {-1440, 0, 1440, 2520}, 300, 2600, 8);
        CHECK(p.y == 0 && p.x >= -1440 && p.x + p.w <= 0,
              "a panel taller than the screen starts at its top, on a screen to the left");
    }
    std::cout << passes << " passed, " << fails << " failed\n";
    return fails != 0;
}
