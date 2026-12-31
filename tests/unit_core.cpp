// Checks the encryption layer against tests/noise_vectors.txt (made by the separate Python version).
#include "../core/channel.h"
#include "../viewer/sps.h"
#include <fstream>
#include <iostream>
#include <map>
#include <thread>

static int fails = 0, passes = 0;
#define CHECK(c, name)                                                                                                 \
    do {                                                                                                               \
        bool ok_ = false;                                                                                              \
        try {                                                                                                          \
            ok_ = (c);                                                                                                 \
        } catch (std::exception & e) {                                                                                 \
            std::cout << "  threw: " << e.what() << "\n";                                                              \
        }                                                                                                              \
        (ok_ ? passes : fails)++;                                                                                      \
        std::cout << (ok_ ? "ok    " : "FAIL  ") << name << "\n";                                                      \
    } while (0)

template <class F>
bool throws(F f) {
    try {
        f();
        return false;
    } catch (std::exception&) {
        return true;
    }
}

static Bytes unhex(const std::string& s) {
    Bytes b;
    for (size_t i = 0; i + 1 < s.size(); i += 2) b.push_back((uint8_t)std::stoi(s.substr(i, 2), nullptr, 16));
    return b;
}

static Key32 k32(const Bytes& b) {
    Key32 k{};
    if (b.size() != 32) throw std::runtime_error("not 32 bytes");
    memcpy(k.data(), b.data(), 32);
    return k;
}

static Bytes B(const char* s) {
    return Bytes(s, s + strlen(s));
}

