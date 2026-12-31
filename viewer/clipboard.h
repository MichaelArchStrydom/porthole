// Copy and paste between the two computers: text, formatted text and pictures.
#pragma once
#include "../core/bytes.h"
#include <windows.h>
#include <string>

struct Clip {
    // text is UTF-8 with plain \n line ends
    std::string text, html;
    Bytes rtf, png;
    // a picture still to be turned into png, which takes a while (see pictureToPng)
    HBITMAP bitmap = nullptr;

    bool empty() const { return text.empty() && html.empty() && rtf.empty() && png.empty(); }
};

Bytes packClip(const Clip& c);  // as sent in a CLIP message
Clip unpackClip(const Bytes& b);
// Windows wraps HTML in a header full of byte positions
std::string toCfHtml(const std::string& html);
std::string fromCfHtml(const std::string& cf);

// Private: a password manager asked for it not to be shared
enum class ClipRead { Ok, Nothing, Private, Busy };
ClipRead readClipboard(HWND owner, Clip& out);
bool writeClipboard(HWND owner, const Clip& c);
Bytes pictureToPng(HBITMAP h);  // safe on any thread
