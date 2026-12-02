#pragma once
// Private interface between display.cpp (panel + framebuffer mode) and display_direct.cpp. Not for apps.

#include <esp_lcd_panel_rgb.h>

namespace sys {
namespace display {
namespace detail {

// Replaces the current panel with a new one. direct = true creates a framebuffer-less panel on core 0;
// false creates the framebuffer panel on the caller's core and rebinds gfx to it.
// `callbacks` (optional) are registered before the new panel starts scanning out.
// Returns false if a direct panel couldn't be created; the framebuffer panel is then restored.
bool recreatePanel(bool direct, const esp_lcd_rgb_panel_event_callbacks_t *callbacks, void *ctx);

}  // namespace detail
}  // namespace display
}  // namespace sys
