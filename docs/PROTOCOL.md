# Porthole protocol, version 1

The **host** shares its app windows (your Mac). The **viewer** shows them (your PC).
The viewer connects to the host over TCP, port 47800.

## Encryption
* Handshake: `Noise_XX_25519_AESGCM_SHA256`, prologue `Porthole/1`, viewer is the initiator. Each handshake
  message is prefixed with a big-endian u16 length and may be at most 1024 bytes.
* Then records: big-endian u16 length + AES-256-GCM ciphertext. The decrypted records form one byte stream.
* In that stream each message is: u32 length (of type + body), u8 type, body. Maximum 32 MB, but 4096 bytes until `READY`.
* All numbers inside messages are little-endian. `str` and `blob` are a u32 byte length + bytes (UTF-8 for str).

## Pairing
Both sides keep the public keys of computers they trust. The host refuses strangers unless its owner has just
chosen "Pair a new computer".

1. viewer → `HELLO`, host → `HELLO`. If both say `knows_you`, the host sends `READY`.
2. Otherwise, if the host's `can_pair` is 0 it sends `NOTICE 1` and closes. If it is 1:
   host → `PAIR_COMMIT` = SHA256(host_nonce ‖ handshake_hash); viewer → `PAIR_NONCE`; host → `PAIR_REVEAL` = host_nonce.
   The viewer must check the commitment.
3. Both show the code: first 8 bytes (big-endian) of HMAC-SHA256(handshake_hash, "porthole-sas" ‖ host_nonce ‖ viewer_nonce) mod 1,000,000.
4. Each side sends `PAIR_CONFIRM 1` once its user says the codes match. When both have, each stores the other's key and the host sends `READY`.

The commitment stops someone in the middle from searching for keys that give a matching code: they get one guess in a million.
Before `READY` the host ignores everything that is not part of pairing.

A stranger gets 10 seconds for the handshake and `HELLO`, 10 more for its nonce, and 3 minutes for the people to compare codes.
Strangers share 12 places, at most 3 per address; a new one takes over the oldest. The host refuses connections from itself, from its routers, and from any address that is neither on a network one of its own cards has joined nor (while Tailscale is running) a Tailscale one. The viewer refuses to call internet addresses. The host is announced in `local.` only.

## Rules for whoever receives
Skip a message that is malformed, of unknown type or about an unknown window; don't disconnect. Numbers must be finite.
Pictures must be real PNGs of a sensible size, checked before any system decoder sees them. `KEY` (down) and `TEXT` are dropped
unless their window still exists and its app can be brought to the front.

## Messages
Coordinates and sizes are in Mac points. `x, y` in mouse messages are relative to the window's top-left corner.

