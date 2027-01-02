// "SWAT 4.exe": starts The Stetchkov Syndicate, which contains SWAT 4, from its own exe or from
// "SWAT 4.bin" next to it.
//
//   SWAT 4.exe [arguments]              play
//   SWAT 4.exe --original [arguments]   start the original SWAT 4 instead
//   (--swat4 and --tss, as TwoFly sends them, both start the normal game)
//   SWAT 4.exe --debug [arguments]      the same, with a detailed log
//   SWAT 4.exe --feedback               the form that prepares a GitHub issue
//   SWAT 4.exe --pack <game> [<mod>]    build "<exe name>.bin" from your own game folder
//   SWAT 4.exe --add-mod <mod>          replace the mod files in the .bin
//   SWAT 4.exe --single <target.exe>   put launcher and .bin together in one exe
//   SWAT 4.exe --brand <Swat4.exe> <target.exe>
#include <windows.h>
#include <shellapi.h>
#include <psapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../common/dat.h"
#include "../common/lan.h"
#include "../common/util.h"
#include "../mod/testmode.h"
#include "brand.h"
#include "feedback.h"
#include "pack.h"
#include "update.h"

#ifndef SWAT4ONLINE_VERSION
#define SWAT4ONLINE_VERSION "0.0.0-dev"
#endif

namespace {

const wchar_t kTitle[] = L"SWAT 4";

struct Game {
    const char* exe;       // in the .bin
    const wchar_t* dir;    // working directory below the cache
    const wchar_t* file;
};
const Game kSwat4 = {"content\\system\\swat4.exe", L"Content\\System", L"Swat4.exe"};
const Game kTss = {"contentexpansion\\system\\swat4x.exe", L"ContentExpansion\\System", L"Swat4X.exe"};

bool EnvOn(const wchar_t* name) {
    wchar_t v[8] = {};
    return GetEnvironmentVariableW(name, v, 8) && v[0] == L'1';
}

void Fail(const std::wstring& msg) {
    util::Log(L"launcher", "FOUT: " + util::Narrow(msg));
    // Background tests must never put a window in front of the user.
    if (!EnvOn(L"SWAT4ONLINE_TESTMODE")) MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONERROR | MB_OK);
}

void AttachOutput() {
    // Keep redirected output (scripts); otherwise write to the console that started us.
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    std::freopen("CONOUT$", "w", stdout);
    std::freopen("CONOUT$", "w", stderr);
}

// Windows itself must be able to load programs and DLLs, so those go to the cache. Everything
// else stays inside the .bin and is served by the mod.
bool StaysVirtual(const std::string& path) {
    if (path.rfind("__mod__\\", 0) == 0) return false;
    auto ends = [&](const char* suf) {
        size_t n = std::strlen(suf);
        return path.size() >= n && path.compare(path.size() - n, n, suf) == 0;
    };
    return !(ends(".exe") || ends(".dll") || ends(".asi") || ends(".m3d") || ends(".flt") || ends(".manifest"));
}

std::wstring CacheTarget(const std::wstring& cacheDir, const std::string& path) {
    const std::string modPrefix = "__mod__\\";
    if (path.rfind(modPrefix, 0) == 0) return cacheDir + L"\\" + util::Widen(path.substr(modPrefix.size()));
    return cacheDir + L"\\" + util::Widen(path);
}

