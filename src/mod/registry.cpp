// Registry keys of the game live in My Games\registry.ini. Nothing is written to the real
// registry; keys of Windows itself pass through untouched.
//
// File format, one value per line: <key>|<value name>|<type>|<data as hex>
#include "registry.h"

#include <windows.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <sstream>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace registry {
namespace {

struct Value {
    DWORD type = REG_SZ;
    std::string bytes;  // strings are kept as ANSI
};
std::wstring g_file;
std::recursive_mutex g_lock;
std::map<std::string, Value> g_values;           // "key|name", lowercase
std::map<HKEY, std::string> g_handles;           // fake handle -> key path
uintptr_t g_nextHandle = 0x7C0D4000;

decltype(&RegOpenKeyExA) oOpenExA;
decltype(&RegOpenKeyExW) oOpenExW;
decltype(&RegOpenKeyA) oOpenA;
decltype(&RegCreateKeyExA) oCreateExA;
decltype(&RegCreateKeyExW) oCreateExW;
decltype(&RegCreateKeyA) oCreateA;
decltype(&RegQueryValueExA) oQueryA;
decltype(&RegQueryValueExW) oQueryW;
decltype(&RegSetValueExA) oSetA;
decltype(&RegSetValueExW) oSetW;
decltype(&RegDeleteValueA) oDeleteA;
decltype(&RegDeleteValueW) oDeleteW;
decltype(&RegDeleteKeyA) oDeleteKeyA;
decltype(&RegDeleteKeyW) oDeleteKeyW;
decltype(&RegCloseKey) oClose;

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}
std::string A(LPCSTR s) { return Lower(s ? s : ""); }
std::string A(LPCWSTR s) { return Lower(s ? util::Narrow(s, CP_ACP) : ""); }

bool IsText(DWORD t) { return t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ; }

bool IsGameKey(const std::string& k) {
    return k.find("swat 4") != std::string::npos || k.find("swat4") != std::string::npos ||
           k.find("irrational games") != std::string::npos || k.find("stetchkov") != std::string::npos ||
           k.find("software\\sierra") != std::string::npos || k.find("software\\gamespy") != std::string::npos;
}

// Finds the key path when the key belongs to the game, directly or below an open fake key.
bool Resolve(HKEY root, const std::string& sub, std::string* path) {
    auto it = g_handles.find(root);
    if (it != g_handles.end()) {
        *path = sub.empty() ? it->second : it->second + "\\" + sub;
        return true;
    }
    if (!IsGameKey(sub)) return false;
    *path = sub;
    return true;
}

HKEY NewHandle(const std::string& path) {
    HKEY h = reinterpret_cast<HKEY>(g_nextHandle += 4);
    g_handles[h] = path;
    return h;
}

bool KeyExists(const std::string& path) {
    for (const auto& v : g_values) {
        if (v.first.compare(0, path.size(), path) == 0 && v.first.size() > path.size() &&
            (v.first[path.size()] == '|' || v.first[path.size()] == '\\'))
            return true;
    }
    return false;
}

void Save() {
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (const auto& v : g_values) {
        out += v.first + "|" + std::to_string(v.second.type) + "|";
        for (unsigned char c : v.second.bytes) {
            out += hex[c >> 4];
            out += hex[c & 15];
        }
        out += "\n";
    }
    util::WriteTextFile(g_file, out);
}

void Load() {
    std::istringstream in(util::ReadTextFile(g_file));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t b = line.find_last_of('|');
        if (b == std::string::npos || b == 0) continue;
        size_t a = line.find_last_of('|', b - 1);
        if (a == std::string::npos) continue;
        Value v;
        v.type = strtoul(line.substr(a + 1, b - a - 1).c_str(), nullptr, 10);
        for (size_t i = b + 1; i + 1 < line.size(); i += 2)
            v.bytes += static_cast<char>(strtoul(line.substr(i, 2).c_str(), nullptr, 16));
        g_values[line.substr(0, a)] = v;
    }
}

LSTATUS Answer(const std::string& bytes, DWORD type, LPDWORD outType, LPBYTE data, LPDWORD cb) {
    if (outType) *outType = type;
    if (!cb) return data ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
    DWORD have = *cb, need = static_cast<DWORD>(bytes.size());
    *cb = need;
    if (!data) return ERROR_SUCCESS;
    if (have < need) return ERROR_MORE_DATA;
    memcpy(data, bytes.data(), need);
    return ERROR_SUCCESS;
}

