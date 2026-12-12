// Keeps every registry value of the game in My Games\registry.ini instead of the Windows registry.
#pragma once
#include <string>
namespace registry {
bool Install(const std::wstring& homeDir);
}
