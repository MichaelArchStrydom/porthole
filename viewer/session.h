// One connection to a host: connects, pairs, reconnects, and passes messages to the UI thread.
#pragma once
#include "../core/channel.h"
#include "video.h"
#include <map>

enum class Ev { PairCode, Ready, Message, Lost, Failed };

struct SessionEvent {
    Ev kind;
    std::string text;
    Message msg;
    uint32_t session = 0;
};

constexpr UINT WM_SESSION = WM_APP + 1;  // lParam = SessionEvent*, owned by the receiver

class Session {
public:
    Session(HWND ui, uint32_t id, std::string addr, uint16_t port, KeyPair me, std::string myName);
    ~Session();
    void confirmPairing(bool yes);
    void send(uint8_t type, Bytes body = {});                  // never blocks
    void setView(uint32_t wid, std::shared_ptr<VideoView> v);  // null removes
    const uint32_t id;
    const std::string addr;
    const uint16_t port;
    // filled in before Ready is posted
    std::string hostName, hostOs;
    Key32 hostKey{};

private:
    void run();
    bool once();
    void pump(std::shared_ptr<Channel> ch);
    void post(Ev k, std::string t = {}, Message m = {});
    HWND ui_;
    KeyPair me_;
    std::string myName_;
    std::mutex mx_;
    std::condition_variable cv_;
    std::deque<Message> out_;
    std::shared_ptr<Channel> ch_;
    bool stop_ = false, up_ = false;
    int pair_ = -1;
    std::mutex vmx_;
    std::map<uint32_t, std::shared_ptr<VideoView>> views_;
    bool everReady_ = false;
    Key32 pinned_{};
    std::thread th_;
};