LSTATUS OpenFake(const std::string& path, PHKEY out) {
    if (!KeyExists(path)) {
        util::Log(L"mod", "registry: gelezen maar afwezig: " + path);
        return ERROR_FILE_NOT_FOUND;
    }
    *out = NewHandle(path);
    return ERROR_SUCCESS;
}

LSTATUS APIENTRY hkOpenExA(HKEY r, LPCSTR s, DWORD o, REGSAM m, PHKEY out) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    return Resolve(r, A(s), &p) ? OpenFake(p, out) : oOpenExA(r, s, o, m, out);
}
LSTATUS APIENTRY hkOpenExW(HKEY r, LPCWSTR s, DWORD o, REGSAM m, PHKEY out) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    return Resolve(r, A(s), &p) ? OpenFake(p, out) : oOpenExW(r, s, o, m, out);
}
LSTATUS APIENTRY hkOpenA(HKEY r, LPCSTR s, PHKEY out) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    return Resolve(r, A(s), &p) ? OpenFake(p, out) : oOpenA(r, s, out);
}
LSTATUS APIENTRY hkCreateExA(HKEY r, LPCSTR s, DWORD res, LPSTR c, DWORD o, REGSAM m, const LPSECURITY_ATTRIBUTES sa,
                             PHKEY out, LPDWORD disp) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    if (!Resolve(r, A(s), &p)) return oCreateExA(r, s, res, c, o, m, sa, out, disp);
    if (disp) *disp = KeyExists(p) ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
    *out = NewHandle(p);
    return ERROR_SUCCESS;
}
LSTATUS APIENTRY hkCreateExW(HKEY r, LPCWSTR s, DWORD res, LPWSTR c, DWORD o, REGSAM m, const LPSECURITY_ATTRIBUTES sa,
                             PHKEY out, LPDWORD disp) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    if (!Resolve(r, A(s), &p)) return oCreateExW(r, s, res, c, o, m, sa, out, disp);
    if (disp) *disp = KeyExists(p) ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
    *out = NewHandle(p);
    return ERROR_SUCCESS;
}
LSTATUS APIENTRY hkCreateA(HKEY r, LPCSTR s, PHKEY out) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    if (!Resolve(r, A(s), &p)) return oCreateA(r, s, out);
    *out = NewHandle(p);
    return ERROR_SUCCESS;
}

bool FakeValue(HKEY k, const std::string& name, std::string* id) {
    auto it = g_handles.find(k);
    if (it == g_handles.end()) return false;
    *id = it->second + "|" + name;
    return true;
}

LSTATUS APIENTRY hkQueryA(HKEY k, LPCSTR n, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string id;
    if (!FakeValue(k, A(n), &id)) return oQueryA(k, n, res, type, data, cb);
    auto it = g_values.find(id);
    if (it == g_values.end()) {
        util::Log(L"mod", "registry: waarde afwezig: " + id);
        return ERROR_FILE_NOT_FOUND;
    }
    return Answer(it->second.bytes, it->second.type, type, data, cb);
}
LSTATUS APIENTRY hkQueryW(HKEY k, LPCWSTR n, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string id;
    if (!FakeValue(k, A(n), &id)) return oQueryW(k, n, res, type, data, cb);
    auto it = g_values.find(id);
    if (it == g_values.end()) {
        util::Log(L"mod", "registry: waarde afwezig: " + id);
        return ERROR_FILE_NOT_FOUND;
    }
    std::string b = it->second.bytes;
    if (IsText(it->second.type)) {
        std::wstring w = util::Widen(b, CP_ACP);
        b.assign(reinterpret_cast<const char*>(w.data()), w.size() * sizeof(wchar_t));
    }
    return Answer(b, it->second.type, type, data, cb);
}
LSTATUS APIENTRY hkSetA(HKEY k, LPCSTR n, DWORD res, DWORD type, const BYTE* data, DWORD cb) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string id;
    if (!FakeValue(k, A(n), &id)) return oSetA(k, n, res, type, data, cb);
    g_values[id] = Value{type, std::string(reinterpret_cast<const char*>(data), data ? cb : 0)};
    Save();
    return ERROR_SUCCESS;
}
LSTATUS APIENTRY hkSetW(HKEY k, LPCWSTR n, DWORD res, DWORD type, const BYTE* data, DWORD cb) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string id;
    if (!FakeValue(k, A(n), &id)) return oSetW(k, n, res, type, data, cb);
    std::string b(reinterpret_cast<const char*>(data), data ? cb : 0);
    if (IsText(type)) b = util::Narrow(std::wstring(reinterpret_cast<const wchar_t*>(data), cb / sizeof(wchar_t)), CP_ACP);
    g_values[id] = Value{type, b};
    Save();
    return ERROR_SUCCESS;
}
LSTATUS Erase(const std::string& id) {
    if (!g_values.erase(id)) return ERROR_FILE_NOT_FOUND;
    Save();
    return ERROR_SUCCESS;
}
LSTATUS APIENTRY hkDeleteA(HKEY k, LPCSTR n) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string id;
    return FakeValue(k, A(n), &id) ? Erase(id) : oDeleteA(k, n);
}
LSTATUS APIENTRY hkDeleteW(HKEY k, LPCWSTR n) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string id;
    return FakeValue(k, A(n), &id) ? Erase(id) : oDeleteW(k, n);
}
LSTATUS EraseKey(const std::string& path) {
    const std::string prefix = path + "|";
    bool found = false;
    for (auto it = g_values.begin(); it != g_values.end();) {
        if (it->first.compare(0, prefix.size(), prefix) == 0) {
            it = g_values.erase(it);
            found = true;
        } else {
            ++it;
        }
    }
    if (found) Save();
    return found ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}
