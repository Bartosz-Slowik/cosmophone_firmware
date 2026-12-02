#pragma once
#include "system/gfx.hpp"
#include <sys/types.h>

namespace sys {
namespace display {

void init();

// Standard back button (top-left). Draw it, then use backButtonTapped(tx, ty) in your touch loop.
void drawBackButton(uint16_t bg = 0x2145, uint16_t border = 0x07FF, uint16_t textColor = 0xFFFF);
bool backButtonTapped(int tx, int ty);

// Double-buffered, vsync-synchronized display.
// All drawing (gfx or raw pixels) goes to the back buffer and becomes visible on endFrame().

// Optional pacing: waits for the next vsync (returns immediately if one happened since the last call).
bool startFrame(bool block = true);

// Back buffer for raw pixel writes. Changes after every endFrame(), so re-fetch it each frame.
uint16_t *getFramebuffer();

// Shows the back buffer at the next vsync and blocks until it's on screen. The new back buffer starts as
// a copy of what's now shown, so apps can keep drawing incrementally.
void endFrame();

}  // namespace display
}  // namespace sys

// Convenience: global gfx pointer for drawing.
extern sys::display::GFX *gfx;