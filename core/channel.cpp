#include "channel.h"

void netInit() {
    static bool once = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)once;
}

// The same idea as on the Mac, from the other end: never call out to the open internet, whatever an address book, a
// name or another computer's announcement says.
bool nearAddress(const sockaddr* a) {
    auto v4 = [](const uint8_t* b) {
        return b[0] == 10 || b[0] == 127 || (b[0] == 172 && b[1] >= 16 && b[1] < 32) || (b[0] == 192 && b[1] == 168) ||
               (b[0] == 169 && b[1] == 254) || (b[0] == 100 && b[1] >= 64 && b[1] < 128);
    };
    if (a->sa_family == AF_INET) return v4((const uint8_t*)&((const sockaddr_in*)a)->sin_addr);
    if (a->sa_family != AF_INET6) return false;
    auto* b = (const uint8_t*)&((const sockaddr_in6*)a)->sin6_addr;
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF},
                         self[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    if (!memcmp(b, mapped, 12)) return v4(b + 12);
    return (b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) || !memcmp(b, self, 16);
}

SOCKET Channel::dial(const std::string& host, uint16_t port, int timeoutMs) {
    netInit();
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
        throw NetError("That address could not be found");
    std::string err = "No answer. Is Porthole running there, and is the address right?";
    bool near_ = false;
    for (auto* a = res; a; a = a->ai_next) near_ |= nearAddress(a->ai_addr);
    if (!near_) {
        freeaddrinfo(res);
        throw NetError(
            "Porthole only connects on your own network or over Tailscale, and that address is on the internet.");
    }
    for (auto* a = res; a; a = a->ai_next) {
        if (!nearAddress(a->ai_addr)) continue;
        SOCKET s = socket(a->ai_family, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        connect(s, a->ai_addr, (int)a->ai_addrlen);
        fd_set w, e;
        FD_ZERO(&w);
        FD_ZERO(&e);
        FD_SET(s, &w);
        FD_SET(s, &e);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        int r = select(0, nullptr, &w, &e, &tv);
        if (r > 0 && FD_ISSET(s, &w)) {
            nb = 0;
            ioctlsocket(s, FIONBIO, &nb);
            BOOL on = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&on, sizeof on);
            setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (char*)&on, sizeof on);
            freeaddrinfo(res);
            return s;
        }
        if (r > 0) err = "The other computer refused the connection. Is Porthole running there?";
        closesocket(s);
    }
    freeaddrinfo(res);
    throw NetError(err);
}

void Channel::setRecvTimeout(int ms) {
    DWORD t = ms;
    setsockopt(s_, SOL_SOCKET, SO_RCVTIMEO, (char*)&t, sizeof t);
}

void Channel::close() {
    if (!closed_.exchange(true) && s_ != INVALID_SOCKET) shutdown(s_, SD_BOTH);
}

void Channel::sendAll(const uint8_t* p, size_t n) {
    while (n) {
        int r = ::send(s_, (const char*)p, (int)n, 0);
        if (r <= 0) throw NetError("Connection lost");
        p += r;
        n -= r;
    }
}

void Channel::recvAll(uint8_t* p, size_t n) {
    while (n) {
        int r = ::recv(s_, (char*)p, (int)n, 0);
        if (r <= 0) throw NetError(r == 0 ? "The other computer closed the connection" : "Connection lost");
        p += r;
        n -= r;
    }
}

void Channel::handshake(bool initiator, const KeyPair& id, int timeoutMs) {
    setRecvTimeout(timeoutMs);
    NoiseXX hs(initiator, id, kPrologue);
    bool mine = initiator;
    while (!hs.done()) {
        if (mine) {
            Bytes m = hs.write();
            uint8_t len[2] = {(uint8_t)(m.size() >> 8), (uint8_t)m.size()};
            Bytes f(len, len + 2);
            f.insert(f.end(), m.begin(), m.end());
            sendAll(f.data(), f.size());
        } else {
            uint8_t len[2];
            recvAll(len, 2);
            size_t n = len[0] << 8 | len[1];
            if (n > 1024) throw NetError("That is not a Porthole computer");
            Bytes m(n);
            recvAll(m.data(), n);
            hs.read(m);
        }
        mine = !mine;
    }
    tx_ = hs.sendCipher;
    rx_ = hs.recvCipher;
    remote_ = hs.remoteStatic();
    hash_ = hs.hash();
    setRecvTimeout(0);
}

