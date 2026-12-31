// The Porthole window: choose a computer, compare the pairing code, choose apps.
#include "app.h"
#include "discovery.h"
#include "icons.h"
#include "store.h"
#include "util.h"
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <wtsapi32.h>
#include <wrl/client.h>
#include <algorithm>
#include <set>
#include <utility>
using Microsoft::WRL::ComPtr;

namespace {
// GUID_CONSOLE_DISPLAY_STATE
const GUID kScreenState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};
constexpr UINT WM_FOUND = WM_APP + 3;
constexpr int kEdit = 10;

struct Hit {
    D2D1_RECT_F r;
    std::function<void()> go;
    std::string key;
    std::function<void(POINT)> menu{};
};

ComPtr<ID2D1Factory> d2;
ComPtr<IDWriteFactory> dw;
ComPtr<ID2D1HwndRenderTarget> rt;
ComPtr<IDWriteTextFormat> fBig, fMid, fText, fSmall, fTile, fCode, fChip, fCount, fGlyph, fGear;
// showing the menu bar settings; the front app's menu waiting for the Mac; room taken by the menu bar
bool settingUp = false;
std::string barMenuFor, barMenuTop;
RECT barMenuAt{};
float barTop = 0, barBottom = 0;
// the desktop being renamed; the app whose menu opens once the Mac has sent its menu bar
HWND nameEdit = nullptr;
uint64_t naming = 0;
std::string menuFor;
POINT menuAt{};
std::map<std::string, ComPtr<ID2D1Bitmap>> bmps;
std::vector<Hit> hits;
std::vector<FoundHost> found;
HWND edit = nullptr;
HFONT editFont = nullptr;
HBRUSH editBrush = nullptr;
std::string status, code, hoverKey, query;
bool statusErr = false, connecting = false, codeChanged = false;
HPOWERNOTIFY powerNote = nullptr;
float scroll = 0, contentH = 0, viewTop = 0;
int kbd = 0;

struct Theme {
    D2D1_COLOR_F bg, card, hover, text, dim, accent, onAccent, err, line;
};

D2D1_COLOR_F c(uint32_t v, float a = 1) {
    return D2D1::ColorF(v, a);
}

Theme th() {
    return app.dark ? Theme{c(0x1C1C1F), c(0x2A2A2E), c(0x36363B), c(0xF4F4F6), c(0xA2A2AA),
                            c(0x4CA6FF), c(0x08131F), c(0xFF8A80), c(0x3C3C42)}
                    : Theme{c(0xF6F6F8), c(0xFFFFFF), c(0xE9EDF4), c(0x1B1B1E), c(0x62626B),
                            c(0x0060C0), c(0xFFFFFF), c(0xB3261E), c(0xDADAE0)};
}

COLORREF cr(D2D1_COLOR_F f) {
    return RGB((int)std::lround(f.r * 255), (int)std::lround(f.g * 255), (int)std::lround(f.b * 255));
}

float dpi() {
    return GetDpiForWindow(app.launcher) / 96.f;
}

void text(const std::wstring& s, IDWriteTextFormat* f, D2D1_RECT_F r, D2D1_COLOR_F col) {
    ComPtr<ID2D1SolidColorBrush> b;
    rt->CreateSolidColorBrush(col, &b);
    rt->DrawTextW(s.c_str(), (UINT32)s.size(), f, r, b.Get(),
                  D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

void box(D2D1_RECT_F r, float rad, D2D1_COLOR_F col, bool outline = false) {
    ComPtr<ID2D1SolidColorBrush> b;
    rt->CreateSolidColorBrush(col, &b);
    auto rr = D2D1::RoundedRect(r, rad, rad);
    if (outline)
        rt->DrawRoundedRectangle(rr, b.Get(), 1.f);
    else
        rt->FillRoundedRectangle(rr, b.Get());
}

bool installed(const wchar_t* family) {
    ComPtr<IDWriteFontCollection> all;
    UINT32 i;
    BOOL found = FALSE;
    return SUCCEEDED(dw->GetSystemFontCollection(&all)) && SUCCEEDED(all->FindFamilyName(family, &i, &found)) && found;
}

ComPtr<IDWriteTextFormat> font(float px, DWRITE_FONT_WEIGHT w, bool centre, bool wrap) {
    ComPtr<IDWriteTextFormat> f;
    // the first one came with Windows 11
    static const wchar_t* face = installed(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    dw->CreateTextFormat(face, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, px, L"", &f);
    if (centre) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    if (!wrap) {
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> dots;
        dw->CreateEllipsisTrimmingSign(f.Get(), &dots);
        f->SetTrimming(&t, dots.Get());
    }
    return f;
}

bool ensure() {
    if (!d2) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2.GetAddressOf());
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
        fBig = font(26, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, false);
        fMid = font(15, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, false);
        fText = font(14, DWRITE_FONT_WEIGHT_NORMAL, false, true);
        fSmall = font(12.5f, DWRITE_FONT_WEIGHT_NORMAL, false, false);
        fTile = font(12.5f, DWRITE_FONT_WEIGHT_NORMAL, true, false);
        fCode = font(64, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, false);
        fChip = font(13, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, false);
        fCount = font(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, true, false);
        dw->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                             DWRITE_FONT_STRETCH_NORMAL, 10, L"", &fGlyph);
        dw->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                             DWRITE_FONT_STRETCH_NORMAL, 18, L"", &fGear);
    }
    if (rt) return true;
    RECT r;
    GetClientRect(app.launcher, &r);
    float d = dpi() * 96;
    bmps.clear();
    return SUCCEEDED(d2->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                     D2D1::PixelFormat(DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_UNKNOWN), d, d),
        D2D1::HwndRenderTargetProperties(app.launcher, D2D1::SizeU(r.right, r.bottom)), &rt));
}

ID2D1Bitmap* tileIcon(const AppInfo& a) {
    auto& b = bmps[a.id];
    if (b) return b.Get();
    int n = (int)std::lround(56 * dpi());
    Bytes px;
    if (!badgedPixels(a.icon, app.hostOs, n, px)) return nullptr;
    rt->CreateBitmap(
        D2D1::SizeU(n, n), px.data(), n * 4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * dpi(),
                               96 * dpi()),
        &b);
    return b.Get();
}

