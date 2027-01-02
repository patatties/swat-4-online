#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace update {

struct ManifestFile {
    std::string sha256;
    uint64_t size = 0;
    std::string path;
    std::string asset;
};

struct LauncherAsset {
    std::string version;
    std::string sha256;
    uint64_t size = 0;
    std::string asset;
};


struct Manifest {
    bool ok = false;
    std::string version;
    std::vector<ManifestFile> files;
    LauncherAsset launcher;
    std::string feedbackUrl;
};

// Reads mod-manifest.txt of the latest release: the signed update list first, GitHub second (updatelist.h).
// Silent or slow servers get about 10 seconds in all; false means offline or no release.
bool FetchManifest(Manifest* m);

enum class SelfResult { NotNeeded, Restarting, Failed };

// Replaces this exe with the release's launcher when that is newer, gives it the icon of
// iconSource and starts it with the same command line. Restarting means: exit now.
SelfResult SelfUpdate(const Manifest& m, const std::wstring& iconSource, const std::string& currentVersion);

// Removes "<exe>.old" left by a self-update.
void CleanupOldLauncher();


// Appends changed mod files to the .dat (all or nothing). Returns a short status line.
std::string ApplyMod(const Manifest& m, const std::wstring& datPath, const std::wstring& myGames);

// One exe without .bin: a running exe cannot change itself. Downloads what is new to stageDir,
// starts a small copy of the launcher from there that changes this exe (ApplySingle) and then
// starts it again. Restarting means: exit now.
SelfResult StageSingle(const Manifest& m, const std::wstring& stageDir, const std::wstring& iconSource,
                       const std::string& currentVersion);

// The second half, run by the copy in stageDir. Waits for the old process to end.
int ApplySingle(const std::wstring& target, DWORD parentPid, const std::wstring& stageDir);

// True when the release is older than this launcher (a newer build than the last release).
bool OlderThan(const std::string& release, const std::string& current);

// --- read-only fallback --------------------------------------------------------------
// When the folder of the exe cannot be written (read-only media, no rights), the update is
// kept in My Games\SWAT 4\cache\fallback instead and used from there on the next start.

struct FallbackFile {
    std::string path;    // path inside the .dat
    std::string name;    // file in the fallback folder
    std::string sha256;
    uint64_t size = 0;
};

struct FallbackPlan {
    bool ok = false;
    std::string version;
    std::string launcherVersion;
    bool head = false;
    std::vector<FallbackFile> files;
};

std::wstring FallbackDir(const std::wstring& myGames);

bool PairedFallback(const std::wstring& home, const std::string& body);

// Reads cache\fallback\plan.txt, if there is one.
bool ReadFallbackPlan(const std::wstring& myGames, FallbackPlan* plan);

// Starts the newer launcher from the cache with the same arguments when the exe folder is
// read-only. True means the cached launcher was started and this process must exit.
bool CheckFallback(const std::wstring& myGames, const std::string& currentVersion,
                   const std::vector<std::wstring>& args, const std::wstring& datPath, bool single);

// Removes leftovers of an earlier (crashed) update in My Games\SWAT 4\update.
void CleanupStaging(const std::wstring& myGames);

}  // namespace update
