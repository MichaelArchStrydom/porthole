// One encrypted connection: TCP -> Noise records -> length-prefixed messages.
#pragma once
#include "noise.h"
#include "proto.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <mutex>

struct NetError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Message {
    uint8_t type = 0;
    Bytes body;
};

bool nearAddress(const sockaddr* a);  // on a private network or Tailscale, not the open internet

class Channel {
public:
    ~Channel() {
        close();
        if (s_ != INVALID_SOCKET) closesocket(s_);
    }

    static SOCKET dial(const std::string& host, uint16_t port, int timeoutMs);

    void attach(SOCKET s) { s_ = s; }

    void handshake(bool initiator, const KeyPair& id, int timeoutMs);
    void send(uint8_t type, const Bytes& body = {});  // any thread
    Message recv();                                   // one reader thread; throws when closed
    void setRecvTimeout(int ms);

    void limitMessages(uint32_t most) { most_ = most; }  // call from the reader thread

    void close();  // any thread; wakes the reader

    Key32 remoteStatic() const { return remote_; }

    Key32 hash() const { return hash_; }

private:
    void sendAll(const uint8_t* p, size_t n);
    void recvAll(uint8_t* p, size_t n);
    void need(size_t n);
    void fill(size_t n);
    SOCKET s_ = INVALID_SOCKET;
    std::atomic<bool> closed_{false};
    std::mutex sendMx_;
    CipherState tx_, rx_;
    Key32 remote_{}, hash_{};
    Bytes wire_, raw_, in_;  // sending; as received; decrypted
    size_t rawPos_ = 0, rawEnd_ = 0, inPos_ = 0, inEnd_ = 0;
    uint32_t most_ = kMaxMessage;
};

// Both screens show the same six digits only if nobody is sitting in the middle.
Key32 pairCommit(const Key32& hostNonce, const Key32& handshakeHash);
std::string pairCode(const Key32& handshakeHash, const Key32& hostNonce, const Key32& viewerNonce);
void netInit();
