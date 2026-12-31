// The Mac's menu bar on the PC: what's in it, icons in the system tray, and the panels its items open.
#include "app.h"
#include "icons.h"
#include "remote_window.h"
#include "store.h"
#include "util.h"
#include <shellapi.h>
#include <algorithm>
#include <utility>

// ---- settings
static std::string safeKey(const std::string& k) {
    std::string r;
    for (char c : k.substr(0, 100)) r += isalnum((unsigned char)c) || c == '.' || c == '-' || c == '#' ? c : '_';
    return r;
}

std::string barOption(const std::string& n) {
    static const std::map<std::string, std::vector<std::string>> all = {{"place", {"top", "bottom", "off"}},
                                                                        {"look", {"icons", "both", "names"}},
                                                                        {"menus", {"on", "off"}},
                                                                        {"battery", {"both", "percent", "picture"}},
                                                                        {"tray", {"percent", "picture"}}};
    auto& v = all.at(n);
    std::string s = getSetting("bar." + n);
    return std::find(v.begin(), v.end(), s) != v.end() ? s : v[0];
}

void setBarOption(const std::string& n, const std::string& v) {
    try {
        setSetting("bar." + n, v);
    } catch (std::exception&) {}
    app.barWatch();
    traySync();
    launcherBar("");
}

// everything is on the page and two things are in the tray until you choose otherwise
bool barShown(const std::string& key, bool tray) {
    // far too small to read there, and Windows has its own
    if (tray && key == kClock) return false;
    return getSetting((tray ? "bar.t." : "bar.p.") + safeKey(key),
                      !tray || key == kBattery || key == "com.apple.menuextra.controlcenter" ? "1" : "0") == "1";
}

void showBar(const std::string& key, bool tray, bool on) {
    try {
        setSetting((tray ? "bar.t." : "bar.p.") + safeKey(key), on ? "1" : "0");
    } catch (std::exception&) {}
    app.barWatch();
    traySync();
    launcherBar("");
    if (tray && !on) maybeQuit();
}

// ---- what the Mac reports
const BarItem* App::barItem(const std::string& key) {
    for (auto& i : bar)
        if (i.key == key) return &i;
    return nullptr;
}

// The battery is worth showing even if the Mac's own menu bar doesn't.
static void addBattery() {
    bool own = app.barItem(kBattery);
    if (!own && app.power.percent >= 0) {
        BarItem b;
        b.key = kBattery;
        b.name = "Battery";
        app.bar.push_back(b);
    } else if (own && app.power.percent < 0)
        std::erase_if(app.bar, [](auto& i) { return i.key == kBattery && !i.press; });
}

void App::onBar(ByteReader& r) {
    float h = r.f32();
    uint32_t n = r.u32();
    if (n > 200 || !(h >= 10 && h <= 100)) return;
    std::vector<BarItem> v;
    for (uint32_t k = 0; k < n; k++) {
        BarItem i;
        i.key = r.str();
        i.name = label(r.str(), 100);
        i.detail = label(r.str(), 200);
        i.app = r.str();
        i.press = r.u8();
        i.w = r.f32();
        if (i.key.empty() || i.key.size() > 200 || !(i.w >= 0 && i.w <= 1200) ||
            std::any_of(v.begin(), v.end(), [&](auto& x) { return x.key == i.key; }))
            continue;
        if (i.name.empty()) i.name = "Item";
        if (auto* o = barItem(i.key)) i.png = o->png;
        v.push_back(std::move(i));
    }
    bar = std::move(v);
    barHeight = h;
    addBattery();
    traySync();
    launcherChanged();
}

void App::onBarPicture(ByteReader& r) {
    std::string key = r.str();
    Bytes png = r.blob();
    uint32_t w, h;
    if (png.size() > (512u << 10) || !pngSize(png, w, h) || w > 2048 || h > 256) return;
    for (auto& i : bar)
        if (i.key == key) {
            i.png = std::move(png);
            traySync();
            launcherBar(key);
            return;
        }
}

void App::onPower(ByteReader& r) {
    PowerInfo p;
    int pc = r.u8();
    uint8_t f = r.u8();
    int m = r.u16();
    if (pc <= 100) {
        p.percent = pc;
        p.charging = f & 1;
        p.plugged = f & 2;
        p.saving = f & 4;
        p.minutes = m == 0xFFFF ? -1 : m;
    }
    power = p;
    addBattery();
    traySync();
    launcherChanged();
}