LSTATUS APIENTRY hkDeleteKeyA(HKEY r, LPCSTR s) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    return Resolve(r, A(s), &p) ? EraseKey(p) : oDeleteKeyA(r, s);
}
LSTATUS APIENTRY hkDeleteKeyW(HKEY r, LPCWSTR s) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    std::string p;
    return Resolve(r, A(s), &p) ? EraseKey(p) : oDeleteKeyW(r, s);
}
LSTATUS APIENTRY hkClose(HKEY k) {
    std::lock_guard<std::recursive_mutex> l(g_lock);
    if (g_handles.erase(k)) return ERROR_SUCCESS;
    return oClose(k);
}

template <typename T>
bool Hook(const char* name, T detour, T* original) {
    MH_STATUS s = MH_CreateHookApi(L"advapi32", name, reinterpret_cast<LPVOID>(detour),
                                   reinterpret_cast<LPVOID*>(original));
    if (s != MH_OK) util::Log(L"mod", std::string("registry-hook mislukt: ") + name + " (" + MH_StatusToString(s) + ")");
    return s == MH_OK;
}

}  // namespace

bool Install(const std::wstring& homeDir) {
    g_file = homeDir + L"\\registry.ini";
    Load();
    LoadLibraryW(L"advapi32.dll");
    bool ok = true;
    ok &= Hook("RegOpenKeyExA", &hkOpenExA, &oOpenExA);
    ok &= Hook("RegOpenKeyExW", &hkOpenExW, &oOpenExW);
    ok &= Hook("RegOpenKeyA", &hkOpenA, &oOpenA);
    ok &= Hook("RegCreateKeyExA", &hkCreateExA, &oCreateExA);
    ok &= Hook("RegCreateKeyExW", &hkCreateExW, &oCreateExW);
    ok &= Hook("RegCreateKeyA", &hkCreateA, &oCreateA);
    ok &= Hook("RegQueryValueExA", &hkQueryA, &oQueryA);
    ok &= Hook("RegQueryValueExW", &hkQueryW, &oQueryW);
    ok &= Hook("RegSetValueExA", &hkSetA, &oSetA);
    ok &= Hook("RegSetValueExW", &hkSetW, &oSetW);
    ok &= Hook("RegDeleteValueA", &hkDeleteA, &oDeleteA);
    ok &= Hook("RegDeleteValueW", &hkDeleteW, &oDeleteW);
    ok &= Hook("RegDeleteKeyA", &hkDeleteKeyA, &oDeleteKeyA);
    ok &= Hook("RegDeleteKeyW", &hkDeleteKeyW, &oDeleteKeyW);
    ok &= Hook("RegCloseKey", &hkClose, &oClose);
    return ok;
}

}  // namespace registry
