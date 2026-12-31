#include "noise.h"

static void nonceFor(uint64_t n, uint8_t out[12]) {
    memset(out, 0, 4);
    for (int i = 0; i < 8; i++) out[4 + i] = (uint8_t)(n >> (56 - 8 * i));
}

void CipherState::sealTo(const uint8_t* p, size_t len, uint8_t* out, const uint8_t* ad, size_t adLen) {
    if (!hasKey) throw CryptoError("no key yet");
    if (n == UINT64_MAX) throw CryptoError("nonce exhausted");
    if (!gcm) gcm = std::make_shared<GcmKey>(k);
    // counted first, so a number is never used twice even after an error
    uint8_t iv[12];
    nonceFor(n, iv);
    n++;
    gcm->seal(iv, ad, adLen, p, len, out);
}

void CipherState::openTo(const uint8_t* p, size_t len, uint8_t* out, const uint8_t* ad, size_t adLen) {
    if (!hasKey) throw CryptoError("no key yet");
    if (n == UINT64_MAX) throw CryptoError("nonce exhausted");
    if (!gcm) gcm = std::make_shared<GcmKey>(k);
    uint8_t iv[12];
    nonceFor(n, iv);
    gcm->open(iv, ad, adLen, p, len, out);
    n++;
}

Bytes CipherState::seal(const uint8_t* ad, size_t adLen, const uint8_t* p, size_t len) {
    if (!hasKey) return Bytes(p, p + len);
    Bytes r(len + 16);
    sealTo(p, len, r.data(), ad, adLen);
    return r;
}

Bytes CipherState::open(const uint8_t* ad, size_t adLen, const uint8_t* p, size_t len) {
    if (!hasKey) return Bytes(p, p + len);
    if (len < 16) throw CryptoError("ciphertext too short");
    Bytes r(len - 16);
    openTo(p, len, r.data(), ad, adLen);
    return r;
}

static void hkdf2(const Key32& ck, const uint8_t* ikm, size_t n, Key32& a, Key32& b) {
    Key32 t = hmacSha256(ck.data(), 32, ikm, n);
    uint8_t one = 1;
    a = hmacSha256(t.data(), 32, &one, 1);
    uint8_t buf[33];
    memcpy(buf, a.data(), 32);
    buf[32] = 2;
    b = hmacSha256(t.data(), 32, buf, 33);
}

NoiseXX::NoiseXX(bool initiator, const KeyPair& s, const std::string& prologue, std::optional<KeyPair> fe)
    : init_(initiator), s_(s) {
    static const char name[] = "Noise_XX_25519_AESGCM_SHA256";
    static_assert(sizeof(name) - 1 <= 32);
    h_.fill(0);
    memcpy(h_.data(), name, sizeof(name) - 1);
    ck_ = h_;
    mixHash((const uint8_t*)prologue.data(), prologue.size());
    if (fe) {
        e_ = *fe;
        fixedE_ = true;
    }
}

void NoiseXX::mixHash(const uint8_t* p, size_t n) {
    Bytes b(h_.begin(), h_.end());
    b.insert(b.end(), p, p + n);
    h_ = sha256(b.data(), b.size());
}

void NoiseXX::mixKey(const Key32& ikm) {
    Key32 ck, k;
    hkdf2(ck_, ikm.data(), 32, ck, k);
    ck_ = ck;
    cs_.setKey(k);
}

Bytes NoiseXX::encryptAndHash(const uint8_t* p, size_t n) {
    Bytes c = cs_.seal(h_.data(), 32, p, n);
    mixHash(c.data(), c.size());
    return c;
}

Bytes NoiseXX::decryptAndHash(const uint8_t* p, size_t n) {
    Bytes r = cs_.open(h_.data(), 32, p, n);
    mixHash(p, n);
    return r;
}

void NoiseXX::split() {
    Key32 a, b;
    hkdf2(ck_, nullptr, 0, a, b);
    CipherState i2r, r2i;
    i2r.setKey(a);
    r2i.setKey(b);
    sendCipher = init_ ? i2r : r2i;
    recvCipher = init_ ? r2i : i2r;
}

//  -> e          <- e, ee, s, es          -> s, se
Bytes NoiseXX::write(const Bytes& payload) {
    if ((step_ % 2 == 0) != init_ || step_ > 2) throw CryptoError("handshake out of order");
    Bytes out;
    auto add = [&](const Bytes& b) { out.insert(out.end(), b.begin(), b.end()); };
    if (step_ < 2) {
        if (!fixedE_) e_ = x25519Generate();
        out.insert(out.end(), e_.pub.begin(), e_.pub.end());
        mixHash(e_.pub.data(), 32);
    }
    if (step_ == 1) {
        mixKey(x25519(e_, re_));
        add(encryptAndHash(s_.pub.data(), 32));
        mixKey(x25519(s_, re_));
    } else if (step_ == 2) {
        add(encryptAndHash(s_.pub.data(), 32));
        mixKey(x25519(s_, re_));
    }
    add(encryptAndHash(payload.data(), payload.size()));
    if (++step_ == 3) split();
    return out;
}

Bytes NoiseXX::read(const Bytes& m) {
    if ((step_ % 2 == 0) == init_ || step_ > 2) throw CryptoError("handshake out of order");
    size_t i = 0;
    auto take = [&](size_t n) {
        if (m.size() - i < n) throw CryptoError("handshake message too short");
        const uint8_t* p = m.data() + i;
        i += n;
        return p;
    };
    if (step_ < 2) {
        memcpy(re_.data(), take(32), 32);
        mixHash(re_.data(), 32);
    }
    if (step_ == 1) {
        mixKey(x25519(e_, re_));
        Bytes rs = decryptAndHash(take(48), 48);
        memcpy(rs_.data(), rs.data(), 32);
        mixKey(x25519(e_, rs_));
    } else if (step_ == 2) {
        Bytes rs = decryptAndHash(take(48), 48);
        memcpy(rs_.data(), rs.data(), 32);
        mixKey(x25519(e_, rs_));
    }
    Bytes payload = decryptAndHash(m.data() + i, m.size() - i);
    if (++step_ == 3) split();
    return payload;
}
