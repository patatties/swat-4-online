#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace lan {
inline bool Endpoint(const std::wstring& s) {
    if (s.size() < 14 || s.size() > 15 || s.compare(0, 10, L"127.0.0.1:") || s[10] == L'0' ||
        s.find_first_not_of(L"0123456789", 10) != s.npos) return false;
    int port = std::stoi(s.substr(10));
    return port >= 1024 && port <= 65535;
}

// The launcher consumes the edition. Validate again inside the game before
// dispatching any console command (also when started by an older wrapper).
inline bool Launcher(const std::vector<std::wstring>& args) {
    if (std::find(args.begin(), args.end(), L"--join-lan") == args.end()) return true;
    return args.size() == 3 && (args[0] == L"--original" || args[0] == L"--tss") &&
           args[1] == L"--join-lan" && Endpoint(args[2]);
}
}  // namespace lan
