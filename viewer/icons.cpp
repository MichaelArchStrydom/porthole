#include "icons.h"
#include <objidl.h>
#include <algorithm>
#include <cmath>
#include <memory>
using std::max;
using std::min;
#include <gdiplus.h>
#include <shlwapi.h>
namespace G = Gdiplus;

void iconsInit() {
    static ULONG_PTR t = 0;
    if (!t) {
        G::GdiplusStartupInput in;
        G::GdiplusStartup(&t, &in, nullptr);
    }
}

static std::unique_ptr<G::Bitmap> load(const Bytes& png) {
    uint32_t pw, ph;
    if (!pngSize(png, pw, ph) || pw > 2048 || ph > 2048) return nullptr;
    IStream* s = SHCreateMemStream(png.data(), (UINT)png.size());
    if (!s) return nullptr;
    std::unique_ptr<G::Bitmap> b(new G::Bitmap(s));
    s->Release();
    if (b->GetLastStatus() != G::Ok || b->GetWidth() == 0) return nullptr;
    // detach from the stream
    std::unique_ptr<G::Bitmap> c(new G::Bitmap(b->GetWidth(), b->GetHeight(), PixelFormat32bppPARGB));
    G::Graphics g(c.get());
    g.DrawImage(b.get(), 0, 0, b->GetWidth(), b->GetHeight());
    return c;
}

static void applePath(G::GraphicsPath& p) {  // drawn in a 100 x 100 box
    p.StartFigure();
    p.AddBezier(50.f, 29.f, 56.f, 29.f, 61.f, 24.f, 70.f, 24.f);
    p.AddBezier(70.f, 24.f, 77.f, 24.f, 83.f, 27.f, 87.f, 33.f);
    p.AddBezier(87.f, 33.f, 78.f, 38.f, 74.f, 45.f, 74.f, 53.f);
    p.AddBezier(74.f, 53.f, 74.f, 63.f, 80.f, 70.f, 89.f, 74.f);
    p.AddBezier(89.f, 74.f, 84.f, 87.f, 76.f, 98.f, 67.f, 98.f);
    p.AddBezier(67.f, 98.f, 61.f, 98.f, 57.f, 95.f, 51.f, 95.f);
    p.AddBezier(51.f, 95.f, 44.f, 95.f, 40.f, 98.f, 35.f, 98.f);
    p.AddBezier(35.f, 98.f, 24.f, 98.f, 12.f, 78.f, 12.f, 57.f);
    p.AddBezier(12.f, 57.f, 12.f, 37.f, 23.f, 25.f, 35.f, 25.f);
    p.AddBezier(35.f, 25.f, 41.f, 25.f, 46.f, 29.f, 50.f, 29.f);
    p.CloseFigure();
    p.StartFigure();
    p.AddBezier(49.f, 23.f, 48.f, 12.f, 57.f, 3.f, 68.f, 2.f);
    p.AddBezier(68.f, 2.f, 69.f, 13.f, 60.f, 23.f, 49.f, 23.f);
    p.CloseFigure();
}