void App::onFront(ByteReader& r) {
    std::string id = r.str(), name = label(r.str(), 100);
    if (id.size() > 255) return;
    frontApp = id;
    frontName = name;
    barWatch();
    launcherChanged();
}

// Something in a panel, such as "Battery Settings…", opened an app on the Mac: show it here too.
void App::onBarOpened(ByteReader& r) {
    std::string id = r.str();
    if (barAsked && find(id)) {
        barAsked = 0;
        openApp(id);
    }
}

std::string App::barText(const BarItem& i, bool full) {
    if (i.key == kClock) return i.detail.empty() ? i.name : i.detail;
    if (i.key == kBattery && power.percent >= 0) {
        std::string s = std::to_string(power.percent) + "%";
        if (!full) return s;
        s = i.name + " " + s +
            (power.charging  ? ", charging"
             : power.plugged ? ", plugged in"
                             : "") +
            (power.saving ? ", low power mode" : "");
        if (int m = power.minutes; m > 0)
            s += ", " + (m >= 60 ? std::to_string(m / 60) + " h " : "") + std::to_string(m % 60) + " min " +
                 (power.charging ? "until full" : "left");
        return s;
    }
    if (full) return i.detail.empty() ? i.name : i.name + ", " + i.detail;
    return i.name;
}

void App::barWatch(bool again) {
    // until the Mac has said what there is
    int want = 0;
    bool page = launcherVisible() && barOption("place") != "off", tray = false;
    for (auto& i : bar) tray |= barShown(i.key, true);
    if (bar.empty()) tray = true;
    if (ready && !away()) {
        if (page || tray) want = BAR_ITEMS | BAR_POWER;
        if (page && barOption("menus") == "on") want |= BAR_FRONT;
    }
    if (again) barWant = -1;
    if (ready && want != barWant) {
        barWant = want;
        send(M_BAR_WATCH, {(uint8_t)want});
    }
    if ((want & BAR_FRONT) && find(frontApp)) {
        static std::string asked;
        static ULONGLONG at;
        auto m = menus.find(frontApp);
        if (m == menus.end() && (asked != frontApp || GetTickCount64() - at > 5000)) {
            asked = frontApp;
            at = GetTickCount64();
            send(M_MENU_GET, ByteWriter().str(frontApp).out);
        }
    }
}

// ---- panels
static bool ours(HWND h) {
    DWORD p = 0;
    GetWindowThreadProcessId(h, &p);
    return p == GetCurrentProcessId();
}

void App::pressBar(const std::string& key, RECT at, bool right) {
    // the same click has just closed it
    auto* i = barItem(key);
    if (!i || !ready || (!i->press && !right)) return;
    if (key == barShut && GetTickCount64() - barShutAt < 600) {
        barShut.clear();
        return;
    }
    closeBar();
    barShut.clear();
    barKey = key;
    barAt = at;
    barAsked = GetTickCount64();
    barFront = ours(GetForegroundWindow());
    send(M_BAR_PRESS, ByteWriter().str(key).u8(right).out);
    launcherChanged();
    // some items only do something, and open nothing
    SetTimer(launcher, 83, 5000, [](HWND h, UINT, UINT_PTR t, DWORD) {
        KillTimer(h, t);
        for (auto& [w, r] : app.windows)
            if (r->info.app == kBarApp) return;
        app.barKey.clear();
        launcherChanged();
    });
}

void App::closeBar() {
    if (barKey.empty()) return;
    barShut = std::exchange(barKey, "");
    barShutAt = GetTickCount64();
    send(M_BAR_CLOSE);
    for (auto& [w, r] : windows)
        if (r->info.app == kBarApp) ShowWindow(r->hwnd, SW_HIDE);
    launcherChanged();
}

// the last of its windows has closed
void App::barGone() {
    for (auto& [w, r] : windows)
        if (r->info.app == kBarApp) return;
    barKey.clear();
    launcherChanged();
}

