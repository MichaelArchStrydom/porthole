// Where the Mac picture sits inside the Windows window, and how clicks map back. No Windows calls, so it can be tested.
#pragma once
#include <algorithm>
#include <cmath>

struct RectI {
    int x = 0, y = 0, w = 0, h = 0;
};

struct PointF2 {
    float x = 0, y = 0;
};

// cw/ch: client pixels. ptW/ptH: Mac window size in points. scale: pixels per point.
// liveResize: the user is dragging the edge, so keep the picture pinned at 1:1 instead of stretching it.
inline RectI placePicture(int cw, int ch, float ptW, float ptH, float scale, bool liveResize) {
    if (cw <= 0 || ch <= 0 || ptW <= 0 || ptH <= 0) return {0, 0, std::max(cw, 0), std::max(ch, 0)};
    int nw = (int)std::lround(ptW * scale), nh = (int)std::lround(ptH * scale);
    // never stretch by a pixel or two: that blurs everything
    if (std::abs(nw - cw) <= 2 && std::abs(nh - ch) <= 2) return {0, 0, nw, nh};
    if (liveResize) return {0, 0, nw, nh};
    float k = std::min((float)cw / nw, (float)ch / nh);
    if (k > 1) k = 1;  // never blow the picture up past 1:1
    int w = std::max(1, (int)std::lround(nw * k)), h = std::max(1, (int)std::lround(nh * k));
    return {(cw - w) / 2, (ch - h) / 2, w, h};
}

inline PointF2 toMac(int px, int py, const RectI& r, float ptW, float ptH) {
    if (r.w <= 0 || r.h <= 0) return {};
    float x = (px - r.x + 0.5f) * ptW / r.w, y = (py - r.y + 0.5f) * ptH / r.h;
    return {std::clamp(x, 0.0f, std::max(0.0f, ptW - 1)), std::clamp(y, 0.0f, std::max(0.0f, ptH - 1))};
}

// Where a panel goes that belongs to a button or tray icon: on the side with more room, centred on it, and all of it
// inside `area`.
inline RectI besideAnchor(const RectI& a, const RectI& area, int w, int h, int gap) {
    bool above = a.y + a.h / 2 - area.y > area.y + area.h - (a.y + a.h / 2);
    int x = a.x + a.w / 2 - w / 2, y = above ? a.y - gap - h : a.y + a.h + gap;
    return {std::clamp(x, area.x, std::max(area.x, area.x + area.w - w)),
            std::clamp(y, area.y, std::max(area.y, area.y + area.h - h)), w, h};
}
