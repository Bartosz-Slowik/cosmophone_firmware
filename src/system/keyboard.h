#pragma once

#include <stddef.h>

namespace sys::keyboard {

struct Options {
    bool password = false;  // mask the text; a SHOW/HIDE button reveals it
};

/// Height of the keyboard panel docked at the bottom of the screen.
constexpr int PANEL_H = 284;

/// Text input with a Gboard-style keyboard docked at the bottom of the screen (framebuffer display
/// mode). Whatever the caller drew stays visible, dimmed, above the panel.
/// `text` is edited in place (capacity includes the terminating NUL).
/// Returns true when confirmed with OK, false when cancelled; on cancel `text` is left unchanged.
/// The caller must redraw its own screen afterwards.
bool edit(const char *title, char *text, size_t capacity, Options options = {});

}  // namespace sys::keyboard
