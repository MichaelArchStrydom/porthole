// Message numbers and limits. docs/PROTOCOL.md describes every payload.
#pragma once
#include <cstdint>

constexpr uint16_t kPort = 47800;
constexpr uint32_t kProtoVersion = 1;
constexpr const char* kPrologue = "Porthole/1";
constexpr uint32_t kMaxBeforeTrust = 4096;   // the same, until the other computer has proved who it is
constexpr uint32_t kMaxMessage = 32u << 20;  // a single message may not exceed 32 MB

enum Msg : uint8_t {
    // both directions, before anything else
    M_HELLO = 0x01,
    M_PAIR_COMMIT = 0x02,
    M_PAIR_NONCE = 0x03,
    M_PAIR_REVEAL = 0x04,
    M_PAIR_CONFIRM = 0x05,
    M_READY = 0x06,
    // viewer -> host
    M_LIST_APPS = 0x10,
    M_OPEN_APP = 0x11,
    M_STOP_APP = 0x12,
    M_QUIT_APP = 0x13,
    M_GO_DESKTOP = 0x14,
    M_BAR_WATCH = 0x15,
    M_BAR_PRESS = 0x16,
    M_BAR_CLOSE = 0x17,
    M_WIN_STREAM = 0x20,
    M_WIN_PAUSE = 0x21,
    M_WIN_RESIZE = 0x22,
    M_WIN_CLOSE = 0x23,
    M_WIN_FOCUS = 0x24,
    M_WIN_KEYFRAME = 0x25,
    M_MOUSE = 0x30,
    M_SCROLL = 0x31,
    M_KEY = 0x32,
    M_TEXT = 0x33,
    M_MENU_GET = 0x50,
    M_MENU_PICK = 0x51,
    M_PING = 0x7E,
    // both directions
    M_CLIP = 0x41,
    // host -> viewer
    M_APP = 0x90,
    M_APP_ICON = 0x91,
    M_APPS_DONE = 0x92,
    M_DESKTOPS = 0x93,
    M_WINDOWS = 0x94,
    M_BAR = 0x95,
    M_BAR_PICTURE = 0x96,
    M_POWER = 0x97,
    M_FRONT = 0x98,
    M_BAR_OPENED = 0x99,
    M_WIN_OPEN = 0xA0,
    M_WIN_UPDATE = 0xA1,
    M_WIN_GONE = 0xA2,
    M_VIDEO = 0xA3,
    M_CURSOR = 0xA4,
    M_MENU = 0xB0,
    M_NOTICE = 0xE0,
    M_PONG = 0xFE,
};

enum WinKind : uint8_t { WK_NORMAL = 0, WK_DIALOG = 1, WK_POPUP = 2 };

enum OpenHow : uint8_t { OPEN_WATCH = 1, OPEN_EVERY_DESKTOP = 2 };

enum BarWant : uint8_t { BAR_ITEMS = 1, BAR_FRONT = 2, BAR_POWER = 4 };

enum WinFlags : uint8_t { WF_RESIZABLE = 1, WF_CLOSABLE = 2 };

enum MouseKind : uint8_t { MK_MOVE = 0, MK_DOWN = 1, MK_UP = 2 };

// Mac-side meaning: the viewer has already translated Ctrl to Command etc.
enum Mods : uint16_t { MOD_SHIFT = 1, MOD_CONTROL = 2, MOD_OPTION = 4, MOD_COMMAND = 8, MOD_CAPS = 16 };

enum MenuItemFlags : uint8_t { MI_ENABLED = 1, MI_CHECKED = 2, MI_SEPARATOR = 4, MI_SUBMENU = 8 };
