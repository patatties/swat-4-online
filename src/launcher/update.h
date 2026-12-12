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

// Reads mod-manifest.txt of the latest GitHub release. Every network step times out after a
// few seconds; false means offline or no release.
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

}  // namespace update

