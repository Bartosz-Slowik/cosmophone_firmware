#pragma once

namespace sys {
namespace menu {

enum class AppMode {
    SKETCH,
    RAINBOW,
    SETTINGS,
    MEMES,
    JBZD,
    MESHTASTIC,
};


AppMode showMenu();

}  // namespace menu
}  // namespace sys
