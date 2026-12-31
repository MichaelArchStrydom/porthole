#include "app.h"
#include "icons.h"
#include "remote_window.h"
#include "store.h"
#include "util.h"
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <utility>

App app;
static std::string g_openWhenReady;

static std::string pcName() {
    wchar_t b[256];
    DWORD n = 256;
    return GetComputerNameExW(ComputerNamePhysicalDnsHostname, b, &n) ? narrow(b) : "Windows PC";
}

static bool anyShown() {
    for (auto& [i, w] : app.windows)
        if (w->info.kind != WK_POPUP) return true;
    return false;
}

void maybeQuit() {
    if (!IsWindowVisible(app.launcher) && !anyShown() && !trayActive()) DestroyWindow(app.launcher);
}

void App::connect(const std::string& addr, uint16_t port) {
    disconnect();
    session = std::make_unique<Session>(launcher, ++sessionId, addr, port, loadIdentity(), pcName());
    launcherStatus("Connecting to " + addr + "…", false);
}

void App::disconnect() {
    ready = false;
    windows.clear();
    openApps.clear();
    stale.clear();
    hidden.clear();
    places.clear();
    idle.clear();
    menus.clear();
    apps.clear();
    desks.clear();
    list.clear();
    going = 0;
    bar.clear();
    power = {};
    frontApp.clear();
    frontName.clear();
    barKey.clear();
    barWant = -1;
    hostName.clear();
    session.reset();
    traySync();
}

void App::openApp(const std::string& id) {
    if (!ready) {
        g_openWhenReady = id;
        if (!session) {
            auto h = loadHosts();
            if (!h.empty())
                connect(h[0].addr, h[0].port);
            else
                launcherShow(true);
        }
        return;
    }
    bool shown = false;
    for (auto& [w, r] : windows)
        if (r->info.app == id && r->info.kind == WK_NORMAL && IsWindowVisible(r->hwnd)) {
            shown = true;
            if (!test) {
                if (IsIconic(r->hwnd)) ShowWindow(r->hwnd, SW_RESTORE);
                SetForegroundWindow(r->hwnd);
            }
        }
    // the Mac now names all its windows again, which brings hidden ones back
    front = shown ? 0 : kFirst;
    frontAt = GetTickCount64();
    std::erase_if(hidden, [&](auto& p) { return p.second == id; });
    idle.erase(id);
    openApps.insert(id);
    send(M_OPEN_APP, ByteWriter().str(id).u8(OPEN_EVERY_DESKTOP).out);
    if (auto* a = find(id); a && !shown) launcherStatus("Opening " + a->name + "…", false);
}

void App::onSession(SessionEvent& e) {
    switch (e.kind) {
    case Ev::PairCode:
        hostName = session->hostName;
        hostOs = session->hostOs;
        launcherPairing(e.text, e.msg.type);
        break;
    case Ev::Ready: {
        ready = true;
        hostName = session->hostName;
        hostOs = session->hostOs;
        auto hs = loadHosts();
        std::erase_if(hs, [&](auto& h) { return h.pub == session->hostKey; });
        hs.insert(hs.begin(), {session->hostKey, hostName, session->addr, session->port});
        try {
            saveHosts(hs);
        } catch (std::exception& x) {
            launcherStatus(x.what(), true);
        }
        launcherStatus("", false);
        send(M_LIST_APPS);
        barWatch(true);
        traySync();
        stale.clear();
        for (auto& [w, r] : windows) stale.insert(w);
        for (auto& a : openApps) watch(a);
        if (!stale.empty())
            SetTimer(launcher, 77, 4000, [](HWND h, UINT, UINT_PTR id, DWORD) {
                KillTimer(h, id);
                auto s = app.stale;
                app.stale.clear();
                if (app.ready)
                    for (auto w : s) app.removeWindow(w);
            });
        if (!g_openWhenReady.empty()) {
            std::string id = std::exchange(g_openWhenReady, "");
            openApp(id);
        }
        break;
    }
    // skip a message that is malformed or can't be carried out, keep the session
    case Ev::Message: try { onMessage(e.msg);
        } catch (std::exception& x) {
            OutputDebugStringA(x.what());
        }
        break;
    case Ev::Lost:
        ready = false;
        barKey.clear();
        traySync();
        for (auto& [w, r] : windows) r->setOffline(true);
        std::erase_if(windows, [](auto& p) { return p.second->info.kind == WK_POPUP; });
        launcherStatus("", false);
        break;
    case Ev::Failed: {
        std::string t = e.text;
        disconnect();
        launcherStatus(t, true);
        launcherShow(false);
        break;
    }
    }
}