// Record: u16 big-endian length, then AES-GCM ciphertext (max 65535 bytes).
void Channel::send(uint8_t type, const Bytes& body) {
    if (body.size() + 1 > kMaxMessage) throw NetError("message too large");
    constexpr size_t chunk = 65535 - 16;
    const size_t total = 5 + body.size();
    uint8_t head[5];
    uint32_t len = (uint32_t)body.size() + 1;
    memcpy(head, &len, 4);
    head[4] = type;
    std::lock_guard lk(sendMx_);
    if (closed_) throw NetError("Connection closed");
    wire_.resize(total + (total + chunk - 1) / chunk * 18);
    uint8_t* w = wire_.data();
    // each record is put together and encrypted in place
    for (size_t i = 0; i < total;) {
        size_t n = std::min(chunk, total - i), skip = i ? 0 : 5;
        if (!i) memcpy(w + 2, head, 5);
        if (n > skip) memcpy(w + 2 + skip, body.data() + i + skip - 5, n - skip);
        tx_.sealTo(w + 2, n, w + 2);
        w[0] = (uint8_t)((n + 16) >> 8);
        w[1] = (uint8_t)(n + 16);
        w += n + 18;
        i += n;
    }
    sendAll(wire_.data(), wire_.size());
    if (wire_.capacity() > (1u << 20)) wire_ = Bytes();
}

// at least n bytes as received, taking whatever else is already there
void Channel::fill(size_t n) {
    if (raw_.empty()) raw_.resize(256 << 10);
    while (rawEnd_ - rawPos_ < n) {
        if (rawPos_ == rawEnd_)
            rawPos_ = rawEnd_ = 0;
        else if (raw_.size() - rawPos_ < n) {
            memmove(raw_.data(), raw_.data() + rawPos_, rawEnd_ - rawPos_);
            rawEnd_ -= rawPos_;
            rawPos_ = 0;
        }
        int r = ::recv(s_, (char*)raw_.data() + rawEnd_, (int)(raw_.size() - rawEnd_), 0);
        if (r <= 0) throw NetError(r == 0 ? "The other computer closed the connection" : "Connection lost");
        rawEnd_ += r;
    }
}

void Channel::need(size_t n) {
    while (inEnd_ - inPos_ < n) {
        fill(2);
        size_t cn = raw_[rawPos_] << 8 | raw_[rawPos_ + 1];
        if (cn < 16) throw NetError("The other computer sent a bad message");
        fill(2 + cn);
        size_t pn = cn - 16;
        if (inPos_ == inEnd_)
            inPos_ = inEnd_ = 0;
        else if (inPos_ && in_.size() - inEnd_ < pn) {
            memmove(in_.data(), in_.data() + inPos_, inEnd_ - inPos_);
            inEnd_ -= inPos_;
            inPos_ = 0;
        }
        if (in_.size() - inEnd_ < pn) in_.resize(std::max(inEnd_ + pn, std::min(in_.size() * 2, inEnd_ + n + 65536)));
        rx_.openTo(raw_.data() + rawPos_ + 2, cn, in_.data() + inEnd_);
        inEnd_ += pn;
        rawPos_ += 2 + cn;
    }
}

Message Channel::recv() {
    need(4);
    uint32_t len;
    memcpy(&len, in_.data() + inPos_, 4);
    if (len == 0 || len > most_) throw NetError("The other computer sent a bad message");
    inPos_ += 4;
    need(len);
    Message m;
    m.type = in_[inPos_];
    m.body.assign(in_.begin() + inPos_ + 1, in_.begin() + inPos_ + len);
    inPos_ += len;
    // don't keep the memory of one big message
    if (inPos_ == inEnd_ && in_.size() > (4u << 20)) {
        in_ = Bytes();
        inPos_ = inEnd_ = 0;
    }
    return m;
}

Key32 pairCommit(const Key32& nh, const Key32& h) {
    uint8_t b[64];
    memcpy(b, nh.data(), 32);
    memcpy(b + 32, h.data(), 32);
    return sha256(b, 64);
}

std::string pairCode(const Key32& h, const Key32& nh, const Key32& nv) {
    Bytes b;
    for (char c : std::string("porthole-sas")) b.push_back((uint8_t)c);
    b.insert(b.end(), nh.begin(), nh.end());
    b.insert(b.end(), nv.begin(), nv.end());
    Key32 m = hmacSha256(h.data(), 32, b.data(), b.size());
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | m[i];
    char s[8];
    snprintf(s, sizeof s, "%06u", (unsigned)(v % 1000000));
    return s;
}