void barMenu(Menu& m, const std::string& key, RECT at, bool tray) {
    auto* i = app.barItem(key);
    if (!i) return;
    m.add(shorten(app.barText(*i, true), 120), nullptr, MF_GRAYED);
    m.line();
    if (i->press) m.add("Open", [key, at] { app.pressBar(key, at); }, app.ready ? 0 : MF_GRAYED);
    if (i->press && i->app.rfind("com.apple.", 0) != 0)
        m.add("Right-click it on the Mac", [key, at] { app.pressBar(key, at, true); }, app.ready ? 0 : MF_GRAYED);
    m.line();
    bool p = barShown(key, false), t = barShown(key, true);
    m.add("Show on the Porthole page", [key, p] { showBar(key, false, !p); }, p ? MF_CHECKED : 0);
    if (key != kClock) m.add("Show in the system tray", [key, t] { showBar(key, true, !t); }, t ? MF_CHECKED : 0);
    m.add("Menu bar settings…", [] { launcherSettings(); });
    if (tray) {
        m.line();
        m.add("Show Porthole", [] { launcherShow(true); });
        m.add("Quit Porthole", [] { DestroyWindow(app.launcher); });
    }
}

void macMenu(HMENU root, const MenuData& d, size_t from, size_t to) {
    std::vector<HMENU> st{root};
    auto& v = d.items;
    to = std::min(to, v.size());
    if (from >= to) return;
    size_t base = v[from].depth;
    for (size_t i = from; i < to; i++) {
        auto& m = v[i];
        size_t depth = std::min<size_t>(m.depth > base ? m.depth - base : 0, st.size() - 1);
        st.resize(depth + 1);
        HMENU h = st.back();
        if (m.flags & MI_SEPARATOR) {
            AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
            continue;
        }
        std::wstring t;
        for (wchar_t c : widen(m.title)) {
            t += c;
            if (c == L'&') t += c;
        }
        if (!m.shortcut.empty()) t += L"\t" + widen(m.shortcut);
        UINT f = MF_STRING | (m.flags & MI_ENABLED ? 0 : MF_GRAYED) | (m.flags & MI_CHECKED ? MF_CHECKED : 0);
        if (m.flags & MI_SUBMENU) {
            HMENU s = CreatePopupMenu();
            AppendMenuW(h, f | MF_POPUP, (UINT_PTR)s, t.c_str());
            st.push_back(s);
        } else
            AppendMenuW(h, f, 0x1000 + i, t.c_str());
    }
}

// ---- the system tray
namespace {
struct Tray {
    UINT id = 0;
    std::string look;
    std::wstring tip;
    HICON icon = nullptr;
};

std::map<std::string, Tray> tray;
HWND trayWnd = nullptr;
UINT restarted = 0;
constexpr UINT WM_TRAY = WM_APP + 60;

RECT whereIs(UINT id) {
    if (app.test) return {app.testX + 1200, app.testY + 1000, app.testX + 1224, app.testY + 1024};
    RECT r{};
    NOTIFYICONIDENTIFIER n{};
    n.cbSize = sizeof n;
    n.hWnd = trayWnd;
    n.uID = id;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&n, &r)) && r.right > r.left) return r;
    POINT p;
    GetCursorPos(&p);
    return {p.x - 8, p.y - 8, p.x + 8, p.y + 8};
}

LRESULT CALLBACK trayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // Explorer restarted, and forgot every icon
    if (m == restarted && restarted) {
        for (auto& [k, t] : tray) {
            if (t.icon) DestroyIcon(t.icon);
        }
        tray.clear();
        traySync();
        return 0;
    }
    if (m == WM_SETTINGCHANGE || m == WM_DPICHANGED || m == WM_DISPLAYCHANGE) traySync();
    if (m != WM_TRAY) return DefWindowProcW(h, m, w, l);
    std::string key;
    for (auto& [k, t] : tray)
        if (t.id == HIWORD(l)) key = k;
    if (key.empty()) return 0;
    UINT e = LOWORD(l);
    RECT at = whereIs(HIWORD(l));
    // Windows only lets the program you're using bring a window to the front, so become that first.
    if (e == NIN_SELECT || e == NIN_KEYSELECT) {
        if (!app.test) SetForegroundWindow(h);
        auto* i = app.barItem(key);
        if (i && i->press && app.ready)
            app.pressBar(key, at);
        else
            launcherShow(true);
    } else if (e == WM_CONTEXTMENU) {
        app.closeBar();
        if (!app.test) SetForegroundWindow(h);
        Menu m2;
        barMenu(m2, key, at, true);
        m2.run({(short)LOWORD(w), (short)HIWORD(w)}, h);
    }
    return 0;
}

