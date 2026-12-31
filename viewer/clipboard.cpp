#include "clipboard.h"
#include "util.h"
#include <gdiplus.h>
#include <shlwapi.h>
#include <memory>
namespace G = Gdiplus;
void iconsInit();
static const size_t kMaxText = 4 << 20, kMaxPicture = 20 << 20;

enum : uint8_t { K_TEXT = 1, K_HTML, K_RTF, K_PNG };

Bytes packClip(const Clip& c) {
    ByteWriter w;
    auto s = [&](uint8_t k, const std::string& t) {
        if (!t.empty() && t.size() <= kMaxText) w.u8(k).str(t);
    };
    s(K_TEXT, c.text);
    s(K_HTML, c.html);
    if (!c.rtf.empty() && c.rtf.size() <= kMaxText) w.u8(K_RTF).blob(c.rtf);
    if (!c.png.empty() && c.png.size() <= kMaxPicture) w.u8(K_PNG).blob(c.png);
    return w.out;
}

Clip unpackClip(const Bytes& b) {
    Clip c;
    ByteReader r(b);
    while (r.left()) {
        uint8_t k = r.u8();
        if (k == K_TEXT)
            c.text = r.str();
        else if (k == K_HTML)
            c.html = r.str();
        else if (k == K_RTF)
            c.rtf = r.blob();
        else if (k == K_PNG)
            c.png = r.blob();
        else
            r.blob();
    }
    return c;
}

std::string toCfHtml(const std::string& html) {
    const std::string a = "<html><body>\r\n<!--StartFragment-->", z = "<!--EndFragment-->\r\n</body></html>";
    char h[160];
    const char* f =
        "Version:0.9\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\nStartFragment:%010zu\r\nEndFragment:%010zu\r\n";
    size_t n = (size_t)snprintf(h, sizeof h, f, (size_t)0, (size_t)0, (size_t)0, (size_t)0), s = n + a.size(),
           e = s + html.size();
    snprintf(h, sizeof h, f, n, e + z.size(), s, e);
    return h + a + html + z;
}

std::string fromCfHtml(const std::string& cf) {
    auto at = [&](const char* k) -> long long {
        size_t p = cf.find(k);
        if (p == std::string::npos || p > 1000) return -1;
        return atoll(cf.c_str() + p + strlen(k));
    };
    auto cut = [&](long long a, long long b) {
        return a > 0 && b > a && b <= (long long)cf.size() ? cf.substr((size_t)a, (size_t)(b - a)) : std::string();
    };
    std::string r = cut(at("StartHTML:"), at("EndHTML:"));
    return r.empty() ? cut(at("StartFragment:"), at("EndFragment:")) : r;
}

static UINT fHtml() {
    static UINT f = RegisterClipboardFormatW(L"HTML Format");
    return f;
}

static UINT fRtf() {
    static UINT f = RegisterClipboardFormatW(L"Rich Text Format");
    return f;
}

static UINT fPng() {
    static UINT f = RegisterClipboardFormatW(L"PNG");
    return f;
}

// the program that is copying may still have it open
static bool openFor(HWND h) {
    for (int i = 0; i < 10; i++) {
        if (OpenClipboard(h)) return true;
        Sleep(10);
    }
    return false;
}

struct Closer {
    ~Closer() { CloseClipboard(); }
};

static Bytes grab(UINT f, size_t max) {
    Bytes b;
    if (HANDLE h = GetClipboardData(f))
        if (auto* p = (const uint8_t*)GlobalLock(h)) {
            size_t n = GlobalSize(h);
            if (n <= max) b.assign(p, p + n);
            GlobalUnlock(h);
        }
    return b;
}

static bool put(UINT f, const void* p, size_t n) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!g) return false;
    memcpy(GlobalLock(g), p, n);
    GlobalUnlock(g);
    if (SetClipboardData(f, g)) return true;
    GlobalFree(g);
    return false;
}

