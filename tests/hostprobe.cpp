// Tries to abuse a running Porthole host the way a stranger on the network could:  hostprobe <address> [port]
// Uses a made-up identity, so it is never trusted, and touches nothing on the host.
#include "../core/channel.h"
#include <cstdio>
static int bad = 0;

static void CHECK(bool ok, const char* n) {
    bad += !ok;
    printf("%s%s\n", ok ? "ok    " : "FAIL  ", n);
    fflush(stdout);
}

static std::string host;
static uint16_t port = kPort;

struct Guest {
    Channel c;
    Message hello;

    Guest() {
        c.attach(Channel::dial(host, port, 3000));
        c.handshake(true, x25519Generate(), 5000);
        c.setRecvTimeout(5000);
    }

    void greet(bool known = false) {
        c.send(M_HELLO, ByteWriter().u32(kProtoVersion).str("probe").str("windows").u8(known).u8(0).out);
        hello = c.recv();
    }
};

static bool closedWithin(Channel& c, int ms) {
    auto t = GetTickCount64();
    c.setRecvTimeout(ms);
    try {
        for (;;) c.recv();
    } catch (std::exception&) {}
    return GetTickCount64() - t < (ULONGLONG)ms - 100;
}

// Announces a message of this size, sends only its first bytes, and reports whether the host hangs up within two
// seconds.
static bool hangsUpOnClaim(uint32_t size) {
    SOCKET s = Channel::dial(host, port, 3000);
    DWORD ms = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&ms, sizeof ms);
    NoiseXX hs(true, x25519Generate(), kPrologue);
    auto put = [&](const Bytes& m) {
        Bytes f = {(uint8_t)(m.size() >> 8), (uint8_t)m.size()};
        f.insert(f.end(), m.begin(), m.end());
        ::send(s, (char*)f.data(), (int)f.size(), 0);
    };
    auto get = [&](uint8_t* p, int n) {
        while (n) {
            int r = ::recv(s, (char*)p, n, 0);
            if (r <= 0) throw NetError("no answer to the handshake");
            p += r;
            n -= r;
        }
    };
    put(hs.write());
    uint8_t l[2];
    get(l, 2);
    Bytes m(l[0] << 8 | l[1]);
    get(m.data(), (int)m.size());
    hs.read(m);
    put(hs.write());
    Bytes start = ByteWriter().u32(size).u8(M_HELLO).u32(kProtoVersion).out;
    put(hs.sendCipher.seal(nullptr, 0, start.data(), start.size()));
    ms = 2000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&ms, sizeof ms);
    char c;
    int r = ::recv(s, &c, 1, 0);
    bool closed = r == 0 || (r < 0 && WSAGetLastError() != WSAETIMEDOUT);
    closesocket(s);
    return closed;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    host = argv[1];
    if (argc > 2) port = (uint16_t)atoi(argv[2]);
    netInit();
    try {
        Guest g;
        g.greet(true);
        ByteReader r(g.hello.body);
        r.u32();
        r.str();
        r.str();
        bool knows = r.u8(), pairs = r.u8();
        CHECK(!knows, "a stranger isn't recognised, even if it claims to know the host");
        if (pairs) {
            printf("The host is in pairing mode; stopping here.\n");
            return 2;
        }
        Message m = g.c.recv();
        CHECK(m.type == M_NOTICE, "and is told it isn't paired");
        g.c.send(M_LIST_APPS);
        g.c.send(M_OPEN_APP, ByteWriter().str("com.apple.calculator").out);
        bool leaked = false;
        try {
            for (;;) {
                m = g.c.recv();
                leaked |= m.type != M_NOTICE;
            }
        } catch (std::exception&) {}
        CHECK(!leaked, "asking for apps anyway gets nothing");
    } catch (std::exception& e) {
        printf("  %s\n", e.what());
        CHECK(false, "stranger");
    }
    try {
        bool quick = hangsUpOnClaim(30'000'000), patient = !hangsUpOnClaim(3000);
        CHECK(quick, "a stranger claiming to send 30 MB is cut off at once");
        CHECK(patient, "one claiming a normal size is given time to send it");
    } catch (std::exception& e) {
        printf("  %s\n", e.what());
        CHECK(false, "a stranger claiming to send 30 MB is cut off at once");
    }
    try {
        std::vector<SOCKET> idle;
        for (int i = 0; i < 20; i++) idle.push_back(Channel::dial(host, port, 3000));
        Sleep(300);
        Guest g;
        g.greet();
        CHECK(g.hello.type == M_HELLO, "twenty idle connections don't keep others out");
        for (auto s : idle) closesocket(s);
    } catch (std::exception& e) {
        printf("  %s\n", e.what());
        CHECK(false, "twenty idle connections don't keep others out");
    }
    try {
        Guest g;
        auto t = GetTickCount64();
        bool gone = closedWithin(g.c, 14000);
        CHECK(gone && GetTickCount64() - t < 12000, "a stranger that says nothing is cut off");
    } catch (std::exception&) {
        CHECK(false, "a stranger that says nothing is cut off");
    }
    printf("%s\n", bad ? "PROBLEMS FOUND" : "HOST HELD UP");
    return bad != 0;
}
