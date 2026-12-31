// The Mac's desktops, the list of everything open on them, and the Dock-style menus for apps and desktops.
#include "app.h"
#include "remote_window.h"
#include "store.h"
#include "util.h"
#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

static std::string safe(const std::string& s) {
    std::string r;
    for (char c : s.substr(0, 64)) r += isalnum((unsigned char)c) || c == '-' ? c : '_';
    return r;
}

static std::string nameKey(const Desk& d) {
    return "desk." + hex(app.session ? app.session->hostKey.data() : Key32{}.data(), 4) + "." + safe(d.key);
}

static void remember(const std::string& k, const std::string& v) {
    try {
        setSetting(k, v);
    } catch (std::exception&) {}
}

// ---- what is where
const WinItem* App::item(uint32_t wid) {
    for (auto& i : list)
        if (i.wid == wid) return &i;
    return nullptr;
}

const Desk* App::desk(uint64_t id) {
    for (auto& d : desks)
        if (d.id == id) return &d;
    return nullptr;
}

bool App::onView(const std::vector<uint64_t>& on) {
    if (!oneDesk || desks.empty() || on.empty()) return true;
    for (auto id : on)
        if (going ? id == going : desk(id) && desk(id)->showing) return true;
    return false;
}

bool App::inView(const WinInfo& w) {
    if (w.app == kBarApp) return true;
    if (w.kind != WK_NORMAL)
        if (auto p = windows.find(w.parent); p != windows.end()) return !p->second->aside();
    auto* i = item(w.wid);
    return !i || onView(i->on);
}

std::string App::deskName(const Desk& d) {
    if (auto s = getSetting(nameKey(d)); !s.empty()) return s;
    if (d.full) {
        for (auto& i : list)
            if (i.on == std::vector<uint64_t>{d.id})
                if (auto* a = find(i.app)) return a->name + " (full screen)";
        return "Full screen";
    }
    int n = 0;
    for (auto& x : desks) {
        n += !x.full;
        if (x.id == d.id) break;
    }
    return "Desktop " + std::to_string(n);
}

bool App::deskNamed(const Desk& d) {
    return !getSetting(nameKey(d)).empty();
}

void App::renameDesk(uint64_t id, const std::string& name) {
    auto* d = desk(id);
    if (!d) return;
    std::string n = label(name, 60);
    while (!n.empty() && n.back() == ' ') n.pop_back();
    while (!n.empty() && n[0] == ' ') n.erase(0, 1);
    if (n != getSetting(nameKey(*d))) remember(nameKey(*d), n);
    launcherChanged();
}

void App::onDesktops(ByteReader& r) {
    std::vector<Desk> v;
    uint32_t n = r.u32();
    if (n > 200) return;
    for (uint32_t k = 0; k < n; k++) {
        Desk d;
        d.id = r.u64();
        d.key = shorten(r.str(), 100);
        uint8_t f = r.u8();
        d.showing = f & 1;
        d.full = f & 2;
        v.push_back(d);
    }
    desks = std::move(v);
    if (going && desk(going) && desk(going)->showing) going = 0;
    applyView();
    launcherChanged();
}

void App::onWindowList(ByteReader& r) {
    std::vector<WinItem> v;
    uint32_t n = r.u32();
    if (n > 2000) return;
    for (uint32_t k = 0; k < n; k++) {
        WinItem i;
        i.wid = r.u32();
        i.app = r.str();
        i.title = label(r.str(), 300);
        i.minimized = r.u8();
        for (uint8_t c = r.u8(); c; c--) i.on.push_back(r.u64());
        v.push_back(std::move(i));
    }
    list = std::move(v);
    applyView();
    launcherChanged();
}

// With one desktop at a time, windows from the others are set aside: still open here, just not visible.
void App::applyView() {
    quiet = true;
    bool any = false, all = windows.empty();
    for (bool popups : {false, true})
        for (auto& [w, r] : windows)
            if ((r->info.kind != WK_NORMAL) == popups) {
                r->setAside(!inView(r->info));
                any |= !r->aside();
            }
    // otherwise there'd be no way back
    quiet = false;
    if (!any && !all && !IsWindowVisible(launcher)) launcherShow(false);
}

void App::setView(uint64_t id) {
    oneDesk = id != 0;
    remember("view", id ? "one" : "all");
    going = 0;
    if (id) goDesk(id);
    applyView();
    launcherChanged();
}

void App::goDesk(uint64_t id) {
    auto* d = desk(id);
    if (!d || d->showing) return;
    going = id;
    send(M_GO_DESKTOP, ByteWriter().u64(id).out);
    // it didn't happen: show what the Mac shows
    SetTimer(launcher, 80, 4000, [](HWND h, UINT, UINT_PTR t, DWORD) {
        KillTimer(h, t);
        if (app.going) {
            app.going = 0;
            app.applyView();
            launcherChanged();
        }
    });
}

// ---- opening particular windows
void App::watch(const std::string& id) {
    openApps.insert(id);
    send(M_OPEN_APP, ByteWriter().str(id).u8(OPEN_WATCH | OPEN_EVERY_DESKTOP).out);
}

