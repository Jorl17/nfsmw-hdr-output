/* Draws the on-screen labels at several picture sizes and checks that none is cut off. With a file name as argument, it
 * also saves the labels for a 3840x2160 picture as a bitmap. */
#include "label_text.h"
#include <cstdio>
#include <cstring>
#include <vector>

int main(int argc, char **argv) {
    const char *labels[] = {"HDR: Off", "Highlight colour: from the scene", "Highlight colour: from the picture", "Stretched share: 100%",
                            "Calm sunlit surfaces: ON, boost 100%", "Calm sunlit surfaces: OFF", "Rain spray brightness: 100%", "Saturation: 100%",
                            "Shadow depth: 0.8", "HDR capture: recording the next frame", "HDR: Real (paper white 1000 nits, peak 4000 nits)",
                            "A text as long as the longest one that fits in the buffer of the on-screen label, 95 characters"};
    const int pictures[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}, {640, 480}};
    const int count = sizeof labels / sizeof *labels;
    int failures = 0;
    for (auto &p : pictures) {
        BITMAPINFO info = {};
        info.bmiHeader = {sizeof info.bmiHeader, p[0], -p[1] / 18 * count - 32 * count, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        DWORD *pixels = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        const int rows = -info.bmiHeader.biHeight;
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, nullptr, 0);
        HGDIOBJ old = SelectObject(dc, bitmap);
        int y = 0;
        for (const char *label : labels) {
            label_text::Size s = label_text::measure(label, p[0], p[1]);
            SetViewportOrgEx(dc, 0, y, nullptr);
            label_text::draw(dc, label, s);
            GdiFlush();
            int first = s.width, last = -1;
            for (int row = y; row < y + s.height; row++)
                for (int x = 0; x < p[0]; x++)
                    if (pixels[row * p[0] + x] & 0xffffff) first = std::min(first, x), last = std::max(last, x);
            const int full = label_text::text_width(dc, label, s.font), pad = label_text::padding(s.height);
            const bool ok = last >= 0 && last < s.width - pad / 2 && full <= s.width - 2 * pad && s.width + s.height <= p[0];
            if (p[1] == 2160 || !ok) std::printf("%s %4d px box, text %4d to %4d, old box %4d: %s\n", ok ? "ok  " : "FAIL", s.width, first, last, s.height * 9, label);
            failures += !ok;
            y += s.height + 8;
        }
        if (argc > 1 && p[1] == 2160) {
            BITMAPFILEHEADER head = {0x4d42, (DWORD)(54 + p[0] * rows * 4), 0, 0, 54};
            if (FILE *f = std::fopen(argv[1], "wb")) std::fwrite(&head, 14, 1, f), std::fwrite(&info.bmiHeader, 40, 1, f), std::fwrite(pixels, 4, p[0] * rows, f), std::fclose(f);
        }
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    std::printf("%d failures\n", failures);
    return failures != 0;
}
