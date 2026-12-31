#include "remote_window.h"
#include "icons.h"
#include "store.h"
#include "util.h"
#include <utility>
#include <dwmapi.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <wrl/client.h>

static const wchar_t* kClass = L"PortholeRemoteWindow";

enum { T_MOVE = 1, T_SETTLE = 2, T_SHOW = 3, T_OUTSIDE = 4 };

constexpr UINT WM_FIRSTFRAME = WM_APP + 2;

static COLORREF backdrop() {
    return app.dark ? RGB(30, 30, 32) : RGB(236, 236, 238);
}

void RemoteWindow::registerClass() {
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = app.inst;
    c.lpszClassName = kClass;
    c.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&c);
}

float RemoteWindow::scale() const {
    return GetDpiForWindow(hwnd) / 96.0f;
}

RemoteWindow::RemoteWindow(const WinInfo& i) : info(i) {
    terminal_ = isTerminalApp(i.app);
    bool popup = i.kind == WK_POPUP;
    HWND owner = nullptr;
    if (i.kind != WK_NORMAL)
        if (auto p = app.windows.find(i.parent); p != app.windows.end()) owner = p->second->hwnd;
    DWORD st = popup ? WS_POPUP
                     : WS_OVERLAPPEDWINDOW & ~((i.flags & WF_RESIZABLE) ? 0 : (WS_THICKFRAME | WS_MAXIMIZEBOX)),
          ex = popup ? (panel() && !app.test ? 0 : WS_EX_NOACTIVATE) | WS_EX_TOOLWINDOW | (app.test ? 0 : WS_EX_TOPMOST)
                     : 0;
    if (app.test && !popup) ex |= WS_EX_NOACTIVATE;
    self_ = true;
    hwnd = CreateWindowExW(ex, kClass, widen(i.title).c_str(), st, CW_USEDEFAULT, CW_USEDEFAULT, 200, 200, owner,
                           nullptr, app.inst, this);
    if (!hwnd) throw std::runtime_error("could not create a window");
    try {
        BOOL dk = app.dark;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dk, sizeof dk);
        if (popup) {
            DWM_WINDOW_CORNER_PREFERENCE cp = DWMWCP_ROUND;
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cp, sizeof cp);
            placePopup();
        } else {
            POINT at{};
            RECT cur;
            GetWindowRect(hwnd, &cur);
            at = {cur.left, cur.top};
            // it was hidden: back where it was
            if (auto p = app.places.find(i.wid);
                p != app.places.end() &&
                (app.test || MonitorFromPoint({p->second.x + 40, p->second.y + 10}, MONITOR_DEFAULTTONULL)))
                at = p->second;
            else if (app.test)
                at = {app.testX, app.testY};
            else if (owner) {
                RECT o;
                GetWindowRect(owner, &o);
                at = {o.left + 40, o.top + 60};
            } else {
                bool first = true;
                for (auto& [w, r] : app.windows) first &= r->info.app != i.app;
                std::string pos = getSetting("pos." + i.app);
                int x, y;
                if (first && sscanf(pos.c_str(), "%d,%d", &x, &y) == 2) {
                    POINT p{x + 40, y + 10};
                    if (MonitorFromPoint(p, MONITOR_DEFAULTTONULL)) at = {x, y};
                }
            }
            SetWindowPos(hwnd, nullptr, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            snapToMac();
            MONITORINFO mi{};
            mi.cbSize = sizeof mi;
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            RECT r;
            GetWindowRect(hwnd, &r);
            RECT wa = mi.rcWork;
            if (!app.test) {
                int w = std::min(r.right - r.left, wa.right - wa.left),
                    h = std::min(r.bottom - r.top, wa.bottom - wa.top), x = std::clamp(r.left, wa.left, wa.right - w),
                    y = std::clamp(r.top, wa.top, wa.bottom - h);
                bool shrunk = w != r.right - r.left || h != r.bottom - r.top;
                self_ = !shrunk;
                SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            taskbarIdentity();
        }
        self_ = false;
        setIcons();
        HWND h = hwnd;
        uint32_t wid = i.wid;
        view_ = std::make_shared<VideoView>(
            hwnd,
            [wid] {
                if (app.session) app.session->send(M_WIN_KEYFRAME, ByteWriter().u32(wid).out);
            },
            [h] { PostMessageW(h, WM_FIRSTFRAME, 0, 0); });
        // show even if no picture arrives
        aside_ = !app.inView(info);
        relayout();
        startStream();
        SetTimer(hwnd, T_SHOW, 2000, nullptr);
        // the window must not outlive this object, which is about to disappear
    } catch (...) {
        view_.reset();
        HWND h = std::exchange(hwnd, nullptr);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        DestroyWindow(h);
        if (big_) DestroyIcon(big_);
        if (small_) DestroyIcon(small_);
        throw;
    }
}

