#pragma once

#include <stddef.h>
#include <stdint.h>

// Chat bubble list shared by messaging apps (framebuffer display mode).
namespace sys::chat {

struct Bubble {
    bool mine;              // right-aligned, accent colour
    const char *header;     // small line above the text (sender, "sending..."); nullptr for none
    uint16_t headerColor;
    const char *text;       // ASCII; wrapped at word boundaries
};

/// Draws bubbles (oldest first in `bubbles`) bottom-up between rows `top` and `bottom`.
/// `scroll` > 0 moves the view toward older messages. Bubbles may spill outside [top, bottom);
/// draw headers/footers afterwards to cover them. Returns the total content height, for clamping
/// `scroll` to max(0, height - (bottom - top)).
int draw(const Bubble *bubbles, size_t count, int top, int bottom, int scroll);

}  // namespace sys::chat