std::string lower(std::string s) {
    for (char& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

std::vector<const AppInfo*> shownApps() {
    std::vector<const AppInfo*> v;
    std::string q = lower(query);
    for (auto& a : app.apps)
        if (q.empty() || lower(a.name).find(q) != std::string::npos) v.push_back(&a);
    std::stable_sort(v.begin(), v.end(), [](auto* a, auto* b) {
        if (a->running != b->running) return a->running;
        return _stricmp(a->name.c_str(), b->name.c_str()) < 0;
    });
    return v;
}

float wide(const std::wstring& s, IDWriteTextFormat* f) {
    ComPtr<IDWriteTextLayout> l;
    dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 2000, 40, &l);
    DWRITE_TEXT_METRICS m{};
    if (l) l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

bool folded(const std::string& k) {
    return getSetting("fold." + k) == "1";
}

void fold(const std::string& k) {
    try {
        setSetting("fold." + k, folded(k) ? "0" : "1");
    } catch (std::exception&) {}
}

void startNaming(uint64_t id, D2D1_RECT_F r) {
    auto* d = app.desk(id);
    if (!d) return;
    float s = dpi();
    naming = id;
    SetWindowTextW(nameEdit, widen(app.deskName(*d)).c_str());
    SetWindowPos(nameEdit, HWND_TOP, (int)(r.left * s), (int)(r.top * s), (int)(std::max(200.f, r.right - r.left) * s),
                 (int)(24 * s), SWP_SHOWWINDOW | SWP_NOACTIVATE);
    SendMessageW(nameEdit, EM_SETSEL, 0, -1);
    if (!app.test) SetFocus(nameEdit);
}

void stopNaming(bool keep) {
    uint64_t id = std::exchange(naming, 0);
    if (!id) return;
    wchar_t b[80] = L"";
    GetWindowTextW(nameEdit, b, 80);
    ShowWindow(nameEdit, SW_HIDE);
    if (keep)
        if (auto* d = app.desk(id); d && narrow(b) != app.deskName(*d)) app.renameDesk(id, narrow(b));
    launcherChanged();
}

void openAppMenu() {
    std::string id = std::exchange(menuFor, "");
    if (id.empty()) return;
    KillTimer(app.launcher, 81);
    Menu m;
    appMenu(m, id);
    m.run(menuAt, app.launcher);
}

// The Mac is asked for the app's menu bar first, for its "New Window" item. That takes a moment; if it takes long, do
// without.
void wantAppMenu(const std::string& id, POINT at) {
    menuFor = id;
    menuAt = at;
    auto* a = app.find(id);
    auto m = app.menus.find(id);
    if (!a || !a->running || !app.ready || (m != app.menus.end() && GetTickCount64() - m->second.at < 60000)) {
        openAppMenu();
        return;
    }
    app.send(M_MENU_GET, ByteWriter().str(id).out);
    SetTimer(app.launcher, 81, 500, nullptr);
}

void button(const std::wstring& s, D2D1_RECT_F r, bool primary, const std::string& key, std::function<void()> go) {
    auto t = th();
    bool h = hoverKey == key;
    box(r, 6, primary ? t.accent : h ? t.hover : t.card);
    if (!primary) box(r, 6, t.line, true);
    if (primary && h) box(r, 6, c(0xFFFFFF, .12f));
    D2D1_RECT_F q{r.left, r.top + (r.bottom - r.top - 20) / 2, r.right, r.bottom};
    auto f = font(14, DWRITE_FONT_WEIGHT_SEMI_BOLD, true, false);
    text(s, f.Get(), q, primary ? t.onAccent : t.text);
    hits.push_back({r, std::move(go), key});
}

void paintConnect(float W, float) {
    auto t = th();
    float x = 32, y = 28;
    text(L"Connect to a computer", fBig.Get(), {x, y, W - x, y + 40}, t.text);
    y += 46;
    text(L"Open Porthole on your Mac. It shows up here if both are on the same network, or you can type its address.",
         fText.Get(), {x, y, W - x, y + 44}, t.dim);
    y += 52;
    D2D1_RECT_F e{x, y, W - x - 116, y + 38};
    box(e, 6, t.card);
    box(e, 6, GetFocus() == edit ? t.accent : t.line, true);
    button(connecting ? L"Connecting…" : L"Connect", {W - x - 104, y, W - x, y + 38}, true, "go",
           [] { SendMessageW(app.launcher, WM_COMMAND, MAKEWPARAM(kEdit, 0xFFFF), 0); });
    y += 54;
    if (!status.empty()) {
        ComPtr<IDWriteTextLayout> l;
        std::wstring s = widen(status);
        dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), fText.Get(), W - 2 * x, 200, &l);
        DWRITE_TEXT_METRICS m{};
        if (l) l->GetMetrics(&m);
        text(s, fText.Get(), {x, y, W - x, y + m.height + 4}, statusErr ? t.err : t.dim);
        y += m.height + 18;
    }

    struct Row {
        std::string name, addr;
        uint16_t port;
        bool known;
    };

    std::vector<Row> rows;
    for (auto& h : loadHosts()) rows.push_back({h.name, h.addr, h.port, true});
    for (auto& f : found) {
        bool dup = false;
        for (auto& r : rows) dup |= r.addr == f.addr && r.port == f.port;
        if (!dup) rows.push_back({f.name, f.addr, f.port, false});
    }
    for (auto& r : rows) {
        std::string key = "h" + r.addr + ":" + std::to_string(r.port);
        D2D1_RECT_F b{x, y, W - x, y + 60};
        box(b, 8, hoverKey == key ? t.hover : t.card);
        box(b, 8, t.line, true);
        text(widen(r.name), fMid.Get(), {x + 16, y + 9, W - x - 130, y + 32}, t.text);
        text(widen(r.addr + (r.port == kPort ? "" : ":" + std::to_string(r.port))), fSmall.Get(),
             {x + 16, y + 32, W - x - 130, y + 52}, t.dim);
        text(r.known ? L"Paired" : L"New", fSmall.Get(), {W - x - 70, y + 20, W - x - 12, y + 40}, t.dim);
        hits.push_back({b, [r] { app.connect(r.addr, r.port); }, key});
        y += 68;
    }
    if (rows.empty()) text(L"No computers found yet.", fText.Get(), {x, y, W - x, y + 24}, t.dim);
}

void paintPair(float W, float) {
    auto t = th();
    float x = 32, y = 28;
    text(L"Do both screens show this code?", fBig.Get(), {x, y, W - x, y + 40}, t.text);
    y += 60;
    std::wstring k = widen(code);
    k.insert(3, L" ");
    text(k, fCode.Get(), {x, y, W - x, y + 90}, t.accent);
    y += 104;
    text(L"“" + widen(app.hostName) +
             L"” should be showing the same six digits. If they differ, someone may be interfering with the "
             L"connection, so choose “They’re different”.",
         fText.Get(), {x, y, W - x, y + 64}, t.dim);
    y += 76;
    if (codeChanged) {
        text(L"Careful: this is not the computer you paired with at this address before. Unless you have reset or "
             L"replaced Porthole on your Mac, choose “They’re different”.",
             fText.Get(), {x, y, W - x, y + 64}, t.err);
        y += 70;
    }
    button(L"Yes, they match", {x, y, x + 170, y + 40}, true, "yes", [] {
        code.clear();
        launcherStatus("Now confirm on the other computer.", false);
        if (app.session) app.session->confirmPairing(true);
    });
    button(L"They’re different", {x + 182, y, x + 352, y + 40}, false, "no", [] {
        code.clear();
        if (app.session) app.session->confirmPairing(false);
        launcherStatus("Pairing cancelled.", true);
    });
}

// ---- the Mac's menu bar
RECT onScreen(D2D1_RECT_F r) {
    float d = dpi();
    RECT q{(LONG)(r.left * d), (LONG)(r.top * d), (LONG)(r.right * d), (LONG)(r.bottom * d)};
    MapWindowPoints(app.launcher, nullptr, (POINT*)&q, 2);
    return q;
}

