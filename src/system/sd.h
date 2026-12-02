#pragma once

namespace sys::sd {

/// VFS path where the SD card is mounted; use with fopen/opendir.
constexpr const char *MOUNT_POINT = "/sd";

/// Mounts the SD card. Must run after sys::display::init(): SCK/MOSI are shared with the
/// ST7701 init bus. Returns false (and stays unmounted) if no card is present.
bool init();

bool isMounted();

}  // namespace sys::sd