RemoteWindow::~RemoteWindow() {
    if (app.session) app.session->setView(info.wid, nullptr);
    view_.reset();
    if (app.active == this) {
        app.active = nullptr;
        updateKeyHook();
    }
    HWND h = hwnd;
    if (h) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        hwnd = nullptr;
        DestroyWindow(h);
    }
    if (big_) DestroyIcon(big_);
    if (small_) DestroyIcon(small_);
}

void RemoteWindow::startStream() {
    if (!app.session) return;
    app.session->setView(info.wid, view_);
    offline_ = false;
    title();
    app.send(M_WIN_STREAM, ByteWriter().u32(info.wid).f32(scale()).u8(60).out);
    sendPause();  // also wakes a window that was hidden
}

void RemoteWindow::sendPause() {
    app.send(M_WIN_PAUSE, ByteWriter().u32(info.wid).u8(paused_ || aside_ || app.away()).out);
}

void RemoteWindow::setAside(bool a) {
    // SHOWNA: minimised stays minimised
    if (a == aside_) return;
    aside_ = a;
    if (a) releaseKeys();
    sendPause();
    if (a)
        ShowWindow(hwnd, SW_HIDE);
    else if (shown_)
        ShowWindow(hwnd, SW_SHOWNA);
    else
        SetTimer(hwnd, T_SHOW, 2000, nullptr);
}

void RemoteWindow::title() {
    std::wstring t = widen(info.title);
    if (t.empty())
        if (auto* a = app.find(info.app)) t = widen(a->name);
    if (offline_) t += L" (reconnecting…)";
    SetWindowTextW(hwnd, t.c_str());
}

void RemoteWindow::setOffline(bool o) {
    offline_ = o;
    title();
}

void RemoteWindow::setIcons() {
    if (info.kind == WK_POPUP) return;
    auto* a = app.find(info.app);
    static const Bytes none;
    const Bytes& png = a ? a->icon : none;
    UINT d = GetDpiForWindow(hwnd);
    HICON b = badgedIcon(png, app.hostOs, std::max(32, GetSystemMetricsForDpi(SM_CXICON, d) * 3 / 2)),
          s = badgedIcon(png, app.hostOs, GetSystemMetricsForDpi(SM_CXSMICON, d));
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)b);
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)s);
    if (big_) DestroyIcon(big_);
    if (small_) DestroyIcon(small_);
    big_ = b;
    small_ = s;
    if (a && !a->icon.empty() && !app.test) try {
            taskbarIdentity();
        } catch (std::exception&) {}
}

// Each Mac app gets its own taskbar button, and can be pinned.
void RemoteWindow::taskbarIdentity() {
    if (info.kind != WK_NORMAL || !app.session) return;
    Microsoft::WRL::ComPtr<IPropertyStore> ps;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&ps)))) return;
    std::string safe;
    for (char c : info.app) safe += isalnum((unsigned char)c) || c == '.' || c == '-' ? c : '_';
    auto* a = app.find(info.app);
    auto set = [&](const PROPERTYKEY& k, const std::wstring& v) {
        PROPVARIANT p;
        if (SUCCEEDED(InitPropVariantFromString(v.c_str(), &p))) {
            ps->SetValue(k, p);
            PropVariantClear(&p);
        }
    };
    if (a && !a->icon.empty() && safe == info.app) {
        std::wstring dir = dataDir() + L"\\icons";
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring ico = dir + L"\\" + widen(safe) + L".ico";
        static std::set<std::string> wrote;
        // only the pinned icon needs it
        if (wrote.insert(safe).second) try {
                writeFileAtomic(ico, badgedIco(a->icon, app.hostOs));
            } catch (std::exception&) {}
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        set(PKEY_AppUserModel_RelaunchCommand, L"\"" + std::wstring(exe) + L"\" --open " + widen(safe));
        set(PKEY_AppUserModel_RelaunchDisplayNameResource, widen(a->name));
        set(PKEY_AppUserModel_RelaunchIconResource, ico + L",0");
    }
    set(PKEY_AppUserModel_ID, L"Porthole." + widen(safe).substr(0, 100));
    ps->Commit();
}

void RemoteWindow::update(const std::string& t, uint8_t f, float x, float y, float w, float h) {
    bool size = std::fabs(w - info.w) > .5f || std::fabs(h - info.h) > .5f;
    info.title = t;
    bool style = (info.flags ^ f) & WF_RESIZABLE;
    info.flags = f;
    info.x = x;
    info.y = y;
    info.w = w;
    info.h = h;
    title();
    if (info.kind == WK_POPUP) {
        placePopup();
        return;
    }
    if (style) {
        LONG s = GetWindowLongW(hwnd, GWL_STYLE), b = WS_THICKFRAME | WS_MAXIMIZEBOX;
        bool was = self_;
        self_ = true;
        SetWindowLongW(hwnd, GWL_STYLE, f & WF_RESIZABLE ? s | b : s & ~b);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        self_ = was;
    }
    if (!size) return;
    // The Mac answered our resize, or the app resized itself.
    if (!sizing_ && GetTickCount64() - wantAt_ > 900) snapToMac();
    relayout();
}

