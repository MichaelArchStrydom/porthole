#include "keymap.h"
#include <algorithm>
#include <cctype>

// PC scancode set 1 -> USB HID usage. Index is the scancode.
static const uint8_t kPlain[0x60] = {
    /*00*/ 0,    0x29, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A, 0x2B,
    /*10*/ 0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C, 0x12, 0x13, 0x2F, 0x30, 0x28, 0xE0, 0x04, 0x16,
    /*20*/ 0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33, 0x34, 0x35, 0xE1, 0x31, 0x1D, 0x1B, 0x06, 0x19,
    /*30*/ 0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xE5, 0x55, 0xE2, 0x2C, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E,
    /*40*/ 0x3F, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5F, 0x60, 0x61, 0x56, 0x5C, 0x5D, 0x5E, 0x57, 0x59,
    /*50*/ 0x5A, 0x5B, 0x62, 0x63, 0,    0,    0x64, 0x44, 0x45, 0,    0,    0,    0,    0,    0,    0};

uint16_t hidFromScancode(uint8_t s, bool ext) {
    if (!ext) return s < sizeof kPlain ? kPlain[s] : 0;
    switch (s) {
    case 0x1C: return 0x58;
    case 0x1D: return 0xE4;
    case 0x35: return 0x54;
    case 0x38: return 0xE6;
    case 0x45: return 0x53;
    case 0x47: return 0x4A;
    case 0x48: return 0x52;
    case 0x49: return 0x4B;
    case 0x4B: return 0x50;
    case 0x4D: return 0x4F;
    case 0x4F: return 0x4D;
    case 0x50: return 0x51;
    case 0x51: return 0x4E;
    case 0x52: return 0x49;
    case 0x53: return 0x4C;
    case 0x5D: return 0x65;
    case 0x5B: return 0xE3;
    case 0x5C: return 0xE7;
    }
    return 0;
}

bool isTerminalApp(const std::string& idIn) {
    std::string id = idIn;
    std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    for (const char* t :
         {"com.apple.terminal", "com.googlecode.iterm2", "com.mitchellh.ghostty", "net.kovidgoyal.kitty",
          "com.github.wez.wezterm", "org.alacritty", "io.alacritty", "dev.warp.warp-stable", "co.zeit.hyper"})
        if (id == t) return true;
    return false;
}

uint16_t macMods(uint16_t m, bool terminal, KeyStyle style) {
    uint16_t r = 0;
    if (m & PC_SHIFT) r |= MOD_SHIFT;
    if (style != KEYS_WINDOWS) {
        if (m & (PC_LCTRL | PC_RCTRL)) r |= MOD_CONTROL;
        if (m & (PC_LALT | PC_RALT)) r |= style == KEYS_MAC ? MOD_COMMAND : MOD_OPTION;
        if (m & (PC_LWIN | PC_RWIN)) r |= style == KEYS_MAC ? MOD_OPTION : MOD_COMMAND;
        if (m & PC_CAPS) r |= MOD_CAPS;
        return r;
    }
    if (m & PC_LCTRL) r |= terminal ? MOD_CONTROL : MOD_COMMAND;
    if (m & PC_RCTRL) r |= MOD_CONTROL;  // right Ctrl is always the Mac's Control key
    if (m & (PC_LALT | PC_RALT)) r |= MOD_OPTION;
    if (m & PC_CAPS) r |= MOD_CAPS;
    return r;
}

