#pragma once

namespace sys {
namespace menu {

enum class AppMode {
    SKETCH,
    RAINBOW,
    GAMEBOY,
    MEMES,
    SETTINGS,
};


AppMode showMenu();

}  // namespace menu
}  // namespace sys
