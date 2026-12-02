#pragma once
#include <stdint.h>

// Direct display mode, an alternative to the default framebuffer mode in display.h.
//
// For apps whose whole screen changes every frame (emulators, animations). There is no framebuffer: the
// panel pulls every line from a callback, so nothing is read from PSRAM and heavy PSRAM use by the app
// can't starve the display. Call beginDirect() when the app starts and endDirect() before it returns.

namespace sys {
namespace display {

// Runs in the LCD interrupt on core 0. Must write `lines` full rows (SCREEN_W pixels each), starting at
// row `y`, into `dst`. Keep it fast and non-blocking, and only use data in internal RAM.
using LineFiller = void (*)(uint16_t *dst, int y, int lines, void *ctx);

// Switches to direct mode. gfx, startFrame/getFramebuffer/endFrame must not be used until endDirect().
// Returns false if there isn't enough internal RAM for it; the display then stays in framebuffer mode
// (don't call endDirect()). Switching needs ~40 KB of DMA-capable internal RAM, so switch before
// allocating large internal buffers and free them before endDirect().
bool beginDirect(LineFiller fill, void *ctx);

// Returns to framebuffer mode. The framebuffers start black; redraw the whole screen.
void endDirect();

}  // namespace display
}  // namespace sys