// w: its width at that height
ID2D1Bitmap* barPicture(const BarItem& i, float h, D2D1_COLOR_F ink, float& w) {
    uint32_t pw, ph;
    if (i.png.empty() || !pngSize(i.png, pw, ph) || !ph) return nullptr;
    w = h * pw / ph;
    int nw = (int)std::lround(w * dpi()), nh = (int)std::lround(h * dpi());
    if (nh == (int)ph + 1 || nh == (int)ph - 1) {
        nh = ph;
        nw = pw;
    }
    auto& b = bmps["bar:" + i.key];
    if (b && (int)b->GetPixelSize().height == nh) return b.Get();
    b.Reset();
    Bytes px;
    if (nw < 1 || nh < 1 || !barPixels(i.png, cr(ink), nw, nh, px)) return nullptr;
    rt->CreateBitmap(
        D2D1::SizeU(nw, nh), px.data(), nw * 4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * dpi(),
                               96 * dpi()),
        &b);
    return b.Get();
}

void battery(float x, float y, D2D1_COLOR_F ink) {  // 27 x 13
    auto& p = app.power;
    auto t = th();
    auto soft = ink;
    soft.a = .55f;
    box({x + .5f, y + .5f, x + 23.5f, y + 12.5f}, 3.5f, soft, true);
    box({x + 24.5f, y + 4, x + 26.5f, y + 9}, 1, soft);
    float w = 19 * std::clamp(p.percent, 0, 100) / 100.f;
    if (w > 0)
        box({x + 2.5f, y + 2.5f, x + 2.5f + w, y + 10.5f}, std::min(2.f, w / 2),
            p.charging        ? c(0x34C759)
            : p.percent <= 20 ? t.err
            : p.saving        ? c(0xFFBE00)
                              : ink);
    if (p.charging)
        text(L"\uE945", fGlyph.Get(), {x + 7, y + 1.5f, x + 20, y + 14},
             app.dark || p.percent < 55 ? t.text : c(0x101012));
}

void barTip() {  // names what the mouse is on
    if (hoverKey.rfind("b:", 0) != 0) return;
    auto* i = app.barItem(hoverKey.substr(2));
    if (!i || i->key == app.barKey) return;
    const Hit* h = nullptr;
    for (auto& x : hits)
        if (x.key == hoverKey) h = &x;
    if (!h) return;
    auto t = th();
    std::wstring s = widen(app.barText(*i, true));
    float w = std::min(wide(s, fSmall.Get()) + 20, 420.f), W = rt->GetSize().width;
    float x = std::clamp((h->r.left + h->r.right - w) / 2, 8.f, std::max(8.f, W - w - 8)),
          y = barBottom > 0 ? h->r.top - 32 : h->r.bottom + 4;
    box({x, y, x + w, y + 27}, 5, t.hover);
    box({x, y, x + w, y + 27}, 5, t.line, true);
    text(s, fSmall.Get(), {x + 10, y + 5, x + w - 8, y + 24}, t.text);
}

void openBarMenu() {
    std::string id = std::exchange(barMenuFor, ""), top = barMenuTop;
    if (id.empty()) return;
    KillTimer(app.launcher, 82);
    auto m = app.menus.find(id);
    if (m == app.menus.end()) return;
    MenuData d = m->second;
    size_t from = 0, to = d.items.size();
    HMENU h = CreatePopupMenu();
    if (!top.empty()) {
        while (from < to && !(d.items[from].depth == 0 && d.items[from].title == top)) from++;
        size_t e = from + 1;
        while (e < to && d.items[e].depth > 0) e++;
        to = e;
        from++;
    }
    if (from < to) {
        macMenu(h, d, from, to);
        int k = popupMenu(h, {barMenuAt.left, barMenuAt.bottom}, app.launcher);
        if (k >= 0x1000 && (size_t)(k - 0x1000) < d.items.size()) {
            if (!app.openApps.count(id)) {
                app.hideOthers(id);
                app.watch(id);
                app.letGoSoon(id);
            }
            app.front = 0;
            app.send(M_MENU_PICK, ByteWriter().str(id).u32(d.serial).u32(k - 0x1000).out);
        }
    }
    DestroyMenu(h);
}

// asked again each time: what can be chosen changes
void wantBarMenu(const std::string& top, D2D1_RECT_F r) {
    if (!app.ready) return;
    barMenuFor = app.frontApp;
    barMenuTop = top;
    barMenuAt = onScreen(r);
    app.send(M_MENU_GET, ByteWriter().str(app.frontApp).out);
    SetTimer(app.launcher, 82, 700, nullptr);
}