bool ExtractEntry(HANDLE datFile, const dat::Entry& e, const std::wstring& target) {
    util::CreateDirs(util::Parent(target));
    std::wstring tmp = target + L".new";
    HANDLE out = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return false;
    std::vector<char> buf(1024 * 1024);
    uint64_t left = e.size, off = e.offset;
    bool ok = true;
    while (left > 0 && ok) {
        DWORD chunk = static_cast<DWORD>(left < buf.size() ? left : buf.size());
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD got = 0, written = 0;
        ok = ReadFile(datFile, buf.data(), chunk, &got, &ov) && got == chunk &&
             WriteFile(out, buf.data(), chunk, &written, nullptr) && written == chunk;
        left -= chunk;
        off += chunk;
    }
    CloseHandle(out);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// The game may use 2 GB of memory, as programs from 2005 do. Large screens need more than that;
// this flag in the program file makes it 4 GB.
void AllowMoreMemory(const std::wstring& exe) {
    HANDLE f = CreateFileW(exe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;  // the game is running: done before
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS32 nt{};
    DWORD got = 0;
    if (ReadFile(f, &dos, sizeof(dos), &got, nullptr) && got == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        SetFilePointer(f, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
        ReadFile(f, &nt, sizeof(nt), &got, nullptr) && got == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
        !(nt.FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE)) {
        const WORD flags = nt.FileHeader.Characteristics | IMAGE_FILE_LARGE_ADDRESS_AWARE;
        const LONG at = dos.e_lfanew + offsetof(IMAGE_NT_HEADERS32, FileHeader.Characteristics);
        SetFilePointer(f, at, nullptr, FILE_BEGIN);
        WriteFile(f, &flags, sizeof(flags), &got, nullptr);
    }
    CloseHandle(f);
}

bool CopyFileAtomic(const std::wstring& src, const std::wstring& target) {
    util::CreateDirs(util::Parent(target));
    const std::wstring tmp = target + L".new";
    if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) return false;
    return MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// A party stamp describes the index, not the bytes Windows will load. Keep both
// files read-shared only from verification through LoadLibrary and module lookup.
struct ReadPin {
    HANDLE file = INVALID_HANDLE_VALUE;
    ReadPin() = default;
    ReadPin(const ReadPin&) = delete;
    ReadPin& operator=(const ReadPin&) = delete;
    ~ReadPin() { close(); }
    void close() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
    bool open(const std::wstring& path) {
        close();
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        return file != INVALID_HANDLE_VALUE;
    }
};

bool HandoffPaths(const std::wstring& home, const std::wstring& bin) {
    auto env = [](const wchar_t* name) {
        wchar_t value[MAX_PATH]{};
        DWORD n = GetEnvironmentVariableW(name, value, MAX_PATH);
        return n && n < MAX_PATH ? std::wstring(value, n) : std::wstring();
    };
    const auto target = env(L"SWAT4ONLINE_TARGET"), single = env(L"SWAT4ONLINE_SINGLE");
    const auto child = update::FallbackDir(home) + L"\\launcher.exe";
    if (env(L"SWAT4ONLINE_FALLBACK") != L"1" || env(L"SWAT4ONLINE_DAT") != bin ||
        _wcsicmp(util::ModulePath(nullptr).c_str(), child.c_str()) ||
        target.size() <= 4 || _wcsicmp(target.c_str() + target.size() - 4, L".exe") ||
        !_wcsicmp(target.c_str(), child.c_str()) || !util::FileExists(target)) return false;
    return (single == L"1" && bin == target) ||
           (single == L"0" && bin == target.substr(0, target.size() - 4) + L".bin");
}

bool PinPartyMod(HANDLE archive, const dat::Entry* entry, const std::wstring& dll, ReadPin& pin,
                 bool handoff) {
    if (!entry || !entry->size || entry->size > 16 * 1024 * 1024) return false;
    const DWORD size = static_cast<DWORD>(entry->size);
    std::string expected(size, '\0');
    OVERLAPPED at{};
    at.Offset = static_cast<DWORD>(entry->offset);
    at.OffsetHigh = static_cast<DWORD>(entry->offset >> 32);
    DWORD got = 0;
    if (!ReadFile(archive, expected.data(), size, &got, &at) || got != size ||
        expected.find("swat4-online " SWAT4ONLINE_VERSION " geladen") == std::string::npos) return false;

    if (handoff && !update::PairedFallback(util::Parent(util::Parent(dll)), expected)) return false;

    auto matches = [&] {
        LARGE_INTEGER length{};
        if (!pin.open(dll) || !GetFileSizeEx(pin.file, &length) || length.QuadPart != size) return false;
        std::string actual(size, '\0');
        return ReadFile(pin.file, actual.data(), size, &got, nullptr) && got == size && actual == expected;
    };
    if (matches()) return true;
    pin.close();
    return ExtractEntry(archive, *entry, dll) && matches();
}

// Writes executables, DLLs and small files to MyGames\cache, only when they changed.
// A newer update that could not be written to the exe folder sits in cache\fallback and
// takes precedence over the old files inside the exe.
bool SyncCache(const std::wstring& datPath, const dat::Index& index, const std::wstring& cacheDir, bool party, bool handoff) {
    util::CreateDirs(cacheDir);
    const std::wstring stampPath = cacheDir + L"\\.swat4online-cache";
    std::string oldStamp = util::ReadTextFile(stampPath);
    std::string newStamp;

    update::FallbackPlan fallback;
    const bool fallbackActive = !party && update::ReadFallbackPlan(util::Parent(cacheDir), &fallback) && fallback.ok &&
                                (EnvOn(L"SWAT4ONLINE_FALLBACK") ||
                                 update::OlderThan(SWAT4ONLINE_VERSION, fallback.version));
    if (fallbackActive)
        util::Log(L"launcher", "mod uit cache-fallback " + fallback.version + " (" + std::to_string(fallback.files.size()) +
                                   " bestanden)");

    HANDLE datFile = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (datFile == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (const dat::Entry& e : index.Entries()) {
        if (StaysVirtual(e.path)) continue;
        // Never stamp the older archive DLL as the active handoff DLL.
        if (handoff && e.path == "__mod__\\swat4online.dll") continue;
        const update::FallbackFile* over = nullptr;
        if (fallbackActive)
            for (const update::FallbackFile& f : fallback.files)
                if (f.path == e.path) { over = &f; break; }
        std::string key;
        if (over) {
            key = e.path + "|fb|" + over->sha256 + "|" + over->name + "\n";
        } else {
            char line[64];
            std::snprintf(line, sizeof(line), "|%llu|%llu\n", static_cast<unsigned long long>(e.offset),
                          static_cast<unsigned long long>(e.size));
            key = e.path + line;
        }
        newStamp += key;
        std::wstring target = CacheTarget(cacheDir, e.path);
        if (oldStamp.find(key) != std::string::npos && util::FileExists(target)) continue;
        if (over) {
            const std::wstring src = update::FallbackDir(util::Parent(cacheDir)) + L"\\" + util::Widen(over->name);
            if (!CopyFileAtomic(src, target)) {
                util::Log(L"launcher", "kan fallback niet plaatsen: " + e.path);
                ok = false;
            }
            continue;
        }
        if (!ExtractEntry(datFile, e, target)) {
            util::Log(L"launcher", "kan niet uitpakken: " + e.path);
            ok = false;
        }
    }
    CloseHandle(datFile);
    if (ok) util::WriteTextFile(stampPath, newStamp);
    return ok;
}

std::wstring QuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    for (wchar_t c : a) {
        if (c == L'"') out += L'\\';
        out += c;
    }
    return out + L"\"";
}

std::wstring SiblingBin() {
    const std::wstring exePath = util::ModulePath(nullptr);
    return exePath.substr(0, exePath.find_last_of(L'.')) + L".bin";
}

// The data file: this exe itself when the game sits behind the launcher, otherwise the
// sibling .bin. A launcher started from the read-only cache fallback is pointed at the
// original exe or .bin with SWAT4ONLINE_DAT.
std::wstring DatPath() {
    wchar_t v[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"SWAT4ONLINE_DAT", v, MAX_PATH);
    if (n > 0 && n < MAX_PATH && v[0]) return v;
    const std::wstring self = util::ModulePath(nullptr);
    dat::Index index;
    if (index.Load(self, nullptr)) return self;  // one exe without .bin
    return SiblingBin();
}

// One exe without .bin: the game sits behind the launcher in this exe. A launcher running
// from the read-only cache fallback gets this from the launcher that started it.
bool IsSingle() {
    static const bool single = [] {
        wchar_t v[8] = {};
        if (GetEnvironmentVariableW(L"SWAT4ONLINE_SINGLE", v, 8)) return v[0] == L'1';
        const std::wstring dat = DatPath();
        if (_wcsicmp(dat.c_str(), util::ModulePath(nullptr).c_str()) != 0) {
            // Started from the cache fallback: the original data file is the single exe
            // itself, or the .bin next to the launcher.
            return dat.size() >= 4 && _wcsicmp(dat.c_str() + dat.size() - 4, L".exe") == 0;
        }
        dat::Index index;
        return index.Load(dat, nullptr);
    }();
    return single;
}

std::wstring BinPath() { return DatPath(); }

// Takes one file out of the .bin.
bool ExtractOne(const std::wstring& bin, const char* path, const std::wstring& target) {
    dat::Index index;
    if (!index.Load(bin, nullptr)) return false;
    const dat::Entry* e = index.Find(path);
    HANDLE h = e ? CreateFileW(bin.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)
                 : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = ExtractEntry(h, *e, target);
    CloseHandle(h);
    return ok;
}

// Checks for a release: first the launcher itself, then the mod files in the .bin.
// Returns false when a new launcher has been started and this one must exit.
bool RunUpdates() {
    if (EnvOn(L"SWAT4ONLINE_NOUPDATE")) return true;
    const std::wstring myGames = util::MyGamesDir();
    update::CleanupStaging(myGames);
    update::Manifest m;
    if (!update::FetchManifest(&m)) return true;
    if (update::OlderThan(m.version, SWAT4ONLINE_VERSION)) return true;
    if (IsSingle()) {
        const std::wstring stage = myGames + L"\\update", icon = stage + L"\\icon.exe";
        // StageSingle makes the staging folder and fetches the icon only when there is
        // something to download, so an up-to-date start leaves nothing behind.
        return update::StageSingle(m, stage, icon, SWAT4ONLINE_VERSION) != update::SelfResult::Restarting;
    }
    const std::wstring icon = myGames + L"\\cache\\Content\\System\\Swat4.exe";
    if (update::SelfUpdate(m, icon, SWAT4ONLINE_VERSION) == update::SelfResult::Restarting) return false;
    if (util::FileExists(BinPath())) update::ApplyMod(m, BinPath(), myGames);
    return true;
}

// Loads the mod into the suspended game. The game only continues when that worked, so it can
// never write to the registry or outside My Games.
bool LoadMod(HANDLE process, const std::wstring& dll, bool party) {
    const SIZE_T size = (dll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) return false;
    DWORD result = 0;
    if (WriteProcessMemory(process, remote, dll.c_str(), size, nullptr)) {
        auto load = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
        HANDLE t = CreateRemoteThread(process, nullptr, 0, load, remote, 0, nullptr);
        if (t) {
            if (WaitForSingleObject(t, 30000) == WAIT_OBJECT_0) GetExitCodeThread(t, &result);
            CloseHandle(t);
        }
    }
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    if (!result || !party) return result != 0;
    wchar_t path[MAX_PATH]{};
    DWORD n = K32GetModuleFileNameExW(process, reinterpret_cast<HMODULE>(result), path, MAX_PATH);
    return n && n < MAX_PATH && !_wcsicmp(path, dll.c_str());
}

int Launch(const Game& game, const std::vector<std::wstring>& passArgs, bool party, bool handoff) {
    const std::wstring bin = BinPath();
    const std::wstring myGames = util::MyGamesDir();
    const std::wstring cache = myGames + L"\\cache";

    ReadPin archive, mod, fallback;
    if (handoff && !HandoffPaths(myGames, bin)) return 1;
    if (party && !archive.open(bin)) {
        Fail(L"Kan het databestand voor LAN niet vastzetten.");
        return 1;
    }
    dat::Index index;
    std::string err;
    if (!index.Load(bin, &err)) {
        Fail(L"Het databestand ontbreekt of is niet leesbaar:\n" + bin +
             L"\n\nZet het .bin-bestand met dezelfde naam naast de .exe.");
        return 1;
    }
    if (!index.Find(game.exe)) {
        Fail(L"Dit spel zit niet in het databestand: " + std::wstring(game.file));
        return 1;
    }
    const std::wstring workDir = cache + L"\\" + game.dir;
    const std::wstring gameExe = workDir + L"\\" + game.file;
    // Fails when a running game keeps its files locked; that is fine if everything is there.
    const std::wstring dll = cache + L"\\swat4online.dll";
    const auto* entry = index.Find("__mod__\\swat4online.dll");
    dat::Entry replacement;
    if (handoff) {
        LARGE_INTEGER size{};
        if (!entry || !fallback.open(update::FallbackDir(myGames) + L"\\swat4online.dll") ||
            !GetFileSizeEx(fallback.file, &size) || size.QuadPart <= 0) return 1;
        replacement.size = static_cast<uint64_t>(size.QuadPart);
        if (!PinPartyMod(fallback.file, &replacement, dll, mod, true)) return 1;
    }
    if ((!SyncCache(bin, index, cache, party, handoff) && (party || !util::FileExists(gameExe))) ||
        (party && !handoff && !PinPartyMod(archive.file, entry, dll, mod, false))) {
        Fail(L"Kan de spelbestanden niet klaarzetten in:\n" + cache);
        return 1;
    }
    AllowMoreMemory(gameExe);
    util::WriteTextFile(cache + L"\\swat4online.cfg",
                        "bin=" + util::Narrow(bin) + "\nhome=" + util::Narrow(myGames) + "\n");
    SetEnvironmentVariableW(L"SteamAppId", L"480");
    SetEnvironmentVariableW(L"SteamGameId", L"480");

    std::wstring cmd = QuoteArg(gameExe);
    for (const std::wstring& a : passArgs) cmd += L" " + QuoteArg(a);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    std::wstring desktop = kTestDesktop;
    if (EnvOn(L"SWAT4ONLINE_TESTMODE")) {
        // Background tests run on an invisible desktop. It lives as long as the game uses it.
        if (!CreateDesktopW(desktop.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr)) {
            Fail(L"Het testbureaublad kan niet gemaakt worden.");
            return 1;
        }
        si.lpDesktop = desktop.data();
    }
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(gameExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        workDir.c_str(), &si, &pi)) {
        Fail(L"Het spel kan niet gestart worden (fout " + std::to_wstring(GetLastError()) + L").");
        return 1;
    }
    const bool loaded = LoadMod(pi.hProcess, dll, party);
    if (loaded) {
        ResumeThread(pi.hThread);
        util::Log(L"launcher", "spel gestart, pid " + std::to_string(pi.dwProcessId));
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (!loaded) {
        Fail(L"De mod kan niet geladen worden. Het spel is niet gestart.");
        return 1;
    }
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args(argv + 1, argv + argc);
    LocalFree(argv);
    if (!args.empty() && args[0] == L"--debug") {
        SetEnvironmentVariableW(L"SWAT4ONLINE_DEBUG", L"1");
        args.erase(args.begin());
    }
    const std::wstring first = args.empty() ? L"" : args[0];

    if (first == L"--pack") {
        AttachOutput();
        return args.size() < 2 ? 2 : PackDat(args[1], args.size() > 2 ? args[2] : L"", SiblingBin());
    }
    if (first == L"--single") {
        AttachOutput();
        if (args.size() < 2 || IsSingle()) return 2;
        const std::wstring stub = args[1] + L".launcher", icon = args[1] + L".icon";
        int rc = CopyFileW(util::ModulePath(nullptr).c_str(), stub.c_str(), FALSE) ? 0 : 6;
        if (rc == 0) rc = ExtractOne(BinPath(), kSwat4.exe, icon) ? BrandWithIcon(icon, stub) : 7;
        if (rc == 0) rc = BuildSingle(stub, BinPath(), args[1]);
        DeleteFileW(stub.c_str());
        DeleteFileW(icon.c_str());
        std::printf(rc ? "Mislukt, code %d\n" : "Klaar\n", rc);
        return rc;
    }
    if (first == L"--apply-update") {
        if (args.size() < 3) return 2;
        const std::wstring target = args[1];
        const int rc = update::ApplySingle(target, std::wcstoul(args[2].c_str(), nullptr, 10),
                                           util::ModuleDir(nullptr));
        // Step aside: a running exe cannot delete itself, the restarted launcher removes this
        // copy from the staging folder.
        const std::wstring self = util::ModulePath(nullptr);
        const std::wstring retired = util::Parent(self) + L"\\launcher.old";
        DeleteFileW(retired.c_str());
        MoveFileExW(self.c_str(), retired.c_str(), MOVEFILE_REPLACE_EXISTING);
        // Do not keep the staging folder busy as our working directory: the restarted
        // launcher removes it.
        SetCurrentDirectoryW(util::Parent(target).c_str());
        // Start the exe again with the arguments it had (args[3] is its own name).
        SetEnvironmentVariableW(L"SWAT4ONLINE_SELFUPDATED", L"1");
        std::wstring cmd = QuoteArg(target);
        for (size_t i = 4; i < args.size(); ++i) cmd += L" " + QuoteArg(args[i]);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(target.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            util::Parent(target).c_str(), &si, &pi)) {
            Fail(L"Het spel kan na de update niet gestart worden:\n" + target);
            return 1;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return rc;
    }
    if (first == L"--add-mod") {
        if (args.size() < 2) return 2;
        std::vector<std::pair<std::string, std::wstring>> files;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((args[1] + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return 2;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                files.emplace_back("__mod__\\" + util::Narrow(fd.cFileName), args[1] + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return AppendToDat(BinPath(), files);
    }
    if (first == L"--brand") {
        if (args.size() < 3) return 2;
        if (!CopyFileW(util::ModulePath(nullptr).c_str(), args[2].c_str(), FALSE)) return 6;
        return BrandWithIcon(args[1], args[2]);
    }
    if (first == L"--feedback") return feedback::ShowForm(util::Widen(SWAT4ONLINE_VERSION));
    if (first == L"--version") {
        AttachOutput();
        std::printf("%s\n", SWAT4ONLINE_VERSION);
        return 0;
    }

    const auto flag = std::find(args.begin(), args.end(), L"--no-update");
    const bool pinned = flag != args.end();
    if (pinned) args.erase(flag);
    const bool party = args.size() >= 2 && (args[0] == L"--original" || args[0] == L"--tss") &&
                       (args[1] == L"--host-lan" || args[1] == L"--join-lan");
    if (pinned && (!party || std::find(args.begin(), args.end(), L"--no-update") != args.end())) return 2;
    if (!lan::Launcher(args)) return 2;
    const bool handoff = party && (GetEnvironmentVariableW(L"SWAT4ONLINE_FALLBACK", nullptr, 0) ||
                                   GetEnvironmentVariableW(L"SWAT4ONLINE_DAT", nullptr, 0));
    if (pinned && handoff) return 1;
    if (args.size() == 3 && args[1] == L"--join-lan") {
        util::Log(L"launcher", "LAN JOIN");
    } else {
        std::string argLog;
        for (const std::wstring& a : args) argLog += (argLog.empty() ? "" : " ") + util::Narrow(a);
        util::Log(L"launcher", std::string("start, versie ") + SWAT4ONLINE_VERSION +
                                   (argLog.empty() ? "" : ", args: " + argLog));
    }
    update::CleanupOldLauncher();
    const std::wstring myGames = util::MyGamesDir();
    // The exe folder was read-only: a newer launcher and mod may wait in the cache.
    if (!party && update::CheckFallback(myGames, SWAT4ONLINE_VERSION, args, DatPath(), IsSingle())) return 0;
    if (!pinned && !handoff && !RunUpdates()) return 0;

    const auto edition = args.empty() ? L"" : args.front();
    const Game& game = edition == L"--original" ? kSwat4 : kTss;
    if (edition == L"--original" || edition == L"--swat4" || edition == L"--tss") args.erase(args.begin());
    feedback::AfterCrash(util::MyGamesDir() + L"\\" + game.dir, util::Widen(SWAT4ONLINE_VERSION));
    return Launch(game, args, party, handoff);
}
