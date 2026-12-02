#pragma once

#include <stddef.h>

namespace sys::keyboard {

// Draws a bottom-docked keyboard overlay. The caller should redraw its screen
// after this returns to restore the area covered by the keyboard. Values may
// contain up to 255 characters; longer values are rejected.
bool input(const char *title, char *value, size_t capacity, bool mask = false);

}  // namespace sys::keyboard