// Draws it if `draw`; says how tall it is either way.
float paintBar(float W, float top, bool draw) {
    auto t = th();
    const float x = 24, row = 34, pad = 8;
    std::string look = barOption("look"), cell = barOption("battery");

    struct Cell {
        const BarItem* i;
        float w = 0, pw = 0;
        std::wstring s;
        bool pic = false, vec = false, icon = false;
    };

    std::vector<Cell> cells;
    for (auto& i : app.bar)
        if (barShown(i.key, false)) {
            Cell k{&i};
            bool power = i.key == kBattery && app.power.percent >= 0, clock = i.key == kClock && !i.detail.empty();
            if (power && cell != "picture") {
                k.vec = look != "names" && cell == "both";
                k.s = widen(app.barText(i));
            } else if (clock)
                k.s = widen(app.barText(i));
            else {
                if (look != "icons") k.s = widen(shorten(i.name, 40));
                k.pic = look != "names";
            }
            if (k.pic) {
                float h = std::min(30.f, app.barHeight);
                if (!barPicture(i, h, t.text, k.pw)) {
                    k.pic = false;
                    if (auto* a = app.find(i.app); a && tileIcon(*a)) {
                        k.icon = true;
                        k.pw = 20;
                    } else if (k.s.empty())
                        k.s = widen(shorten(i.name, 40));
                }
            }
            if (k.vec) k.pw = 27;
            k.w = 12 + k.pw + (k.s.empty() ? 0 : wide(k.s, fSmall.Get()) + (k.pw > 0 ? 6 : 0));
            cells.push_back(k);
        }

    struct Top {
        std::wstring s;
        std::string name;
        float w;
    };

    std::vector<Top> tops;
    float tw = 0;
    if (barOption("menus") == "on" && app.find(app.frontApp))
        if (auto m = app.menus.find(app.frontApp); m != app.menus.end())
            for (auto& q : m->second.items)
                if (q.depth == 0 && !q.title.empty() && tops.size() < 20) {
                    Top k{widen(shorten(q.title, 40)), q.title, 0};
                    k.w = wide(k.s, tops.empty() ? fChip.Get() : fSmall.Get()) + 16;
                    tw += k.w;
                    tops.push_back(k);
                }
    if (cells.empty() && tops.empty()) return 0;
    float room = W - 2 * x - 2 * pad, cw = 0;
    for (auto& k : cells) cw += k.w + 2;
    std::vector<std::vector<Cell>> rows(1);
    float used = 0;
    for (auto& k : cells) {
        if (used + k.w > room && !rows.back().empty()) {
            rows.emplace_back();
            used = 0;
        }
        rows.back().push_back(k);
        used += k.w + 2;
    }
    bool beside = tops.empty() || cells.empty() || tw + cw + 16 <= room;
    float h = row * (float)(rows.size() - (cells.empty() ? 1 : 0) +
                            (beside && !cells.empty() ? 0
                             : tops.empty()           ? 0
                                                      : 1)) +
              4;
    if (!draw) return h;
    box({x, top, W - x, top + h}, 8, t.card);
    box({x, top, W - x, top + h}, 8, t.line, true);
    float y = top + 2, mx = x + pad;
    for (size_t k = 0; k < tops.size(); k++) {
        auto& q = tops[k];
        bool more = k + 1 < tops.size() && mx + q.w + 30 > W - x - pad;
        D2D1_RECT_F r{mx, y + 4, mx + (more ? 28 : q.w), y + row - 4};
        std::string key = "m:" + (more ? std::string() : q.name);
        if (hoverKey == key) box(r, 5, t.hover);
        text(more ? L"»" : q.s, k || more ? fSmall.Get() : fChip.Get(), {r.left + 8, r.top + 4, r.right + 4, r.bottom},
             t.text);
        hits.push_back({r, [name = more ? std::string() : q.name, r] { wantBarMenu(name, r); }, key});
        mx = r.right;
        if (more) break;
    }
    if (!beside) y += row;
    for (auto& line : rows) {
        float lw = -2;
        for (auto& k : line) lw += k.w + 2;
        float cx = W - x - pad - lw;
        for (auto& k : line) {
            D2D1_RECT_F r{cx, y + 2, cx + k.w, y + row - 2};
            std::string key = "b:" + k.i->key;
            bool open = app.barKey == k.i->key;
            if (open || (hoverKey == key && k.i->press)) {
                auto a = t.accent;
                a.a = .3f;
                box(r, 5, open ? a : t.hover);
            }
            float ix = cx + 6, my = (r.top + r.bottom) / 2;
            auto ink = t.text;
            if (!app.ready) ink.a = .5f;
            if (k.vec)
                battery(ix, my - 6.5f, ink);
            else if (k.pic) {
                float ph = std::min(30.f, app.barHeight), pw;
                if (auto* b = barPicture(*k.i, ph, t.text, pw)) {
                    float d = dpi(), l = std::round(ix * d) / d, u = std::round((my - ph / 2) * d) / d;
                    auto s = b->GetSize();
                    rt->DrawBitmap(b, {l, u, l + s.width, u + s.height}, ink.a);
                }
            } else if (k.icon)
                if (auto* b = tileIcon(*app.find(k.i->app))) rt->DrawBitmap(b, {ix, my - 10, ix + 20, my + 10}, ink.a);
            if (!k.s.empty())
                text(k.s, fSmall.Get(), {ix + k.pw + (k.pw > 0 ? 6 : 0), my - 9, r.right + 6, my + 10}, ink);
            std::string id = k.i->key;
            hits.push_back({r, [id, r] { app.pressBar(id, onScreen(r)); }, key,
                            [id, r](POINT p) {
                                Menu m;
                                barMenu(m, id, onScreen(r), false);
                                m.run(p, app.launcher);
                            }});
            cx += k.w + 2;
        }
        y += row;
    }
    return h;
}

void paintSettings(float W, float H) {
    auto t = th();
    float x = 24, y = 84 + 4 - scroll;
    viewTop = 84;
    rt->PushAxisAlignedClip({0, viewTop, W, H}, D2D1_ANTIALIAS_MODE_ALIASED);
    auto hit = [&](D2D1_RECT_F r, const std::string& key, std::function<void()> go) {
        if (r.bottom > viewTop && r.top < H)
            hits.push_back({{r.left, std::max(r.top, viewTop), r.right, r.bottom}, std::move(go), key});
    };
    auto choice = [&](const wchar_t* name, const wchar_t* note, const std::string& opt,
                      std::vector<std::pair<const char*, const wchar_t*>> v) {
        text(name, fText.Get(), {x + 4, y + 7, x + 260, y + 28}, t.text);
        if (*note) text(note, fSmall.Get(), {x + 4, y + 26, x + 300, y + 44}, t.dim);
        std::string now = barOption(opt);
        float total = 0;
        for (auto& [k, s] : v) total += wide(s, fSmall.Get()) + 24;
        float cx = W - x - 4 - total;
        box({cx, y + 4, cx + total, y + 34}, 7, t.card);
        box({cx, y + 4, cx + total, y + 34}, 7, t.line, true);
        for (auto& [k, s] : v) {
            float w = wide(s, fSmall.Get()) + 24;
            D2D1_RECT_F r{cx, y + 4, cx + w, y + 34};
            std::string key = "o:" + opt + "=" + k;
            bool on = now == k;
            if (on)
                box({r.left + 2, r.top + 2, r.right - 2, r.bottom - 2}, 5, t.accent);
            else if (hoverKey == key)
                box({r.left + 2, r.top + 2, r.right - 2, r.bottom - 2}, 5, t.hover);
            text(s, fSmall.Get(), {r.left + 12, r.top + 6, r.right, r.bottom}, on ? t.onAccent : t.text);
            hit(r, key, [opt, k = std::string(k)] { setBarOption(opt, k); });
            cx += w;
        }
        y += *note ? 52 : 42;
    };
    auto title = [&](const wchar_t* s) {
        text(s, fMid.Get(), {x + 4, y + 4, W - 200, y + 28}, t.text);
        y += 34;
    };
    title(L"Where and how");
    choice(L"Menu bar on this page", L"", "place", {{"top", L"Top"}, {"bottom", L"Bottom"}, {"off", L"Off"}});
    choice(L"Show its items as", L"", "look", {{"icons", L"Icons"}, {"both", L"Icons and names"}, {"names", L"Names"}});
    choice(L"Menus of the app in front", L"File, Edit and so on", "menus", {{"on", L"On"}, {"off", L"Off"}});
    choice(L"Battery on this page", L"", "battery",
           {{"both", L"Picture and percentage"}, {"percent", L"Percentage"}, {"picture", L"As on the Mac"}});
    choice(L"Battery in the system tray", L"", "tray", {{"percent", L"Percentage"}, {"picture", L"Picture"}});
    y += 10;
    float c1 = W - x - 150, c2 = W - x - 58;
    title(L"What to show");
    text(L"This page", fSmall.Get(), {c1 - 28, y - 24, c1 + 60, y}, t.dim);
    text(L"System tray", fSmall.Get(), {c2 - 32, y - 24, c2 + 60, y}, t.dim);
    for (auto& i : app.bar) {
        D2D1_RECT_F r{x, y, W - x, y + 40};
        box({r.left, r.top, r.right, r.bottom - 2}, 6, t.card);
        float pw = 0;
        if (i.key == kBattery && app.power.percent >= 0)
            battery(x + 14, y + 12.5f, t.text);
        else if (auto* b = barPicture(i, std::min(30.f, app.barHeight), t.text, pw)) {
            float k = std::min(1.f, 46 / pw), h = std::min(30.f, app.barHeight) * k;
            rt->DrawBitmap(b, {x + 28 - pw * k / 2, y + 19 - h / 2, x + 28 + pw * k / 2, y + 19 + h / 2});
        } else if (auto* a = app.find(i.app))
            if (auto* q = tileIcon(*a)) rt->DrawBitmap(q, {x + 18, y + 9, x + 38, y + 29});
        std::wstring n = widen(i.name),
                     d = widen(i.key == kBattery     ? app.barText(i, true).substr(
                                                           std::min(app.barText(i, true).size(), i.name.size() + 1))
                               : i.w <= 0 && i.press ? "hidden on the Mac at the moment"
                                                     : i.detail);
        float nw = std::min(wide(n, fText.Get()), c1 - x - 100);
        text(n, fMid.Get(), {x + 62, y + 9, x + 70 + nw * 1.08f, y + 32}, t.text);
        if (!d.empty()) text(d, fSmall.Get(), {x + 76 + nw * 1.08f, y + 11, c1 - 34, y + 32}, t.dim);
        for (bool tray : {false, true}) {
            if (tray && i.key == kClock) continue;
            float bx = (tray ? c2 : c1) - 10;
            bool on = barShown(i.key, tray);
            std::string key = (tray ? "t:" : "p:") + i.key;
            D2D1_RECT_F b{bx, y + 9, bx + 20, y + 29};
            box(b, 4, on ? t.accent : hoverKey == key ? t.hover : t.bg);
            if (!on)
                box(b, 4, t.dim, true);
            else
                text(L"\uE73E", fGlyph.Get(), {bx + 5, y + 14, bx + 20, y + 29}, t.onAccent);
            hit({bx - 24, y, bx + 44, y + 38}, key, [key = i.key, tray, on] { showBar(key, tray, !on); });
        }
        y += 42;
    }
    if (app.bar.empty()) {
        text(app.ready ? L"Waiting for the Mac. If nothing appears, it needs the newest Porthole too."
                       : L"Not connected.",
             fText.Get(), {x + 4, y + 4, W - x, y + 44}, t.dim);
        y += 48;
    }
    text(L"Click an item to open it as if you were at the Mac; right-click it for more. Windows puts new tray icons "
         L"behind the ^ arrow: drag them onto the taskbar to keep them in view. While Porthole has icons there it "
         L"keeps running when you close this page. To stop it, right-click one and choose Quit Porthole.",
         fText.Get(), {x + 4, y + 10, W - x - 4, y + 96}, t.dim);
    y += 100;
    contentH = y + scroll - viewTop + 8;
    rt->PopAxisAlignedClip();
    float vh = H - viewTop;
    if (contentH > vh) {
        float bh = std::max(30.f, vh * vh / contentH), by = viewTop + scroll / (contentH - vh) * (vh - bh - 8) + 4;
        box({W - 9, by, W - 5, by + bh}, 2, t.line);
    }
    text(L"Mac menu bar", fBig.Get(), {x + 4, 20, W - 160, 60}, t.text);
    button(L"Done", {W - 118, 20, W - 24, 58}, true, "done", [] {
        settingUp = false;
        scroll = 0;
    });
}