static std::unique_ptr<G::Bitmap> compose(const Bytes& png, const std::string& os, int n) {
    std::unique_ptr<G::Bitmap> out(new G::Bitmap(n, n, PixelFormat32bppPARGB));
    G::Graphics g(out.get());
    g.SetSmoothingMode(G::SmoothingModeAntiAlias);
    g.SetInterpolationMode(G::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(G::PixelOffsetModeHighQuality);
    if (auto b = load(png)) {
        G::ImageAttributes ia;
        ia.SetWrapMode(G::WrapModeTileFlipXY);
        g.DrawImage(b.get(), G::Rect(0, 0, n, n), 0, 0, b->GetWidth(), b->GetHeight(), G::UnitPixel, &ia);
    } else {
        G::GraphicsPath p;
        float r = n * .22f, m = n * .08f, e = n - m;
        p.AddArc(m, m, 2 * r, 2 * r, 180, 90);
        p.AddArc(e - 2 * r, m, 2 * r, 2 * r, 270, 90);
        p.AddArc(e - 2 * r, e - 2 * r, 2 * r, 2 * r, 0, 90);
        p.AddArc(m, e - 2 * r, 2 * r, 2 * r, 90, 90);
        p.CloseFigure();
        G::SolidBrush f(G::Color(255, 120, 128, 140));
        g.FillPath(&f, &p);
    }
    // the badge takes more of a tiny icon so it stays readable in the taskbar
    float k = n <= 20 ? .60f : n <= 32 ? .52f : n <= 48 ? .46f : .40f, d = n * k, x = n - d, y = n - d;
    G::SolidBrush ring(G::Color(255, 255, 255, 255)), dark(G::Color(255, 28, 28, 30)), blue(G::Color(255, 0, 103, 192));
    bool mac = os == "macos";
    g.FillEllipse(&ring, x, y, d - .5f, d - .5f);
    float in = d * .05f;
    g.FillEllipse(mac ? &dark : &blue, x + in, y + in, d - .5f - 2 * in, d - .5f - 2 * in);
    if (mac) {
        G::GraphicsPath p;
        applePath(p);
        G::Matrix m;
        float s = d * .60f / 100;
        m.Translate(x + d * .5f - 50 * s - d * .01f, y + d * .47f - 50 * s);
        m.Scale(s, s);
        p.Transform(&m);
        g.FillPath(&ring, &p);
    } else {
        float s = d * .23f, gp = max(.6f, d * .035f), cx = x + d / 2 - .25f, cy = y + d / 2 - .25f;
        for (int i = 0; i < 4; i++)
            g.FillRectangle(&ring, i & 1 ? cx + gp / 2 : cx - gp / 2 - s, i & 2 ? cy + gp / 2 : cy - gp / 2 - s, s, s);
    }
    return out;
}

HICON badgedIcon(const Bytes& png, const std::string& os, int n) {
    iconsInit();
    HICON h = nullptr;
    compose(png, os, n)->GetHICON(&h);
    return h;
}

static Bytes toPng(G::Bitmap& b) {
    CLSID id;
    CLSIDFromString(L"{557CF406-1A04-11D3-9A73-0000F81EF32E}", &id);
    IStream* s = nullptr;
    CreateStreamOnHGlobal(nullptr, TRUE, &s);
    b.Save(s, &id, nullptr);
    STATSTG st;
    s->Stat(&st, STATFLAG_NONAME);
    Bytes r((size_t)st.cbSize.QuadPart);
    LARGE_INTEGER z{};
    s->Seek(z, STREAM_SEEK_SET, nullptr);
    ULONG got;
    s->Read(r.data(), (ULONG)r.size(), &got);
    s->Release();
    return r;
}

Bytes badgedPng(const Bytes& png, const std::string& os, int n) {
    iconsInit();
    return toPng(*compose(png, os, n));
}

Bytes badgedIco(const Bytes& png, const std::string& os) {
    iconsInit();
    const int sizes[] = {16, 20, 24, 32, 40, 48, 64, 256};
    ByteWriter w;
    w.u16(0).u16(1).u16(std::size(sizes));
    std::vector<Bytes> imgs;
    uint32_t off = 6 + 16 * (uint32_t)std::size(sizes);
    for (int n : sizes) {
        imgs.push_back(toPng(*compose(png, os, n)));
        w.u8((uint8_t)n).u8((uint8_t)n).u8(0).u8(0).u16(1).u16(32).u32((uint32_t)imgs.back().size()).u32(off);
        off += (uint32_t)imgs.back().size();
    }
    for (auto& i : imgs) w.raw(i.data(), i.size());
    return w.out;
}

bool badgedPixels(const Bytes& png, const std::string& os, int n, Bytes& out) {
    iconsInit();
    auto b = compose(png, os, n);
    G::BitmapData d;
    G::Rect r(0, 0, n, n);
    if (b->LockBits(&r, G::ImageLockModeRead, PixelFormat32bppPARGB, &d) != G::Ok) return false;
    out.resize((size_t)n * n * 4);
    for (int y = 0; y < n; y++) memcpy(out.data() + (size_t)y * n * 4, (uint8_t*)d.Scan0 + y * d.Stride, (size_t)n * 4);
    b->UnlockBits(&d);
    return true;
}

HCURSOR cursorFromPng(const Bytes& png, int w, int h, int hx, int hy) {
    iconsInit();
    auto b = load(png);
    if (!b || w <= 0 || h <= 0 || w > 256 || h > 256) return nullptr;
    G::Bitmap c(w, h, PixelFormat32bppARGB);
    {
        G::Graphics g(&c);
        g.SetInterpolationMode(G::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(G::PixelOffsetModeHighQuality);
        g.DrawImage(b.get(), G::Rect(0, 0, w, h));
    }
    HICON i = nullptr;
    c.GetHICON(&i);
    if (!i) return nullptr;
    ICONINFO ii{};
    GetIconInfo(i, &ii);
    ii.fIcon = FALSE;
    ii.xHotspot = std::clamp(hx, 0, w - 1);
    ii.yHotspot = std::clamp(hy, 0, h - 1);
    HCURSOR r = (HCURSOR)CreateIconIndirect(&ii);
    DeleteObject(ii.hbmColor);
    DeleteObject(ii.hbmMask);
    DestroyIcon(i);
    return r;
}

// ---- the Mac's menu bar
struct Px {
    G::Bitmap& b;
    G::BitmapData d{};
    bool ok;

    Px(G::Bitmap& x, UINT mode) : b(x) {
        G::Rect r(0, 0, x.GetWidth(), x.GetHeight());
        ok = b.LockBits(&r, mode, PixelFormat32bppPARGB, &d) == G::Ok;
    }

    ~Px() {
        if (ok) b.UnlockBits(&d);
    }

    uint8_t* at(UINT px, UINT y) { return (uint8_t*)d.Scan0 + (ptrdiff_t)y * d.Stride + px * 4; }
};

// false: it has colours of its own, left as they are
static bool tint(G::Bitmap& b, COLORREF ink) {
    Px p(b, G::ImageLockModeRead | G::ImageLockModeWrite);
    if (!p.ok) return false;
    uint64_t inked = 0, coloured = 0, light = 0, alpha = 0;
    int top = 1;
    for (UINT y = 0; y < p.d.Height; y++)
        for (UINT x = 0; x < p.d.Width; x++) {
            auto* q = p.at(x, y);
            if (q[3] < 40) continue;
            int hi = max({q[0], q[1], q[2]}), lo = min({q[0], q[1], q[2]});
            inked++;
            coloured += (hi - lo) * 255 / q[3] > 45;
            light += (q[0] + q[1] + q[2]) / 3;
            alpha += q[3];
            top = max(top, (q[0] + q[1] + q[2]) / 3);
        }
    if (coloured * 30 > inked) return false;
    bool white = light * 2 > alpha;
    int c[3] = {GetBValue(ink), GetGValue(ink), GetRValue(ink)};
    for (UINT y = 0; y < p.d.Height; y++)
        for (UINT x = 0; x < p.d.Width; x++) {
            auto* q = p.at(x, y);
            int l = (q[0] + q[1] + q[2]) / 3, a = std::clamp(white ? l * 255 / top : q[3] - l, 0, 255);
            for (int k = 0; k < 3; k++) q[k] = (uint8_t)(c[k] * a / 255);
            q[3] = (uint8_t)a;
        }
    return true;
}

bool barPixels(const Bytes& png, COLORREF ink, int w, int h, Bytes& out) {
    iconsInit();
    auto b = load(png);
    if (!b || w <= 0 || h <= 0 || w > 2048 || h > 512) return false;
    tint(*b, ink);
    G::Bitmap c(w, h, PixelFormat32bppPARGB);
    {
        G::Graphics g(&c);
        g.SetInterpolationMode((UINT)w == b->GetWidth() ? G::InterpolationModeNearestNeighbor
                                                        : G::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(G::PixelOffsetModeHighQuality);
        g.DrawImage(b.get(), G::Rect(0, 0, w, h));
    }
    Px p(c, G::ImageLockModeRead);
    if (!p.ok) return false;
    out.resize((size_t)w * h * 4);
    for (int y = 0; y < h; y++) memcpy(out.data() + (size_t)y * w * 4, p.at(0, y), (size_t)w * 4);
    return true;
}

HICON barIcon(const Bytes& png, COLORREF ink, int n) {
    iconsInit();
    auto b = load(png);
    if (!b) return nullptr;
    tint(*b, ink);
    int x0 = 1 << 20, y0 = x0, x1 = -1, y1 = -1;
    {
        Px p(*b, G::ImageLockModeRead);
        if (!p.ok) return nullptr;
        for (int y = 0; y < (int)p.d.Height; y++)
            for (int x = 0; x < (int)p.d.Width; x++)
                if (p.at(x, y)[3] > 24) {
                    x0 = min(x0, x);
                    x1 = max(x1, x);
                    y0 = min(y0, y);
                    y1 = max(y1, y);
                }
    }
    // a slight enlargement only blurs
    if (x1 < x0) return nullptr;
    float w = x1 - x0 + 1.f, h = y1 - y0 + 1.f, k = min(n / w, n / h);
    if (k > 1 && k < 1.2f) k = 1;
    G::Bitmap c(n, n, PixelFormat32bppARGB);
    {
        G::Graphics g(&c);
        g.SetInterpolationMode(G::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(G::PixelOffsetModeHighQuality);
        float dw = w * k, dh = h * k;
        G::RectF to(std::floor((n - dw) / 2), std::floor((n - dh) / 2), dw, dh);
        g.DrawImage(b.get(), to, (float)x0, (float)y0, w, h, G::UnitPixel);
    }
    HICON i = nullptr;
    c.GetHICON(&i);
    return i;
}

HICON batteryIcon(int pc, bool charging, bool saving, bool number, COLORREF ink, int n) {
    iconsInit();
    pc = std::clamp(pc, 0, 100);
    G::Bitmap c(n, n, PixelFormat32bppARGB);
    G::Graphics g(&c);
    g.SetSmoothingMode(G::SmoothingModeAntiAlias);
    G::Color base(255, GetRValue(ink), GetGValue(ink), GetBValue(ink)),
        faint(110, GetRValue(ink), GetGValue(ink), GetBValue(ink));
    G::Color fill = charging   ? G::Color(255, 52, 199, 89)
                    : pc <= 20 ? G::Color(255, 255, 82, 72)
                    : saving   ? G::Color(255, 255, 190, 0)
                               : base;
    float u = n / 16.f;
    if (number) {  // the number, with its level as a bar underneath
        std::wstring s = std::to_wstring(pc);
        G::StringFormat f(G::StringFormat::GenericTypographic());
        f.SetFormatFlags(f.GetFormatFlags() | G::StringFormatFlagsNoWrap | G::StringFormatFlagsNoClip);
        G::FontFamily seg(L"Segoe UI");
        G::GraphicsPath p;
        p.AddString(s.c_str(), -1, &seg, G::FontStyleBold, 20, G::PointF(0, 0), &f);
        G::RectF b;
        p.GetBounds(&b);
        float H = 11 * u, k = min(H / b.Height, n / b.Width * 1.f), wx = min(n / (b.Width * k), 1.12f);
        G::Matrix m;
        m.Translate((n - b.Width * k * wx) / 2, (H - b.Height * k) / 2);
        m.Scale(k * wx, k);
        m.Translate(-b.X, -b.Y);
        p.Transform(&m);
        G::SolidBrush br(base);
        g.FillPath(&br, &p);
        G::SolidBrush bg(faint), fg(fill);
        float y = 13 * u, h = 3 * u;
        g.SetSmoothingMode(G::SmoothingModeNone);
        g.FillRectangle(&bg, 0.f, y, (float)n, h);
        g.FillRectangle(&fg, 0.f, y, std::round(n * pc / 100.f), h);
    } else {
        G::Pen pen(base, max(1.f, u));
        float x = .5f * u, y = 4 * u, w = 13 * u, h = 8 * u;
        g.DrawRectangle(&pen, x, y, w, h);
        G::SolidBrush cap(base), fg(fill);
        g.FillRectangle(&cap, x + w + u * .5f, y + 2.5f * u, 1.5f * u, 3 * u);
        g.FillRectangle(&fg, x + 1.5f * u, y + 1.5f * u, (w - 3 * u) * pc / 100, h - 3 * u);
        if (charging) {
            G::PointF z[] = {{8.2f * u, 1.5f * u},  {4 * u, 8.8f * u},     {6.8f * u, 8.8f * u},
                             {5.8f * u, 14.5f * u}, {10.4f * u, 7.2f * u}, {7.6f * u, 7.2f * u}};
            G::SolidBrush bolt(base);
            G::Pen edge(G::Color(255, 40, 40, 44), 1.2f * u);
            g.DrawPolygon(&edge, z, 6);
            g.FillPolygon(&bolt, z, 6);
        }
    }
    HICON i = nullptr;
    c.GetHICON(&i);
    return i;
}
