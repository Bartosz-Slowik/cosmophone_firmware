#pragma once

namespace sys {
namespace menu {

enum class AppMode {
    SKETCH,
    RAINBOW,
    GAMEBOY,
    SETTINGS,
};


AppMode showMenu();

}  // namespace menu
}  // namespace sys
