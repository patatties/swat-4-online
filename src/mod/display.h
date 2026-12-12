#pragma once

#include <string>

namespace display {

// Prepares the game's settings before it starts: the resolution of this screen on the first
// start, and every resolution of this screen in the video menu. Needs the file layer.
void PrepareSettings(const std::wstring& baseDir, const std::wstring& home);

// Widescreen camera, menus and HUD, and the frame rate. Before MH_EnableHook.
bool Install();

}  // namespace display
