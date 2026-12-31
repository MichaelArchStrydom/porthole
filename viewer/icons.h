// App icons with a small Apple or Windows badge in the bottom-right corner.
#pragma once
#include "../core/bytes.h"
#include <windows.h>
#include <string>
void iconsInit();
HICON badgedIcon(const Bytes& png, const std::string& hostOs, int size);  // png may be empty
Bytes badgedPng(const Bytes& png, const std::string& hostOs, int size);
Bytes badgedIco(const Bytes& png, const std::string& hostOs);  // several sizes in one .ico
bool badgedPixels(const Bytes& png, const std::string& hostOs, int size, Bytes& bgraPremultiplied);
// The Mac's menu bar pictures have no background. Those in one colour are redrawn in `ink`, so they can be seen on a
// light or a dark one.
bool barPixels(const Bytes& png, COLORREF ink, int w, int h, Bytes& bgraPremultiplied);
// null if there's nothing to draw
HICON barIcon(const Bytes& png, COLORREF ink, int size);
HICON batteryIcon(int percent, bool charging, bool saving, bool number, COLORREF ink, int size);
HCURSOR cursorFromPng(const Bytes& png, int w, int h, int hotX, int hotY);