static bool isPrivate() {
    if (IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")))
        return true;
    // present on ordinary copies too: only a zero means "keep this here"
    for (auto n : {L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"}) {
        UINT f = RegisterClipboardFormatW(n);
        if (!IsClipboardFormatAvailable(f)) continue;
        Bytes b = grab(f, 64);
        DWORD v = 1;
        if (b.size() >= 4) memcpy(&v, b.data(), 4);
        if (!v) return true;
    }
    return false;
}

ClipRead readClipboard(HWND owner, Clip& c) {
    // files: not supported
    if (!openFor(owner)) return ClipRead::Busy;
    Closer done;
    if (isPrivate()) return ClipRead::Private;
    if (IsClipboardFormatAvailable(CF_HDROP)) return ClipRead::Nothing;
    Bytes t = grab(CF_UNICODETEXT, kMaxText * 2);
    if (t.size() >= 2) {
        auto* p = (const wchar_t*)t.data();
        std::wstring s(p, wcsnlen(p, t.size() / 2)), u;
        for (size_t i = 0; i < s.size(); i++)
            if (s[i] != L'\r' || i + 1 >= s.size() || s[i + 1] != L'\n') u += s[i];
        c.text = narrow(u);
    }
    Bytes h = grab(fHtml(), kMaxText);
    if (!h.empty()) c.html = fromCfHtml(std::string((const char*)h.data(), strnlen((const char*)h.data(), h.size())));
    c.rtf = grab(fRtf(), kMaxText);
    while (!c.rtf.empty() && !c.rtf.back()) c.rtf.pop_back();
    if (c.text.empty()) {
        c.png = grab(fPng(), kMaxPicture);
        if (c.png.empty())
            if (auto b = (HBITMAP)GetClipboardData(CF_BITMAP))
                c.bitmap = (HBITMAP)CopyImage(b, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
    }
    return c.empty() && !c.bitmap ? ClipRead::Nothing : ClipRead::Ok;
}

bool writeClipboard(HWND owner, const Clip& in) {
    Clip c = in;
    uint32_t pw, ph;
    if (!pngSize(c.png, pw, ph) || (uint64_t)pw * ph > 100'000'000) c.png.clear();
    if (c.empty() || !openFor(owner)) return false;
    Closer done;
    EmptyClipboard();
    bool any = false;
    if (!c.text.empty()) {
        std::wstring w = widen(c.text), u;
        for (size_t i = 0; i < w.size(); i++) {
            if (w[i] == L'\n' && (!i || w[i - 1] != L'\r')) u += L'\r';
            u += w[i];
        }
        any |= put(CF_UNICODETEXT, u.c_str(), (u.size() + 1) * 2);
    }
    if (!c.html.empty()) {
        std::string h = toCfHtml(c.html);
        any |= put(fHtml(), h.c_str(), h.size() + 1);
    }
    if (!c.rtf.empty()) {
        Bytes r = c.rtf;
        r.push_back(0);
        any |= put(fRtf(), r.data(), r.size());
    }
    if (!c.png.empty()) {
        iconsInit();
        any |= put(fPng(), c.png.data(), c.png.size());
        // older programs only know plain bitmaps, without transparency
        if (IStream* s = SHCreateMemStream(c.png.data(), (UINT)c.png.size())) {
            {
                G::Bitmap pic(s);
                int w = (int)pic.GetWidth(), h = (int)pic.GetHeight();
                if (pic.GetLastStatus() == G::Ok && w > 0 && h > 0 && (size_t)w * h <= 100'000'000) {
                    Bytes d(sizeof(BITMAPINFOHEADER) + (size_t)w * h * 4);
                    BITMAPINFOHEADER b{sizeof b, w, h, 1, 32, BI_RGB, (DWORD)((size_t)w * h * 4), 0, 0, 0, 0};
                    memcpy(d.data(), &b, sizeof b);
                    G::Bitmap out(w, h, -w * 4, PixelFormat32bppRGB, d.data() + sizeof b + (size_t)(h - 1) * w * 4);
                    {
                        G::Graphics g(&out);
                        g.Clear(G::Color(255, 255, 255));
                        g.DrawImage(&pic, G::Rect(0, 0, w, h), 0, 0, w, h, G::UnitPixel);
                    }
                    for (size_t i = sizeof b + 3; i < d.size(); i += 4) d[i] = 255;
                    any |= put(CF_DIB, d.data(), d.size());
                }
            }
            s->Release();
        }
    }
    return any;
}

Bytes pictureToPng(HBITMAP h) {
    iconsInit();
    Bytes r;
    std::unique_ptr<G::Bitmap> b(G::Bitmap::FromHBITMAP(h, nullptr));
    if (!b || b->GetLastStatus() != G::Ok) return r;
    static const CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    IStream* s = SHCreateMemStream(nullptr, 0);
    if (!s) return r;
    if (b->Save(s, &png, nullptr) == G::Ok) {
        STATSTG st{};
        s->Stat(&st, STATFLAG_NONAME);
        if (st.cbSize.QuadPart <= (ULONGLONG)kMaxPicture) {
            r.resize((size_t)st.cbSize.QuadPart);
            LARGE_INTEGER z{};
            s->Seek(z, STREAM_SEEK_SET, nullptr);
            ULONG got = 0;
            s->Read(r.data(), (ULONG)r.size(), &got);
            r.resize(got);
        }
    }
    s->Release();
    return r;
}