void RemoteWindow::snapToMac() {  // make the Windows window exactly fit the Mac one
    if (IsZoomed(hwnd) || IsIconic(hwnd)) return;
    static auto arranged = (BOOL(WINAPI*)(HWND))(void*)GetProcAddress(GetModuleHandleW(L"user32"), "IsWindowArranged");
    if (arranged && arranged(hwnd)) return;
    RECT r{0, 0, (LONG)std::lround(info.w * scale()), (LONG)std::lround(info.h * scale())};
    RECT c;
    GetClientRect(hwnd, &c);
    if (c.right == r.right && c.bottom == r.bottom) return;
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(hwnd, GWL_EXSTYLE), GetDpiForWindow(hwnd));
    bool was = self_;
    self_ = true;
    SetWindowPos(hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    self_ = was;
}

void RemoteWindow::placePopup() {
    // next to the button or tray icon it was opened from
    if (panel()) {
        RECT a = app.barAt;
        SetWindowPos(hwnd, nullptr, a.left, a.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromRect(&a, MONITOR_DEFAULTTONEAREST), &mi);
        RECT q = app.test ? RECT{app.testX, app.testY, app.testX + 1400, app.testY + 1100} : mi.rcWork;
        // smaller if it wouldn't fit
        int m = (int)std::lround(8 * scale());
        RectI area{q.left + m, q.top + m, q.right - q.left - 2 * m, q.bottom - q.top - 2 * m};
        float s = std::min({scale(), area.w / info.w, area.h / info.h});
        RectI to =
            besideAnchor({a.left, a.top, a.right - a.left, a.bottom - a.top}, area,
                         std::max(1, (int)std::lround(info.w * s)), std::max(1, (int)std::lround(info.h * s)), m);
        SetWindowPos(hwnd, nullptr, to.x, to.y, to.w, to.h, SWP_NOZORDER | SWP_NOACTIVATE);
        relayout();
        for (auto& [id, r] : app.windows)
            if (r && r.get() != this && r->info.parent == info.wid) r->placePopup();
        return;
    }
    auto p = app.windows.find(info.parent);
    POINT o{app.testX, app.testY};
    float s = scale();
    if (p != app.windows.end()) {
        auto& w = *p->second;
        o = {w.pic_.x, w.pic_.y};
        ClientToScreen(w.hwnd, &o);
        s = w.info.w > 0 ? w.pic_.w / w.info.w : s;
        o.x += std::lround((info.x - w.info.x) * s);
        o.y += std::lround((info.y - w.info.y) * s);
    } else if (!app.test) {
        GetCursorPos(&o);
    }
    SetWindowPos(hwnd, nullptr, o.x, o.y, std::max(1L, std::lround(info.w * s)), std::max(1L, std::lround(info.h * s)),
                 SWP_NOZORDER | SWP_NOACTIVATE);
    relayout();
}

