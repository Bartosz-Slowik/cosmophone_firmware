#pragma once

namespace sys {
namespace menu {

enum class AppMode {
    SKETCH,
    RAINBOW,
    SETTINGS,
};


AppMode showMenu();

}  // namespace menu
}  // namespace sys
