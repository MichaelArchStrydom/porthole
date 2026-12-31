// A pretend Mac for testing the viewer: same encryption and protocol, drawn windows, Windows' own H.264 encoder.
// usage: fakemac <port> <home folder> <log file> [--no-pairing] [--wrong-code] [--animate] [--desktops] [--bar] listens
// on 127.0.0.1 only
#include "../core/channel.h"
#include "../viewer/icons.h"
#include <cmath>
#include <random>
#include <initguid.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <cmath>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <thread>
// missing from MinGW
__CRT_UUID_DECL(ICodecAPI, 0x901db4c7, 0x31ce, 0x41a2, 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda)
using Microsoft::WRL::ComPtr;
static std::ofstream logf_;
static std::mutex logMx;

static void lg(const std::string& s) {
    std::lock_guard l(logMx);
    logf_ << GetTickCount64() << " " << s << "\n";
    logf_.flush();
}

static void hr(HRESULT h, const char* w) {
    if (FAILED(h)) {
        char b[100];
        snprintf(b, 100, "%s 0x%08lx", w, (unsigned long)h);
        throw std::runtime_error(b);
    }
}

struct Encoder {
    ComPtr<IMFTransform> t;
    int w, h;
    uint64_t n = 0;

    Encoder(int w_, int h_) : w(w_), h(h_) {
        hr(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&t)), "encoder");
        ComPtr<ICodecAPI> c;
        t.As(&c);
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        if (c) c->SetValue(&CODECAPI_AVLowLatencyMode, &v);
        ComPtr<IMFMediaType> o;
        MFCreateMediaType(&o);
        o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        o->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        o->SetUINT32(MF_MT_AVG_BITRATE, 20000000);
        MFSetAttributeSize(o.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(o.Get(), MF_MT_FRAME_RATE, 60, 1);
        o->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        o->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        hr(t->SetOutputType(0, o.Get(), 0), "enc out");
        ComPtr<IMFMediaType> i;
        MFCreateMediaType(&i);
        i->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        i->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(i.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(i.Get(), MF_MT_FRAME_RATE, 60, 1);
        i->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        hr(t->SetInputType(0, i.Get(), 0), "enc in");
        hr(t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "enc start");
    }

    Bytes encode(const Bytes& nv12) {
        ComPtr<IMFMediaBuffer> b;
        MFCreateMemoryBuffer((DWORD)nv12.size(), &b);
        BYTE* p;
        b->Lock(&p, 0, 0);
        memcpy(p, nv12.data(), nv12.size());
        b->Unlock();
        b->SetCurrentLength((DWORD)nv12.size());
        ComPtr<IMFSample> s;
        MFCreateSample(&s);
        s->AddBuffer(b.Get());
        s->SetSampleTime(n++ * 166666);
        s->SetSampleDuration(166666);
        hr(t->ProcessInput(0, s.Get(), 0), "enc feed");
        Bytes out;
        for (;;) {
            MFT_OUTPUT_STREAM_INFO si{};
            t->GetOutputStreamInfo(0, &si);
            ComPtr<IMFSample> os;
            MFCreateSample(&os);
            ComPtr<IMFMediaBuffer> ob;
            MFCreateMemoryBuffer(std::max<DWORD>(si.cbSize, 1 << 20), &ob);
            os->AddBuffer(ob.Get());
            MFT_OUTPUT_DATA_BUFFER o{};
            o.pSample = os.Get();
            DWORD st;
            HRESULT r = t->ProcessOutput(0, 1, &o, &st);
            if (r == MF_E_TRANSFORM_NEED_MORE_INPUT) break;
            hr(r, "enc out");
            LONGLONG ts = 0;
            os->GetSampleTime(&ts);
            if (int lag = (int)(n - 1) - (int)((ts + 80000) / 166666)) lg("ENCODER LAG " + std::to_string(lag));
            DWORD len;
            ob->Lock(&p, 0, &len);
            out.insert(out.end(), p, p + len);
            ob->Unlock();
        }
        return out;
    }
};

struct Win {
    uint32_t wid;
    std::string app, title;
    uint8_t kind = 0, flags = 3;
    uint32_t parent = 0;
    float x = 100, y = 100, w = 800, h = 600, minW = 400, minH = 300, scale = 0;
    bool stream = false, paused = false, dirty = true, key = true;
    std::unique_ptr<Encoder> enc;
    std::string typed;
    float mx = -50, my = -50;
    int frames = 0;
    size_t rep = 0;
    int repW = 0, repH = 0, tw = 0, th = 0;
};

// With PORTHOLE_REPLAY=<folder>, window 101 shows video recorded on a real Mac (tests/macprobe) instead of a drawing.
static const char* replayDir = getenv("PORTHOLE_REPLAY");