MacKey translateKey(uint16_t hid, uint16_t m, bool terminal, KeyStyle style) {
    if (style != KEYS_WINDOWS) {  // a Mac keyboard: every key is itself
        if (style == KEYS_MAC) switch (hid) {
            case 0xE2: hid = 0xE3; break;
            case 0xE6: hid = 0xE7; break;
            case 0xE3: hid = 0xE2; break;
            case 0xE7: hid = 0xE6; break;
            }
        return {hid, macMods(m, terminal, style)};
    }
    if (hid == 0xE3 || hid == 0xE7) return {};  // the Windows key stays with Windows
    // the modifier keys themselves
    if (hid == 0xE0) return {(uint16_t)(terminal ? 0xE0 : 0xE3), macMods(m, terminal, style)};
    if (hid == 0xE4) return {0xE0, macMods(m, terminal, style)};
    MacKey k{hid, macMods(m, terminal, style)};
    bool ctrl = m & PC_LCTRL, shift = m & PC_SHIFT, alt = m & (PC_LALT | PC_RALT);
    uint16_t sh = (uint16_t)(k.mods & (MOD_SHIFT | MOD_CAPS));
    if (terminal) {
        // Windows Terminal habits: Ctrl+Shift+C/V/T/N/W/F reach the Mac terminal's own ⌘ shortcuts.
        if (ctrl && shift && !alt &&
            (hid == 0x06 || hid == 0x19 || hid == 0x17 || hid == 0x11 || hid == 0x1A || hid == 0x09))
            return {hid, MOD_COMMAND};
        return k;
    }
    const uint16_t L = 0x50, R = 0x4F, U = 0x52, D = 0x51, HOME = 0x4A, END = 0x4D, BKSP = 0x2A, DEL = 0x4C;
    if (ctrl && !alt) {
        // by word
        if (hid == L || hid == R || hid == BKSP || hid == DEL) return {hid, (uint16_t)(sh | MOD_OPTION)};
        // top of document
        if (hid == HOME) return {U, (uint16_t)(sh | MOD_COMMAND)};
        if (hid == END) return {D, (uint16_t)(sh | MOD_COMMAND)};
        // Ctrl+Y = redo
        if (hid == 0x1C && !shift) return {0x1D, MOD_COMMAND | MOD_SHIFT};
        // Ctrl+Tab = next tab
        if (hid == 0x2B) return {hid, (uint16_t)(sh | MOD_CONTROL)};
    } else if (!alt && !(m & PC_RCTRL)) {
        // start of line
        if (hid == HOME) return {L, (uint16_t)(sh | MOD_COMMAND)};
        if (hid == END) return {R, (uint16_t)(sh | MOD_COMMAND)};
    }
    return k;
}

bool hasAltGr(HKL layout) {
    static HKL last = nullptr;
    static bool has = false;
    if (layout == last) return has;
    last = layout;
    has = false;
    for (wchar_t c = 0x20; c < 0x2100 && !has; c++) {
        SHORT s = VkKeyScanExW(c, layout);
        has = s != -1 && (HIBYTE(s) & 6) == 6;  // needs both Ctrl and Alt
    }
    return has;
}

std::wstring altGrText(UINT vk, UINT scan, bool shift, bool caps, HKL layout) {
    BYTE keys[256] = {};
    keys[VK_CONTROL] = keys[VK_LCONTROL] = keys[VK_MENU] = keys[VK_RMENU] = 0x80;
    if (shift) keys[VK_SHIFT] = keys[VK_LSHIFT] = 0x80;
    if (caps) keys[VK_CAPITAL] = 1;
    wchar_t out[8] = {};
    int n = ToUnicodeEx(vk, scan, keys, out, 8, 4, layout);  // 4: don't disturb accents being typed elsewhere
    if (n < 0) n = 1;                                        // an accent waiting for its letter: type it by itself
    std::wstring s(out, out + n);
    return s.empty() || s[0] < 32 ? L"" : s;
}

WinKey::Act WinKey::on(int vk, bool down, bool shift, KeyStyle style, uint64_t now) {
    if (vk == 0x5B || vk == 0x5C) {  // left or right Windows key
        if (down) {
            if (!held) {
                held = true;
                used = false;
                at = now;
            }
            return SWALLOW;
        }
        if (!held) return PASS;
        held = false;
        return !used && now - at < 500 ? START_MENU : SWALLOW;
    }
    if (!held || !down) return PASS;
    used = true;
    if (vk == 0x09) return TO_WINDOWS;  // Win+Tab
    if (style == KEYS_MAC && vk == 'L') return LOCK;
    if (style == KEYS_MAC && vk == 'S' && shift) return TO_WINDOWS;  // Win+Shift+S, the snipping tool
    return PASS;
}