void put(DWORD what, Tray& t) {
    if (app.test) return;
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = trayWnd;
    n.uID = t.id;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = t.icon;
    wcsncpy(n.szTip, t.tip.c_str(), 127);
    Shell_NotifyIconW(what, &n);
    if (what == NIM_ADD) {
        n.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &n);
    }
}
}  // namespace

bool trayActive() {
    return !tray.empty();
}

void trayEnd() {
    for (auto& [k, t] : tray) {
        put(NIM_DELETE, t);
        if (t.icon) DestroyIcon(t.icon);
    }
    tray.clear();
    if (trayWnd) DestroyWindow(std::exchange(trayWnd, nullptr));
}

void traySync() {
    if (!trayWnd) {
        WNDCLASSW c{};
        c.lpfnWndProc = trayProc;
        c.hInstance = app.inst;
        c.lpszClassName = L"PortholeTray";
        RegisterClassW(&c);
        restarted = RegisterWindowMessageW(L"TaskbarCreated");
        trayWnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"PortholeTray", L"Porthole", WS_POPUP, 0, 0, 0, 0, nullptr,
                                  nullptr, app.inst, nullptr);
        if (!trayWnd) return;
    }
    DWORD light = 0, sz = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &sz);
    COLORREF ink = light ? RGB(26, 26, 28) : RGB(255, 255, 255);
    if (!app.ready) ink = light ? RGB(150, 150, 152) : RGB(130, 130, 134);
    HWND bar = app.test ? nullptr : FindWindowW(L"Shell_TrayWnd", nullptr);
    UINT dpi = bar ? GetDpiForWindow(bar) : 96;
    int n = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    bool number = barOption("tray") == "percent";
    std::set<std::string> keep;
    std::set<UINT> used;
    for (auto& [k, t] : tray) used.insert(t.id);
    for (auto& i : app.bar)
        if (barShown(i.key, true)) {
            bool cell = i.key == kBattery && app.power.percent >= 0;
            if (!cell && i.png.empty()) {
                if (tray.count(i.key)) keep.insert(i.key);
                continue;
            }
            keep.insert(i.key);
            auto& t = tray[i.key];
            bool fresh = !t.id;
            // Windows remembers by this number whether you dragged the icon out of the hidden ones, so it has to be the
            // same every time.
            if (fresh) {
                uint32_t f = 2166136261u;
                for (unsigned char c : i.key) f = (f ^ c) * 16777619u;
                t.id = 0x100 + f % 0xF000;
                while (used.count(t.id)) t.id++;
                used.insert(t.id);
            }
            std::string look = std::to_string(n) + "." + std::to_string(ink) + "." +
                               (cell ? std::to_string(app.power.percent) + (app.power.charging ? "c" : "") +
                                           (app.power.saving ? "s" : "") + (number ? "n" : "p")
                                     : hex(sha256(i.png.data(), i.png.size()).data(), 32));
            std::string tip = app.barText(i, true) + (app.ready ? "" : " (reconnecting…)") + "\n" + app.hostName;
            std::wstring wt = widen(shorten(tip, 120));
            if (!fresh && look == t.look && wt == t.tip) continue;
            if (look != t.look) {
                HICON h = cell ? batteryIcon(app.power.percent, app.power.charging, app.power.saving, number, ink, n)
                               : barIcon(i.png, ink, n);
                if (t.icon) DestroyIcon(t.icon);
                t.icon = h;
                t.look = look;
            }
            t.tip = wt;
            put(fresh ? NIM_ADD : NIM_MODIFY, t);
        }
    for (auto i = tray.begin(); i != tray.end();)
        if (keep.count(i->first))
            ++i;
        else {
            put(NIM_DELETE, i->second);
            if (i->second.icon) DestroyIcon(i->second.icon);
            i = tray.erase(i);
        }
    if (app.test) {
        std::string s;
        for (auto& [k, t] : tray) {
            std::string tip = narrow(t.tip);
            std::replace(tip.begin(), tip.end(), '\n', '|');
            s += std::to_string(t.id) + "\t" + k + "\t" + tip + "\t" + t.look + "\n";
        }
        try {
            writeFileAtomic(dataDir() + L"\\tray.txt", Bytes(s.begin(), s.end()));
        } catch (std::exception&) {}
    }
}
