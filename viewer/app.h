// Everything the UI thread knows.
#pragma once
#include "keymap.h"
#include "session.h"
#include "clipboard.h"
#include <functional>
#include <map>
#include <set>

struct AppInfo {
    std::string id, name;
    bool running = false;
    Bytes icon;
};

struct MenuItem {
    uint8_t depth = 0, flags = 0;
    std::string title, shortcut;
};

struct MenuData {
    uint32_t serial = 0;
    std::vector<MenuItem> items;
    ULONGLONG at = 0;
};

struct WinInfo {
    uint32_t wid = 0;
    std::string app, title;
    uint8_t kind = 0, flags = 0;
    uint32_t parent = 0;
    float x = 0, y = 0, w = 0, h = 0, radius = 0;
};

// one of the Mac's desktops
struct Desk {
    uint64_t id = 0;
    std::string key;
    bool showing = false, full = false;
};

// a window open on the Mac, shown here or not
struct WinItem {
    uint32_t wid = 0;
    std::string app, title;
    bool minimized = false;
    std::vector<uint64_t> on;
};

// something in the Mac's menu bar. press: it opens something. w: in points, 0 if it isn't visible there
struct BarItem {
    std::string key, name, detail, app;
    bool press = false;
    float w = 0;
    Bytes png;
};

// -1: unknown, or no battery
struct PowerInfo {
    int percent = -1, minutes = -1;
    bool charging = false, plugged = false, saving = false;
};

constexpr const char* kBarApp = "porthole.menubar";
constexpr const char* kBattery = "com.apple.menuextra.battery";
constexpr const char* kClock = "com.apple.menuextra.clock";
class RemoteWindow;
// wParam = clipboard number, lParam = Bytes*, owned by the receiver
constexpr UINT WM_CLIPREADY = WM_APP + 4;
// the same window also has 77 and 78 (main.cpp), 80 (desktops.cpp), 81 and 82 (launcher.cpp) and 83 (menubar.cpp)
constexpr UINT_PTR kClipTimer = 79;

struct App {
    HINSTANCE inst = nullptr;
    HWND launcher = nullptr;
    bool dark = true;
    // PORTHOLE_TEST=x,y : never takes focus
    HKL layout = nullptr;  // only set by tests: the keyboard layout to assume
    bool test = false, apart = false;
    int testX = 0, testY = 0;
    std::unique_ptr<Session> session;
    uint32_t sessionId = 0;
    bool ready = false;
    std::string hostName, hostOs;
    std::vector<AppInfo> apps;
    std::map<uint32_t, std::unique_ptr<RemoteWindow>> windows;
    std::set<std::string> openApps;
    std::set<uint32_t> stale;
    std::map<std::string, MenuData> menus;
    HCURSOR cursor = nullptr;
    bool cursorHidden = false;
    // closed here but still open on the Mac, with the app each belongs to
    std::map<uint32_t, std::string> hidden;
    // where hidden windows were; apps whose last window just went away
    std::map<uint32_t, POINT> places;
    std::set<std::string> idle;
    RemoteWindow* active = nullptr;
    ULONGLONG activeAt = 0;
    DWORD clipSeq = 0;
    KeyStyle keys = KEYS_MAC;
    WinKey win;
    // nobody can see the windows: the Mac needn't send them
    bool locked = false, screenOff = false;

    bool away() const { return locked || screenOff; }

    void setAway(bool lock, bool dark);

    // desktops.cpp
    // oneDesk: show only the desktop the Mac is showing. going: the one it's on its way to
    std::vector<Desk> desks;
    std::vector<WinItem> list;
    bool oneDesk = false, quiet = false;
    uint64_t going = 0;
    // of several windows opening at once, only this one (or the first) comes to the front
    static constexpr uint32_t kFirst = 0xFFFFFFFF;
    uint32_t front = 0;
    ULONGLONG frontAt = 0;
    const WinItem* item(uint32_t wid);
    const Desk* desk(uint64_t id);
    std::vector<const WinItem*> windowsOf(const std::string& id, uint64_t on);
    bool onView(const std::vector<uint64_t>& on);
    bool inView(const WinInfo& w);
    void applyView();
    std::string deskName(const Desk& d);
    bool deskNamed(const Desk& d);
    void renameDesk(uint64_t id, const std::string& name);
    void onDesktops(ByteReader& r);
    void onWindowList(ByteReader& r);
    void setView(uint64_t id);  // 0 = all desktops together
    void goDesk(uint64_t id);
    void watch(const std::string& id);
    void hideOthers(const std::string& id);
    void showSome(const std::string& id, std::vector<uint32_t> want);
    // all of an app's windows on one desktop, or everywhere (0)
    void showWindows(const std::string& id, uint64_t on);
    void hideApp(const std::string& id);
    void quitApp(const std::string& id, bool force);
    void letGoSoon(const std::string& id);

