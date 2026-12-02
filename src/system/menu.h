#pragma once

namespace sys {
namespace menu {

enum class AppMode {
    SKETCH,
    RAINBOW,
    GAMEBOY,
};


AppMode showMenu();

}  // namespace menu
}  // namespace sys
