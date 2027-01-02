#include "engine.h"
#include "net.h"

#include <windows.h>

#include <atomic>
#include <mutex>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace engine {
namespace {

// The engine's own types, only as far as they are read here.
struct FString {
    const wchar_t* data;
    int num, max;
};
struct FURL {
    FString protocol, host;
    int port;
    FString map;
};

// Both functions are __thiscall; __fastcall with an unused second argument is the same thing.
using LoadMapFn = void*(__fastcall*)(void*, void*, const FURL*, void*, const void*, FString*);
using ExecFn = int(__fastcall*)(void*, void*, const wchar_t*, void*);
LoadMapFn oLoadMap;
ExecFn oExec;
void* g_exec = nullptr;  // the object Exec is called on
void** g_log = nullptr;  // Core's GLog

std::atomic<bool> g_inMenu{false};
std::mutex g_lock;
std::wstring g_command;

void* __fastcall hkLoadMap(void* self, void* edx, const FURL* url, void* pending, const void* travel, FString* error) {
    const std::wstring map = url && url->map.num > 0 ? url->map.data : L"";
    // The menu level and the small level that is always loaded first.
    g_inMenu = _wcsnicmp(map.c_str(), L"swat_splashscene", 16) == 0 || _wcsnicmp(map.c_str(), L"entry", 5) == 0;
    if (g_inMenu) net::LeaveLan();
    util::Log(L"mod", "level: " + util::Narrow(map));
    return oLoadMap(self, edx, url, pending, travel, error);
}

int __fastcall hkExec(void* self, void* edx, const wchar_t* command, void* out) {
    g_exec = self;
    return oExec(self, edx, command, out);
}

}  // namespace

bool Install() {
    HMODULE dll = GetModuleHandleW(L"Engine.dll"), core = GetModuleHandleW(L"Core.dll");
    g_log = core ? reinterpret_cast<void**>(GetProcAddress(core, "?GLog@@3PAVFOutputDevice@@A")) : nullptr;
    auto hook = [&](const char* name, void* detour, void** original) {
        FARPROC target = dll ? GetProcAddress(dll, name) : nullptr;
        return target && MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, original) == MH_OK;
    };
    const bool ok = g_log &&
                    hook("?LoadMap@UGameEngine@@UAEPAVULevel@@ABVFURL@@PAVUPendingLevel@@PBV?$TMap@VFString@@V1@@@AAVFString@@@Z",
                         reinterpret_cast<void*>(&hkLoadMap), reinterpret_cast<void**>(&oLoadMap)) &&
                    hook("?Exec@UGameEngine@@UAEHPBGAAVFOutputDevice@@@Z", reinterpret_cast<void*>(&hkExec),
                         reinterpret_cast<void**>(&oExec));
    if (!ok) util::Log(L"mod", "engine: functies niet gevonden, geen versienummer in het menu");
    return ok;
}

bool InMenu() { return g_inMenu; }

void Join(const std::string& address) { Command(L"open " + util::Widen(address)); }

void Command(const std::wstring& command) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_command = command;
}

void Pump() {
    std::wstring command;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (g_command.empty() || !g_exec || !*g_log) return;
        command.swap(g_command);
    }
    util::Log(L"mod", command.rfind(L"open 127.", 0) == 0 ? "engine: join" : "engine: " + util::Narrow(command));
    oExec(g_exec, nullptr, command.c_str(), *g_log);
}

}  // namespace engine
