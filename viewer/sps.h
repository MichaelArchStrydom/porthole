// Tells the decoder that pictures always arrive in display order.
// Apple's encoder leaves this out of its stream header, and Windows' decoder then holds back as many pictures as the
// format allows (10 at 800x600) before showing the first, in case they turn out to be shuffled. Porthole never sends
// them shuffled.
#pragma once
#include "../core/bytes.h"
#include <stdexcept>

namespace sps {
struct Bits {
    const Bytes& d;
    size_t pos = 0;

    uint32_t u(int n) {
        uint32_t v = 0;
        while (n--) {
            if (pos >= d.size() * 8) throw std::runtime_error("short stream header");
            v = v << 1 | (d[pos >> 3] >> (7 - (pos & 7)) & 1);
            pos++;
        }
        return v;
    }

    uint32_t ue() {
        int z = 0;
        while (!u(1))
            if (++z > 31) throw std::runtime_error("bad stream header");
        return (1u << z) - 1 + (z ? u(z) : 0);
    }

    int32_t se() {
        uint32_t k = ue();
        return k & 1 ? (int32_t)(k / 2 + 1) : -(int32_t)(k / 2);
    }
};

struct Out {
    Bytes d;
    int n = 0;

    void bit(int b) {
        if (!(n & 7)) d.push_back(0);
        if (b) d.back() |= (uint8_t)(0x80 >> (n & 7));
        n++;
    }

    void ue(uint32_t v) {
        int len = 0;
        while ((v + 1) >> (len + 1)) len++;
        for (int i = 0; i < len; i++) bit(0);
        for (int i = len; i >= 0; i--) bit((v + 1) >> i & 1);
    }
};

inline void hrd(Bits& b) {
    uint32_t n = b.ue();
    if (n > 31) throw std::runtime_error("bad stream header");
    b.u(8);
    for (uint32_t i = 0; i <= n; i++) {
        b.ue();
        b.ue();
        b.u(1);
    }
    b.u(20);
}

/// One sequence header, without its start code. Anything unexpected comes back unchanged.
inline Bytes inOrder(const Bytes& nal) try {
    if (nal.size() < 5 || (nal[0] & 31) != 7) return nal;
    Bytes raw;
    for (size_t i = 0; i < nal.size(); i++) {
        if (i >= 2 && nal[i] == 3 && !nal[i - 1] && !nal[i - 2]) continue;
        raw.push_back(nal[i]);
    }
    Bits b{raw};
    b.u(8);
    uint32_t profile = b.u(8);
    b.u(16);
    b.ue();
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128) {
        uint32_t chroma = b.ue();
        if (chroma == 3) b.u(1);
        b.ue();
        b.ue();
        b.u(1);
        if (b.u(1))
            for (int i = 0; i < (chroma == 3 ? 12 : 8); i++)
                if (b.u(1))
                    for (int j = 0, last = 8, next = 8; j < (i < 6 ? 16 : 64); j++) {
                        if (next) next = (last + b.se() + 256) & 255;
                        if (next) last = next;
                    }
    }
    b.ue();
    uint32_t poc = b.ue();
    if (poc == 0)
        b.ue();
    else if (poc == 1) {
        b.u(1);
        b.se();
        b.se();
        uint32_t n = b.ue();
        if (n > 255) return nal;
        while (n--) b.se();
    }
    uint32_t refs = b.ue();
    if (refs > 16) return nal;
    b.u(1);
    b.ue();
    b.ue();
    if (!b.u(1)) b.u(1);
    b.u(1);
    if (b.u(1))
        for (int i = 0; i < 4; i++) b.ue();
    size_t vuiAt = b.pos;
    bool vui = b.u(1);
    if (vui) {
        if (b.u(1))
            if (b.u(8) == 255) b.u(32);
        if (b.u(1)) b.u(1);
        if (b.u(1)) {
            b.u(4);
            if (b.u(1)) b.u(24);
        }
        if (b.u(1)) {
            b.ue();
            b.ue();
        }
        if (b.u(1)) {
            b.u(32);
            b.u(32);
            b.u(1);
        }
        bool a = b.u(1);
        if (a) hrd(b);
        bool c = b.u(1);
        if (c) hrd(b);
        if (a || c) b.u(1);
        b.u(1);
    }
    size_t keep = vui ? b.pos : vuiAt;
    if (vui) b.u(1);
    Out o;
    Bits copy{raw};
    while (copy.pos < keep) o.bit(copy.u(1));
    if (!vui) {
        o.bit(1);
        for (int i = 0; i < 8; i++) o.bit(0);
    }
    o.bit(1);
    o.bit(1);
    o.ue(0);
    o.ue(0);
    o.ue(16);
    o.ue(16);
    o.ue(0) /* no reordering */;
    o.ue(refs ? refs : 1);
    o.bit(1);
    Bytes r;
    int zeros = 0;
    for (uint8_t x : o.d) {
        if (zeros >= 2 && x <= 3) {
            r.push_back(3);
            zeros = 0;
        }
        r.push_back(x);
        zeros = x ? 0 : zeros + 1;
    }
    return r;
} catch (std::exception&) {
    return nal;
}

/// The same for a whole keyframe: fixes the sequence header and leaves everything else alone.
inline Bytes fixKeyframe(const Bytes& v) {
    auto start = [&](size_t i) {
        for (; i + 3 <= v.size(); i++)
            if (!v[i] && !v[i + 1] && v[i + 2] == 1) return i;
        return v.size();
    };
    for (size_t s = start(0); s < v.size(); s = start(s + 3)) {
        if (s + 3 >= v.size() || (v[s + 3] & 31) != 7) continue;
        size_t from = s + 3, to = start(from);
        while (to > from && !v[to - 1]) to--;
        Bytes n = inOrder(Bytes(v.begin() + from, v.begin() + to)), out(v.begin(), v.begin() + from);
        out.insert(out.end(), n.begin(), n.end());
        out.insert(out.end(), v.begin() + to, v.end());
        return out;
    }
    return v;
}
}  // namespace sps
