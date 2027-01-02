#pragma once

#include <string>

namespace vfs {
void HostSettings(const std::wstring& rel, const std::wstring& file);

// baseDir: the folder the game runs from (MyGames\cache).
// homeDir: where every write goes (MyGames).
// datPath: the .dat that serves files missing from both.
bool Install(const std::wstring& baseDir, const std::wstring& homeDir, const std::wstring& datPath);

}  // namespace vfs