// Only when Windows didn't let the panel come to the front, so that it can't tell when you click elsewhere.
void RemoteWindow::watchOutside() {
    if (GetForegroundWindow() == hwnd) {
        KillTimer(hwnd, T_OUTSIDE);
        return;
    }
    if (!((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000)) return;
    POINT p;
    GetCursorPos(&p);
    HWND over = WindowFromPoint(p);
    for (auto& [id, r] : app.windows)
        if (r->info.app == kBarApp && r->hwnd == over) return;
    KillTimer(hwnd, T_OUTSIDE);
    app.closeBar();
}

void RemoteWindow::relayout() {
    RECT c;
    GetClientRect(hwnd, &c);
    bool waiting = sizing_ || GetTickCount64() - wantAt_ < 900;
    pic_ = info.kind == WK_POPUP
               ? RectI{0, 0, c.right, c.bottom}
               : placePicture(c.right, c.bottom, info.w, info.h, scale(), waiting && (info.flags & WF_RESIZABLE));
    if (view_) view_->layout(c.right, c.bottom, pic_, backdrop(), info.w > 0 ? info.radius * pic_.w / info.w : 0);
}

void RemoteWindow::sized() {
    RECT c;
    GetClientRect(hwnd, &c);
    if (c.right <= 0 || c.bottom <= 0) return;
    if (!self_ && info.kind != WK_POPUP && (info.flags & WF_RESIZABLE)) {
        float w = std::round(c.right / scale()), h = std::round(c.bottom / scale());
        if (std::fabs(w - info.w) >= 1 || std::fabs(h - info.h) >= 1 || wantAt_) {
            wantW_ = w;
            wantH_ = h;
            wantAt_ = GetTickCount64();
            sendResize(false);
            SetTimer(hwnd, T_SETTLE, 120, nullptr);
        }
    }
    relayout();
}

void RemoteWindow::sendResize(bool force) {
    // at most 20 a second while dragging; the last one is always sent
    if (!force && GetTickCount64() - sentAt_ < 50) return;
    sentAt_ = GetTickCount64();
    app.send(M_WIN_RESIZE, ByteWriter().u32(info.wid).f32(wantW_).f32(wantH_).out);
}

void RemoteWindow::syncMods() {
    auto dn = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    pc_ = 0;
    if (app.test) return;
    if (dn(VK_SHIFT)) pc_ |= PC_SHIFT;
    if (dn(VK_LCONTROL)) pc_ |= PC_LCTRL;
    if (dn(VK_RCONTROL)) pc_ |= PC_RCTRL;
    if (dn(VK_LMENU)) pc_ |= PC_LALT;
    if (dn(VK_RMENU)) pc_ |= PC_RALT;
    if (app.win.held) pc_ |= PC_LWIN;
}

void RemoteWindow::key(WPARAM vk, LPARAM lp, bool dn) {
    if (vk == VK_PACKET || vk == VK_PROCESSKEY) return;  // text arrives as WM_CHAR
    uint16_t hid = hidFromScancode((uint8_t)(lp >> 16), lp & (1 << 24));
    if (hid && !altGr((UINT)vk, (lp >> 16) & 0xFF, hid, dn)) key(hid, dn);
}

// On keyboards with AltGr, right Alt can't double as a second Command key. Windows reports AltGr as Ctrl plus right
// Alt, so typing @ on a German keyboard would reach the Mac as Control-Command-Q, which locks it. Send what was typed
// instead.
bool RemoteWindow::altGr(UINT vk, UINT scan, uint16_t hid, bool dn) {
    HKL layout = app.layout ? app.layout : GetKeyboardLayout(0);
    if (hid == 0xE6 && dn && (altGr_ || hasAltGr(layout))) {
        if (!altGr_) key(0xE0, false);  // the Ctrl that came just before it wasn't really pressed
        altGr_ = true;
        return true;
    }
    if (!altGr_) return false;
    if (hid == 0xE6) {
        altGr_ = false;
        return true;
    }
    if (hid == 0xE0) return true;
    if (!dn || (hid >= 0xE0 && hid <= 0xE7)) return false;
    std::wstring s = altGrText(vk, scan, pc_ & PC_SHIFT, pc_ & PC_CAPS, layout);
    if (s.empty()) return false;
    app.front = 0;
    flushMove();
    app.send(M_TEXT, ByteWriter().u32(info.wid).str(narrow(s)).out);
    return true;
}

// Shortcuts about windows are done here, because the windows are here. The Mac would only change ones you can't see.
bool RemoteWindow::windowShortcut(uint16_t hid, uint16_t mods) {
    if (app.keys == KEYS_WINDOWS || (mods & ~MOD_CAPS) != MOD_COMMAND) return false;
    int min = app.test ? SW_SHOWMINNOACTIVE : SW_MINIMIZE;
    // Command-Space: Porthole's own app search
    if (hid == 0x2C)
        launcherShow(!app.test);
    else if (hid == 0x10)
        ShowWindow(hwnd, min);  // Command-M
    // Command-H
    else if (hid == 0x0B) {
        for (auto& [id, r] : app.windows)
            if (r->info.app == info.app && r->info.kind != WK_POPUP && !r->aside()) ShowWindow(r->hwnd, min);
    } else if (hid == 0x35) {  // Command-`: next window of this app
        auto i = app.windows.find(info.wid);
        if (i == app.windows.end()) return true;
        for (size_t n = app.windows.size(); --n > 0;) {
            if (++i == app.windows.end()) i = app.windows.begin();
            auto& r = *i->second;
            if (r.info.app == info.app && r.info.kind != WK_POPUP && !r.aside() && !IsIconic(r.hwnd)) {
                if (app.test)
                    SendMessageW(r.hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
                else
                    SetForegroundWindow(r.hwnd);
                break;
            }
        }
    } else
        return false;
    return true;
}

void RemoteWindow::key(uint16_t hid, bool dn) {
    uint16_t bit = hid == 0xE1 || hid == 0xE5 ? PC_SHIFT
                   : hid == 0xE0              ? PC_LCTRL
                   : hid == 0xE4              ? PC_RCTRL
                   : hid == 0xE2              ? PC_LALT
                   : hid == 0xE6              ? PC_RALT
                   : hid == 0xE3              ? PC_LWIN
                   : hid == 0xE7              ? PC_RWIN
                                              : 0;
    pc_ = (uint16_t)(dn ? pc_ | bit : pc_ & ~bit);
    pc_ = (uint16_t)((pc_ & ~PC_CAPS) | (!app.test && (GetKeyState(VK_CAPITAL) & 1) ? PC_CAPS : 0));
    MacKey k = translateKey(hid, pc_, terminal_, app.keys);
    if (!k.hid) return;
    if (dn && windowShortcut(k.hid, k.mods)) return;
    if (!dn) {
        auto i = down_.find(hid);
        if (i == down_.end()) return;
        k.hid = i->second;
        down_.erase(i);
    } else
        down_[hid] = k.hid;
    app.front = 0;
    flushMove();
    app.send(M_KEY, ByteWriter().u32(info.wid).u16(k.hid).u8(dn).u16(k.mods).out);
}

// Windows keeps the Windows key for itself unless a program asks for it first. Porthole only listens while a Mac window
// is in front. marks key presses Porthole hands back to Windows
static HHOOK winHook;
static const ULONG_PTR kOurs = 0x504F5254;

static void replay(std::initializer_list<std::pair<int, bool>> keys) {
    std::vector<INPUT> v;
    for (auto [vk, dn] : keys) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = (WORD)vk;
        i.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        i.ki.dwFlags = (dn ? 0 : KEYEVENTF_KEYUP) | (vk == VK_LWIN ? KEYEVENTF_EXTENDEDKEY : 0);
        i.ki.dwExtraInfo = kOurs;
        v.push_back(i);
    }
    SendInput((UINT)v.size(), v.data(), sizeof(INPUT));
}

static LRESULT CALLBACK onKey(int code, WPARAM w, LPARAM l) {
    auto* k = (KBDLLHOOKSTRUCT*)l;
    if (code != HC_ACTION || k->dwExtraInfo == kOurs || !app.active) return CallNextHookEx(nullptr, code, w, l);
    bool dn = w == WM_KEYDOWN || w == WM_SYSKEYDOWN, was = app.win.held;
    auto act = app.win.on((int)k->vkCode, dn, GetAsyncKeyState(VK_SHIFT) & 0x8000, app.keys, GetTickCount64());
    if (act == WinKey::PASS) return CallNextHookEx(nullptr, code, w, l);
    bool isWin = k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
    if (isWin ? was != app.win.held : true)
        PostMessageW(app.active->hwnd, WM_APP + 51, isWin && dn, isWin && k->vkCode == VK_RWIN ? 0xE7 : 0xE3);
    if (act == WinKey::START_MENU)
        replay({{VK_LWIN, true}, {VK_LWIN, false}});
    else if (act == WinKey::LOCK)
        LockWorkStation();
    else if (act == WinKey::TO_WINDOWS)
        replay({{VK_LWIN, true}, {(int)k->vkCode, true}, {(int)k->vkCode, false}, {VK_LWIN, false}});
    return 1;
}

void updateKeyHook() {
    bool want = app.active && !app.test && app.keys != KEYS_WINDOWS;
    if (want == !!winHook) return;
    if (want)
        winHook = SetWindowsHookExW(WH_KEYBOARD_LL, onKey, app.inst, 0);
    else {
        UnhookWindowsHookEx(winHook);
        winHook = nullptr;
        app.win = {};
    }
}

void setKeyStyle(KeyStyle s) {
    if (app.active) app.active->releaseKeys();
    app.keys = s;
    try {
        setSetting("keys", s == KEYS_MAC ? "mac" : s == KEYS_MAC_WIN ? "mac-win" : "windows");
    } catch (std::exception&) {}
    updateKeyHook();
}

void RemoteWindow::releaseKeys() {
    for (auto& [p, m] : down_) app.send(M_KEY, ByteWriter().u32(info.wid).u16(m).u8(0).u16(0).out);
    down_.clear();
    altGr_ = false;
    pc_ = 0;
}

void RemoteWindow::flushMove() {
    if (!hasPending_) return;
    hasPending_ = false;
    KillTimer(hwnd, T_MOVE);
    moveAt_ = GetTickCount64();
    app.send(M_MOUSE, ByteWriter()
                          .u32(info.wid)
                          .u8(MK_MOVE)
                          .u8(0)
                          .u8(0)
                          .u8(held_)
                          .f32(pending_.x)
                          .f32(pending_.y)
                          .u16(macMods(pc_, terminal_, app.keys))
                          .out);
}

void RemoteWindow::mouse(uint8_t kind, uint8_t btn, LPARAM lp) {
    if (kind != MK_MOVE) {
        app.win.used = true;
        app.front = 0;
    }
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    PointF2 m = toMac(p.x, p.y, pic_, info.w, info.h);
    if (kind == MK_MOVE) {
        if (!held_ && (p.x < pic_.x || p.y < pic_.y || p.x >= pic_.x + pic_.w || p.y >= pic_.y + pic_.h)) return;
        pending_ = m;
        hasPending_ = true;
        if (GetTickCount64() - moveAt_ >= 8)
            flushMove();
        else
            SetTimer(hwnd, T_MOVE, USER_TIMER_MINIMUM, nullptr);
        return;
    }
    flushMove();
    if (kind == MK_DOWN) {
        DWORD now = (DWORD)GetMessageTime();
        bool again = btn == lastBtn_ && now - downAt_ <= GetDoubleClickTime() &&
                     std::abs(p.x - downPt_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) &&
                     std::abs(p.y - downPt_.y) <= GetSystemMetrics(SM_CYDOUBLECLK);
        clicks_ = again ? (uint8_t)std::min(clicks_ + 1, 3) : 1;
        lastBtn_ = btn;
        downAt_ = now;
        downPt_ = p;
        if (!held_) SetCapture(hwnd);
        held_ |= 1 << btn;
    } else {
        if (!(held_ & (1 << btn))) return;
        held_ &= ~(1 << btn);
    }
    app.send(M_MOUSE, ByteWriter()
                          .u32(info.wid)
                          .u8(kind)
                          .u8(btn)
                          .u8(clicks_)
                          .u8(held_)
                          .f32(m.x)
                          .f32(m.y)
                          .u16(macMods(pc_, terminal_, app.keys))
                          .out);
    if (kind == MK_UP && !held_) ReleaseCapture();
}

void RemoteWindow::wheel(WPARAM wp, LPARAM lp, bool horiz) {
    app.win.used = true;
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(hwnd, &p);
    PointF2 m = toMac(p.x, p.y, pic_, info.w, info.h);
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    if (lines == 0 || lines > 20) lines = 3;
    float d = GET_WHEEL_DELTA_WPARAM(wp) / 120.0f * lines, dx = horiz ? -d : 0, dy = horiz ? 0 : d;
    if (!horiz && (pc_ & PC_SHIFT)) {
        dx = dy;
        dy = 0;
    }
    flushMove();
    app.send(M_SCROLL, ByteWriter()
                           .u32(info.wid)
                           .f32(m.x)
                           .f32(m.y)
                           .f32(dx)
                           .f32(dy)
                           .u16((uint16_t)(macMods(pc_, terminal_, app.keys) & ~MOD_SHIFT))
                           .out);
}

// The Mac app's own menu bar, as a Windows menu. With `manage`, a menu about the app and its windows, like the Dock's,
// with the menu bar inside it.
void RemoteWindow::showMenu(POINT at, int testPick, bool manage) {
    Menu m;
    HMENU top = m.h, root = top;
    if (manage) {
        appMenu(m, info.app);
        m.line();
        root = CreatePopupMenu();
        AppendMenuW(top, MF_STRING | MF_POPUP, (UINT_PTR)root, L"App menus");
    }
    auto it = app.menus.find(info.app);
    uint32_t serial = 0;
    size_t n = 0;
    if (it != app.menus.end()) {
        serial = it->second.serial;
        n = it->second.items.size();
        macMenu(root, it->second, 0, n);
    } else
        AppendMenuW(root, MF_STRING | MF_GRAYED, 0, L"Getting the app’s menus…");
    root = top;
    AppendMenuW(root, MF_SEPARATOR, 0, nullptr);
    HMENU kb = CreatePopupMenu();
    AppendMenuW(kb, MF_STRING, 10, L"Mac layout: Alt is ⌘, Windows key is ⌥");
    AppendMenuW(kb, MF_STRING, 11, L"Mac layout: Windows key is ⌘, Alt is ⌥");
    AppendMenuW(kb, MF_STRING, 12, L"Windows shortcuts: Ctrl acts as ⌘");
    CheckMenuRadioItem(kb, 10, 12, 10 + app.keys, MF_BYCOMMAND);
    AppendMenuW(root, MF_STRING | MF_POPUP, (UINT_PTR)kb, L"Keyboard");
    AppendMenuW(root, MF_STRING | (app.clipShared() ? MF_CHECKED : 0), 13, L"Share clipboard");
    AppendMenuW(root, MF_STRING, 1, L"Show Porthole");
    AppendMenuW(root, MF_STRING, 2, L"Hide window\tAlt+F4");
    AppendMenuW(root, MF_STRING | (app.ready && (info.flags & WF_CLOSABLE) ? 0 : MF_GRAYED), 3,
                L"Close window on the Mac");
    // also catches "no such item" (-1)
    HWND h = hwnd;
    uint32_t wid = info.wid;
    std::string id = info.app;
    int c = testPick;
    if (!app.test || manage)
        c = popupMenu(root, at, h);
    else if (GetMenuState(root, testPick, MF_BYCOMMAND) & (MF_GRAYED | MF_SEPARATOR))
        c = 0;
    // `this` may be gone by now, so only locals from here
    app.send(M_MENU_GET, ByteWriter().str(id).out);
    if (c >= (int)Menu::kBase) {
        if ((size_t)(c - Menu::kBase) < m.acts.size()) m.acts[c - Menu::kBase]();
    } else if (c == 1)
        launcherShow(true);
    else if (c == 2)
        app.hideWindow(wid);
    else if (c == 3)
        app.send(M_WIN_CLOSE, ByteWriter().u32(wid).out);
    else if (c >= 10 && c <= 12)
        setKeyStyle((KeyStyle)(c - 10));
    else if (c == 13) {
        try {
            setSetting("clipboard", app.clipShared() ? "off" : "on");
        } catch (std::exception&) {}
        app.pushClipboard();
    } else if (c >= 0x1000 && (size_t)(c - 0x1000) < n)
        app.send(M_MENU_PICK, ByteWriter().str(id).u32(serial).u32(c - 0x1000).out);
}

LRESULT CALLBACK RemoteWindow::proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) {
        auto* t = (RemoteWindow*)((CREATESTRUCTW*)l)->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)t);
        t->hwnd = h;
    }
    auto* t = (RemoteWindow*)GetWindowLongPtrW(h, GWLP_USERDATA);
    return t && t->hwnd ? t->handle(m, w, l) : DefWindowProcW(h, m, w, l);
}

