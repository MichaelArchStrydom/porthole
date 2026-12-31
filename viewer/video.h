// Decodes one window's H.264 stream with Windows' own decoder and draws it with the graphics card.
// Decoding runs on the CPU. With hardware decoding the graphics device was reset on every second change of picture
// size. The cause was not isolated: RivaTuner's overlay was loaded into the process at the time (main.cpp now keeps
// such add-ins out), so hardware decoding may be worth another try. CPU decoding measured 3.5 ms a frame at 2560x1400.
#pragma once
#include "../core/bytes.h"
#include "layout.h"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

struct VideoPacket {
    bool key = false;
    int w = 0, h = 0;
    uint64_t timeUs = 0;
    Bytes data;
};

class VideoView {
public:
    VideoView(HWND hwnd, std::function<void()> needKeyframe, std::function<void()> firstFrame);
    ~VideoView();
    void push(VideoPacket p);  // any thread
    void layout(int clientW, int clientH, RectI dest, COLORREF background, float cornerRadius = 0);

    uint64_t framesShown() const { return shown_; }

private:
    void run();
    struct Impl;
    std::unique_ptr<Impl> d_;
    HWND hwnd_;
    std::function<void()> needKey_, first_;
    std::mutex mx_;
    std::condition_variable cv_;
    std::deque<VideoPacket> q_;
    int cw_ = 0, ch_ = 0;
    RectI dest_;
    COLORREF bg_ = 0;
    float radius_ = 0;
    bool dirty_ = false, stop_ = false, gap_ = false;
    std::atomic<uint64_t> shown_{0};
    int64_t busyUs_ = 0;
    std::thread th_;
};
