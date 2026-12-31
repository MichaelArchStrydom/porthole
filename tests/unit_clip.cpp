// Tests real copy and paste through Windows, on a separate window station with its own clipboard, so yours is not
// touched.
#include "../viewer/clipboard.h"
#include <cstdio>
static int passes, fails;

static void CHECK(bool ok, const char* n) {
    ok ? passes++ : fails++;
    printf("%s%s\n", ok ? "ok    " : "FAIL  ", n);
}

static void putRaw(UINT f, const void* p, size_t n) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
    memcpy(GlobalLock(g), p, n);
    GlobalUnlock(g);
    SetClipboardData(f, g);
}

int main() {
    HWINSTA old = GetProcessWindowStation(), ws = CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
    if (!ws || ws == old || !SetProcessWindowStation(ws)) {
        printf("FAIL  no separate clipboard (%lu)\n0 passed, 1 failed\n", GetLastError());
        return 1;
    }
    HDESK d = CreateDesktopW(L"clip", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (d) SetThreadDesktop(d);
    HWND w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, nullptr, nullptr);
    // the same bytes are in SelfTest.swift
    const Bytes sample = {1, 9, 0,    0,    0,    0x68, 0xC3, 0xA9, 0x0A, 0xE2, 0x8C, 0x98, 0x21, 0x0A, 2, 8, 0,
                          0, 0, 0x3C, 0x62, 0x3E, 0x68, 0x3C, 0x2F, 0x62, 0x3E, 9,    1,    0,    0,    0, 7};
    Clip c = unpackClip(sample);
    CHECK(c.text == "h\xC3\xA9\n\xE2\x8C\x98!\n" && c.html == "<b>h</b>" && c.png.empty(),
          "a message from the Mac is understood, and unknown kinds are skipped");
    Bytes known(sample.begin(), sample.end() - 6);
    CHECK(packClip(c) == known, "and packs back to the same bytes");
    CHECK(writeClipboard(w, c), "text goes onto the clipboard");
    OpenClipboard(w);
    auto* t = (wchar_t*)GlobalLock(GetClipboardData(CF_UNICODETEXT));
    CHECK(t && std::wstring(t) == L"h\u00E9\r\n\u2318!\r\n", "with Windows line ends");
    auto* h = (char*)GlobalLock(GetClipboardData(RegisterClipboardFormatW(L"HTML Format")));
    std::string cf = h ? h : "";
    CloseClipboard();
    CHECK(cf.find("<!--StartFragment--><b>h</b><!--EndFragment-->") != std::string::npos &&
              fromCfHtml(cf).find("<b>h</b>") != std::string::npos,
          "and HTML in the form Word and browsers want");
    size_t sf = (size_t)atoi(cf.c_str() + cf.find("StartFragment:") + 14);
    CHECK(cf.compare(sf, 8, "<b>h</b>") == 0, "whose positions are right");
    Clip r;
    CHECK(readClipboard(w, r) == ClipRead::Ok && r.text == c.text && r.html.find("<b>h</b>") != std::string::npos,
          "it reads back the same, with Mac line ends");
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), 40, -30, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    uint32_t* px;
    HBITMAP bm = CreateDIBSection(dc, &bi, 0, (void**)&px, 0, 0);
    for (int i = 0; i < 1200; i++) px[i] = i % 40 < 20 ? 0xDC1E1E : 0x1E3CDC;
    OpenClipboard(w);
    EmptyClipboard();
    HBITMAP copy = (HBITMAP)CopyImage(bm, IMAGE_BITMAP, 0, 0, 0);
    SetClipboardData(CF_BITMAP, copy);
    CloseClipboard();
    Clip p;
    CHECK(readClipboard(w, p) == ClipRead::Ok && p.bitmap && p.text.empty(), "a copied picture is found");
    p.png = pictureToPng(p.bitmap);
    DeleteObject(p.bitmap);
    p.bitmap = nullptr;
    CHECK(p.png.size() > 60 && p.png[1] == 'P', "and turned into PNG");
    CHECK(writeClipboard(w, p), "a picture goes onto the clipboard");
    OpenClipboard(w);
    auto* dib = (uint8_t*)GlobalLock(GetClipboardData(CF_DIB));
    auto* b = (BITMAPINFOHEADER*)dib;
    uint32_t* q = (uint32_t*)(dib + (b ? b->biSize : 0));
    CHECK(b && b->biWidth == 40 && b->biHeight == 30 && (q[0] & 0xFFFFFF) == 0xDC1E1E &&
              (q[39] & 0xFFFFFF) == 0x1E3CDC && (q[29 * 40] & 0xFFFFFF) == 0xDC1E1E,
          "with the right size and colours");
    CHECK(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG")), "and as PNG");
    CloseClipboard();
    auto withFlag = [&](const wchar_t* f, DWORD v) {
        OpenClipboard(w);
        EmptyClipboard();
        putRaw(CF_UNICODETEXT, L"pw", 6);
        putRaw(RegisterClipboardFormatW(f), &v, 4);
        CloseClipboard();
        Clip x;
        return readClipboard(w, x);
    };
    CHECK(withFlag(L"ExcludeClipboardContentFromMonitorProcessing", 1) == ClipRead::Private &&
              withFlag(L"CanIncludeInClipboardHistory", 0) == ClipRead::Private &&
              withFlag(L"CanUploadToCloudClipboard", 0) == ClipRead::Private,
          "passwords stay on this PC");
    CHECK(withFlag(L"CanIncludeInClipboardHistory", 1) == ClipRead::Ok,
          "an ordinary copy that allows history is shared");
    bool threw = false;
    try {
        unpackClip({1, 200, 0, 0, 0, 1});
    } catch (ParseError&) {
        threw = true;
    }
    CHECK(threw, "a broken message is refused");
    srand(2);
    for (int i = 0; i < 50000; i++) {
        std::string s = "StartHTML:" + std::to_string(rand()) + "\r\nEndHTML:" + std::to_string(rand() % 300) +
                        "\r\nStartFragment:" + std::to_string(rand() % 99 - 9) +
                        "\r\nEndFragment:" + std::to_string(rand() % 200) + std::string(rand() % 90, 'x');
        fromCfHtml(s);
    }
    CHECK(true, "nonsense HTML headers do no harm");
    printf("%d passed, %d failed\n", passes, fails);
    return fails != 0;
}