    // menubar.cpp
    // barWant: what the Mac was last asked to report
    std::vector<BarItem> bar;
    float barHeight = 24;
    PowerInfo power;
    std::string frontApp, frontName;
    int barWant = -1;
    // the item that is open, and where its panel belongs; the one that was just closed
    std::string barKey, barShut;
    RECT barAt{};
    ULONGLONG barAsked = 0, barShutAt = 0;
    bool barFront = false;
    void onBar(ByteReader& r);
    void onBarPicture(ByteReader& r);
    void onPower(ByteReader& r);
    void onFront(ByteReader& r);
    void onBarOpened(ByteReader& r);
    const BarItem* barItem(const std::string& key);
    std::string barText(const BarItem& i, bool full = false);
    // tells the Mac what to report: nothing it isn't needed for
    void barWatch(bool again = false);
    void pressBar(const std::string& key, RECT at, bool right = false);
    void closeBar();
    void barGone();

    AppInfo* find(const std::string& id) {
        for (auto& a : apps)
            if (a.id == id) return &a;
        return nullptr;
    }

    void connect(const std::string& addr, uint16_t port);
    void disconnect();
    void openApp(const std::string& id);
    void onSession(SessionEvent& e);
    void onMessage(Message& m);
    void removeWindow(uint32_t wid);
    // the X: gone from the PC, untouched on the Mac
    void hideWindow(uint32_t wid);
    void stopApp(const std::string& id);
    void pushClipboard();
    bool clipShared();

    void send(uint8_t t, Bytes b = {}) {
        if (session && ready) session->send(t, std::move(b));
    }
};

extern App app;

struct Menu {  // a menu whose items know what to do
    static constexpr UINT kBase = 0x4000;
    HMENU h = CreatePopupMenu();
    std::vector<std::function<void()>> acts;
    bool any = false;
    Menu() = default;
    Menu(const Menu&) = delete;

    ~Menu() { DestroyMenu(h); }

    void add(const std::string& text, std::function<void()> go, UINT flags = 0);
    void line();
    void run(POINT at, HWND owner);
};

int popupMenu(HMENU h, POINT at, HWND owner);
void appMenu(Menu& m, const std::string& id);
void deskMenu(Menu& m, uint64_t id, std::function<void()> rename);
// menubar.cpp
// place: top, bottom, off. look: icons, both, names. menus: on, off. battery: both, percent, picture. tray: percent,
// picture
std::string barOption(const std::string& name);
void setBarOption(const std::string& name, const std::string& value);
bool barShown(const std::string& key, bool tray);
void showBar(const std::string& key, bool tray, bool on);
void barMenu(Menu& m, const std::string& key, RECT at, bool tray);
void traySync();
bool trayActive();
void trayEnd();
// part of an app's menu bar; its items get the numbers 0x1000 + index
void macMenu(HMENU root, const MenuData& d, size_t from, size_t to);
// launcher.cpp
// an item looks different now ("" = all); show the menu bar settings
bool launcherVisible();
void launcherBar(const std::string& key);
void launcherSettings();
void launcherMenus(const std::string& id);  // an app's menus have arrived
HWND createLauncher();
void launcherChanged();  // apps, state or text changed
void launcherShow(bool activate);
// changed: not the computer that used to be at this address
void launcherPairing(const std::string& code, bool changed);
void launcherStatus(const std::string& text, bool error);
void launcherAppIcon(const std::string& id);
// remote_window.cpp
void updateKeyHook();  // listens for the Windows key only while a Mac window is in front
// main.cpp
void maybeQuit();