int main(int argc, char** argv) {
    std::map<std::string, std::string> v;
    std::ifstream f(argc > 1 ? argv[1] : "tests/noise_vectors.txt");
    std::string a, b;
    while (f >> a >> b) v[a] = b;
    CHECK(v.size() > 15, "vectors loaded");
    auto kp = [&](const char* n) {
        return KeyPair{k32(unhex(v[std::string("priv_") + n])), k32(unhex(v[std::string("pub_") + n]))};
    };
    try {
        NoiseXX I(true, kp("si"), kPrologue, kp("ei")), R(false, kp("sr"), kPrologue, kp("er"));
        Bytes m1 = I.write();
        CHECK(m1 == unhex(v["msg1"]), "handshake message 1 matches reference");
        CHECK(R.read(m1).empty(), "message 1 accepted");
        Bytes m2 = R.write(B("hello from the mac"));
        CHECK(m2 == unhex(v["msg2"]), "handshake message 2 matches reference");
        CHECK(I.read(m2) == B("hello from the mac"), "message 2 decrypts");
        Bytes m3 = I.write(B("hello from the pc"));
        CHECK(m3 == unhex(v["msg3"]), "handshake message 3 matches reference");
        CHECK(R.read(m3) == B("hello from the pc"), "message 3 decrypts");
        CHECK(I.hash() == k32(unhex(v["hash"])) && R.hash() == I.hash(), "handshake hash matches");
        CHECK(R.remoteStatic() == kp("si").pub && I.remoteStatic() == kp("sr").pub,
              "each side learns the other's identity");
        auto s = [](CipherState& c, const char* t) {
            Bytes p = B(t);
            return c.seal(nullptr, 0, p.data(), p.size());
        };
        CHECK(s(I.sendCipher, "first") == unhex(v["i2r_0"]) && s(I.sendCipher, "second") == unhex(v["i2r_1"]),
              "viewer->host records match");
        CHECK(s(R.sendCipher, "reply") == unhex(v["r2i_0"]), "host->viewer record matches");
        Key32 nh = k32(unhex(v["nonce_h"])), nv = k32(unhex(v["nonce_v"]));
        CHECK(pairCommit(nh, I.hash()) == k32(unhex(v["commit"])), "pairing commitment matches");
        CHECK(pairCode(I.hash(), nh, nv) == v["sas"], "pairing code matches");
    } catch (std::exception& e) {
        fails++;
        std::cout << "FAIL  handshake threw: " << e.what() << "\n";
    }

    // tampering
    KeyPair s1 = x25519Generate(), s2 = x25519Generate();
    for (int msg = 1; msg <= 3; msg++) {
        bool caught = throws([&] {
            NoiseXX I(true, s1, kPrologue), R(false, s2, kPrologue);
            auto flip = [&](Bytes m, int n) {
                if (n == msg) m[m.size() / 2] ^= 1;
                return m;
            };
            R.read(flip(I.write(), 1));
            I.read(flip(R.write(), 2));
            R.read(flip(I.write(), 3));
        });
        CHECK(caught, "flipping one bit in handshake message " + std::to_string(msg) + " is rejected");
    }
    CHECK(throws([&] {
              NoiseXX I(true, s1, "Porthole/1"), R(false, s2, "Porthole/2");
              R.read(I.write());
              I.read(R.write());
          }),
          "different protocol versions are rejected");
    CHECK(throws([&] { x25519(s1, Key32{}); }), "all-zero public key is rejected");

    // real sockets
    netInit();
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in ad{};
    ad.sin_family = AF_INET;
    ad.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ls, (sockaddr*)&ad, sizeof ad);
    listen(ls, 4);
    int al = sizeof ad;
    getsockname(ls, (sockaddr*)&ad, &al);
    uint16_t port = ntohs(ad.sin_port);
    Bytes big(5'000'000);
    randomBytes(big.data(), big.size());
    bool echoed = false, order = true;
    std::thread srv([&] {
        try {
            Channel c;
            c.attach(accept(ls, 0, 0));
            c.handshake(false, s2, 3000);
            for (;;) {
                Message m = c.recv();
                if (m.type == 0xEE) break;
                c.send(m.type, m.body);
            }
        } catch (std::exception& e) {
            std::cout << "  server: " << e.what() << "\n";
        }
    });
    try {
        Channel c;
        c.attach(Channel::dial("127.0.0.1", port, 2000));
        c.handshake(true, s1, 3000);
        c.send(7, big);
        c.send(8, {});
        for (uint8_t i = 0; i < 200; i++) c.send(9, {i});
        Message m = c.recv();
        echoed = m.type == 7 && m.body == big;
        m = c.recv();
        echoed = echoed && m.type == 8 && m.body.empty();
        for (uint8_t i = 0; i < 200; i++) {
            m = c.recv();
            order = order && m.type == 9 && m.body == Bytes{i};
        }
        CHECK(c.remoteStatic() == s2.pub, "socket: viewer sees the host's real key");
        c.send(0xEE);
    } catch (std::exception& e) {
        std::cout << "  client: " << e.what() << "\n";
    }
    srv.join();
    CHECK(echoed, "socket: 5 MB message survives round trip");
    CHECK(order, "socket: 200 small messages stay in order");

    // hostile input: bytes changed on the wire, garbage instead of a handshake
    {
        SOCKET cs = Channel::dial("127.0.0.1", port, 2000);
        SOCKET as = accept(ls, 0, 0);
        std::string junk = "GET / HTTP/1.1\r\n\r\n";
        ::send(cs, junk.data(), (int)junk.size(), 0);
        bool r = throws([&] {
            Channel c;
            c.attach(as);
            c.handshake(false, s2, 1500);
        });
        CHECK(r, "socket: a web browser connecting is refused");
        closesocket(cs);
    }
    {
        SOCKET cs = Channel::dial("127.0.0.1", port, 2000);
        SOCKET as = accept(ls, 0, 0);
        auto t0 = GetTickCount64();
        bool r = throws([&] {
            Channel c;
            c.attach(as);
            c.handshake(false, s2, 800);
        });
        CHECK(r && GetTickCount64() - t0 < 3000, "socket: a silent connection times out");
        closesocket(cs);
    }
    closesocket(ls);
    Bytes shortMsg = {5, 0, 0, 0, 'a'};
    CHECK(throws([&] { ByteReader(shortMsg).str(); }), "a string longer than its message is rejected");
    {  // the stream header from a real Mac (macOS 27, Apple silicon, 800x600)
        const Bytes mac = {0x27, 0x64, 0x00, 0x20, 0xac, 0x56, 0x80, 0xc8,
                           0x13, 0x7e, 0x59, 0xa8, 0x08, 0x08, 0x08, 0x10};
        Bytes f = sps::inOrder(mac);
        CHECK(f != mac && f.size() < mac.size() + 12, "video header: ordering information is added");
        CHECK(std::equal(mac.begin(), mac.end() - 1, f.begin()), "video header: everything else stays the same");
        CHECK(sps::inOrder(f) == f, "video header: fixing it twice changes nothing");
        Bytes frame = {0, 0, 0, 1};
        frame.insert(frame.end(), mac.begin(), mac.end());
        const Bytes rest = {0, 0, 0, 1, 0x28, 0xee, 0x3c, 0xb0, 0, 0, 0, 1, 0x65, 1, 2, 3};
        frame.insert(frame.end(), rest.begin(), rest.end());
        Bytes g = sps::fixKeyframe(frame), want = {0, 0, 0, 1};
        want.insert(want.end(), f.begin(), f.end());
        want.insert(want.end(), rest.begin(), rest.end());
        CHECK(g == want, "video header: only the header inside a frame changes");
        CHECK(sps::fixKeyframe(rest) == rest && sps::fixKeyframe({}).empty(),
              "video header: frames without one are untouched");
        srand(1);
        size_t big = 0;
        for (int i = 0; i < 200000; i++) {
            Bytes x(1 + rand() % 40);
            for (auto& c : x) c = (uint8_t)rand();
            if (i & 1) x[0] = 0x67;
            if (i % 4 == 1 && x.size() > 1) x[1] = 100;
            big = std::max(big, sps::inOrder(x).size());
        }
        CHECK(big < 100, "video header: 200,000 garbage headers do no harm");
        bool cut = true;
        for (size_t i = 0; i < mac.size() - 1; i++) {
            Bytes x(mac.begin(), mac.begin() + i);
            cut &= sps::inOrder(x).size() <= x.size() + 12;
        }
        CHECK(cut, "video header: cut-off headers do no harm");
    }
    {  // text and pictures from the other computer
        CHECK(label("Mac\nBook\t\xE2\x80\xAE"
                    "evil\xE2\x81\xA6\xE2\x80\x8B!") == "MacBookevil!" &&
                  label("caf\xC3\xA9 \xE2\x80\x99s \xF0\x9F\x8D\x8E") == "caf\xC3\xA9 \xE2\x80\x99s \xF0\x9F\x8D\x8E",
              "names: hidden and reordering characters are removed, normal ones kept");
        CHECK(shorten("ab\xC3\xA9", 3) == "ab" && shorten("ab\xC3\xA9", 4) == "ab\xC3\xA9",
              "names: cutting never splits a character");
        Bytes png = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 40, 0, 0, 0, 30};
        uint32_t w, h;
        Bytes cut = png;
        png.resize(60);
        CHECK(pngSize(png, w, h) && w == 40 && h == 30 && !pngSize(cut, w, h) && !pngSize({}, w, h) &&
                  !pngSize(Bytes(60, 'G'), w, h),
              "pictures: only real PNGs are accepted");
        png[16] = 1;
        CHECK(!pngSize(png, w, h), "pictures: absurd sizes are refused");
        CHECK(throws([] { ByteReader(Bytes{0, 0, 0xC0, 0x7F}).f32(); }) &&
                  throws([] { ByteReader(Bytes{0, 0, 0x80, 0x7F}).f32(); }),
              "numbers: infinity and not-a-number are refused");
        SOCKET l2 = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in q{};
        q.sin_family = AF_INET;
        q.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(l2, (sockaddr*)&q, sizeof q);
        listen(l2, 1);
        int ql = sizeof q;
        getsockname(l2, (sockaddr*)&q, &ql);
        bool small = false, big = false;
        std::thread t([&] {
            try {
                Channel c;
                c.attach(accept(l2, 0, 0));
                c.handshake(false, s2, 3000);
                c.limitMessages(kMaxBeforeTrust);
                small = c.recv().body.size() == 4000;
                big = throws([&] { c.recv(); });
            } catch (std::exception&) {}
        });
        try {
            Channel c;
            c.attach(Channel::dial("127.0.0.1", ntohs(q.sin_port), 2000));
            c.handshake(true, s1, 3000);
            c.send(1, Bytes(4000));
            c.send(1, Bytes(5000));
            t.join();
        } catch (std::exception&) {
            if (t.joinable()) t.join();
        }
        closesocket(l2);
        CHECK(small && big, "socket: before trust, only small messages are accepted");
    }
    {
        auto near4 = [](const char* t) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            inet_pton(AF_INET, t, &a.sin_addr);
            return nearAddress((sockaddr*)&a);
        };
        auto near6 = [](const char* t) {
            sockaddr_in6 a{};
            a.sin6_family = AF_INET6;
            inet_pton(AF_INET6, t, &a.sin6_addr);
            return nearAddress((sockaddr*)&a);
        };
        CHECK(near4("192.168.1.20") && near4("10.1.2.3") && near4("172.31.0.1") && near4("100.64.0.10") &&
                  near4("127.0.0.1") && near6("fd7a:115c:a1e0::1") && near6("fe80::1") && near6("::ffff:192.168.1.5"),
              "the PC may call home and Tailscale addresses");
        CHECK(!near4("8.8.8.8") && !near4("172.32.0.1") && !near4("100.128.0.1") && !near4("192.169.1.1") &&
                  !near4("0.0.0.0") && !near6("2001:db8::1") && !near6("::ffff:8.8.8.8") && !near6("::"),
              "but nothing on the internet");
        std::string why;
        auto t0 = GetTickCount64();
        try {
            Channel::dial("192.0.2.1", 47800, 3000);
        } catch (std::exception& e) {
            why = e.what();
        }
        CHECK(why.find("own network") != why.npos && GetTickCount64() - t0 < 1000,
              "and it says so without even trying");
    }
    std::cout << passes << " passed, " << fails << " failed\n";
    return fails != 0;
}
