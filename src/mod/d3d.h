#pragma once

#include <windows.h>

#include <string>

namespace d3d {

// Hooks Direct3D 9 to show the mod version small in the main menu (and Steam notices).
// bin is the file with the game; the launcher has the same name.
bool Install(bool testing, const std::wstring& bin);

// Opens the feedback form of the launcher.
void OpenFeedback();

}  // namespace d3d