void paintApps(float W, float H) {
    barTop = barBottom = 0;
    std::string place = barOption("place");
    if (place != "off") {
        float h = paintBar(W, 0, false);
        if (h > 0) {
            (place == "top" ? barTop : barBottom) = h + 8;
            paintBar(W, place == "top" ? 78 : H - h - 8, true);
            if (barBottom > 0) H -= barBottom + 4;
        }
    }
    auto t = th();
    float x = 24;
    viewTop = 84 + barTop;
    auto v = shownApps();
    int cols = std::max(1, (int)((W - 2 * x + 8) / 116));
    float tw = (W - 2 * x + 8) / cols - 8, thh = 108;
    kbd = std::clamp(kbd, 0, std::max(0, (int)v.size() - 1));
    float y = viewTop + 4 - scroll;
    rt->PushAxisAlignedClip({0, viewTop, W, H}, D2D1_ANTIALIAS_MODE_ALIASED);
    auto clip = [&](D2D1_RECT_F r) {
        return D2D1_RECT_F{r.left, std::max(r.top, viewTop), r.right, std::min(r.bottom, H)};
    };

    struct Part {
        std::string key;
        std::wstring name, note;
        uint64_t desk = 0;
        std::vector<const AppInfo*> apps;
    };

    std::vector<Part> parts;
    bool desks = app.desks.size() > 1 && query.empty();
    if (!query.empty())
        parts.push_back({"", L"", L"", 0, v});
    else {
        std::set<std::string> listed;
        auto take = [&](auto want) {
            std::vector<const AppInfo*> o;
            for (auto* a : v)
                if (want(*a)) o.push_back(a);
            for (auto* a : o) listed.insert(a->id);
            return o;
        };
        if (desks)
            for (auto& d : app.desks)
                if (app.onView({d.id})) {
                    std::set<std::string> on;
                    for (auto& i : app.list)
                        if (std::find(i.on.begin(), i.on.end(), d.id) != i.on.end()) on.insert(i.app);
                    auto apps = take([&](auto& a) { return a.running && on.count(a.id); });
                    parts.push_back(
                        {"d" + d.key.substr(0, 60), widen(app.deskName(d)),
                         (apps.empty() ? L"nothing open"
                                       : std::to_wstring(apps.size()) + (apps.size() == 1 ? L" app" : L" apps")) +
                             (d.showing ? L"  ·  showing on the Mac" : L""),
                         d.id, apps});
                }
        std::set<std::string> has;
        for (auto& i : app.list) has.insert(i.app);
        if (auto o = take([&](auto& a) { return a.running && !listed.count(a.id) && (!desks || !has.count(a.id)); });
            !o.empty())
            parts.push_back({desks ? "nowindow" : "open", desks ? L"Open without a window" : L"Open now", L"", 0, o});
        if (auto o = take([&](auto& a) { return !listed.count(a.id); }); !o.empty())
            parts.push_back({"all", desks ? L"Other apps" : L"All apps", L"", 0, o});
    }
    // click to fold it away
    auto head = [&](const std::string& key, const std::wstring& name, const std::wstring& note, uint64_t desk) {
        std::string hk = "s" + key;
        bool shut = folded(key), hot = hoverKey == hk || hoverKey == "n" + key;
        D2D1_RECT_F r{x, y + 2, W - x, y + 32};
        if (hot) box(r, 6, t.card);
        text(shut ? L"\uE76C" : L"\uE70D", fGlyph.Get(), {x + 8, y + 12, x + 22, y + 28}, t.dim);
        float nw = wide(name, fMid.Get());
        D2D1_RECT_F nr{x + 28, y + 6, std::min(x + 32 + nw, W - x - 90), y + 30};
        text(name, fMid.Get(), nr, desk ? t.text : t.dim);
        if (!note.empty()) text(note, fSmall.Get(), {nr.right + 8, y + 9, W - x - 84, y + 30}, t.dim);
        D2D1_RECT_F at{x + 24, y + 5, W - x - 90, y + 29};
        auto menu = desk ? std::function<void(POINT)>([desk, at](POINT p) {
            Menu m;
            deskMenu(m, desk, [desk, at] { startNaming(desk, at); });
            m.run(p, app.launcher);
        })
                         : nullptr;
        if (r.bottom > viewTop && desk && hot) {
            text(L"Rename", fSmall.Get(), {W - x - 62, y + 9, W - x - 8, y + 30},
                 hoverKey == "n" + key ? t.accent : t.dim);
            hits.push_back(
                {clip({W - x - 70, y + 2, W - x, y + 32}), [desk, at] { startNaming(desk, at); }, "n" + key, menu});
        }
        if (r.bottom > viewTop && r.top < H) hits.push_back({clip(r), [key] { fold(key); }, hk, menu});
        y += 36;
        return !shut;
    };
    if (desks) {
        std::wstring now = L"showing all together";
        if (app.oneDesk)
            for (auto& d : app.desks)
                if (app.onView({d.id})) now = L"showing only " + widen(app.deskName(d));
        if (head("desktops", L"Desktops", now, 0)) {
            float cx = x + 4;
            auto chip = [&](const std::wstring& name, uint64_t id, bool on, bool here) {
                float w = std::min(wide(name, fChip.Get()) + 28 + (here ? 14 : 0), 260.f);
                if (cx + w > W - x && cx > x + 4) {
                    cx = x + 4;
                    y += 40;
                }
                D2D1_RECT_F r{cx, y, cx + w, y + 32};
                std::string k = "v" + std::to_string(id);
                box(r, 16, on ? t.accent : hoverKey == k ? t.hover : t.card);
                if (!on) box(r, 16, t.line, true);
                if (here) box({cx + 12, y + 12.5f, cx + 19, y + 19.5f}, 3.5f, on ? t.onAccent : c(0x35C46A));
                text(name, fChip.Get(), {cx + 14 + (here ? 12 : 0), y + 7, cx + w - 10, y + 28},
                     on ? t.onAccent : t.text);
                if (r.bottom > viewTop && r.top < H)
                    hits.push_back({clip(r),
                                    [id] {
                                        app.setView(id);
                                        scroll = 0;
                                    },
                                    k,
                                    id ? std::function<void(POINT)>([id, r](POINT p) {
                                        Menu m;
                                        deskMenu(m, id,
                                                 [id, r] { startNaming(id, {r.left, r.top + 4, r.right, r.bottom}); });
                                        m.run(p, app.launcher);
                                    })
                                       : nullptr});
                cx += w + 8;
            };
            chip(L"All desktops", 0, !app.oneDesk, false);
            for (auto& d : app.desks) chip(widen(app.deskName(d)), d.id, app.oneDesk && app.onView({d.id}), d.showing);
            y += 44;
        }
    }
    for (auto& part : parts) {
        if (query.empty() && !head(part.key, part.name, part.note, part.desk)) continue;
        size_t col = 0;
        auto& v = part.apps;
        for (size_t i = 0; i < v.size(); i++) {
            float tx = x + col * (tw + 8);
            D2D1_RECT_F r{tx, y, tx + tw, y + thh};
            if (r.bottom > viewTop && r.top < H) {
                auto* a = v[i];
                std::string key = "a" + std::to_string(part.desk) + a->id;
                int count = 0;
                bool here = false;
                if (part.desk)
                    for (auto* w : app.windowsOf(a->id, part.desk)) {
                        count++;
                        here |= app.windows.count(w->wid) > 0;
                    }
                else
                    here = app.openApps.count(a->id);
                bool sel = !query.empty() && (int)i == kbd;
                if (hoverKey == key || sel) box(r, 8, t.hover);
                if (sel) box(r, 8, t.accent, true);
                if (auto* b = tileIcon(*a)) rt->DrawBitmap(b, {tx + (tw - 56) / 2, y + 12, tx + (tw + 56) / 2, y + 68});
                text(widen(a->name), fTile.Get(), {tx + 6, y + 75, tx + tw - 6, y + 95}, t.text);
                if (count > 1) {
                    float bx = tx + (tw + 56) / 2 - 8;
                    box({bx, y + 8, bx + (count > 9 ? 22 : 17), y + 25}, 8.5f, t.accent);
                    text(std::to_wstring(count), fCount.Get(), {bx, y + 9, bx + (count > 9 ? 22 : 17), y + 25},
                         t.onAccent);
                }
                if (here) box({tx + tw / 2 - 10, y + 98, tx + tw / 2 + 10, y + 101}, 1.5f, t.accent);
                hits.push_back({clip(r),
                                [id = a->id, desk = part.desk] {
                                    if (desk)
                                        app.showWindows(id, desk);
                                    else
                                        app.openApp(id);
                                },
                                key, [id = a->id](POINT p) { wantAppMenu(id, p); }});
            }
            if (++col == (size_t)cols) {
                col = 0;
                y += thh + 6;
            }
        }
        if (col) y += thh + 6;
        y += 6;
    }
    if (v.empty())
        text(app.apps.empty() ? L"Getting the list of apps…" : L"No app by that name.", fText.Get(),
             {x + 4, y + 12, W - x, y + 40}, t.dim);
    contentH = y + scroll - viewTop + 12;
    rt->PopAxisAlignedClip();
    float vh = H - viewTop;
    if (contentH > vh) {
        float bh = std::max(30.f, vh * vh / contentH), by = viewTop + scroll / (contentH - vh) * (vh - bh - 8) + 4;
        box({W - 9, by, W - 5, by + bh}, 2, t.line);
    }
    text(widen(app.hostName), fMid.Get(), {x + 22, 18, W - 376, 40}, t.text);
    box({x + 4, 25, x + 13, 34}, 4.5f, app.ready ? c(0x35C46A) : c(0xE5A63B));
    text(status.empty() ? (app.ready ? L"Connected" : L"Reconnecting…") : widen(status), fSmall.Get(),
         {x + 22, 41, W - 376, 60}, statusErr ? t.err : t.dim);
    D2D1_RECT_F e{W - 362, 20, W - 174, 58};
    box(e, 6, t.card);
    box(e, 6, GetFocus() == edit ? t.accent : t.line, true);
    D2D1_RECT_F g{W - 166, 20, W - 126, 58};
    box(g, 6, hoverKey == "gear" ? t.hover : t.card);
    box(g, 6, t.line, true);
    text(L"\uE713", fGear.Get(), {g.left + 11, g.top + 10, g.right, g.bottom}, t.text);
    hits.push_back({g, [] { launcherSettings(); }, "gear"});
    button(L"Disconnect", {W - 118, 20, W - 24, 58}, false, "dis", [] {
        app.disconnect();
        launcherStatus("", false);
    });
}

