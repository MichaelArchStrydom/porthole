// Thin wrappers over the crypto built into Windows (CNG / bcrypt.dll).
// No cipher or hash is implemented here.
#pragma once
#include "bytes.h"
#include <array>

using Key32 = std::array<uint8_t, 32>;

struct CryptoError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct KeyPair {
    Key32 priv{};
    Key32 pub{};
};

void randomBytes(void* p, size_t n);
Key32 sha256(const void* p, size_t n);
Key32 hmacSha256(const uint8_t* key, size_t keyLen, const void* p, size_t n);
KeyPair x25519Generate();
Key32 x25519(const KeyPair& mine, const Key32& theirPublic);  // throws on an all-zero result

class GcmKey {  // one AES-256-GCM key, loaded once
public:
    explicit GcmKey(const Key32& key);
    ~GcmKey();
    GcmKey(const GcmKey&) = delete;
    GcmKey& operator=(const GcmKey&) = delete;
    // writes n + 16 bytes; out may be p
    void seal(const uint8_t nonce[12], const uint8_t* ad, size_t adLen, const uint8_t* p, size_t n, uint8_t* out);
    // writes n - 16 bytes; throws if tampered with
    void open(const uint8_t nonce[12], const uint8_t* ad, size_t adLen, const uint8_t* p, size_t n, uint8_t* out);

private:
    void* h_ = nullptr;
};

bool equalConstTime(const void* a, const void* b, size_t n);
std::string hex(const void* p, size_t n);
