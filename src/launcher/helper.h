#pragma once
#include <string>
#include <vector>

namespace helper {
using Args = std::vector<std::wstring>;
bool Available(const std::wstring& exe, const Args& args);
// Caller owns the install guard. True transfers responsibility, not success.
bool Request(const std::wstring& exe, const Args& args, bool recovery);
}