bool setup() {
    return settingUp && app.session && code.empty() && !app.hostName.empty();
}

bool inApps() {
    return app.session && code.empty() && !app.hostName.empty() && !connecting;
}

void placeEdit() {
    if (!edit) return;
    RECT r;
    GetClientRect(app.launcher, &r);
    float d = dpi(), W = r.right / d;
    bool show = code.empty() && !setup();
    D2D1_RECT_F e = inApps() ? D2D1_RECT_F{W - 362, 20, W - 174, 58} : D2D1_RECT_F{32, 126, W - 148, 164};
    SetWindowPos(edit, nullptr, (int)((e.left + 12) * d), (int)((e.top + 9) * d), (int)((e.right - e.left - 24) * d),
                 (int)(21 * d), SWP_NOZORDER | SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    static int mode = -1;
    int m = inApps();
    if (m != mode) {
        mode = m;
        query.clear();
        SetWindowTextW(edit, L"");
        SendMessageW(edit, EM_SETCUEBANNER, TRUE,
                     (LPARAM)(m ? L"Search apps" : L"Address, e.g. 192.168.1.20 or my-mac.local"));
    }
}

void paint() {
    PAINTSTRUCT ps;
    BeginPaint(app.launcher, &ps);
    if (ensure()) {
        hits.clear();
        auto s = rt->GetSize();
        rt->BeginDraw();
        rt->Clear(th().bg);
        if (!code.empty())
            paintPair(s.width, s.height);
        else if (setup())
            paintSettings(s.width, s.height);
        else if (inApps()) {
            paintApps(s.width, s.height);
            barTip();
        } else
            paintConnect(s.width, s.height);
        // tells tests where everything is
        if (app.test || app.apart) {
            std::string o;
            float d = dpi();
            for (auto& h : hits) {
                char b[64];
                snprintf(b, 64, "%d %d %d %d ", (int)(h.r.left * d), (int)(h.r.top * d), (int)(h.r.right * d),
                         (int)(h.r.bottom * d));
                o += b + h.key + "\n";
            }
            try {
                writeFileAtomic(dataDir() + L"\\hits.txt", Bytes(o.begin(), o.end()));
            } catch (std::exception&) {}
        }
        if (rt->EndDraw() == D2DERR_RECREATE_TARGET) {
            rt.Reset();
            bmps.clear();
            InvalidateRect(app.launcher, nullptr, FALSE);
        }
    }
    EndPaint(app.launcher, &ps);
}

void goAddress() {
    wchar_t b[256];
    GetWindowTextW(edit, b, 256);
    std::string s = narrow(b);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s[0] == ' ') s.erase(0, 1);
    if (s.empty()) {
        launcherStatus("Type the address shown in Porthole’s menu on the Mac.", false);
        return;
    }
    uint16_t port = kPort;
    if (auto p = s.rfind(':'); p != s.npos && s.find(':') == p) {
        int n = atoi(s.c_str() + p + 1);
        if (n < 1 || n > 65535) {
            launcherStatus("That port number isn’t valid.", true);
            return;
        }
        port = (uint16_t)n;
        s.resize(p);
    }
    app.connect(s, port);
}

