#include "crypto.h"
#include <windows.h>
#include <bcrypt.h>

#ifndef BCRYPT_ECDH_ALGORITHM
#define BCRYPT_ECDH_ALGORITHM L"ECDH"  // missing from some MinGW headers
#endif
#ifndef BCRYPT_ECC_CURVE_NAME
#define BCRYPT_ECC_CURVE_NAME L"ECCCurveName"
#endif

namespace {
void check(NTSTATUS s, const char* what) {
    if (s < 0) {
        char b[96];
        snprintf(b, sizeof b, "%s failed (0x%08lx)", what, (unsigned long)s);
        throw CryptoError(b);
    }
}

struct Alg {
    BCRYPT_ALG_HANDLE h = nullptr;

    Alg(LPCWSTR id, ULONG flags = 0) { check(BCryptOpenAlgorithmProvider(&h, id, nullptr, flags), "open algorithm"); }
};

struct KeyH {
    BCRYPT_KEY_HANDLE h = nullptr;

    ~KeyH() {
        if (h) BCryptDestroyKey(h);
    }
};

struct SecretH {
    BCRYPT_SECRET_HANDLE h = nullptr;

    ~SecretH() {
        if (h) BCryptDestroySecret(h);
    }
};

BCRYPT_ALG_HANDLE shaAlg() {
    static Alg a(BCRYPT_SHA256_ALGORITHM);
    return a.h;
}

BCRYPT_ALG_HANDLE hmacAlg() {
    static Alg a(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    return a.h;
}

BCRYPT_ALG_HANDLE gcmAlg() {
    static Alg a(BCRYPT_AES_ALGORITHM);
    static bool once = [] {
        check(BCryptSetProperty(a.h, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM),
                                0),
              "set GCM");
        return true;
    }();
    (void)once;
    return a.h;
}

BCRYPT_ALG_HANDLE x25519Alg() {
    static Alg a(BCRYPT_ECDH_ALGORITHM);
    static bool once = [] {
        static const wchar_t name[] = L"curve25519";
        check(BCryptSetProperty(a.h, BCRYPT_ECC_CURVE_NAME, (PUCHAR)name, sizeof name, 0), "select curve25519");
        return true;
    }();
    (void)once;
    return a.h;
}

struct PubBlob {
    BCRYPT_ECCKEY_BLOB h;
    uint8_t x[32], y[32];
};

struct PrivBlob {
    BCRYPT_ECCKEY_BLOB h;
    uint8_t x[32], y[32], d[32];
};
}  // namespace

void randomBytes(void* p, size_t n) {
    check(BCryptGenRandom(nullptr, (PUCHAR)p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG), "random");
}

Key32 sha256(const void* p, size_t n) {
    Key32 r;
    check(BCryptHash(shaAlg(), nullptr, 0, (PUCHAR)p, (ULONG)n, r.data(), 32), "sha256");
    return r;
}

Key32 hmacSha256(const uint8_t* key, size_t keyLen, const void* p, size_t n) {
    Key32 r;
    check(BCryptHash(hmacAlg(), (PUCHAR)key, (ULONG)keyLen, (PUCHAR)p, (ULONG)n, r.data(), 32), "hmac");
    return r;
}

KeyPair x25519Generate() {
    KeyH k;
    check(BCryptGenerateKeyPair(x25519Alg(), &k.h, 255, 0), "generate key");
    check(BCryptFinalizeKeyPair(k.h, 0), "finalize key");
    PrivBlob b{};
    ULONG got = 0;
    check(BCryptExportKey(k.h, nullptr, BCRYPT_ECCPRIVATE_BLOB, (PUCHAR)&b, sizeof b, &got, 0), "export key");
    if (got != sizeof b || b.h.cbKey != 32) throw CryptoError("unexpected key size");
    KeyPair r;
    memcpy(r.priv.data(), b.d, 32);
    memcpy(r.pub.data(), b.x, 32);
    SecureZeroMemory(&b, sizeof b);
    return r;
}