| # | Name | Body |
|---|---|---|
| 01 | HELLO (both) | u32 version, str name, str os (`macos`/`windows`), u8 knows_you, u8 can_pair |
| 02 / 03 / 04 | PAIR_COMMIT / NONCE / REVEAL | 32 bytes |
| 05 | PAIR_CONFIRM (both) | u8 yes |
| 06 | READY (host) | – |
| 10 | LIST_APPS | – → APP…, APP_ICON…, APPS_DONE |
| 11 | OPEN_APP | str app_id, u8 how (may be missing; 1 = only watch its windows, don't open or activate it; 2 = windows on every desktop, not just the showing one). The host then sends WIN_OPEN for each window |
| 12 | STOP_APP | str app_id |
| 13 | QUIT_APP | str app_id, u8 force |
| 14 | GO_DESKTOP | u64 desktop_id |
| 15 | BAR_WATCH | u8 what to report from now on (1 the menu bar's items, 2 the app in front, 4 the battery; 0 = nothing). Everything asked for is sent once, then after changes |
| 16 | BAR_PRESS | str key, u8 right_click. What opens arrives as WIN_OPEN with app_id `porthole.menubar`, kind 2 and parent 0; further windows of it have the first one as parent |
| 17 | BAR_CLOSE | – closes whatever BAR_PRESS opened |
| 20 | WIN_STREAM | u32 wid, f32 scale (pixels per point), u8 fps. Starts or changes the stream |
| 21 | WIN_PAUSE | u32 wid, u8 paused. The viewer also pauses every window while its computer is locked or its screens are off |
| 22 | WIN_RESIZE | u32 wid, f32 w, f32 h |
| 23 / 24 / 25 | WIN_CLOSE / WIN_FOCUS / WIN_KEYFRAME | u32 wid |
| 30 | MOUSE | u32 wid, u8 kind (0 move, 1 down, 2 up), u8 button (0 left, 1 right, 2 middle), u8 clicks, u8 held (bit per button), f32 x, f32 y, u16 mods |
| 31 | SCROLL | u32 wid, f32 x, f32 y, f32 dx, f32 dy (lines, + is up/left), u16 mods |
| 32 | KEY | u32 wid, u16 usb_hid_usage, u8 down, u16 mods |
| 33 | TEXT | u32 wid, str |
| 41 | CLIP (both) | repeated: u8 kind (1 text, 2 HTML, 3 RTF, 4 PNG), blob. Text and HTML are UTF-8, text with \n line ends. Unknown kinds are skipped |
| 50 | MENU_GET | str app_id |
| 51 | MENU_PICK | str app_id, u32 serial, u32 index |
| 7E / FE | PING / PONG | u64 echoed back |
| 90 | APP | str app_id, str name, u8 running |
| 91 | APP_ICON | str app_id, blob png |
| 92 | APPS_DONE | – |
| 93 | DESKTOPS | u32 count, then per desktop, left to right: u64 desktop_id, str key (stays the same after a restart), u8 flags (1 showing, 2 a full-screen app). Sent at the start and after every change |
| 94 | WINDOWS | every ordinary window of every app: u32 count, then u32 wid, str app_id, str title, u8 minimised, u8 n, n × u64 desktop_id. At most once a second, only when something changed |
| 95 | BAR | f32 height of the menu bar, u32 count, then per item, left to right: str key (stays the same), str name, str detail, str app_id, u8 can be opened, f32 width (0 = not visible at the moment) |
| 96 | BAR_PICTURE | str key, blob png. One-colour pictures may be recoloured to suit the background |
| 97 | POWER | u8 percent (255 = no battery), u8 flags (1 charging, 2 plugged in, 4 low power mode), u16 minutes until full or empty (65535 = unknown) |
| 98 | FRONT | str app_id, str name of the app in front |
| 99 | BAR_OPENED | str app_id: something chosen in a panel brought this app to the front |
| A0 | WIN_OPEN | u32 wid, str app_id, str title, u8 kind (0 normal, 1 dialog, 2 popup), u8 flags (1 resizable, 2 closable), u32 parent, f32 x, y, w, h, f32 corner_radius (pop-ups; may be missing). For pop-ups x, y, w, h is the visible part, without the shadow's margin |
| A1 | WIN_UPDATE | u32 wid, str title, u8 flags, f32 x, y, w, h |
| A2 | WIN_GONE | u32 wid |
| A3 | VIDEO | u32 wid, u8 keyframe, u16 px_w, u16 px_h, u64 time_us, then H.264 Annex B (SPS/PPS before every keyframe; pictures always in display order). px_w and px_h are the part to show; the video itself is rounded up to even sizes |
| A4 | CURSOR | f32 hot_x, f32 hot_y, f32 w, f32 h, blob png (empty = hidden) |
| B0 | MENU | str app_id, u32 serial, u32 count, then per item: u8 depth, u8 flags (1 enabled, 2 checked, 4 separator, 8 has submenu), str title, str shortcut |
| E0 | NOTICE | u8 code (1 not paired, 2 permission missing, 3 app could not be opened, 4 other), str text |

mods: 1 Shift, 2 Control, 4 Option, 8 Command, 16 Caps Lock. The viewer has already turned Ctrl into Command.