void App::hideOthers(const std::string& id) {
    for (auto& i : list)
        if (i.app == id && !windows.count(i.wid)) hidden[i.wid] = id;
}

static void raise(RemoteWindow& w, bool activate) {
    if (app.test) return;
    if (IsIconic(w.hwnd)) ShowWindow(w.hwnd, activate ? SW_RESTORE : SW_SHOWNOACTIVATE);
    if (activate)
        SetForegroundWindow(w.hwnd);
    else
        SetWindowPos(w.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void App::showSome(const std::string& id, std::vector<uint32_t> want) {
    if (want.empty()) return;
    idle.erase(id);
    hideOthers(id);
    front = 0;
    bool need = !openApps.count(id);
    std::vector<RemoteWindow*> here;
    for (auto w : want) {
        hidden.erase(w);
        if (auto i = windows.find(w); i != windows.end())
            here.push_back(i->second.get());
        else
            need = true;
    }
    if (auto* i = item(want[0]); i && !onView(i->on)) setView(i->on[0]);
    if (need) {
        front = want.size() == 1 ? want[0] : kFirst;
        frontAt = GetTickCount64();
        watch(id);
        if (auto* a = find(id); a && here.empty()) launcherStatus("Opening " + a->name + "…", false);
    }
    // the Mac brings it back out of the Dock
    if (auto* i = item(want[0]); i && i->minimized && !windows.count(want[0]))
        send(M_WIN_FOCUS, ByteWriter().u32(want[0]).out);
    for (size_t k = here.size(); k--;) raise(*here[k], k == 0 && !need);
    launcherChanged();
}

std::vector<const WinItem*> App::windowsOf(const std::string& id, uint64_t on) {
    std::vector<const WinItem*> v;
    for (auto& i : list)
        if (i.app == id && (!on || std::find(i.on.begin(), i.on.end(), on) != i.on.end())) v.push_back(&i);
    std::stable_sort(v.begin(), v.end(),
                     [](auto* a, auto* b) { return _stricmp(a->title.c_str(), b->title.c_str()) < 0; });
    return v;
}

void App::showWindows(const std::string& id, uint64_t on) {
    std::vector<uint32_t> w;
    for (auto* i : windowsOf(id, on))
        if (!i->minimized) w.push_back(i->wid);
    if (w.empty())
        for (auto* i : windowsOf(id, on)) {
            w.push_back(i->wid);
            break;
        }
    if (w.empty())
        openApp(id);
    else
        showSome(id, w);
}

void App::hideApp(const std::string& id) {
    std::vector<uint32_t> go;
    for (auto& [w, r] : windows)
        if (r->info.app == id && r->info.kind != WK_POPUP) go.push_back(w);
    for (auto w : go) hideWindow(w);
    if (openApps.count(id)) stopApp(id);
}

void App::quitApp(const std::string& id, bool force) {
    // so that a question such as "Save changes?" shows up here
    if (!openApps.count(id)) {
        hideOthers(id);
        watch(id);
        letGoSoon(id);
    }
    send(M_QUIT_APP, ByteWriter().str(id).u8(force).out);
}

// ---- menus
void Menu::add(const std::string& t, std::function<void()> go, UINT flags) {
    std::wstring w;
    for (wchar_t c : widen(t)) {
        w += c;
        if (c == L'&') w += c;
    }
    AppendMenuW(h, MF_STRING | flags, go ? kBase + acts.size() : 0, w.c_str());
    if (go) acts.push_back(std::move(go));
    any = true;
}

void Menu::line() {
    if (any) AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
    any = false;
}

// Tests can't open a menu on screen: they read what is in it from menu.txt, and pick by writing the start of an item's
// text to pick.txt.
static void dump(HMENU h, int depth, std::string& out, const std::string& pick, int& c) {
    for (int i = 0, n = GetMenuItemCount(h); i < n; i++) {
        wchar_t b[400] = L"";
        GetMenuStringW(h, i, b, 400, MF_BYPOSITION);
        UINT s = GetMenuState(h, i, MF_BYPOSITION);
        std::string t = narrow(b);
        HMENU sub = GetSubMenu(h, i);
        out +=
            std::string(depth * 2, ' ') +
            (!sub && (s & MF_SEPARATOR) ? "---"
                                        : ((s & MF_CHECKED) ? "[x] " : "") + t + ((s & MF_GRAYED) ? " (grey)" : "")) +
            "\n";
        if (sub)
            dump(sub, depth + 1, out, pick, c);
        else if (!c && !pick.empty() && t.rfind(pick, 0) == 0 && !(s & MF_GRAYED))
            c = (int)GetMenuItemID(h, i);
    }
}

int popupMenu(HMENU h, POINT at, HWND owner) {
    if (!app.test) return TrackPopupMenuEx(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, owner, nullptr);
    std::string out, pick;
    int c = 0;
    {
        std::ifstream f((dataDir() + L"\\pick.txt").c_str(), std::ios::binary);
        pick.assign(std::istreambuf_iterator<char>(f), {});
    }
    DeleteFileW((dataDir() + L"\\pick.txt").c_str());
    dump(h, 0, out, pick, c);
    try {
        writeFileAtomic(dataDir() + L"\\menu.txt", Bytes(out.begin(), out.end()));
    } catch (std::exception&) {}
    return c;
}

void Menu::run(POINT at, HWND owner) {
    int c = popupMenu(h, at, owner);
    auto go = c >= (int)kBase && (size_t)(c - kBase) < acts.size() ? acts[c - kBase] : nullptr;
    if (go) go();
    launcherChanged();
}

static std::string brief(std::string t) {
    if (t.size() <= 80) return t;
    return shorten(t, 77) + "…";
}

// Like right-clicking an app in the Dock: its windows, then what you can do with it.
void appMenu(Menu& m, const std::string& id) {
    auto* a = app.find(id);
    if (!a) return;
    std::string name = a->name;
    auto all = app.windowsOf(id, 0);
    bool shown = false;
    for (auto& [w, r] : app.windows) shown |= r->info.app == id && r->info.kind != WK_POPUP;
    std::vector<std::pair<std::string, std::vector<const WinItem*>>> groups;
    auto put = [&](const std::string& g, const WinItem* i) {
        for (auto& x : groups)
            if (x.first == g) {
                x.second.push_back(i);
                return;
            }
        groups.push_back({g, {i}});
    };
    for (auto& d : app.desks)
        for (auto* i : all)
            if (i->on.size() == 1 && i->on[0] == d.id) put(app.deskName(d), i);
    for (auto* i : all)
        if (i->on.size() != 1 || !app.desk(i->on[0])) put(i->on.size() > 1 ? "On every desktop" : "Elsewhere", i);
    for (auto& [g, v] : groups) {
        if (groups.size() > 1 || (app.desks.size() > 1 && !all.empty())) {
            m.line();
            m.add(g, nullptr, MF_GRAYED);
        }
        for (auto* i : v)
            m.add(
                brief(i->title.empty() ? name : i->title) + (i->minimized ? "\tminimised" : ""),
                [id, w = i->wid] { app.showSome(id, {w}); }, app.windows.count(i->wid) ? MF_CHECKED : 0);
    }
    if (all.empty() && a->running && !app.desks.empty()) m.add("No windows open", nullptr, MF_GRAYED);
    m.line();
    if (auto x = app.menus.find(id); x != app.menus.end() && a->running)
        for (size_t k = 0; k < x->second.items.size(); k++)
            if (auto& q = x->second.items[k]; q.shortcut == "⌘N" && (q.flags & MI_ENABLED) && !(q.flags & MI_SUBMENU)) {
                m.add(q.title + "\t⌘N", [id, k, s = x->second.serial] {
                    if (!app.openApps.count(id)) {
                        app.hideOthers(id);
                        app.watch(id);
                        app.letGoSoon(id);
                    }
                    app.front = 0;
                    app.send(M_MENU_PICK, ByteWriter().str(id).u32(s).u32((uint32_t)k).out);
                });
                break;
            }
    if (!a->running)
        m.add("Open", [id] { app.openApp(id); });
    else if (all.empty())
        m.add("Show", [id] { app.openApp(id); });
    else if (all.size() > 1)
        m.add("Show all " + std::to_string(all.size()) + " windows", [id] { app.showWindows(id, 0); });
    if (shown) m.add("Hide from this PC", [id] { app.hideApp(id); });
    if (a->running && id != "com.apple.finder") {
        bool force = !app.test && GetAsyncKeyState(VK_SHIFT) < 0;
        m.line();
        m.add((force ? "Force quit " : "Quit ") + name, [id, force] { app.quitApp(id, force); });
    }
}

void deskMenu(Menu& m, uint64_t id, std::function<void()> rename) {
    auto* d = app.desk(id);
    if (!d) return;
    bool only = app.oneDesk && (app.going ? app.going == id : d->showing);
    std::set<std::string> apps;
    int n = 0;
    for (auto& i : app.list)
        if (!i.minimized && std::find(i.on.begin(), i.on.end(), id) != i.on.end()) {
            apps.insert(i.app);
            n++;
        }
    m.add("Show only this desktop", [id] { app.setView(id); }, only ? MF_CHECKED : 0);
    m.add("Show all desktops together", [] { app.setView(0); }, app.oneDesk ? 0 : MF_CHECKED);
    m.line();
    if (n)
        m.add(n == 1 ? "Open its window here" : "Open all " + std::to_string(n) + " windows here", [id, apps] {
            for (auto& a : apps) app.showWindows(a, id);
        });
    if (!d->showing)
        m.add("Switch the Mac to this desktop", [id] {
            if (app.oneDesk)
                app.setView(id);
            else
                app.goDesk(id);
        });
    m.line();
    m.add("Rename…", std::move(rename));
    if (app.deskNamed(*d)) m.add("Use its normal name", [id] { app.renameDesk(id, ""); });
}