void App::onMessage(Message& m) {
    ByteReader r(m.body);
    switch (m.type) {
    // which app is in front is often known before the apps are
    case M_APP: {
        AppInfo a;
        a.id = r.str();
        a.name = label(r.str(), 200);
        a.running = r.u8();
        if (a.id.empty() || a.id.size() > 255 || (apps.size() >= 4000 && !find(a.id))) break;
        if (auto* o = find(a.id)) {
            o->name = a.name;
            o->running = a.running;
        } else
            apps.push_back(a);
        if (a.id == frontApp) barWatch();
        launcherChanged();
        break;
    }
    case M_APP_ICON: {
        std::string id = r.str();
        if (auto* a = find(id)) {
            Bytes png = r.blob();
            uint32_t pw, ph;
            if (png.size() > (2u << 20) || !pngSize(png, pw, ph)) break;
            a->icon = std::move(png);
            launcherAppIcon(id);
            for (auto& [w, x] : windows)
                if (x->info.app == id) x->setIcons();
        }
        break;
    }
    case M_APPS_DONE: launcherChanged(); break;
    case M_DESKTOPS: onDesktops(r); break;
    case M_WINDOWS: onWindowList(r); break;
    case M_BAR: onBar(r); break;
    case M_BAR_PICTURE: onBarPicture(r); break;
    case M_POWER: onPower(r); break;
    case M_FRONT: onFront(r); break;
    case M_BAR_OPENED: onBarOpened(r); break;
    case M_WIN_OPEN: {
        WinInfo i;
        i.wid = r.u32();
        i.app = r.str();
        i.title = shorten(r.str(), 500);
        i.kind = r.u8();
        i.flags = r.u8();
        i.parent = r.u32();
        i.x = r.f32();
        i.y = r.f32();
        i.w = r.f32();
        i.h = r.f32();
        if (r.left() >= 4) i.radius = std::clamp(r.f32(), 0.0f, 100.0f);
        // panels only while one was asked for
        if (!(i.w > 0 && i.h > 0 && i.w < 20000 && i.h < 20000) || i.kind > WK_POPUP) break;
        bool panel = i.app == kBarApp;
        if (panel ? barKey.empty() || i.kind != WK_POPUP : !openApps.count(i.app)) break;
        // a menu always belongs to a window you can see
        if (!windows.count(i.wid) &&
            (windows.size() >= 200 || (i.kind == WK_POPUP && !(panel && !i.parent) && !windows.count(i.parent))))
            break;
        if (hidden.count(i.wid) || (i.kind == WK_POPUP && hidden.count(i.parent))) break;
        stale.erase(i.wid);
        launcherStatus("", false);
        if (auto w = windows.find(i.wid); w != windows.end()) {
            w->second->update(i.title, i.flags, i.x, i.y, i.w, i.h);
            w->second->startStream();
        } else
            windows[i.wid] = std::make_unique<RemoteWindow>(i);
        break;
    }
    case M_WIN_UPDATE: {
        uint32_t w = r.u32();
        std::string t = shorten(r.str(), 500);
        uint8_t f = r.u8();
        float x = r.f32(), y = r.f32(), ww = r.f32(), h = r.f32();
        if (auto i = windows.find(w); i != windows.end() && ww > 0 && h > 0 && ww < 20000 && h < 20000)
            i->second->update(t, f, x, y, ww, h);
        break;
    }
    case M_WIN_GONE: {
        uint32_t w = r.u32();
        hidden.erase(w);
        places.erase(w);
        removeWindow(w);
        break;
    }
    case M_CURSOR: {
        float hx = r.f32(), hy = r.f32(), w = r.f32(), h = r.f32();
        Bytes png = r.blob();
        if (!(w >= 0 && w <= 512 && h >= 0 && h <= 512 && std::fabs(hx) <= 512 && std::fabs(hy) <= 512)) break;
        cursorHidden = png.empty();
        if (!cursorHidden) {
            float s = active ? GetDpiForWindow(active->hwnd) / 96.f : 1;
            HCURSOR c =
                cursorFromPng(png, (int)std::lround(w * s), (int)std::lround(h * s), (int)(hx * s), (int)(hy * s));
            if (c) {
                std::swap(c, cursor);
                if (c) DestroyCursor(c);
            }
        }
        if (active) {
            POINT p;
            GetCursorPos(&p);
            if (WindowFromPoint(p) == active->hwnd)
                SendMessageW(active->hwnd, WM_SETCURSOR, (WPARAM)active->hwnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
        break;
    }
    case M_MENU: {
        std::string id = r.str();
        if (!find(id)) break;
        MenuData d;
        d.serial = r.u32();
        uint32_t n = std::min(r.u32(), 5000u);
        for (uint32_t i = 0; i < n; i++) {
            MenuItem x;
            x.depth = r.u8();
            x.flags = r.u8();
            x.title = shorten(r.str(), 300);
            x.shortcut = shorten(r.str(), 40);
            d.items.push_back(std::move(x));
        }
        d.at = GetTickCount64();
        menus[id] = std::move(d);
        launcherMenus(id);
        break;
    }
    case M_CLIP: {
        if (!clipShared()) break;
        if (test) {
            writeFileAtomic(dataDir() + L"\\clip.bin", m.body);
            break;
        }
        if (writeClipboard(launcher, unpackClip(m.body))) clipSeq = GetClipboardSequenceNumber();
        break;
    }
    case M_NOTICE: {
        r.u8();
        launcherStatus(shorten(r.str(), 500), true);
        launcherShow(false);
        break;
    }
    }
}

void App::setAway(bool lock, bool dark) {
    bool was = away();
    locked = lock;
    screenOff = dark;
    if (was != away()) {
        for (auto& [w, r] : windows) r->sendPause();
        if (away()) closeBar();
        barWatch();
    }
}

void App::stopApp(const std::string& id) {
    send(M_STOP_APP, ByteWriter().str(id).out);
    openApps.erase(id);
    idle.erase(id);
    std::erase_if(hidden, [&](auto& p) { return p.second == id; });
    launcherChanged();
}

void App::removeWindow(uint32_t w) {
    // it may go while Alt is still down, which would leave Command stuck on the Mac
    auto i = windows.find(w);
    if (i == windows.end()) return;
    i->second->releaseKeys();
    std::string id = i->second->info.app;
    auto dead = std::move(i->second);
    windows.erase(i);
    dead.reset();
    bool left = false;
    for (auto& [k, r] : windows) left |= r->info.app == id;
    // An app may close one window just before it opens the next, so wait a little before letting go of it.
    if (!left && openApps.count(id)) letGoSoon(id);
    if (id == kBarApp) barGone();
    launcherChanged();
    maybeQuit();
}

void App::letGoSoon(const std::string& id) {
    idle.insert(id);
    SetTimer(launcher, 78, 10000, [](HWND h, UINT, UINT_PTR t, DWORD) {
        KillTimer(h, t);
        std::set<std::string> live;
        for (auto& [k, r] : app.windows) live.insert(r->info.app);
        for (auto& a : std::exchange(app.idle, {}))
            if (!live.count(a)) app.stopApp(a);
    });
}

void App::hideWindow(uint32_t w) {
    auto i = windows.find(w);
    if (i == windows.end()) return;
    std::string id = i->second->info.app;
    std::vector<uint32_t> go;
    bool left = false;
    // its menus and dialogs first
    for (auto& [k, r] : windows)
        if (k != w && r->info.parent == w) go.push_back(k);
    go.push_back(w);
    for (auto& [k, r] : windows)
        left |= r->info.app == id && r->info.kind != WK_POPUP && std::find(go.begin(), go.end(), k) == go.end();
    for (auto k : go) {
        auto& r = *windows[k];
        r.releaseKeys();
        if (r.info.kind == WK_POPUP) continue;
        hidden[k] = id;
        if (IsIconic(r.hwnd) || IsZoomed(r.hwnd)) continue;
        RECT q;
        GetWindowRect(r.hwnd, &q);
        places[k] = {q.left, q.top};
        if (!test && r.info.kind == WK_NORMAL) try {
                setSetting("pos." + id, std::to_string(q.left) + "," + std::to_string(q.top));
            } catch (std::exception&) {}
    }
    // nothing of this app is left here, so the Mac can stop watching it
    if (left)
        for (auto k : go) send(M_WIN_PAUSE, ByteWriter().u32(k).u8(1).out);
    else
        stopApp(id);
    for (auto k : go) removeWindow(k);
}

bool App::clipShared() {
    return getSetting("clipboard", "on") == "on";
}

void App::pushClipboard() {
    if (test || !ready || !clipShared()) return;
    DWORD s = GetClipboardSequenceNumber();
    if (s == clipSeq) return;
    Clip c;
    ClipRead r = readClipboard(launcher, c);
    if (r == ClipRead::Busy) {
        SetTimer(launcher, kClipTimer, 150, nullptr);
        return;
    }
    clipSeq = s;
    if (r != ClipRead::Ok) return;
    if (!c.bitmap) {
        send(M_CLIP, packClip(c));
        return;
    }
    // a big screenshot takes a moment
    std::thread([h = c.bitmap, s, to = launcher] {
        Clip p;
        p.png = pictureToPng(h);
        DeleteObject(h);
        auto* b = new Bytes(packClip(p));
        if (b->empty() || !PostMessageW(to, WM_CLIPREADY, s, (LPARAM)b)) delete b;
    }).detach();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    // Keep other programs' add-ins (overlays, global hooks) out of this process: they would draw over the Mac windows
    // and could read what you type.
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY noHooks{};
    noHooks.DisableExtensionPoints = 1;
    SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &noHooks, sizeof noHooks);
    // If a hole in some decoder were ever used to break in, these leave it less to work with: no starting programs, no
    // code or fonts from elsewhere.
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY noKids{};
    noKids.NoChildProcessCreation = 1;
    SetProcessMitigationPolicy(ProcessChildProcessPolicy, &noKids, sizeof noKids);
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
    images.NoRemoteImages = images.NoLowMandatoryLabelImages = 1;
    SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof images);
    PROCESS_MITIGATION_FONT_DISABLE_POLICY fonts{};
    fonts.DisableNonSystemFonts = 1;
    SetProcessMitigationPolicy(ProcessFontDisablePolicy, &fonts, sizeof fonts);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    app.inst = inst;
    std::string open, addr;
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; i + 1 < n; i++) {
        if (!wcscmp(a[i], L"--open"))
            open = narrow(a[++i]);
        else if (!wcscmp(a[i], L"--connect"))
            addr = narrow(a[++i]);
    }
    LocalFree(a);
    wchar_t t[64];
    if (GetEnvironmentVariableW(L"PORTHOLE_TEST", t, 64) && swscanf(t, L"%d,%d", &app.testX, &app.testY) == 2)
        app.test = true;
    app.oneDesk = getSetting("view") == "one";
    {
        std::string k = getSetting("keys", "mac");
        app.keys = k == "windows" ? KEYS_WINDOWS : k == "mac-win" ? KEYS_MAC_WIN : KEYS_MAC;
    }
    // a copy with its own data, for tests
    if (app.test && GetEnvironmentVariableW(L"PORTHOLE_LAYOUT", t, 64))
        app.layout = LoadKeyboardLayoutW(t, KLF_NOTELLSHELL);
    app.apart = GetEnvironmentVariableW(L"PORTHOLE_HOME", t, 64) != 0;
    if (!app.test && !app.apart) {
        CreateMutexW(nullptr, FALSE, L"Local\\PortholeViewer");
        if (GetLastError() == ERROR_ALREADY_EXISTS)
            if (HWND h = FindWindowW(L"PortholeLauncher", nullptr)) {
                DWORD pid;
                GetWindowThreadProcessId(h, &pid);
                AllowSetForegroundWindow(pid);
                COPYDATASTRUCT c{0x504F, (DWORD)open.size(), open.data()};
                SendMessageW(h, WM_COPYDATA, 0, (LPARAM)&c);
                return 0;
            }
    }
    DWORD light = 0, sz = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &sz);
    app.dark = !light;
    netInit();
    iconsInit();
    RemoteWindow::registerClass();
    if (!createLauncher()) return 1;
    auto hosts = loadHosts();
    if (!addr.empty()) {
        uint16_t p = kPort;
        if (auto c = addr.rfind(':'); c != addr.npos) {
            p = (uint16_t)atoi(addr.c_str() + c + 1);
            addr.resize(c);
        }
        app.connect(addr, p);
    } else if (!hosts.empty())
        app.connect(hosts[0].addr, hosts[0].port);
    if (!open.empty())
        g_openWhenReady = open;
    else
        launcherShow(true);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        wchar_t cls[32] = L"";
        bool raw = false;
        if (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) {
            GetClassNameW(m.hwnd, cls, 32);
            raw = !wcscmp(cls, L"PortholeRemoteWindow") && m.wParam != VK_PACKET && m.wParam != VK_PROCESSKEY;
        }
        if (!raw) TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    app.disconnect();
    return 0;
}
