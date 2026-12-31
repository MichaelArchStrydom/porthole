// A real Windows window showing one Mac window.
#pragma once
#include "app.h"
#include "keymap.h"

class RemoteWindow {
public:
    void releaseKeys();
    explicit RemoteWindow(const WinInfo& i);
    ~RemoteWindow();
    void update(const std::string& title, uint8_t flags, float x, float y, float w, float h);
    void startStream();  // also after a reconnect
    void setIcons();
    void setOffline(bool off);
    void sendPause();  // minimised, set aside, or the PC is locked or its screens are off
    // its desktop isn't the one being looked at
    void setAside(bool a);

    bool aside() const { return aside_; }

    HWND hwnd = nullptr;
    WinInfo info;
    static void registerClass();

private:
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    float scale() const;

    bool panel() const { return info.app == kBarApp && !info.parent; }

    void watchOutside();
    void relayout();
    void sized();
    void sendResize(bool force);
    void snapToMac();
    void placePopup();
    void title();
    void mouse(uint8_t kind, uint8_t button, LPARAM lp);
    void flushMove();
    void wheel(WPARAM wp, LPARAM lp, bool horizontal);
    void key(WPARAM vk, LPARAM lp, bool down);
    void key(uint16_t hid, bool down);
    bool windowShortcut(uint16_t hid, uint16_t mods);
    bool altGr(UINT vk, UINT scan, uint16_t hid, bool down);
    void syncMods();
    void showMenu(POINT at, int testPick = 0, bool manage = false);
    void taskbarIdentity();
    std::shared_ptr<VideoView> view_;
    RectI pic_{};
    HICON big_ = nullptr, small_ = nullptr;
    bool sizing_ = false, self_ = false, offline_ = false, shown_ = false, paused_ = false, aside_ = false,
         terminal_ = false;
    float wantW_ = 0, wantH_ = 0;
    ULONGLONG wantAt_ = 0, sentAt_ = 0;
    uint8_t held_ = 0, clicks_ = 0;
    int lastBtn_ = -1;
    POINT downPt_{};
    DWORD downAt_ = 0;
    PointF2 pending_{};
    bool hasPending_ = false;
    ULONGLONG moveAt_ = 0;
    uint16_t pc_ = 0;
    std::map<uint16_t, uint16_t> down_;
    bool altGr_ = false;  // held
    wchar_t high_ = 0;
    float wheelX_ = 0, wheelY_ = 0;
};