static bool replay(Win& w, int pw, int ph, Bytes& v, bool& key) {
    static std::map<std::pair<int, int>, std::vector<std::pair<bool, Bytes>>> cache;
    if (!replayDir || w.wid != 101) return false;
    auto& c = cache[{pw, ph}];
    if (c.empty()) {
        std::ifstream f(std::string(replayDir) + "/mac_" + std::to_string(pw) + "x" + std::to_string(ph) + ".bin",
                        std::ios::binary);
        uint8_t h[5];
        while (f.read((char*)h, 5)) {
            Bytes b(h[0] | h[1] << 8 | h[2] << 16 | h[3] << 24);
            f.read((char*)b.data(), b.size());
            c.push_back({h[4] != 0, std::move(b)});
        }
        lg("REPLAY " + std::to_string(pw) + "x" + std::to_string(ph) + " frames=" + std::to_string(c.size()));
    }
    if (c.empty()) return false;
    if (w.key || w.repW != pw || w.repH != ph) {
        w.rep = 0;
        w.key = false;
        w.repW = pw;
        w.repH = ph;
    }
    if (w.rep >= c.size()) {
        w.dirty = false;
        return true;
    }
    key = c[w.rep].first;
    v = c[w.rep].second;
    if (++w.rep == c.size()) lg("REPLAYED " + std::to_string(pw) + "x" + std::to_string(ph));
    w.dirty = true;
    return true;
}

// coloured corners, typed text and a dot where the mouse is
static Bytes draw(Win& w, int pw, int ph, int tick) {
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), pw, -ph, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bm = CreateDIBSection(dc, &bi, 0, &bits, 0, 0);
    auto old = SelectObject(dc, bm);
    float s = std::lround(w.w * w.scale) / w.w;
    auto R = [&](float x, float y, float ww, float hh, COLORREF c) {
        RECT r{(LONG)(x * s), (LONG)(y * s), (LONG)std::lround((x + ww) * s), (LONG)std::lround((y + hh) * s)};
        HBRUSH b = CreateSolidBrush(c);
        FillRect(dc, &r, b);
        DeleteObject(b);
    };
    R(0, 0, w.w + 2, w.h + 2, w.kind == 2 ? RGB(250, 250, 250) : RGB(255, 255, 255));
    if (w.kind != 2) {
        R(0, 0, w.w + 2, 52, RGB(232, 232, 236));
        for (int i = 0; i < 3; i++)
            R(60 + i * 20.f, 20, 12, 12, i == 0 ? RGB(255, 95, 87) : i == 1 ? RGB(254, 188, 46) : RGB(40, 200, 64));
    }
    float k = w.kind == 2 ? 12 : 40;
    R(0, 0, k, k, RGB(220, 30, 30));
    R(w.w - k, 0, k + 2, k, RGB(30, 170, 60));
    R(0, w.h - k, k, k + 2, RGB(30, 60, 220));
    R(w.w - k, w.h - k, k + 2, k + 2, RGB(240, 200, 30));
    HFONT f =
        CreateFontW(-(int)(18 * s), 0, 0, 0, 500, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    auto of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    std::string t = w.kind == 2 ? "Cut\nCopy\nPaste" : w.title + "\n" + w.typed;
    RECT tr{(LONG)(50 * s), (LONG)(70 * s), pw - 10, ph};
    if (w.kind == 2) tr = {(LONG)(20 * s), (LONG)(14 * s), pw, ph};
    DrawTextA(dc, t.c_str(), -1, &tr, DT_LEFT | DT_WORDBREAK);
    SelectObject(dc, of);
    DeleteObject(f);
    // one-pixel lines: any stretching turns them grey
    if (w.kind == 0)
        for (int i = 0; i < 40; i++) {
            RECT r{60 + i * 2, (LONG)(300 * s), 61 + i * 2, (LONG)(320 * s)};
            FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
    R(w.mx - 6, w.my - 6, 12, 12, RGB(230, 0, 230));
    if (tick) R(60 + (tick * 7) % 300, 200, 60, 60, RGB(20, 120, 240));
    GdiFlush();
    // outside the rounded corners: must never be seen
    if (w.kind == 2) {
        auto* q = (uint32_t*)bits;
        float r = 12 * s, W = w.w * s, H = w.h * s;
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                float cx = std::clamp(x + .5f, r, W - r), cy = std::clamp(y + .5f, r, H - r);
                if (std::hypot(x + .5f - cx, y + .5f - cy) > r) q[y * pw + x] = 0xFF00FF;
            }
    }
    Bytes nv((size_t)pw * ph * 3 / 2);
    auto* px = (uint8_t*)bits;
    auto Y = [&](int x, int y) { return px + ((size_t)y * pw + x) * 4; };
    for (int y = 0; y < ph; y++)
        for (int x = 0; x < pw; x++) {
            auto* p = Y(x, y);
            nv[(size_t)y * pw + x] =
                (uint8_t)std::lround(16 + (0.2126 * p[2] + 0.7152 * p[1] + 0.0722 * p[0]) * 219 / 255);
        }
    for (int y = 0; y < ph; y += 2)
        for (int x = 0; x < pw; x += 2) {
            double b = 0, g = 0, r = 0;
            for (int i = 0; i < 4; i++) {
                auto* p = Y(x + (i & 1), y + (i >> 1));
                b += p[0];
                g += p[1];
                r += p[2];
            }
            b /= 4;
            g /= 4;
            r /= 4;
            double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            size_t o = (size_t)pw * ph + (size_t)y / 2 * pw + x;
            nv[o] = (uint8_t)std::lround(128 + (b - l) / 1.8556 * 224 / 255);
            nv[o + 1] = (uint8_t)std::lround(128 + (r - l) / 1.5748 * 224 / 255);
        }
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
    return nv;
}

