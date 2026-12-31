// Turns Windows key presses into the Mac key presses people mean by them.
#pragma once
#include "../core/proto.h"
#include <string>
#include <winsock2.h>  // has to come before windows.h
#include <windows.h>

enum PcMods : uint16_t {
    PC_SHIFT = 1,
    PC_LCTRL = 2,
    PC_RCTRL = 4,
    PC_LALT = 8,
    PC_RALT = 16,
    PC_CAPS = 32,
    PC_LWIN = 64,
    PC_RWIN = 128
};

// How the PC keyboard behaves inside Mac windows.
// laid out like a Mac keyboard: Ctrl = Control, Windows key = Option, Alt = Command
enum KeyStyle {
    KEYS_MAC,
    KEYS_MAC_WIN,  // the same, with the Windows key as Command and Alt as Option
    // Windows shortcuts are turned into the Mac ones: Ctrl+C = Command-C, Home = start of line, ...
    KEYS_WINDOWS
};

struct MacKey {
    uint16_t hid = 0;
    uint16_t mods = 0;
};

uint16_t hidFromScancode(uint8_t scan, bool extended);  // 0 = unknown key
bool isTerminalApp(const std::string& bundleId);        // there Ctrl must stay Control
uint16_t macMods(uint16_t pcMods, bool terminal, KeyStyle style);
// hid 0 = nothing to send
MacKey translateKey(uint16_t hid, uint16_t pcMods, bool terminal, KeyStyle style);

// Keyboards where right Alt is AltGr, the key that types the third character on a key (@ or € on many of them).
bool hasAltGr(HKL layout);
// What AltGr plus this key types, or nothing.
std::wstring altGrText(UINT vk, UINT scan, bool shift, bool caps, HKL layout);

// Decides what happens to the Windows key while a Mac window is in front, so that it can be Option or Command there.
struct WinKey {
    enum Act { PASS, SWALLOW, START_MENU, TO_WINDOWS, LOCK };

    bool held = false, used = false;
    uint64_t at = 0;
    Act on(int vk, bool down, bool shift, KeyStyle style, uint64_t now);
};