LRESULT CALLBACK nameProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_CHAR && (w == 13 || w == 27)) return 0;
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        stopNaming(w == VK_RETURN);
        if (!app.test) SetFocus(edit);
        return 0;
    }
    if (m == WM_KILLFOCUS) stopNaming(true);
    return DefSubclassProc(h, m, w, l);
}

LRESULT CALLBACK editProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_CHAR && (w == 13 || w == 27)) return 0;
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) {
            if (inApps()) {
                auto v = shownApps();
                if (!v.empty()) {
                    std::string id = v[query.empty() ? 0 : kbd]->id;
                    if (!query.empty()) app.openApp(id);
                }
            } else
                goAddress();
            return 0;
        }
        if (w == VK_ESCAPE) {
            SetWindowTextW(h, L"");
            return 0;
        }
        if (inApps() && !query.empty() && (w == VK_DOWN || w == VK_UP || w == VK_LEFT || w == VK_RIGHT)) {
            kbd += w == VK_DOWN || w == VK_RIGHT ? 1 : -1;
            launcherChanged();
            return 0;
        }
    }
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) InvalidateRect(app.launcher, nullptr, FALSE);
    return DefSubclassProc(h, m, w, l);
}

const Hit* at(LPARAM l) {
    float d = dpi(), x = GET_X_LPARAM(l) / d, y = GET_Y_LPARAM(l) / d;
    for (auto& h : hits)
        if (x >= h.r.left && x < h.r.right && y >= h.r.top && y < h.r.bottom) return &h;
    return nullptr;
}

