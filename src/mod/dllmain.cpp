// swat4online.dll: loaded by the launcher into the suspended game, so the hooks are in place
// before any game code runs.
#include <winsock2.h>
#include <windows.h>

#include <memory>
#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "audio.h"
#include "borderless.h"
#include "d3d.h"
#include "display.h"
#include "engine.h"
#include "host.h"
#include "net.h"
#include "registry.h"
#include "steam.h"
#include "testmode.h"
#include "version.h"
#include "vfs.h"

namespace {

DWORD WINAPI StartSteam(LPVOID p) {
    std::unique_ptr<std::wstring> dir(static_cast<std::wstring*>(p));
    const std::wstring exe = util::ModulePath(nullptr);
    steam::Start(*dir, _wcsicmp(exe.substr(exe.find_last_of(L'\\') + 1).c_str(), L"Swat4X.exe") == 0 ? "tss" : "swat4");
    return 0;
}

bool Init(HMODULE self) {
    const std::wstring baseDir = util::ModuleDir(self);
    const std::string ini = util::ReadTextFile(baseDir + L"\\swat4online.cfg");
    const std::wstring bin = util::Widen(util::IniGet(ini, "bin"));
    const std::wstring home = util::Widen(util::IniGet(ini, "home"));
    if (bin.empty() || home.empty()) return false;
    util::Log(L"mod", std::string("swat4-online ") + SWAT4ONLINE_VERSION + " geladen");
    if (MH_Initialize() != MH_OK) return false;
    if (!vfs::Install(baseDir, home, bin)) return false;
    if (!registry::Install(home)) return false;
    SetProcessDPIAware();
    wchar_t test[8] = {};
    const bool testing = GetEnvironmentVariableW(L"SWAT4ONLINE_TESTMODE", test, 8) && test[0] == L'1';
    if (testing && !EnableTestMode(home)) return false;
    const bool engineReady = engine::Install();
    display::Install();
    borderless::Install();
    audio::Install();
    if (!net::Install(testing)) return false;
    if (!d3d::Install(testing, bin) && testing) return false;
    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) return false;
    display::PrepareSettings(baseDir, home);
    std::wstring map;
    std::string join, gameType;
    if (!host::Prepare(baseDir, home, map, join, gameType)) return false;
    if (!join.empty()) {
        if (!engineReady) return false;
        engine::Join(join);  // queued until Pump has a usable engine and log
        return true;
    }
    if (!map.empty()) {
        if (!engineReady) return false;
        net::LanHost(host::Expansion(), util::Narrow(map.substr(3)), gameType);
        engine::Command(L"open " + map + L"?Name=Host?listen");
        return true;  // A direct LAN host must never advertise a public Steam lobby.
    }
    // Steam needs a finished process start, so it gets its own thread.
    CreateThread(nullptr, 0, StartSteam, new std::wstring(baseDir), 0, nullptr);
    return true;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        // FALSE makes the launcher stop the game: it never runs without the redirection.
        return Init(inst);
    }
    return TRUE;
}
