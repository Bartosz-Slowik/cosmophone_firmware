#include "rainbow.h"
#include "system/display.h"
#include "system/display_direct.h"
#include "system/touch.h"
#include <string.h>

namespace apps {
namespace rainbow {

constexpr int W = 480;

static uint16_t hsv565(int h) {
    int region = h / 60;
    int t      = (h % 60) * 256 / 60;
    uint8_t r, g, b;
    switch (region) {
        case 0:  r = 255;     g = t;       b = 0;       break;
        case 1:  r = 255 - t; g = 255;     b = 0;       break;
        case 2:  r = 0;       g = 255;     b = t;       break;
        case 3:  r = 0;       g = 255 - t; b = 255;     break;
        case 4:  r = t;       g = 0;       b = 255;     break;
        default: r = 255;     g = 0;       b = 255 - t; break;
    }
    return ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
}

// static bool justTouched(bool &prev) {
//     int tx, ty;
//     bool cur = sys::touch::getTouch(tx, ty);
//     bool rising = cur && !prev;
//     prev = cur;
//     return rising;
// }

// Every row shows the same 480-entry window into a doubled palette, so the display interrupt builds lines
// straight from internal RAM (direct mode). The window moves one pixel per refresh.
static uint16_t extPal[960];
static int offs = 0;  // only used by the display interrupt; changes at the start of each frame

static void IRAM_ATTR fillLines(uint16_t *dst, int y, int lines, void *) {
    if (y == 0 && ++offs >= 480) offs = 0;
    for (int i = 0; i < lines; i++, dst += W) {
        memcpy(dst, &extPal[offs], W * sizeof(uint16_t));
    }
}

void run() {
    for (int i = 0; i < 480; i++) {
        extPal[i] = extPal[i + 480] = hsv565(i * 360 / 480);
    }

    if (!sys::display::beginDirect(fillLines, nullptr)) return;
    while (!sys::touch::isTouched()) {
        delay(10);
    }
    sys::display::endDirect();
}

}  // namespace rainbow
}  // namespace apps