Key32 x25519(const KeyPair& mine, const Key32& theirPublic) {
    PrivBlob sb{};
    sb.h = {BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC, 32};
    memcpy(sb.x, mine.pub.data(), 32);
    memcpy(sb.d, mine.priv.data(), 32);
    // RFC 7748 clamping; CNG refuses keys without it
    sb.d[0] &= 248;
    sb.d[31] &= 127;
    sb.d[31] |= 64;
    PubBlob pb{};
    pb.h = {BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC, 32};
    memcpy(pb.x, theirPublic.data(), 32);
    KeyH s, p;
    SecretH z;
    NTSTATUS st = BCryptImportKeyPair(x25519Alg(), nullptr, BCRYPT_ECCPRIVATE_BLOB, &s.h, (PUCHAR)&sb, sizeof sb, 0);
    SecureZeroMemory(&sb, sizeof sb);
    check(st, "import private key");
    check(BCryptImportKeyPair(x25519Alg(), nullptr, BCRYPT_ECCPUBLIC_BLOB, &p.h, (PUCHAR)&pb, sizeof pb, 0),
          "import public key");
    check(BCryptSecretAgreement(s.h, p.h, &z.h, 0), "key agreement");
    uint8_t le[32];
    ULONG got = 0;
    check(BCryptDeriveKey(z.h, BCRYPT_KDF_RAW_SECRET, nullptr, le, 32, &got, 0), "read secret");
    if (got != 32) throw CryptoError("unexpected secret size");
    Key32 r;
    uint8_t any = 0;
    // CNG hands the raw secret back byte-reversed relative to RFC 7748.
    for (int i = 0; i < 32; i++) {
        r[i] = le[31 - i];
        any |= le[i];
    }
    SecureZeroMemory(le, 32);
    if (!any) throw CryptoError("rejected a weak public key");
    return r;
}

GcmKey::GcmKey(const Key32& key) {
    check(BCryptGenerateSymmetricKey(gcmAlg(), &h_, nullptr, 0, (PUCHAR)key.data(), 32, 0), "load AES key");
}

GcmKey::~GcmKey() {
    if (h_) BCryptDestroyKey(h_);
}

static void gcmInfo(BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO& ai, const uint8_t* nonce, const uint8_t* ad, size_t adLen,
                    uint8_t* tag) {
    BCRYPT_INIT_AUTH_MODE_INFO(ai);
    ai.pbNonce = (PUCHAR)nonce;
    ai.cbNonce = 12;
    ai.pbAuthData = (PUCHAR)ad;
    ai.cbAuthData = (ULONG)adLen;
    ai.pbTag = tag;
    ai.cbTag = 16;
}

void GcmKey::seal(const uint8_t nonce[12], const uint8_t* ad, size_t adLen, const uint8_t* p, size_t n, uint8_t* out) {
    uint8_t tag[16], none = 0;
    ULONG got = 0;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO ai;
    gcmInfo(ai, nonce, ad, adLen, tag);
    check(BCryptEncrypt(h_, n ? (PUCHAR)p : &none, (ULONG)n, &ai, nullptr, 0, out, (ULONG)n, &got, 0), "encrypt");
    memcpy(out + n, tag, 16);
}

void GcmKey::open(const uint8_t nonce[12], const uint8_t* ad, size_t adLen, const uint8_t* p, size_t n, uint8_t* out) {
    if (n < 16) throw CryptoError("ciphertext too short");
    uint8_t tag[16], none = 0;
    memcpy(tag, p + n - 16, 16);
    ULONG got = 0;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO ai;
    gcmInfo(ai, nonce, ad, adLen, tag);
    check(BCryptDecrypt(h_, (PUCHAR)p, (ULONG)n - 16, &ai, nullptr, 0, n > 16 ? out : &none, (ULONG)n - 16, &got, 0),
          "decrypt (tampered or wrong key)");
}

bool equalConstTime(const void* a, const void* b, size_t n) {
    auto *x = (const volatile uint8_t*)a, *y = (const volatile uint8_t*)b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= x[i] ^ y[i];
    return d == 0;
}

std::string hex(const void* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    auto* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) {
        s += d[b[i] >> 4];
        s += d[b[i] & 15];
    }
    return s;
}
