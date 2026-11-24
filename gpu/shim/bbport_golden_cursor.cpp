// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_golden_cursor.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>

namespace BbGoldenCursor {

namespace {
// One 96x96 master picture per state, straight-alpha RGBA, and the place of the arrow's tip in it.
#include "bbport_cursor_data.inc"
} // namespace

bool On() {
    static const bool on = [] {
        const char* e = std::getenv("BB_MENU_CURSOR");
        return !(e && e[0] == '0');
    }();
    return on;
}

int SizeFor(int window_height) {
    return std::clamp((window_height * 26 + 540) / 1080, MinSize, MaxSize); // (rounded to the nearest px)
}

Point Hotspot(int size) {
    return {CursorHotX * size / CursorMasterSize, CursorHotY * size / CursorMasterSize};
}

std::vector<unsigned char> Pixels(State state, int size) {
    constexpr int master = CursorMasterSize;
    size = std::clamp(size, MinSize, MaxSize);
    const unsigned char* source = CursorPixels[std::clamp(static_cast<int>(state), 0, States - 1)];
    std::vector<unsigned char> pixels(static_cast<size_t>(size) * size * 4);
    // Every pixel is the mean of the master's pixels it covers (a box filter), the colours weighted by their alpha;
    // above the master's size it is the master's nearest pixel.
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int x0 = x * master / size, x1 = std::max(x0 + 1, (x + 1) * master / size);
            const int y0 = y * master / size, y1 = std::max(y0 + 1, (y + 1) * master / size);
            float r = 0, g = 0, b = 0, a = 0;
            int n = 0;
            for (int yy = y0; yy < y1 && yy < master; ++yy) {
                for (int xx = x0; xx < x1 && xx < master; ++xx) {
                    const unsigned char* p = &source[(yy * master + xx) * 4];
                    const float pa = p[3] / 255.0f;
                    r += p[0] * pa;
                    g += p[1] * pa;
                    b += p[2] * pa;
                    a += pa;
                    ++n;
                }
            }
            unsigned char* q = &pixels[(static_cast<size_t>(y) * size + x) * 4];
            if (a > 0.0f && n > 0) {
                q[0] = static_cast<unsigned char>(std::min(255.0f, r / a));
                q[1] = static_cast<unsigned char>(std::min(255.0f, g / a));
                q[2] = static_cast<unsigned char>(std::min(255.0f, b / a));
                q[3] = static_cast<unsigned char>(std::min(255.0f, a / n * 255.0f));
            } else {
                q[0] = q[1] = q[2] = q[3] = 0;
            }
        }
    }
    return pixels;
}

} // namespace BbGoldenCursor
