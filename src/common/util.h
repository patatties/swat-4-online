#pragma once

#include <windows.h>

#include <string>

namespace util {

std::wstring Widen(const std::string& s, UINT codePage = CP_UTF8);
std::string Narrow(const std::wstring& s, UINT codePage = CP_UTF8);

// %USERPROFILE%\Documents\My Games\SWAT 4 (created if missing).
std::wstring MyGamesDir();

// Directory of the given module (no trailing backslash).
std::wstring ModuleDir(HMODULE module);
std::wstring ModulePath(HMODULE module);

// Creates every directory in the path (path is a directory).
bool CreateDirs(const std::wstring& dir);

// Parent directory of a file path.
std::wstring Parent(const std::wstring& path);

bool FileExists(const std::wstring& path);

// Appends a line to MyGames\logs\<name>.log with a timestamp.
void Log(const wchar_t* name, const std::string& line);

// The same, but only with "debug=1" in swat4online.ini or after --debug.
bool DebugOn();
void Debug(const std::string& line);

std::string ReadTextFile(const std::wstring& path);
bool WriteTextFile(const std::wstring& path, const std::string& text);

// Very small key=value file reader (one pair per line, '#' comments).
std::string IniGet(const std::string& text, const std::string& key);

}  // namespace util
