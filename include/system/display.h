#pragma once
#include <display/Arduino_RGB_Display.h>
#include <sys/types.h>

namespace sys {
namespace display {

void init();

// Standard back button (top-left). Draw it, then use backButtonTapped(tx, ty) in your touch loop.
void drawBackButton(uint16_t bg = 0x2145, uint16_t border = 0x07FF, uint16_t textColor = 0xFFFF);
bool backButtonTapped(int tx, int ty);

// Acquires a framebuffer for drawing; call flushDirect() to present direct writes.
uint16_t *getDirectFramebuffer();
uint16_t *getBufferedFramebuffer();

void flushDirect();
void flush();

}  // namespace display
}  // namespace sys

// Convenience: global gfx pointer for drawing.
#ifdef NEW_DISPLAY_TEST
#include "system/experiments/new_display/gfx.hpp"
extern sys::display::GFX *gfx;
#else
extern Arduino_GFX *gfx;
#endif