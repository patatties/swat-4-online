#pragma once
#include <windows.h>
#include "helper.h"

namespace update {
// This build cannot commit or recover an install. Refuse an outstanding
// transaction and hold the shared per-install lock through game start.
class LaunchGuard {
    HANDLE lock_ = INVALID_HANDLE_VALUE, exe_ = INVALID_HANDLE_VALUE, bin_ = INVALID_HANDLE_VALUE;
    bool recovery_ = false;
public:
    bool ownsLock() const { return lock_ != INVALID_HANDLE_VALUE; }
    bool needsRecovery() const { return recovery_; }
    LaunchGuard() = default;
    LaunchGuard(const LaunchGuard&) = delete;
    LaunchGuard& operator=(const LaunchGuard&) = delete;
    ~LaunchGuard();
    bool acquire(const std::wstring& exe, const std::wstring& bin);
};

enum class Decision { proceed, delegated, blocked };
Decision Check(const std::wstring& exe, const std::wstring& bin, const helper::Args& args, const LaunchGuard& guard);
bool PairedMod(const std::string& body);
std::wstring FallbackDir(const std::wstring& home);
bool PairedFallback(const std::wstring& home, const std::string& body);
}  // namespace update
