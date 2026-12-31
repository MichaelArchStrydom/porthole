// Little-endian byte reader/writer used for every message on the wire.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

class ByteWriter {
public:
    Bytes out;

    ByteWriter& u8(uint8_t v) {
        out.push_back(v);
        return *this;
    }

    ByteWriter& u16(uint16_t v) { return raw(&v, 2); }

    ByteWriter& u32(uint32_t v) { return raw(&v, 4); }

    ByteWriter& u64(uint64_t v) { return raw(&v, 8); }

    ByteWriter& f32(float v) { return raw(&v, 4); }

    ByteWriter& str(const std::string& s) {
        u32((uint32_t)s.size());
        return raw(s.data(), s.size());
    }

    ByteWriter& blob(const Bytes& b) {
        u32((uint32_t)b.size());
        return raw(b.data(), b.size());
    }

    ByteWriter& raw(const void* p, size_t n) {
        size_t at = out.size();
        out.resize(at + n);
        if (n) memcpy(out.data() + at, p, n);
        return *this;
    }
};

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Every read is bounds-checked: a malformed message throws, it never reads past the buffer.
class ByteReader {
public:
    ByteReader(const uint8_t* p, size_t n) : p_(p), n_(n) {}

    explicit ByteReader(const Bytes& b) : p_(b.data()), n_(b.size()) {}

    uint8_t u8() { return get<uint8_t>(); }

    uint16_t u16() { return get<uint16_t>(); }

    uint32_t u32() { return get<uint32_t>(); }

    uint64_t u64() { return get<uint64_t>(); }

    float f32() {
        float v = get<float>();
        if (!std::isfinite(v)) throw ParseError("not a number");
        return v;
    }

    std::string str() {
        uint32_t n = u32();
        need(n);
        std::string s((const char*)p_ + i_, n);
        i_ += n;
        return s;
    }

    Bytes blob() {
        uint32_t n = u32();
        need(n);
        Bytes b(p_ + i_, p_ + i_ + n);
        i_ += n;
        return b;
    }

    Bytes fixed(size_t n) {
        need(n);
        Bytes b(p_ + i_, p_ + i_ + n);
        i_ += n;
        return b;
    }

    const uint8_t* rest() const { return p_ + i_; }

    size_t left() const { return n_ - i_; }

private:
    template <class T>
    T get() {
        need(sizeof(T));
        T v;
        memcpy(&v, p_ + i_, sizeof(T));
        i_ += sizeof(T);
        return v;
    }

    void need(size_t n) const {
        if (n > n_ - i_) throw ParseError("message is shorter than it claims");
    }

    const uint8_t* p_;
    size_t n_;
    size_t i_ = 0;
};

// Helpers for text and pictures that come from the other computer.
// never splits a character
inline std::string shorten(std::string s, size_t max) {
    if (s.size() > max) {
        while (max && (s[max] & 0xC0) == 0x80) max--;
        s.resize(max);
    }
    return s;
}

// A computer's name for display, without line breaks or the invisible characters that reorder text and could disguise
// it.
inline std::string label(const std::string& s, size_t max = 64) {
    std::string r;
    for (size_t i = 0; i < s.size(); i++) {
        auto at = [&](size_t k) { return i + k < s.size() ? (uint8_t)s[i + k] : 0; };
        if (at(0) < 32 || at(0) == 127) continue;
        if (at(0) == 0xE2 &&
            ((at(1) == 0x80 && ((at(2) >= 0x8B && at(2) <= 0x8F) || (at(2) >= 0xA8 && at(2) <= 0xAE))) ||
             (at(1) == 0x81 && at(2) >= 0xA0 && at(2) <= 0xAF))) {
            i += 2;
            continue;
        }
        r += s[i];
    }
    return shorten(r, max);
}

// The size of a PNG, or false if it isn't one. Checked before Windows decodes a picture: its decoders would also accept
// old formats with a history of security holes, and a tiny file can claim to be enormous.
inline bool pngSize(const Bytes& b, uint32_t& w, uint32_t& h) {
    static const uint8_t start[16] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (b.size() < 45 || memcmp(b.data(), start, 16)) return false;
    auto be = [&](size_t i) {
        return (uint32_t)b[i] << 24 | (uint32_t)b[i + 1] << 16 | (uint32_t)b[i + 2] << 8 | b[i + 3];
    };
    w = be(16);
    h = be(20);
    return w && h && w <= 32767 && h <= 32767;
}