void makeFont() {
    if (editFont) DeleteObject(editFont);
    editFont = CreateFontW(-(int)std::lround(15 * dpi()), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(edit, WM_SETFONT, (WPARAM)editFont, TRUE);
    SendMessageW(nameEdit, WM_SETFONT, (WPARAM)editFont, TRUE);
}

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        app.launcher = h;
        edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 10, 10, h,
                               (HMENU)(INT_PTR)kEdit, app.inst, nullptr);
        SetWindowSubclass(edit, editProc, 1, 0);
        nameEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 10, 10, h,
                                   (HMENU)(INT_PTR)(kEdit + 1), app.inst, nullptr);
        SendMessageW(nameEdit, EM_LIMITTEXT, 40, 0);
        SetWindowSubclass(nameEdit, nameProc, 1, 0);
        makeFont();
        placeEdit();
        AddClipboardFormatListener(h);
        if (!app.test) {
            WTSRegisterSessionNotification(h, NOTIFY_FOR_THIS_SESSION);
            powerNote = RegisterPowerSettingNotification(h, &kScreenState, DEVICE_NOTIFY_WINDOW_HANDLE);
        }
        startDiscovery([h](FoundHost f) {
            auto* p = new FoundHost(std::move(f));
            if (!PostMessageW(h, WM_FOUND, 0, (LPARAM)p)) delete p;
        });
        return 0;
    case WM_FOUND: {
        std::unique_ptr<FoundHost> f((FoundHost*)l);
        bool dup = false;
        if (app.test)
            if (FILE* o = _wfopen((dataDir() + L"\\found.log").c_str(), L"a")) {
                fprintf(o, "%s %s %d\n", f->name.c_str(), f->addr.c_str(), f->port);
                fclose(o);
            }
        for (auto& x : found)
            if ((x.addr == f->addr || x.name == f->name) && x.port == f->port) {
                if (x.addr.rfind("100.", 0) == 0) x.addr = f->addr;
                x.name = f->name;
                dup = true;
            } /* one row per computer; prefer its home-network address to its Tailscale one */
        if (!dup && found.size() < 32) found.push_back(*f);
        launcherChanged();
        return 0;
    }
    case WM_SESSION: {
        std::unique_ptr<SessionEvent> e((SessionEvent*)l);
        if (app.session && e->session == app.session->id) app.onSession(*e);
        return 0;
    }
    // what the Mac should report depends on whether this page can be seen
    case WM_SHOWWINDOW: PostMessageW(h, WM_APP + 5, 0, 0); break;
    case WM_APP + 5: app.barWatch(); return 0;
    case WM_TIMER:
        if (w == 81) {
            openAppMenu();
            return 0;
        }
        if (w == 82) {
            openBarMenu();
            return 0;
        }
        if (w == kClipTimer) {
            KillTimer(h, kClipTimer);
            app.pushClipboard();
            return 0;
        }
        break;
    case WM_WTSSESSION_CHANGE:
        if (w == WTS_SESSION_LOCK || w == WTS_SESSION_UNLOCK) app.setAway(w == WTS_SESSION_LOCK, app.screenOff);
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_POWERSETTINGCHANGE) {
            auto* p = (POWERBROADCAST_SETTING*)l;
            if (p->PowerSetting == kScreenState && p->DataLength >= 4) {
                DWORD v;
                memcpy(&v, p->Data, 4);
                app.setAway(app.locked, v == 0);
            }
        }
        return TRUE;
    // give the program that is copying time to finish
    case WM_CLIPBOARDUPDATE: SetTimer(h, kClipTimer, 60, nullptr); return 0;
    case WM_CLIPREADY: {
        std::unique_ptr<Bytes> b((Bytes*)l);
        if ((DWORD)w == app.clipSeq) app.send(M_CLIP, std::move(*b));
        return 0;
    }
    case WM_COPYDATA: {
        auto* cd = (COPYDATASTRUCT*)l;
        if (cd->dwData == 0x504F && cd->cbData < 512) {
            std::string id((char*)cd->lpData, cd->cbData);
            if (id.empty())
                launcherShow(true);
            else
                app.openApp(id);
        }
        return TRUE;
    }
    case WM_PAINT: paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (rt && w != SIZE_MINIMIZED) rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
        placeEdit();
        launcherChanged();
        app.barWatch();
        return 0;
    case WM_DPICHANGED: {
        auto* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        rt.Reset();
        makeFont();
        placeEdit();
        launcherChanged();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* i = (MINMAXINFO*)l;
        float d = GetDpiForWindow(h) / 96.f;
        i->ptMinTrackSize = {(LONG)(560 * d), (LONG)(420 * d)};
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        auto t = th();
        SetTextColor((HDC)w, cr(t.text));
        SetBkColor((HDC)w, cr(t.card));
        if (!editBrush) editBrush = CreateSolidBrush(cr(t.card));
        return (LRESULT)editBrush;
    }
    case WM_COMMAND:
        if (LOWORD(w) == kEdit && HIWORD(w) == 0xFFFF)
            goAddress();
        else if (LOWORD(w) == kEdit && HIWORD(w) == EN_CHANGE) {
            wchar_t b[128];
            GetWindowTextW(edit, b, 128);
            query = inApps() ? narrow(b) : "";
            kbd = 0;
            scroll = 0;
            launcherChanged();
        }
        return 0;
    case WM_MOUSEMOVE: {
        auto* t = at(l);
        std::string k = t ? t->key : "";
        if (k != hoverKey) {
            hoverKey = k;
            launcherChanged();
        }
        TRACKMOUSEEVENT e{sizeof e, TME_LEAVE, h, 0};
        TrackMouseEvent(&e);
        return 0;
    }
    case WM_MOUSELEAVE:
        hoverKey.clear();
        launcherChanged();
        return 0;
    case WM_LBUTTONUP:
        if (auto* t = at(l)) {
            auto go = t->go;
            go();
            launcherChanged();
        }
        return 0;
    case WM_RBUTTONUP:
        if (auto* t = at(l); t && t->menu) {
            auto menu = t->menu;
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ClientToScreen(h, &p);
            menu(p);
        }
        return 0;
    case WM_LBUTTONDOWN:
        stopNaming(true);
        if (!app.test) SetFocus(edit);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && (HWND)w == h) {
            SetCursor(LoadCursor(nullptr, hoverKey.empty() ? IDC_ARROW : IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEWHEEL: {
        RECT r;
        GetClientRect(h, &r);
        float vh = r.bottom / dpi() - viewTop;
        scroll = std::clamp(scroll - GET_WHEEL_DELTA_WPARAM(w) * .8f, 0.f, std::max(0.f, contentH - vh));
        stopNaming(true);
        launcherChanged();
        return 0;
    }
    case WM_SETFOCUS: SetFocus(edit); return 0;
    case WM_CLOSE:
        settingUp = false;
        ShowWindow(h, SW_HIDE);
        maybeQuit();
        return 0;
    case WM_DESTROY:
        trayEnd();
        if (powerNote) UnregisterPowerSettingNotification(powerNote);
        if (!app.test) WTSUnRegisterSessionNotification(h);
        stopDiscovery();
        RemoveClipboardFormatListener(h);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}  // namespace

HWND createLauncher() {
    WNDCLASSEXW k{};
    k.cbSize = sizeof k;
    k.lpfnWndProc = proc;
    k.hInstance = app.inst;
    k.lpszClassName = L"PortholeLauncher";
    k.hCursor = LoadCursor(nullptr, IDC_ARROW);
    k.hIcon = LoadIconW(app.inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&k);
    UINT d = GetDpiForSystem();
    int w = MulDiv(780, d, 96), h = MulDiv(600, d, 96);
    HWND x = CreateWindowExW(app.test ? WS_EX_NOACTIVATE : 0, k.lpszClassName, L"Porthole",
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, app.test ? app.testX : CW_USEDEFAULT,
                             app.test ? app.testY : CW_USEDEFAULT, w, h, nullptr, nullptr, app.inst, nullptr);
    BOOL dk = app.dark;
    DwmSetWindowAttribute(x, DWMWA_USE_IMMERSIVE_DARK_MODE, &dk, sizeof dk);
    COLORREF cap = cr(th().bg);
    DwmSetWindowAttribute(x, DWMWA_CAPTION_COLOR, &cap, sizeof cap);
    return x;
}

void launcherChanged() {
    if (app.launcher) {
        placeEdit();
        InvalidateRect(app.launcher, nullptr, FALSE);
    }
}

void launcherShow(bool act) {
    if (app.test) {
        ShowWindow(app.launcher, SW_SHOWNOACTIVATE);
        return;
    }
    ShowWindow(app.launcher, IsIconic(app.launcher) ? SW_RESTORE : SW_SHOW);
    if (act) SetForegroundWindow(app.launcher);
}

void launcherPairing(const std::string& k, bool changed) {
    if (app.test)
        if (FILE* o = _wfopen((dataDir() + L"\\pair.log").c_str(), L"a")) {
            fprintf(o, "%s\n", changed ? "CHANGED" : "new");
            fclose(o);
        }
    code = k;
    codeChanged = changed;
    connecting = false;
    launcherShow(true);
    launcherChanged();
}

void launcherStatus(const std::string& s, bool err) {
    status = s;
    statusErr = err;
    connecting = app.session && !app.ready && !err && app.hostName.empty();
    if (err || !app.session) code.clear();
    launcherChanged();
}

void launcherMenus(const std::string& id) {
    if (menuFor == id) openAppMenu();
    if (barMenuFor == id) openBarMenu();
    launcherChanged();
}

bool launcherVisible() {
    return app.launcher && IsWindowVisible(app.launcher) && !IsIconic(app.launcher);
}

void launcherBar(const std::string& key) {
    if (key.empty())
        std::erase_if(bmps, [](auto& b) { return b.first.rfind("bar:", 0) == 0; });
    else
        bmps.erase("bar:" + key);
    launcherChanged();
}

void launcherSettings() {
    settingUp = true;
    scroll = 0;
    if (!launcherVisible()) launcherShow(true);
    launcherChanged();
}

void launcherAppIcon(const std::string& id) {
    bmps.erase(id);
    launcherChanged();
}
