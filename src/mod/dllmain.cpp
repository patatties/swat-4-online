// swat4online.dll: loaded by the launcher into the suspended game, so the hooks are in place
// before any game code runs.
#include <windows.h>

#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "registry.h"
#include "testmode.h"
#include "version.h"
#include "vfs.h"

namespace {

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
    if (GetEnvironmentVariableW(L"SWAT4ONLINE_TESTMODE", test, 8) && test[0] == L'1' && !EnableTestMode(home)) return false;
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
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