// Everything a broken or hostile computer might send once connected. Window 101 keeps working afterwards if Porthole
// copes.
static void attack(Channel& c, Win& w) {
    std::mt19937 rng(7);
    auto R = [&](uint32_t n) { return (uint32_t)(rng() % n); };
    auto junk = [&](size_t n) {
        Bytes b(n);
        for (auto& x : b) x = (uint8_t)rng();
        return b;
    };
    const uint8_t types[] = {M_APP,         M_APP_ICON, M_APPS_DONE, M_WIN_OPEN,   M_WIN_UPDATE, M_WIN_GONE, M_VIDEO,
                             M_CURSOR,      M_MENU,     M_CLIP,      M_PONG,       M_DESKTOPS,   M_WINDOWS,  M_BAR,
                             M_BAR_PICTURE, M_POWER,    M_FRONT,     M_BAR_OPENED, 0x00,         0x77,       0xFF};
    // noise
    for (int i = 0; i < 3000; i++) c.send(types[R(sizeof types)], junk(R(i % 50 ? 60 : 5000)));
    auto open = [&](uint32_t wid, float x, float y, float ww, float h, uint8_t kind, uint32_t parent,
                    const std::string& title) {
        return ByteWriter()
            .u32(wid)
            .str(w.app)
            .str(title)
            .u8(kind)
            .u8(3)
            .u32(parent)
            .f32(x)
            .f32(y)
            .f32(ww)
            .f32(h)
            .f32(1e9f)
            .out;
    };
    // cut short at every point
    Bytes good = open(101, w.x, w.y, w.w, w.h, 0, 0, w.title);
    for (size_t n = 0; n < good.size(); n++) c.send(M_WIN_OPEN, Bytes(good.begin(), good.begin() + n));
    float nan = std::nanf(""), inf = INFINITY;
    for (float v : {nan, inf, -inf, 0.f, -5.f, 1e30f}) {
        c.send(M_WIN_OPEN, open(900, 0, 0, v, 300, 0, 0, "bad size"));
        c.send(M_WIN_OPEN, open(901, v, v, 300, 300, 2, 101, "bad place"));
        c.send(M_WIN_GONE, ByteWriter().u32(901).out);
        c.send(M_WIN_UPDATE, ByteWriter().u32(101).str("x").u8(3).f32(v).f32(v).f32(v).f32(v).out);
        c.send(M_CURSOR, ByteWriter().f32(v).f32(v).f32(v).f32(v).blob(junk(80)).out);
    }
    c.send(M_WIN_OPEN, open(902, 0, 0, 300, 300, 2, 555, "menu of no window"));
    c.send(M_WIN_OPEN, open(903, 0, 0, 300, 300, 77, 0, "no such kind"));
    Bytes wmf = {0xD7, 0xCD, 0xC6, 0x9A, 0, 0, 0, 0, 0, 0, 0xFF, 0x7F, 0xFF, 0x7F, 0x60, 0};
    wmf.resize(400);
    Bytes bomb = {0x89, 'P', 'N', 'G',  13,   10, 26, 10,   0,    0, 0, 13, 'I', 'H', 'D',
                  'R',  0,   0,   0x7F, 0xFF, 0,  0,  0x7F, 0xFF, 8, 6, 0,  0,   0};
    bomb.resize(300);
    for (auto& p : {wmf, bomb, junk(4000), Bytes{}}) {
        c.send(M_APP_ICON, ByteWriter().str(w.app).blob(p).out);
        c.send(M_CURSOR, ByteWriter().f32(1).f32(1).f32(16).f32(16).blob(p).out);
    }
    c.send(M_DESKTOPS, ByteWriter().u32(0xFFFFFFFF).out);
    c.send(M_WINDOWS, ByteWriter().u32(0x7FFFFFFF).out);
    c.send(M_WINDOWS, ByteWriter().u32(1).u32(101).str("nobody").str(std::string(200000, 'w')).u8(0).u8(255).out);
    c.send(M_DESKTOPS, ByteWriter().u32(0).out);
    c.send(M_WINDOWS, ByteWriter().u32(0).out);
    auto item = [](ByteWriter& o, const std::string& k, const std::string& n, float width) {
        o.str(k).str(n).str(std::string(5000, 'd')).str("nobody").u8(1).f32(width);
    };
    for (float v : {nan, inf, -5.f, 1e30f, 30.f}) {
        ByteWriter o;
        o.f32(v).u32(3);
        item(o, "x", std::string(100000, 'n'), v);
        item(o, "x", "twice", 20);
        item(o, std::string(5000, 'k'), "long", 20);
        c.send(M_BAR, o.out);
    }
    c.send(M_BAR, ByteWriter().f32(30).u32(0xFFFFFFFF).out);
    for (auto& p : {wmf, bomb, junk(4000), Bytes{}})
        for (auto k : {"x", "missing"}) c.send(M_BAR_PICTURE, ByteWriter().str(k).blob(p).out);
    c.send(M_POWER, ByteWriter().u8(200).u8(255).u16(65535).out);
    c.send(M_BAR_OPENED, ByteWriter().str("com.fake.calc").out);
    c.send(M_FRONT, ByteWriter().str(std::string(100000, 'f')).str("\n\n").out);
    // a panel nobody asked for
    c.send(M_WIN_OPEN, ByteWriter()
                           .u32(904)
                           .str("porthole.menubar")
                           .str("")
                           .u8(2)
                           .u8(0)
                           .u32(0)
                           .f32(0)
                           .f32(0)
                           .f32(300)
                           .f32(300)
                           .f32(0)
                           .out);
    c.send(M_BAR, ByteWriter().f32(30).u32(0).out);
    c.send(M_POWER, ByteWriter().u8(255).u8(0).u16(65535).out);
    c.send(M_MENU, ByteWriter().str(w.app).u32(9).u32(0xFFFFFFFF).out);
    c.send(M_APP, ByteWriter().str(std::string(100000, 'i')).str("long id").u8(1).out);
    c.send(M_WIN_UPDATE,
           ByteWriter().u32(101).str(std::string(3'000'000, 'T')).u8(3).f32(w.x).f32(w.y).f32(w.w).f32(w.h).out);
    // broken video
    for (int i = 0; i < 300; i++) {
        Bytes v = junk(20 + R(3000));
        if (i & 1) {
            v[0] = v[1] = v[2] = 0;
            v[3] = 1;
            v[4] = (uint8_t)(i % 3 ? 0x67 : 0x65);
        }
        c.send(M_VIDEO, ByteWriter()
                            .u32(101)
                            .u8(i % 3 == 0)
                            .u16((uint16_t)R(65536))
                            .u16((uint16_t)R(65536))
                            .u64(rng())
                            .raw(v.data(), v.size())
                            .out);
    }
}

