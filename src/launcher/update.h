#pragma once
#include <windows.h>
#include <string>

namespace update {
// This build cannot commit or recover an install. Refuse an outstanding
// transaction and hold the shared per-install lock through game start.
class LaunchGuard {
    HANDLE lock_ = INVALID_HANDLE_VALUE, exe_ = INVALID_HANDLE_VALUE, bin_ = INVALID_HANDLE_VALUE;
public:
    LaunchGuard() = default;
    LaunchGuard(const LaunchGuard&) = delete;
    LaunchGuard& operator=(const LaunchGuard&) = delete;
    ~LaunchGuard();
    bool acquire(const std::wstring& exe, const std::wstring& bin);
};

bool Check(const std::wstring& exe, const std::wstring& bin);
bool PairedMod(const std::string& body);
std::wstring FallbackDir(const std::wstring& home);
bool PairedFallback(const std::wstring& home, const std::string& body);
}  // namespace update
