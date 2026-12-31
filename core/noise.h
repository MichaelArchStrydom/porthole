// Noise_XX_25519_AESGCM_SHA256 (noiseprotocol.org, revision 34).
// Both computers prove they own a long-term key, and every connection uses fresh keys.
#pragma once
#include "crypto.h"
#include <memory>
#include <optional>

struct CipherState {
    Key32 k{};
    uint64_t n = 0;
    bool hasKey = false;
    Bytes seal(const uint8_t* ad, size_t adLen, const uint8_t* p, size_t len);
    Bytes open(const uint8_t* ad, size_t adLen, const uint8_t* p, size_t len);
    // writes len + 16 bytes; out may be p
    void sealTo(const uint8_t* p, size_t len, uint8_t* out, const uint8_t* ad = nullptr, size_t adLen = 0);
    // writes len - 16 bytes
    void openTo(const uint8_t* p, size_t len, uint8_t* out, const uint8_t* ad = nullptr, size_t adLen = 0);

    void setKey(const Key32& key) {
        k = key;
        n = 0;
        hasKey = true;
        gcm.reset();
    }

    std::shared_ptr<GcmKey> gcm;  // made from k on first use
};

class NoiseXX {
public:
    NoiseXX(bool initiator, const KeyPair& staticKey, const std::string& prologue,
            std::optional<KeyPair> fixedEphemeral = {});  // fixedEphemeral is for test vectors only
    Bytes write(const Bytes& payload = {});
    Bytes read(const Bytes& message);

    bool done() const { return step_ == 3; }

    Key32 remoteStatic() const { return rs_; }

    Key32 hash() const { return h_; }

    CipherState sendCipher, recvCipher;  // valid once done()
private:
    void mixHash(const uint8_t* p, size_t n);
    void mixKey(const Key32& ikm);
    Bytes encryptAndHash(const uint8_t* p, size_t n);
    Bytes decryptAndHash(const uint8_t* p, size_t n);
    void split();
    bool init_;
    int step_ = 0;
    KeyPair s_, e_;
    bool fixedE_ = false;
    Key32 rs_{}, re_{};
    Key32 ck_{}, h_{};
    CipherState cs_;
};
