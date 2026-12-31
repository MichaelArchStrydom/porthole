#include "session.h"
#include "store.h"

// do not retry
struct Fatal : std::runtime_error {
    using std::runtime_error::runtime_error;
};

Session::Session(HWND ui, uint32_t i, std::string a, uint16_t p, KeyPair me, std::string n)
    : id(i), addr(std::move(a)), port(p), ui_(ui), me_(me), myName_(std::move(n)) {
    th_ = std::thread([this] { run(); });
}

Session::~Session() {
    {
        std::lock_guard lk(mx_);
        stop_ = true;
        if (ch_) ch_->close();
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    std::lock_guard lk(vmx_);
    views_.clear();
}

void Session::confirmPairing(bool y) {
    {
        std::lock_guard lk(mx_);
        pair_ = y;
        if (!y && ch_) ch_->close();
    }
    cv_.notify_all();
}

void Session::send(uint8_t t, Bytes b) {
    {
        std::lock_guard lk(mx_);
        if (!up_) return;
        out_.push_back({t, std::move(b)});
    }
    cv_.notify_all();
}

void Session::setView(uint32_t w, std::shared_ptr<VideoView> v) {
    std::shared_ptr<VideoView> old;
    std::lock_guard lk(vmx_);
    if (v)
        views_[w] = std::move(v);
    else if (auto i = views_.find(w); i != views_.end()) {
        old = std::move(i->second);
        views_.erase(i);
    }
}

void Session::post(Ev k, std::string t, Message m) {
    auto* e = new SessionEvent{k, std::move(t), std::move(m), id};
    if (!PostMessageW(ui_, WM_SESSION, 0, (LPARAM)e)) delete e;
}

void Session::run() {
    int wait = 500;
    for (;;) {
        std::string err;
        bool fatal = false, was = false;
        try {
            was = once();
        } catch (Fatal& e) {
            err = e.what();
            fatal = true;
        } catch (CryptoError&) {
            err = "The encrypted connection could not be set up. Are both computers on the same version of Porthole?";
        } catch (std::exception& e) {
            err = e.what();
        }
        std::unique_lock lk(mx_);
        was = up_;
        up_ = false;
        ch_.reset();
        out_.clear();
        if (stop_) return;
        if (fatal || !everReady_) {
            lk.unlock();
            post(Ev::Failed, err);
            return;
        }
        if (was) {
            wait = 500;
            lk.unlock();
            post(Ev::Lost, err);
            lk.lock();
        }
        cv_.wait_for(lk, std::chrono::milliseconds(wait), [&] { return stop_; });
        if (stop_) return;
        wait = std::min(wait * 2, 8000);
    }
}

bool Session::once() {
    auto ch = std::make_shared<Channel>();
    ch->attach(Channel::dial(addr, port, 4000));
    {
        std::lock_guard lk(mx_);
        if (stop_) return false;
        ch_ = ch;
    }
    ch->handshake(true, me_, 6000);
    Key32 key = ch->remoteStatic();
    if (everReady_ && key != pinned_)
        throw Fatal("The computer at this address is no longer the one you were connected to.");
    bool known = false, other = false;
    for (auto& h : loadHosts()) {
        known |= h.pub == key;
        other |= h.pub != key && h.addr == addr && h.port == port;
    }
    // a different computer now answers where a paired one used to be
    const bool changed = !known && other;

    ch->setRecvTimeout(8000);
    ch->limitMessages(kMaxBeforeTrust);
    ch->send(M_HELLO, ByteWriter().u32(kProtoVersion).str(myName_).str("windows").u8(known).u8(0).out);
    Message m = ch->recv();
    if (m.type != M_HELLO) throw Fatal("That is not a Porthole computer.");
    ByteReader r(m.body);
    uint32_t ver = r.u32();
    std::string name = label(r.str()), os = label(r.str(), 16);
    bool knowsMe = r.u8(), canPair = r.u8();
    if (ver != kProtoVersion) throw Fatal("The two computers have different versions of Porthole.");
    if (!known || !knowsMe) {
        if (!canPair && changed)
            throw Fatal("The computer answering at " + addr +
                        " isn’t the one you paired with. Check the address in Porthole’s menu on your Mac.");
        if (!canPair)
            throw Fatal("“" + name +
                        "” doesn’t know this PC yet. On that computer, open Porthole’s menu and choose “Pair a New "
                        "Computer…”, then try again.");
        m = ch->recv();
        if (m.type != M_PAIR_COMMIT || m.body.size() != 32) throw Fatal("Pairing failed.");
        Key32 commit;
        memcpy(commit.data(), m.body.data(), 32);
        Key32 nv;
        randomBytes(nv.data(), 32);
        ch->send(M_PAIR_NONCE, Bytes(nv.begin(), nv.end()));
        m = ch->recv();
        if (m.type != M_PAIR_REVEAL || m.body.size() != 32) throw Fatal("Pairing failed.");
        Key32 nh;
        memcpy(nh.data(), m.body.data(), 32);
        if (Key32 c = pairCommit(nh, ch->hash()); !equalConstTime(c.data(), commit.data(), 32))
            throw Fatal("Pairing was stopped: the other computer’s answer did not add up.");
        {
            std::lock_guard lk(mx_);
            pair_ = -1;
        }
        hostName = name;
        hostOs = os;
        post(Ev::PairCode, pairCode(ch->hash(), nh, nv), {(uint8_t)changed, {}});
        {
            std::unique_lock lk(mx_);
            if (!cv_.wait_for(lk, std::chrono::minutes(2), [&] { return stop_ || pair_ >= 0; }))
                throw Fatal("Pairing timed out.");
            if (stop_) return false;
            if (pair_ == 0) throw Fatal("Pairing cancelled.");
        }
        ch->send(M_PAIR_CONFIRM, {1});
        ch->setRecvTimeout(120000);
        m = ch->recv();
        if (m.type != M_PAIR_CONFIRM || m.body != Bytes{1})
            throw Fatal("The other computer said the codes don’t match.");
    }
    m = ch->recv();
    if (m.type != M_READY) throw Fatal("The other computer refused the connection.");
    ch->limitMessages(kMaxMessage);
    {
        std::lock_guard lk(mx_);
        if (stop_) return false;
        out_.clear();
        up_ = true;
    }
    hostName = name;
    hostOs = os;
    hostKey = pinned_ = key;
    everReady_ = true;
    ch->setRecvTimeout(15000);
    post(Ev::Ready);

    std::thread tx([this, ch] { pump(ch); });

    struct Join {
        std::shared_ptr<Channel> c;
        std::thread& t;
        std::condition_variable& cv;

        ~Join() {
            c->close();
            cv.notify_all();
            t.join();
        }
    } join{ch, tx, cv_};

    for (;;) {
        m = ch->recv();
        if (m.type == M_PONG) continue;
        if (m.type != M_VIDEO) {
            post(Ev::Message, {}, std::move(m));
            continue;
        }
        if (m.body.size() < 17) continue;  // too short to be a picture
        ByteReader v(m.body);
        uint32_t wid = v.u32();
        VideoPacket p;
        p.key = v.u8();
        p.w = v.u16();
        p.h = v.u16();
        p.timeUs = v.u64();
        p.data.assign(v.rest(), v.rest() + v.left());
        std::shared_ptr<VideoView> view;
        {
            std::lock_guard lk(vmx_);
            if (auto i = views_.find(wid); i != views_.end()) view = i->second;
        }
        if (view && !p.data.empty()) view->push(std::move(p));
    }
}

// sends queued input; pings so a dead link is noticed
void Session::pump(std::shared_ptr<Channel> ch) {
    try {
        for (;;) {
            std::deque<Message> work;
            {
                std::unique_lock lk(mx_);
                cv_.wait_for(lk, std::chrono::seconds(4), [&] { return stop_ || ch_ != ch || !out_.empty(); });
                if (stop_ || ch_ != ch) return;
                work.swap(out_);
            }
            if (work.empty()) ch->send(M_PING, ByteWriter().u64(GetTickCount64()).out);
            for (auto& m : work) ch->send(m.type, m.body);
        }
    } catch (std::exception&) {
        ch->close();
    }
}