LRESULT RemoteWindow::handle(UINT m, WPARAM w, LPARAM l) {
    HWND h = hwnd;
    switch (m) {
    case WM_FIRSTFRAME:
    case WM_TIMER:
        if (m == WM_TIMER && w == T_MOVE) {
            flushMove();
            return 0;
        }
        if (m == WM_TIMER && w == T_SETTLE) {
            if (sizing_) {
                sendResize(true);
                return 0;
            }
            KillTimer(h, T_SETTLE);
            sendResize(true);
            wantAt_ = GetTickCount64();
            SetTimer(h, 100, 950, nullptr);
            return 0;
        }
        if (m == WM_TIMER && w == 100) {
            KillTimer(h, 100);
            wantAt_ = 0;
            snapToMac();
            relayout();
            return 0;
        }
        if (m == WM_TIMER && w == T_OUTSIDE) {
            watchOutside();
            return 0;
        }
        KillTimer(h, T_SHOW);
        if (aside_) return 0;
        if (!shown_ && panel()) {
            shown_ = true;
            if (app.barKey.empty()) return 0;
            bool mine = app.test;
            if (!mine) {
                DWORD p = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &p);
                mine = p == GetCurrentProcessId();
            }
            // you've gone on to another program in the meantime
            if (!mine && app.barFront) {
                app.closeBar();
                return 0;
            }
            ShowWindow(h, app.test ? SW_SHOWNOACTIVATE : SW_SHOW);
            if (!app.test && !SetForegroundWindow(h)) SetTimer(h, T_OUTSIDE, 60, nullptr);
            return 0;
        }
        if (!shown_) {
            shown_ = true;
            bool batch = app.front && GetTickCount64() - app.frontAt < 3000,
                 mine = !batch || app.front == App::kFirst || app.front == info.wid;
            if (batch && app.front == App::kFirst) app.front = info.wid;
            bool quiet = app.test || info.kind == WK_POPUP || !mine;
            ShowWindow(h, quiet ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
            if (!quiet) SetForegroundWindow(h);
        }
        return 0;
    // tests pick a menu item without opening the menu on screen
    case WM_APP + 50:
        if (app.test) showMenu({}, (int)w);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(h, nullptr); return 0;
    case WM_ENTERSIZEMOVE: sizing_ = true; return 0;
    case WM_EXITSIZEMOVE: {
        sizing_ = false;
        if (wantAt_) SetTimer(h, T_SETTLE, 10, nullptr);
        relayout();
        RECT r;
        GetWindowRect(h, &r);
        if (!app.test && !IsZoomed(h)) try {
                setSetting("pos." + info.app, std::to_string(r.left) + "," + std::to_string(r.top));
            } catch (std::exception&) {}
        return 0;
    }
    case WM_SIZE: {
        bool min = w == SIZE_MINIMIZED;
        if (min != paused_) {
            paused_ = min;
            sendPause();
        }
        if (!min) sized();
        return 0;
    }
    case WM_MOVE:
        for (auto& [id, r] : app.windows)
            if (r->info.kind == WK_POPUP && r->info.parent == info.wid) r->placePopup();
        return 0;
    case WM_GETMINMAXINFO:
        // Windows won't let a window outgrow the screen. Tests run off-screen, on machines with very small ones.
        if (!app.test) break;
        ((MINMAXINFO*)l)->ptMaxTrackSize = {16000, 16000};
        return 0;
    case WM_DPICHANGED:
        if (panel()) {
            if (view_) startStream();
            return 0;
        }
        {
            auto* r = (RECT*)l;
            self_ = true;
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            self_ = false;
            setIcons();
            startStream();
            if (!sizing_) snapToMac();
            relayout();
            return 0;
        }
    case WM_MOUSEACTIVATE:
        if ((info.kind == WK_POPUP && !panel()) || app.test) return MA_NOACTIVATE;
        break;
    case WM_ACTIVATE:
        // a click anywhere else closes it
        if (info.app == kBarApp) {
            if (LOWORD(w) == WA_INACTIVE) app.closeBar();
            return 0;
        }
        if (LOWORD(w) != WA_INACTIVE) {
            if (app.away()) app.setAway(false, false);
            app.active = this;
            app.activeAt = GetTickCount64();
            updateKeyHook();
            syncMods();
            app.pushClipboard();
            if (!app.quiet) app.send(M_WIN_FOCUS, ByteWriter().u32(info.wid).out);
            auto i = app.menus.find(info.app);
            if (i == app.menus.end() || GetTickCount64() - i->second.at > 15000)
                app.send(M_MENU_GET, ByteWriter().str(info.app).out);
        } else {
            releaseKeys();
            if (app.active == this) {
                app.active = nullptr;
                app.activeAt = GetTickCount64();
                updateKeyHook();
            }
            // Esc closes an open Mac menu
            bool popup = false;
            for (auto& [id, r] : app.windows) popup |= r->info.kind == WK_POPUP && r->info.app == info.app;
            if (popup)
                for (uint8_t d : {1, 0}) app.send(M_KEY, ByteWriter().u32(info.wid).u16(0x29).u8(d).u16(0).out);
        }
        return 0;
    // `this` is gone now
    case WM_CLOSE:
        if (info.app == kBarApp) {
            app.closeBar();
            return 0;
        }
        app.hideWindow(info.wid);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            SetCursor(app.cursorHidden ? nullptr : app.cursor ? app.cursor : LoadCursor(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: mouse(MK_MOVE, 0, l); return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: mouse(MK_DOWN, 0, l); return 0;
    case WM_LBUTTONUP: mouse(MK_UP, 0, l); return 0;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK: mouse(MK_DOWN, 1, l); return 0;
    case WM_RBUTTONUP: mouse(MK_UP, 1, l); return 0;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK: mouse(MK_DOWN, 2, l); return 0;
    case WM_MBUTTONUP: mouse(MK_UP, 2, l); return 0;
    // back / forward
    case WM_XBUTTONDOWN:
        for (uint8_t d : {1, 0})
            app.send(M_KEY, ByteWriter()
                                .u32(info.wid)
                                .u16(GET_XBUTTON_WPARAM(w) == XBUTTON1 ? 0x2F : 0x30)
                                .u8(d)
                                .u16(MOD_COMMAND)
                                .out);
        return TRUE;
    case WM_CAPTURECHANGED:
        for (uint8_t b = 0; b < 3; b++)
            if (held_ & (1 << b)) {
                held_ &= ~(1 << b);
                app.send(M_MOUSE, ByteWriter()
                                      .u32(info.wid)
                                      .u8(MK_UP)
                                      .u8(b)
                                      .u8(clicks_)
                                      .u8(held_)
                                      .f32(pending_.x)
                                      .f32(pending_.y)
                                      .u16(0)
                                      .out);
            }
        return 0;
    case WM_MOUSEWHEEL: wheel(w, l, false); return 0;
    case WM_MOUSEHWHEEL: wheel(w, l, true); return TRUE;
    case WM_KEYDOWN:
        if (info.app == kBarApp) {
            if (w == VK_ESCAPE) app.closeBar();
            return 0;
        }
        key(w, l, true);
        return 0;
    case WM_KEYUP: key(w, l, false); return 0;
    // the Windows key, from onKey
    case WM_APP + 51: key((uint16_t)l, w); return 0;
    case WM_SYSKEYDOWN:
        if (info.app == kBarApp) break;
        if (w == VK_F4 || (w == VK_SPACE && app.keys != KEYS_MAC)) break;
        if (w == VK_F10 && !(l & (1 << 29))) {
            POINT p{0, 0};
            ClientToScreen(h, &p);
            showMenu(p);
            return 0;
        }
        key(w, l, true);
        return 0;
    case WM_SYSKEYUP:
        if (w == VK_F4 || (w == VK_SPACE && app.keys != KEYS_MAC) || (w == VK_F10 && !(l & (1 << 29)))) break;
        key(w, l, false);
        return 0;
    case WM_SYSCHAR:
        if (w == VK_SPACE && app.keys != KEYS_MAC) break;
        return 0;
    case WM_CHAR:
        if (info.app == kBarApp) return 0;
        {
            wchar_t c = (wchar_t)w;
            std::wstring s;
            if (IS_HIGH_SURROGATE(c)) {
                high_ = c;
                return 0;
            }
            if (IS_LOW_SURROGATE(c)) {
                s = {high_, c};
                high_ = 0;
            } else
                s = {c};
            if (c >= 32) app.send(M_TEXT, ByteWriter().u32(info.wid).str(narrow(s)).out);
            return 0;
        }
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        if (w == HTSYSMENU) {
            POINT p{0, 0};
            ClientToScreen(h, &p);
            showMenu(p);
            return 0;
        }
        break;
    case WM_NCRBUTTONUP:
        if (w == HTCAPTION || w == HTSYSMENU) {
            showMenu({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, 0, true);
            return 0;
        }
        break;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == SC_KEYMENU && l != VK_SPACE) return 0;
        break;
    }
    return DefWindowProcW(h, m, w, l);
}