int main(int argc, char** argv) {
    std::set<std::string> opt(argv + 4, argv + argc);
    uint16_t port = (uint16_t)atoi(argv[1]);
    std::string home = argv[2];
    logf_.open(argv[3]);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    netInit();
    iconsInit();
    KeyPair me;
    std::string kf = home + "/fakemac.key";
    {
        std::ifstream f(kf, std::ios::binary);
        if (!f.read((char*)&me, sizeof me)) {
            me = x25519Generate();
            std::ofstream(kf, std::ios::binary).write((char*)&me, sizeof me);
        }
    }
    std::set<std::string> trusted;
    {
        std::ifstream f(home + "/fakemac.trust");
        std::string s;
        while (f >> s) trusted.insert(s);
    }
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in ad{};
    ad.sin_family = AF_INET;
    ad.sin_port = htons(port);
    ad.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (sockaddr*)&ad, sizeof ad)) {
        lg("BIND FAILED");
        return 1;
    }
    listen(ls, 4);
    lg("LISTENING");
    for (;;) try {
            Channel c;
            SOCKET as = accept(ls, 0, 0);
            BOOL on = 1;
            setsockopt(as, IPPROTO_TCP, TCP_NODELAY, (char*)&on, sizeof on);
            c.attach(as);
            c.handshake(false, me, 5000);
            std::string who = hex(c.remoteStatic().data(), 32);
            bool knows = trusted.count(who), can = !opt.count("--no-pairing");
            Message m = c.recv();
            ByteReader r(m.body);
            r.u32();
            std::string nm = r.str();
            r.str();
            bool vk = r.u8();
            lg("HELLO from=" + nm + " trusted=" + std::to_string(knows));
            if (opt.count("--huge-hello")) {
                c.send(M_HELLO, Bytes(2'000'000));
                c.recv();
                lg("STILL THERE");
                continue;
            }
            c.send(M_HELLO, ByteWriter().u32(kProtoVersion).str("Fake MacBook").str("macos").u8(knows).u8(can).out);
            if (!knows || !vk) {
                if (!can) {
                    c.send(M_NOTICE, ByteWriter().u8(1).str("not paired").out);
                    lg("REFUSED");
                    continue;
                }
                Key32 nh;
                randomBytes(nh.data(), 32);
                Key32 cm = pairCommit(nh, c.hash());
                c.send(M_PAIR_COMMIT, Bytes(cm.begin(), cm.end()));
                m = c.recv();
                Key32 nv;
                memcpy(nv.data(), m.body.data(), 32);
                if (opt.count("--wrong-code")) nh[0] ^= 1;
                c.send(M_PAIR_REVEAL, Bytes(nh.begin(), nh.end()));
                lg("CODE " + pairCode(c.hash(), nh, nv));
                m = c.recv();
                if (m.type != M_PAIR_CONFIRM || m.body != Bytes{1}) {
                    lg("PAIR REJECTED");
                    continue;
                }
                c.send(M_PAIR_CONFIRM, {1});
                trusted.insert(who);
                std::ofstream f(home + "/fakemac.trust");
                for (auto& s : trusted) f << s << "\n";
                lg("PAIRED");
            }
            c.send(M_READY);
            lg("READY");
            std::mutex mx;
            std::map<uint32_t, Win> wins;
            std::atomic<bool> live{true};
            uint32_t next = 300;
            uint32_t mods = 0;
            (void)mods;
            auto announce = [&](Win& w) {
                c.send(M_WIN_OPEN, ByteWriter()
                                       .u32(w.wid)
                                       .str(w.app)
                                       .str(w.title)
                                       .u8(w.kind)
                                       .u8(w.flags)
                                       .u32(w.parent)
                                       .f32(w.x)
                                       .f32(w.y)
                                       .f32(w.w)
                                       .f32(w.h)
                                       .f32(w.kind == 2 ? 12 : 0)
                                       .out);
            };
            auto upd = [&](Win& w) {
                c.send(M_WIN_UPDATE,
                       ByteWriter().u32(w.wid).str(w.title).u8(w.flags).f32(w.x).f32(w.y).f32(w.w).f32(w.h).out);
            };
            auto gone = [&](uint32_t id) {
                if (wins.erase(id)) c.send(M_WIN_GONE, ByteWriter().u32(id).out);
            };
            // With --desktops: desktops 1, 3 (showing) and 4. Notes has a window on 1 and one on 3, Calculator is on 4,
            // Safari has a minimised window on 3.
            uint64_t showing = 3;
            bool spaces = opt.count("--desktops"), quitCalc = false;
            std::map<uint32_t, uint64_t> place = {{101, 3}, {104, 1}, {201, 4}};
            auto tellDesks = [&] {
                ByteWriter o;
                o.u32(3);
                for (uint64_t d : {1, 3, 4})
                    o.u64(d).str(d == 1 ? "first" : d == 3 ? "AAAA-3" : "AAAA-4").u8(d == showing);
                c.send(M_DESKTOPS, o.out);
            };
            auto tellList = [&] {
                ByteWriter o;
                o.u32(quitCalc ? 3 : 4)
                    .u32(101)
                    .str("com.fake.notes")
                    .str("Shopping list")
                    .u8(0)
                    .u8(1)
                    .u64(3)
                    .u32(104)
                    .str("com.fake.notes")
                    .str("Diary & plans")
                    .u8(0)
                    .u8(1)
                    .u64(1);
                if (!quitCalc) o.u32(201).str("com.fake.calc").str("Calculator").u8(0).u8(1).u64(4);
                o.u32(301).str("com.fake.app2").str("Apple").u8(1).u8(1).u64(3);
                c.send(M_WINDOWS, o.out);
            };
            if (spaces) {
                tellDesks();
                tellList();
            }
            // With --bar: a menu bar as described in bar.txt (key|name|detail|app|opens|width), with bar0.png and so
            // on. Any item opens a panel, numbered 400; a click in that closes it, and com.fake.tool's then opens
            // Calculator.
            bool hasBar = opt.count("--bar");
            int watched = 0;
            std::string openItem;
            auto tellPower = [&](int pc, int flags, int minutes) {
                c.send(M_POWER, ByteWriter().u8((uint8_t)pc).u8((uint8_t)flags).u16((uint16_t)minutes).out);
            };
            auto tellBar = [&](bool pictures) {
                std::ifstream f(home + "/bar.txt");
                std::vector<std::vector<std::string>> v;
                std::string l;
                while (std::getline(f, l)) {
                    if (!l.empty() && l.back() == '\r') l.pop_back();
                    std::vector<std::string> p(1);
                    for (char ch : l)
                        if (ch == '|')
                            p.emplace_back();
                        else
                            p.back() += ch;
                    if (p.size() == 6) v.push_back(p);
                }
                ByteWriter o;
                o.f32(30).u32((uint32_t)v.size());
                for (auto& p : v)
                    o.str(p[0]).str(p[1]).str(p[2]).str(p[3]).u8(p[4] == "1").f32((float)atof(p[5].c_str()));
                c.send(M_BAR, o.out);
                if (pictures)
                    for (size_t i = 0; i < v.size(); i++) {
                        std::ifstream q(home + "/bar" + std::to_string(i) + ".png", std::ios::binary);
                        Bytes png((std::istreambuf_iterator<char>(q)), {});
                        if (!png.empty()) c.send(M_BAR_PICTURE, ByteWriter().str(v[i][0]).blob(png).out);
                    }
            };
            std::thread tx([&] {
                CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                int tick = 0;
                try {
                    while (live) {
                        {
                            std::lock_guard l(mx);
                            tick++;
                            for (auto& [id, w] : wins) {
                                if (!w.stream || w.paused || !(w.dirty || opt.count("--animate"))) continue;
                                int tw = std::max(2, (int)std::lround(w.w * w.scale)),
                                    th = std::max(2, (int)std::lround(w.h * w.scale)), pw = (tw + 1) & ~1,
                                    ph = (th + 1) & ~1;
                                Bytes mv;
                                bool mk = false;
                                if (replay(w, tw, th, mv, mk)) {
                                    if (!mv.empty())
                                        c.send(M_VIDEO, ByteWriter()
                                                            .u32(id)
                                                            .u8(mk)
                                                            .u16((uint16_t)tw)
                                                            .u16((uint16_t)th)
                                                            .u64(GetTickCount64() * 1000)
                                                            .raw(mv.data(), mv.size())
                                                            .out);
                                    continue;
                                }
                                if (!w.enc || w.enc->w != pw || w.enc->h != ph || w.tw != tw || w.th != th || w.key) {
                                    w.tw = tw;
                                    w.th = th;
                                    w.enc = std::make_unique<Encoder>(pw, ph);
                                    w.key = false;
                                    w.frames = 0;
                                }
                                Bytes v = w.enc->encode(draw(w, pw, ph, opt.count("--animate") ? tick : 0));
                                w.dirty = false;
                                if (v.empty()) {
                                    w.dirty = true;
                                    continue;
                                }
                                ByteWriter b;
                                b.u32(id)
                                    .u8(w.frames++ == 0)
                                    .u16((uint16_t)tw)
                                    .u16((uint16_t)th)
                                    .u64(GetTickCount64() * 1000)
                                    .raw(v.data(), v.size());
                                c.send(M_VIDEO, b.out);
                            }
                        }
                        Sleep(12);
                    }
                } catch (std::exception& e) {
                    lg(std::string("TX ") + e.what());
                    c.close();
                }
            });

            struct J {
                std::atomic<bool>& l;
                std::thread& t;

                ~J() {
                    l = false;
                    t.join();
                }
            } j{live, tx};

            for (;;) {
                m = c.recv();
                ByteReader b(m.body);
                std::lock_guard l(mx);
                auto W = [&]() -> Win* {
                    auto i = wins.find(b.u32());
                    return i == wins.end() ? nullptr : &i->second;
                };
                char t[200];
                switch (m.type) {
                case M_PING: c.send(M_PONG, m.body); break;
                // the real one often says this before the PC knows the apps
                case M_LIST_APPS:
                    if (hasBar) c.send(M_FRONT, ByteWriter().str("com.fake.notes").str("Fake Notes").out);
                    {
                        lg("LIST");
                        const char* names[] = {"Fake Notes",    "Fake Calculator", "Safari",  "Messages", "Photos",
                                               "Final Cut Pro", "Logic Pro",       "Xcode",   "Music",    "Mail",
                                               "Calendar",      "Pages",           "Numbers", "Keynote",  "Preview",
                                               "Terminal",      "Reminders",       "Freeform"};
                        int i = 0;
                        for (auto n : names) {
                            std::string id = i == 0   ? "com.fake.notes"
                                             : i == 1 ? "com.fake.calc"
                                                      : "com.fake.app" + std::to_string(i);
                            c.send(M_APP, ByteWriter().str(id).str(n).u8(i < 3).out);
                            i++;
                        }
                        Bytes px;
                        for (int k = 0; k < 2; k++) {
                            std::ifstream f(home + (k ? "/calc.png" : "/notes.png"), std::ios::binary);
                            Bytes png((std::istreambuf_iterator<char>(f)), {});
                            c.send(M_APP_ICON, ByteWriter().str(k ? "com.fake.calc" : "com.fake.notes").blob(png).out);
                        }
                        c.send(M_APPS_DONE);
                        break;
                    }
                case M_OPEN_APP: {
                    std::string id = b.str();
                    int how = b.left() ? b.u8() : 0;
                    lg("OPEN " + id + (how & 1 ? " watch" : ""));
                    if (spaces && id == "com.fake.notes" && !wins.count(104)) {
                        Win w;
                        w.wid = 104;
                        w.app = id;
                        w.title = "Diary & plans";
                        w.w = 500;
                        w.h = 400;
                        wins[104] = std::move(w);
                        if (!wins.count(101)) {
                            Win q;
                            q.wid = 101;
                            q.app = id;
                            q.title = "Shopping list";
                            wins[101] = std::move(q);
                        }
                    }
                    bool have = false;
                    for (auto& [k, w] : wins)
                        if (w.app == id) {
                            have = true;
                            announce(w);
                        }
                    if (have) break;
                    if (id == "com.fake.notes") {
                        Win w;
                        w.wid = 101;
                        w.app = id;
                        w.title = "Shopping list";
                        announce(wins[101] = std::move(w));
                    } else if (id == "com.fake.calc") {
                        Win w;
                        w.wid = 201;
                        w.app = id;
                        w.title = "Calculator";
                        w.w = 232;
                        w.h = 322;
                        w.flags = WF_CLOSABLE;
                        announce(wins[201] = std::move(w));
                    } else
                        c.send(M_NOTICE, ByteWriter().u8(3).str("That app could not be opened.").out);
                    break;
                }
                case M_BAR_WATCH: {
                    int w = b.u8(), fresh = w & ~watched;
                    watched = w;
                    lg("BARWATCH " + std::to_string(w));
                    if (!hasBar) break;
                    if (fresh & BAR_ITEMS) tellBar(true);
                    if (fresh & BAR_POWER) tellPower(75, 3, 245);
                    break;
                }
                case M_BAR_PRESS: {
                    std::string id = b.str();
                    int right = b.u8();
                    lg("BARPRESS " + id + " right=" + std::to_string(right));
                    if (!hasBar) break;
                    if (id == "com.apple.menuextra.sound") {
                        tellPower(15, 0, 40);
                        break;
                    }
                    openItem = id;
                    gone(400);
                    Win p;
                    p.wid = 400;
                    p.app = "porthole.menubar";
                    p.kind = WK_POPUP;
                    p.flags = 0;
                    p.parent = 0;
                    p.x = 2080;
                    p.y = 26;
                    p.w = 300;
                    p.h = 400;
                    announce(wins[400] = std::move(p));
                    break;
                }
                case M_BAR_CLOSE:
                    lg("BARCLOSE");
                    gone(400);
                    break;
                case M_STOP_APP: lg("STOP " + b.str()); break;
                case M_QUIT_APP: {
                    std::string id = b.str();
                    lg("QUIT " + id + " force=" + std::to_string(b.u8()));
                    std::vector<uint32_t> d;
                    for (auto& [i, q] : wins)
                        if (q.app == id) d.push_back(i);
                    for (auto i : d) gone(i);
                    if (id == "com.fake.calc") quitCalc = true;
                    c.send(M_APP, ByteWriter().str(id).str("Fake Calculator").u8(0).out);
                    if (spaces) tellList();
                    break;
                }
                case M_GO_DESKTOP: {
                    uint64_t d = b.u64();
                    lg("DESKTOP " + std::to_string(d));
                    if (spaces && (d == 1 || d == 3 || d == 4)) {
                        showing = d;
                        tellDesks();
                    }
                    break;
                }
                case M_WIN_STREAM:
                    if (auto* w = W()) {
                        w->scale = b.f32();
                        w->stream = w->dirty = w->key = true;
                        snprintf(t, 200, "STREAM %u scale=%.2f", w->wid, w->scale);
                        lg(t);
                    }
                    break;
                case M_WIN_PAUSE:
                    if (auto* w = W()) {
                        w->paused = b.u8();
                        w->dirty = w->key = true;
                        lg("PAUSE " + std::to_string(w->wid) + " " + std::to_string(w->paused));
                    }
                    break;
                case M_WIN_RESIZE:
                    if (auto* w = W()) {
                        float nw = b.f32(), nh = b.f32();
                        w->w = std::max(nw, w->minW);
                        w->h = std::max(nh, w->minH);
                        w->dirty = true;
                        snprintf(t, 200, "RESIZE %u ask=%.0fx%.0f got=%.0fx%.0f", w->wid, nw, nh, w->w, w->h);
                        lg(t);
                        upd(*w);
                    }
                    break;
                case M_WIN_CLOSE:
                    if (auto* w = W()) {
                        uint32_t id = w->wid;
                        lg("CLOSE " + std::to_string(id));
                        gone(id);
                    }
                    break;
                case M_WIN_FOCUS: {
                    uint32_t f = b.u32();
                    lg("FOCUS " + std::to_string(f));
                    if (spaces && place.count(f) && place[f] != showing) {
                        showing = place[f];
                        tellDesks();
                    }
                    break;
                }
                case M_WIN_KEYFRAME:
                    if (auto* w = W()) {
                        w->key = w->dirty = true;
                        lg("KEYFRAME " + std::to_string(w->wid));
                    }
                    break;
                case M_MOUSE:
                    if (auto* w = W()) {
                        int k = b.u8(), bt = b.u8(), cl = b.u8(), he = b.u8();
                        w->mx = b.f32();
                        w->my = b.f32();
                        int md = b.u16();
                        w->dirty = true;
                        snprintf(t, 200, "MOUSE %u kind=%d btn=%d clicks=%d held=%d x=%.1f y=%.1f mods=%d", w->wid, k,
                                 bt, cl, he, w->mx, w->my, md);
                        lg(t);
                        if (k == 1 && bt == 1 && w->kind == 0) {
                            Win p;
                            p.wid = next++;
                            p.app = w->app;
                            p.kind = WK_POPUP;
                            p.flags = 0;
                            p.parent = w->wid;
                            p.x = w->x + w->mx;
                            p.y = w->y + w->my;
                            p.w = 180;
                            p.h = 120;
                            announce(wins[p.wid] = std::move(p));
                        } else if (k == 1) {
                            std::vector<uint32_t> d;
                            for (auto& [i, q] : wins)
                                if (q.kind == WK_POPUP) d.push_back(i);
                            for (auto i : d) {
                                gone(i);
                                if (i == 400 && openItem == "com.fake.tool")
                                    c.send(M_BAR_OPENED, ByteWriter().str("com.fake.calc").out);
                            }
                        }
                    }
                    break;
                case M_SCROLL:
                    if (auto* w = W()) {
                        float x = b.f32(), y = b.f32(), dx = b.f32(), dy = b.f32();
                        snprintf(t, 200, "SCROLL %u x=%.1f y=%.1f dx=%.2f dy=%.2f mods=%d", w->wid, x, y, dx, dy,
                                 b.u16());
                        lg(t);
                    }
                    break;
                case M_KEY:
                    if (auto* w = W()) {
                        int h = b.u16(), d = b.u8(), md = b.u16();
                        snprintf(t, 200, "KEY %u hid=%02x down=%d mods=%d", w->wid, h, d, md);
                        lg(t);
                        if (d && (h == 0x3F || h == 0x40)) {
                            Win n;
                            n.wid = h == 0x3F ? 102 : 103;
                            n.app = w->app;
                            n.title = h == 0x3F ? "Ideas" : "Export";
                            if (h == 0x40) {
                                n.kind = WK_DIALOG;
                                n.parent = 101;
                                n.w = 300;
                                n.h = 200;
                            }
                            announce(wins[n.wid] = std::move(n));
                            break;
                        }
                        if (d && h == 0x41) {
                            attack(c, *w);
                            upd(*w);
                            announce(*w);
                            w->key = w->dirty = true;
                            lg("ATTACKED");
                            break;
                        }
                        if (d && h == 0x3E) c.send(M_CLIP, ByteWriter().u8(1).str("from the mac").out);
                        if (d && !md && h >= 4 && h <= 29) {
                            w->typed += (char)('a' + h - 4);
                            w->dirty = true;
                        }
                        if (d && !md && h == 0x2C) w->typed += ' ';
                    }
                    break;
                case M_TEXT:
                    if (auto* w = W()) {
                        std::string s = b.str();
                        w->typed += s;
                        w->dirty = true;
                        lg("TEXT " + std::to_string(w->wid) + " " + hex(s.data(), s.size()));
                    }
                    break;
                case M_MENU_GET: {
                    std::string id = b.str();
                    lg("MENUGET " + id);
                    ByteWriter o;
                    o.str(id).u32(7).u32(6);
                    auto it = [&](int d, int f, const char* s, const char* k) {
                        o.u8((uint8_t)d).u8((uint8_t)f).str(s).str(k);
                    };
                    it(0, 9, "File", "");
                    it(1, 1, "New Note", "\xE2\x8C\x98N");
                    it(1, 4, "", "");
                    it(1, 1, "Close", "\xE2\x8C\x98W");
                    it(0, 9, "Edit", "");
                    it(1, 0, "Undo", "\xE2\x8C\x98Z");
                    c.send(M_MENU, o.out);
                    break;
                }
                case M_MENU_PICK: {
                    std::string id = b.str();
                    uint32_t s = b.u32(), i = b.u32();
                    lg("MENUPICK " + id + " serial=" + std::to_string(s) + " index=" + std::to_string(i));
                    break;
                }
                case M_CLIP: lg("CLIP " + hex(m.body.data(), m.body.size())); break;
                default: lg("UNKNOWN " + std::to_string(m.type));
                }
            }
        } catch (std::exception& e) {
            lg(std::string("END ") + e.what());
        }
}
