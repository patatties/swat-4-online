#include "util.h"

#include <shlobj.h>

#include <cstdio>
#include <vector>

namespace util {

std::wstring Widen(const std::string& s, UINT codePage) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(codePage, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(codePage, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string Narrow(const std::wstring& s, UINT codePage) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(codePage, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(codePage, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring MyGamesDir() {
    // Background tests use their own folder, so they never touch the real profile.
    wchar_t over[MAX_PATH];
    DWORD on = GetEnvironmentVariableW(L"SWAT4ONLINE_HOME", over, MAX_PATH);
    if (on > 0 && on < MAX_PATH) {
        CreateDirs(over);
        return over;
    }
    PWSTR docs = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &docs)) && docs) {
        base = docs;
        CoTaskMemFree(docs);
    } else {
        wchar_t buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH);
        base = std::wstring(buf, n) + L"\\Documents";
    }
    std::wstring dir = base + L"\\My Games\\SWAT 4";
    CreateDirs(dir);
    return dir;
}

std::wstring ModulePath(HMODULE module) {
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        DWORD n = GetModuleFileNameW(module, buf.data(), static_cast<DWORD>(buf.size()));
        if (n < buf.size()) return std::wstring(buf.data(), n);
        buf.resize(buf.size() * 2);
    }
}

std::wstring ModuleDir(HMODULE module) { return Parent(ModulePath(module)); }

std::wstring Parent(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring() : path.substr(0, pos);
}

bool CreateDirs(const std::wstring& dir) {
    if (dir.empty()) return false;
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = Parent(dir);
    if (!parent.empty() && parent != dir && parent.back() != L':') CreateDirs(parent);
    return CreateDirectoryW(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool FileExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

void Log(const wchar_t* name, const std::string& line) {
    // Initialised once, also when several threads log at the same time.
    static const std::wstring dir = [] {
        std::wstring d = MyGamesDir() + L"\\logs";
        CreateDirs(d);
        return d;
    }();
    std::wstring path = dir + L"\\" + name + L".log";
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) && info.nFileSizeLow > 4 * 1024 * 1024)
        MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    // Another process (launcher, game, a virus scanner) can have the file open for a moment: try a few times.
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 10 && h == INVALID_HANDLE_VALUE; ++i) {
        if (i) Sleep(20);
        h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d ", st.wYear, st.wMonth, st.wDay, st.wHour,
                  st.wMinute, st.wSecond);
    std::string text = stamp + line + "\r\n";
    DWORD written;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
}

bool DebugOn() {
    static const bool on = [] {
        wchar_t v[8] = {};
        return (GetEnvironmentVariableW(L"SWAT4ONLINE_DEBUG", v, 8) && v[0] == L'1') ||
               IniGet(ReadTextFile(MyGamesDir() + L"\\swat4online.ini"), "debug") == "1";
    }();
    return on;
}

void Debug(const std::string& line) {
    if (DebugOn()) Log(L"mod", "debug: " + line);
}

std::string ReadTextFile(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    std::string out(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!out.empty()) ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
    out.resize(got);
    CloseHandle(h);
    return out;
}

bool WriteTextFile(const std::wstring& path, const std::string& text) {
    CreateDirs(Parent(path));
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != text.size()) return false;
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

std::string IniGet(const std::string& text, const std::string& key) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (line.compare(0, eq, key) == 0 && eq == key.size()) return line.substr(eq + 1);
    }
    return {};
}

}  // namespace util
