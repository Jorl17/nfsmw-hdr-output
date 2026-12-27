/* The size and the drawing of the on-screen label. The box is as wide as its text. */
#ifndef LABEL_TEXT_H
#define LABEL_TEXT_H

#include <windows.h>
#include <algorithm>

namespace label_text {

struct Size {
    int width, height, font;
};

inline HFONT make_font(int pixels) {
    return CreateFontA(-pixels, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, "Segoe UI");
}

inline int text_width(HDC dc, const char *text, int font_pixels) {
    HFONT font = make_font(font_pixels);
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size = {};
    GetTextExtentPoint32A(dc, text, lstrlenA(text), &size);
    SelectObject(dc, old);
    DeleteObject(font);
    return size.cx;
}

inline int padding(int height) { return height * 35 / 100; }

/* The box for `text` in a picture of this size. A text that is too wide for the picture gets a smaller font. */
inline Size measure(const char *text, int picture_width, int picture_height) {
    Size s = {};
    s.height = std::max(32, picture_height / 18);
    s.font = s.height * 55 / 100;
    const int widest = std::max(64, picture_width - s.height); // half the height is left free on each side
    const int room = widest - 2 * padding(s.height);
    HDC dc = CreateCompatibleDC(nullptr);
    int width = text_width(dc, text, s.font);
    while (width > room && s.font > 8) width = text_width(dc, text, --s.font);
    DeleteDC(dc);
    s.width = std::min(widest, width + 2 * padding(s.height));
    return s;
}

inline void draw(HDC dc, const char *text, const Size &s) {
    RECT box = {0, 0, s.width, s.height};
    FillRect(dc, &box, (HBRUSH)GetStockObject(BLACK_BRUSH));
    HFONT font = make_font(s.font);
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT area = {padding(s.height), 0, s.width, s.height};
    DrawTextA(dc, text, -1, &area, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
    DeleteObject(font);
}

} // namespace label_text
#endif
