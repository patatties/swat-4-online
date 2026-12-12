#pragma once

#include <windows.h>

namespace d3d {

// Hooks Direct3D 9 to show the mod version small in the main menu (and Steam notices).
bool Install(bool testing);

}  // namespace d3d
