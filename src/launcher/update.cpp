// Incremental mod and launcher updates from the releases of patatties/swat-4-online: our signed update list first, GitHub second.
//
// Each release carries "mod-manifest.txt", "checksums.txt" plus the mod files as assets.
// Only mod files are ever published; game files never leave the user's own .dat.
//
// mod-manifest.txt:
//   version <x.y.z>
//   file <sha256-hex> <size> <path-in-dat> <asset-name>
//   launcher <x.y.z> <sha256-hex> <size> <asset-name>
//   feedback <discord-webhook-url>          (optional, replaces the built-in one)
//
// checksums.txt (sha256sum format, one line per asset):
//   <sha256-hex> *<asset-name>
// Both the manifest itself and every asset named in it must match checksums.txt.
//
// The launcher asset is our own code only (no game icon); the icon is added locally.
#include "update.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "../common/dat.h"
#include "../common/util.h"
#include "brand.h"
#include "pack.h"
#include "updatelist.h"

namespace update {
namespace {

// Where GitHub is asked: the newest release, without the API. For tests SWAT4ONLINE_UPDATE_URL, a server on this PC.
std::string GitHub() {
    const std::string test = updatelist::Env(L"SWAT4ONLINE_UPDATE_URL");
    return updatelist::Local(test) ? test : "https://github.com/patatties/swat-4-online/releases/latest/download/";
}

void Say(const char* fmt, ...) {
    char line[600];
    va_list v;
    va_start(v, fmt);
    vsnprintf(line, sizeof line, fmt, v);
    va_end(v);
    util::Log(L"update", line);
}

// The address of the files of the newest release when the signed update list gives it, else empty: then GitHub is asked.
std::string g_files;

// One file of the newest release: from next to the list, else from GitHub (updatelist.h).
bool Fetch(const std::string& name, std::string* body, size_t maxBytes) {
    // For tests: a local folder with the assets of a release that is not published yet.
    wchar_t dir[MAX_PATH];
    const DWORD dirLen = GetEnvironmentVariableW(L"SWAT4ONLINE_UPDATEDIR", dir, MAX_PATH);
    if (dirLen > 0 && dirLen < MAX_PATH) {
        *body = util::ReadTextFile(std::wstring(dir) + L"\\" + util::Widen(name));
        return !body->empty() && body->size() <= maxBytes;
    }
    const std::string& at = g_files.empty() ? GitHub() : g_files;
    return updatelist::Get(util::Widen(at + name), maxBytes, updatelist::Getter(), Say, *body);
}

// Asks the list, once per start. A list that was not compared with GitHub for a day: GitHub's version is looked at too.
void FindRelease() {
    updatelist::Again();
    g_files = updatelist::NewestFiles(util::MyGamesDir() + L"\\cache", updatelist::Getter(), Say, [] {
        std::string text, word;
        if (!updatelist::Getter()(util::Widen(GitHub() + "mod-manifest.txt"), 64 * 1024, text)) return std::string();
        std::istringstream in(text);
        while (in >> word)
            if (word == "version" && in >> word) return word;
        return std::string();
    });
}

std::string Sha256Hex(const void* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0);
        BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    char hex[65];
    for (int i = 0; i < 32; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 64);
}

std::string DatEntryHash(const std::wstring& datPath, const dat::Entry& e) {
    if (e.size > 256ull * 1024 * 1024) return {};
    HANDLE h = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::vector<char> buf(static_cast<size_t>(e.size));
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(e.offset);
    ov.OffsetHigh = static_cast<DWORD>(e.offset >> 32);
    DWORD got = 0;
    bool ok = buf.empty() || (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, &ov) && got == buf.size());
    CloseHandle(h);
    return ok ? Sha256Hex(buf.data(), buf.size()) : std::string();
}

// Writes one file out of a .dat (the game's own Swat4.exe, used for its icon).
bool ExtractEntryTo(const std::wstring& datPath, const std::string& path, const std::wstring& target) {
    dat::Index index;
    if (!index.Load(datPath, nullptr)) return false;
    const dat::Entry* e = index.Find(path);
    if (!e || e->size > 64ull * 1024 * 1024) return false;
    HANDLE h = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string data(static_cast<size_t>(e->size), '\0');
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(e->offset);
    ov.OffsetHigh = static_cast<DWORD>(e->offset >> 32);
    DWORD got = 0;
    const bool ok = data.empty() || (ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &got, &ov) && got == data.size());
    CloseHandle(h);
    return ok && util::WriteTextFile(target, data);
}

bool SafeAssetName(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (char c : s)
        if (!(isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) return false;
    return true;
}

bool NoSelfUpdate(const std::string& currentVersion) {
    wchar_t flag[8];
    return currentVersion.find("-dev") != std::string::npos ||
           GetEnvironmentVariableW(L"SWAT4ONLINE_SELFUPDATED", flag, 8) ||
           GetEnvironmentVariableW(L"SWAT4ONLINE_NOSELFUPDATE", flag, 8);
}

std::string LowerHex(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool IsHex64(const std::string& s) {
    if (s.size() != 64) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

std::string TrimCopy(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    return s.substr(a, b - a);
}

std::string BaseName(std::string s) {
    for (char& c : s) if (c == '/') c = '\\';
    const size_t pos = s.find_last_of('\\');
    return pos == std::string::npos ? s : s.substr(pos + 1);
}

// sha256sum text -> { asset name -> lowercase hex }. Accepts "hex  name" and "hex *name".
std::unordered_map<std::string, std::string> ParseChecksums(const std::string& text) {
    std::unordered_map<std::string, std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = TrimCopy(line);
        if (t.empty() || t[0] == '#') continue;
        const size_t sp = t.find_first_of(" \t");
        if (sp == std::string::npos) continue;
        const std::string hex = LowerHex(t.substr(0, sp));
        if (!IsHex64(hex)) continue;
        std::string name = TrimCopy(t.substr(sp + 1));
        if (!name.empty() && name[0] == '*') name.erase(0, 1);
        name = BaseName(TrimCopy(name));
        if (!name.empty()) out[name] = hex;
    }
    return out;
}

// The launcher we put in the first kHeadSize bytes must be a real 32-bit program.
bool ValidLauncher(const std::string& body) {
    return body.size() <= dat::kHeadSize && IsPe32(body);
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

// The single exe that is being updated. Normally this is our own exe; a launcher running
// from the read-only cache fallback points at the original exe with SWAT4ONLINE_TARGET.
std::wstring TargetExe() {
    wchar_t v[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"SWAT4ONLINE_TARGET", v, MAX_PATH);
    if (n > 0 && n < MAX_PATH && v[0]) return v;
    return util::ModulePath(nullptr);
}

struct PlanFile {
    std::string path;
    std::string name;
    std::string sha256;
    uint64_t size = 0;
};

struct PlanData {
    std::string version;
    std::string launcherVersion;
    bool head = false;
    std::vector<PlanFile> files;
};

// Plan written by StageSingle:
//   version <x.y.z>
//   launcher <x.y.z>          (when the launcher changes)
//   head                      (when the launcher changes)
//   file <path> <name> <sha256> <size>
// Plans of older launchers have "file <path> <name>" without the hash and size.
bool ParsePlanText(const std::string& text, PlanData* p) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string kind;
        ls >> kind;
        if (kind == "version") {
            ls >> p->version;
        } else if (kind == "launcher") {
            ls >> p->launcherVersion;
        } else if (kind == "head") {
            p->head = true;
        } else if (kind == "file") {
            PlanFile f;
            ls >> f.path >> f.name;
            f.path = dat::NormalisePath(f.path);
            if (ls >> f.sha256 >> f.size) {
                if (!IsHex64(LowerHex(f.sha256))) f.sha256.clear();
            } else {
                f.sha256.clear();
                f.size = 0;
            }
            if (!f.path.empty() && SafeAssetName(f.name)) p->files.push_back(f);
        }
    }
    return !p->version.empty();
}

// Deletes the files in a staging folder and the folder itself. Our own running exe (the
// update helper) is skipped; the restarted launcher removes it on its next start.
void CleanStage(const std::wstring& stageDir) {
    if (stageDir.empty()) return;
    const std::wstring self = util::ModulePath(nullptr);
    for (int attempt = 0; attempt < 40; ++attempt) {
        bool selfPresent = false, anyOther = false;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((stageDir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::wstring path = stageDir + L"\\" + fd.cFileName;
                if (_wcsicmp(path.c_str(), self.c_str()) == 0) {
                    selfPresent = true;
                    continue;
                }
                anyOther = true;
                DeleteFileW(path.c_str());
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (RemoveDirectoryW(stageDir.c_str())) return;
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return;
        if (selfPresent && !anyOther) return;  // only the running helper itself is left
        Sleep(50);
    }
}

// Deletes every file in dir whose (lowercase) name is not in keep.
void CleanDirExcept(const std::wstring& dir, const std::vector<std::wstring>& keep) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        bool wanted = false;
        for (const std::wstring& k : keep)
            if (_wcsicmp(fd.cFileName, k.c_str()) == 0) { wanted = true; break; }
        if (!wanted) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void WriteFallbackPlan(const std::wstring& myGames, const FallbackPlan& plan) {
    std::string text = "version " + plan.version + "\n";
    if (!plan.launcherVersion.empty()) text += "launcher " + plan.launcherVersion + "\n";
    if (plan.head) text += "head\n";
    for (const FallbackFile& f : plan.files)
        text += "file " + f.path + " " + f.name + " " + f.sha256 + " " + std::to_string(f.size) + "\n";
    util::WriteTextFile(FallbackDir(myGames) + L"\\plan.txt", text);
}

void DeleteFallback(const std::wstring& myGames) {
    const std::wstring dir = FallbackDir(myGames);
    CleanDirExcept(dir, {});
    DeleteFileW((dir + L"\\plan.txt").c_str());
    RemoveDirectoryW(dir.c_str());
}

// Keeps the update from stageDir in the cache, for when the exe folder cannot be written.
// Returns true when every file could be copied and verified.
bool WriteFallbackFromStage(const std::wstring& myGames, const std::wstring& stageDir, const PlanData& pd) {
    const std::wstring dir = FallbackDir(myGames);
    if (!util::CreateDirs(dir)) return false;
    FallbackPlan out;
    out.ok = true;
    out.version = pd.version;
    std::vector<std::wstring> keep = {L"plan.txt"};
    if (pd.head) {
        const std::string body = util::ReadTextFile(stageDir + L"\\launcher.exe");
        if (ValidLauncher(body) && util::WriteTextFile(dir + L"\\launcher.exe", body)) {
            out.launcherVersion = pd.launcherVersion;
            out.head = true;
            keep.push_back(L"launcher.exe");
        } else {
            util::Log(L"update", "launcher in de cache zetten mislukt, alleen de mod uit de cache");
        }
    }
    for (const PlanFile& f : pd.files) {
        const std::string body = util::ReadTextFile(stageDir + L"\\" + util::Widen(f.name));
        const std::string sha = Sha256Hex(body.data(), body.size());
        if (body.empty() || (f.size != 0 && body.size() != f.size) || (!f.sha256.empty() && LowerHex(f.sha256) != sha)) {
            util::Log(L"update", "bestand in de cache klopt niet: " + f.name);
            return false;
        }
        if (!util::WriteTextFile(dir + L"\\" + util::Widen(f.name), body)) return false;
        out.files.push_back({f.path, f.name, f.sha256.empty() ? sha : LowerHex(f.sha256), body.size()});
        keep.push_back(util::Widen(f.name));
    }
    if (out.files.empty() && !out.head) return false;
    CleanDirExcept(dir, keep);
    WriteFallbackPlan(myGames, out);
    return true;
}

bool WriteFallbackLauncher(const Manifest& m, const std::string& body, const std::wstring& iconSource) {
    const std::wstring myGames = util::MyGamesDir();
    const std::wstring dir = FallbackDir(myGames);
    if (!util::CreateDirs(dir)) return false;
    const std::wstring target = dir + L"\\launcher.exe";
    if (!util::WriteTextFile(target, body)) return false;
    if (util::FileExists(iconSource) && BrandWithIcon(iconSource, target) != 0)
        util::Log(L"update", "icoon zetten mislukt, launcher werkt zonder spelicoon");
    FallbackPlan plan;
    ReadFallbackPlan(myGames, &plan);
    plan.ok = true;
    plan.version = m.version;
    plan.launcherVersion = m.launcher.version;
    plan.head = true;
    WriteFallbackPlan(myGames, plan);
    return true;
}

bool WriteFallbackFiles(const std::wstring& myGames, const Manifest& m,
                        const std::vector<std::pair<std::string, std::wstring>>& toAppend) {
    const std::wstring dir = FallbackDir(myGames);
    if (!util::CreateDirs(dir)) return false;
    FallbackPlan plan;
    ReadFallbackPlan(myGames, &plan);
    plan.ok = true;
    plan.version = m.version;
    for (const auto& f : toAppend) {
        const ManifestFile* mf = nullptr;
        for (const ManifestFile& x : m.files)
            if (x.path == f.first) { mf = &x; break; }
        if (!mf) continue;
        const std::string body = util::ReadTextFile(f.second);
        if (body.size() != mf->size || Sha256Hex(body.data(), body.size()) != mf->sha256) return false;
        if (!util::WriteTextFile(dir + L"\\" + util::Widen(mf->asset), body)) return false;
        auto it = std::find_if(plan.files.begin(), plan.files.end(), [&](const FallbackFile& x) { return x.path == mf->path; });
        if (it != plan.files.end()) {
            it->name = mf->asset;
            it->sha256 = mf->sha256;
            it->size = mf->size;
        } else {
            plan.files.push_back({mf->path, mf->asset, mf->sha256, mf->size});
        }
    }
    WriteFallbackPlan(myGames, plan);
    return true;
}

}  // namespace

bool OlderThan(const std::string& a, const std::string& b) {
    int x[3] = {}, y[3] = {};
    std::sscanf(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
    std::sscanf(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i]) return x[i] < y[i];
    return false;
}

std::wstring FallbackDir(const std::wstring& myGames) { return myGames + L"\\cache\\fallback"; }

// A writable plan is not a trust anchor. Only the exact post-signing DLL
// paired with this launcher at release time can replace the archive entry.
bool PairedFallback(const std::wstring& home, const std::string& body) {
#ifdef SWAT4ONLINE_PAIR_SHA256
    constexpr char digest[] = SWAT4ONLINE_PAIR_SHA256;
    if (Sha256Hex(body.data(), body.size()) != digest) return false;
    std::istringstream plan(util::ReadTextFile(FallbackDir(home) + L"\\plan.txt"));
    std::string line;
    auto next = [&] {
        if (!std::getline(plan, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    if (!next() || line != "version " SWAT4ONLINE_VERSION ||
        !next() || line != "launcher " SWAT4ONLINE_VERSION || !next()) return false;
    if (line == "head" && !next()) return false;
    return line == std::string("file __mod__\\swat4online.dll swat4online.dll ") + digest + " " +
                   std::to_string(body.size()) && !next();
#else
    return false;  // unpaired development build
#endif
}

bool ReadFallbackPlan(const std::wstring& myGames, FallbackPlan* plan) {
    *plan = FallbackPlan{};
    const std::string text = util::ReadTextFile(FallbackDir(myGames) + L"\\plan.txt");
    if (text.empty()) return false;
    PlanData pd;
    if (!ParsePlanText(text, &pd)) return false;
    plan->ok = true;
    plan->version = pd.version;
    plan->launcherVersion = pd.launcherVersion;
    plan->head = pd.head;
    for (const PlanFile& f : pd.files) plan->files.push_back({f.path, f.name, f.sha256, f.size});
    return true;
}

void CleanupStaging(const std::wstring& myGames) {
    CleanStage(myGames + L"\\update");
    CleanStage(myGames + L"\\update-staging");
}

bool CheckFallback(const std::wstring& myGames, const std::string& currentVersion,
                   const std::vector<std::wstring>& args, const std::wstring& datPath, bool single) {
    FallbackPlan plan;
    if (!ReadFallbackPlan(myGames, &plan)) return false;
    const std::wstring launcher = FallbackDir(myGames) + L"\\launcher.exe";

    // A newer launcher in the cache: start it in our place, with the same arguments and with
    // the original data file. The cached launcher is a normal launcher and cannot update this
    // exe, so it leaves the update work pointing at the original exe (SWAT4ONLINE_TARGET).
    if (!plan.launcherVersion.empty() && OlderThan(currentVersion, plan.launcherVersion) && util::FileExists(launcher)) {
        const std::string body = util::ReadTextFile(launcher);
        if (!ValidLauncher(body)) {
            util::Log(L"update", "launcher in de cache is geen geldige 32-bits PE, niet gebruikt");
            return false;
        }
        std::wstring cmd = L"\"" + launcher + L"\"";
        for (const std::wstring& a : args) cmd += L" " + QuoteArg(a);
        SetEnvironmentVariableW(L"SWAT4ONLINE_DAT", datPath.c_str());
        SetEnvironmentVariableW(L"SWAT4ONLINE_TARGET", util::ModulePath(nullptr).c_str());
        SetEnvironmentVariableW(L"SWAT4ONLINE_FALLBACK", L"1");
        SetEnvironmentVariableW(L"SWAT4ONLINE_SINGLE", single ? L"1" : L"0");
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(launcher.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, util::Parent(launcher).c_str(),
                            &si, &pi)) {
            util::Log(L"update", "launcher uit de cache starten mislukt, fout " + std::to_string(GetLastError()));
            return false;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        util::Log(L"update", "nieuwere launcher uit de cache gestart (" + plan.launcherVersion + ")");
        return true;
    }

    // The exe is newer than the fallback: the cache is no longer needed.
    if (!plan.version.empty() && OlderThan(plan.version, currentVersion)) {
        DeleteFallback(myGames);
        util::Log(L"update", "fallback in de cache opgeruimd (exe is nieuwer dan " + plan.version + ")");
    }
    return false;
}

bool FetchManifest(Manifest* m) {
    std::string text;
    FindRelease();
    if (!Fetch("mod-manifest.txt", &text, 64 * 1024)) {
        util::Log(L"update", "geen update-informatie (offline of geen release)");
        return false;
    }
    std::string sumsText;
    if (!Fetch("checksums.txt", &sumsText, 64 * 1024)) {
        util::Log(L"update", "checksums.txt niet gevonden, update overgeslagen");
        return false;
    }
    const auto sums = ParseChecksums(sumsText);
    const auto sumMatches = [&](const std::string& asset, const std::string& sha) {
        const auto it = sums.find(BaseName(asset));
        return it != sums.end() && it->second == LowerHex(sha);
    };
    if (sums.empty() || !sumMatches("mod-manifest.txt", Sha256Hex(text.data(), text.size()))) {
        util::Log(L"update", "checksums.txt klopt niet voor mod-manifest.txt, update overgeslagen");
        return false;
    }
    bool badSum = false;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string kind;
        ls >> kind;
        if (kind == "version") {
            ls >> m->version;
        } else if (kind == "file") {
            ManifestFile f;
            ls >> f.sha256 >> f.size >> f.path >> f.asset;
            f.path = dat::NormalisePath(f.path);
            // Updates may only touch mod files, never game files.
            if (IsHex64(LowerHex(f.sha256)) && f.path.rfind("__mod__\\", 0) == 0 &&
                f.path.find("..") == std::string::npos && SafeAssetName(f.asset)) {
                if (!sumMatches(f.asset, f.sha256)) {
                    util::Log(L"update", "checksums.txt klopt niet voor " + f.asset + ", update overgeslagen");
                    badSum = true;
                } else {
                    m->files.push_back(f);
                }
            }
        } else if (kind == "feedback") {
            ls >> m->feedbackUrl;
        } else if (kind == "launcher") {
            LauncherAsset l;
            ls >> l.version >> l.sha256 >> l.size >> l.asset;
            if (!l.version.empty() && IsHex64(LowerHex(l.sha256)) && l.size > 0 && SafeAssetName(l.asset)) {
                if (!sumMatches(l.asset, l.sha256)) {
                    util::Log(L"update", "checksums.txt klopt niet voor " + l.asset + ", update overgeslagen");
                    badSum = true;
                } else {
                    m->launcher = l;
                }
            }
        }
    }
    if (badSum) return false;
    m->ok = !m->version.empty();
    if (!m->ok) util::Log(L"update", "mod-manifest.txt heeft geen versienummer");
    return m->ok;
}

void CleanupOldLauncher() {
    const std::wstring exe = util::ModulePath(nullptr);
    DeleteFileW((exe + L".old").c_str());
    DeleteFileW((exe + L".new").c_str());
}

SelfResult SelfUpdate(const Manifest& m, const std::wstring& iconSource, const std::string& currentVersion) {
    if (m.launcher.version.empty() || !OlderThan(currentVersion, m.launcher.version)) return SelfResult::NotNeeded;
    // Development builds and a just-updated launcher never replace themselves (no update loops).
    if (NoSelfUpdate(currentVersion)) return SelfResult::NotNeeded;
    {
        FallbackPlan fb;
        if (ReadFallbackPlan(util::MyGamesDir(), &fb) && !fb.launcherVersion.empty() &&
            !OlderThan(fb.launcherVersion, m.launcher.version)) {
            util::Log(L"update", "launcher staat al in de cache (fallback), niet nog eens gedownload");
            return SelfResult::NotNeeded;
        }
    }

    const std::wstring exe = util::ModulePath(nullptr);
    const std::wstring fresh = exe + L".new", old = exe + L".old";
    std::string body;
    if (!Fetch(m.launcher.asset, &body, 64 * 1024 * 1024) ||
        body.size() != m.launcher.size || Sha256Hex(body.data(), body.size()) != LowerHex(m.launcher.sha256)) {
        util::Log(L"update", "launcher-download mislukt of hash klopt niet, launcher niet bijgewerkt");
        return SelfResult::Failed;
    }
    if (!ValidLauncher(body)) {
        util::Log(L"update", "launcher-asset is geen geldige 32-bits PE, launcher niet bijgewerkt");
        return SelfResult::Failed;
    }
    if (!util::WriteTextFile(fresh, body)) {
        if (WriteFallbackLauncher(m, body, iconSource)) {
            util::Log(L"update", "exe-map niet schrijfbaar; launcher " + m.launcher.version + " in de cache gezet (fallback)");
            return SelfResult::Failed;
        }
        util::Log(L"update", "kan de nieuwe launcher niet naast de oude zetten (map alleen-lezen?)");
        return SelfResult::Failed;
    }
    // The release exe has no icon of its own: the game icon comes from the user's own Swat4.exe.
    if (util::FileExists(iconSource) && BrandWithIcon(iconSource, fresh) != 0)
        util::Log(L"update", "icoon zetten mislukt, launcher werkt zonder spelicoon");
    // A running exe can be renamed but not overwritten.
    DeleteFileW(old.c_str());
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        util::Log(L"update", "kan de draaiende launcher niet hernoemen, fout " + std::to_string(GetLastError()));
        DeleteFileW(fresh.c_str());
        if (WriteFallbackLauncher(m, body, iconSource))
            util::Log(L"update", "launcher " + m.launcher.version + " in de cache gezet (fallback)");
        return SelfResult::Failed;
    }
    if (!MoveFileExW(fresh.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        util::Log(L"update", "kan de nieuwe launcher niet plaatsen, oude teruggezet");
        MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (WriteFallbackLauncher(m, body, iconSource))
            util::Log(L"update", "launcher " + m.launcher.version + " in de cache gezet (fallback)");
        return SelfResult::Failed;
    }
    util::Log(L"update", "launcher bijgewerkt van " + currentVersion + " naar " + m.launcher.version + ", herstart");
    SetEnvironmentVariableW(L"SWAT4ONLINE_SELFUPDATED", L"1");
    std::wstring cmd = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        util::Log(L"update", "herstart mislukt, fout " + std::to_string(GetLastError()));
        return SelfResult::Failed;  // the new exe is in place and runs next time
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return SelfResult::Restarting;
}

std::string ApplyMod(const Manifest& m, const std::wstring& datPath, const std::wstring& myGames) {
    {
        FallbackPlan fb;
        if (ReadFallbackPlan(myGames, &fb) && !fb.version.empty() && !OlderThan(fb.version, m.version)) {
            util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
            util::Log(L"update", "mod staat al in de cache (fallback), niets te doen");
            return "mod is up-to-date";
        }
    }
    dat::Index index;
    if (!index.Load(datPath, nullptr)) return "databestand niet leesbaar";

    const std::wstring staging = myGames + L"\\update-staging";
    CleanStage(staging);
    util::CreateDirs(staging);
    std::vector<std::pair<std::string, std::wstring>> toAppend;
    for (const ManifestFile& f : m.files) {
        const dat::Entry* e = index.Find(f.path);
        if (e && e->size == f.size && DatEntryHash(datPath, *e) == f.sha256) continue;
        std::string body;
        if (!Fetch(f.asset, &body, 64 * 1024 * 1024) || body.size() != f.size ||
            Sha256Hex(body.data(), body.size()) != f.sha256) {
            util::Log(L"update", "download mislukt of hash klopt niet: " + f.asset + ", update overgeslagen");
            CleanStage(staging);
            return "mod-update mislukt (zie logs)";  // all or nothing
        }
        std::wstring local = staging + L"\\" + util::Widen(f.asset);
        if (!util::WriteTextFile(local, body)) {
            util::Log(L"update", "kan " + f.asset + " niet klaarzetten");
            CleanStage(staging);
            return "mod-update mislukt (zie logs)";
        }
        toAppend.emplace_back(f.path, local);
    }
    if (toAppend.empty()) {
        util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
        util::Log(L"update", "mod is up-to-date (" + m.version + ")");
        CleanStage(staging);
        return "mod is up-to-date";
    }
    int rc = AppendToDat(datPath, toAppend);
    if (rc != 0) {
        // The .bin cannot be written (read-only folder): keep the new mod in the cache.
        if (WriteFallbackFiles(myGames, m, toAppend)) {
            util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
            util::Log(L"update", "databestand niet schrijfbaar; mod " + m.version + " in de cache gezet (fallback)");
            CleanStage(staging);
            return "mod in de cache gezet";
        }
    } else {
        const int cc = CompactDat(datPath);
        if (cc != 0) util::Log(L"update", "opruimen van oude blokken mislukt, code " + std::to_string(cc));
    }
    if (rc != 0) {
        util::Log(L"update", "bijwerken mislukt, code " + std::to_string(rc));
        CleanStage(staging);
        return "mod-update mislukt (zie logs)";
    }
    util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
    util::Log(L"update", "bijgewerkt naar " + m.version);
    CleanStage(staging);
    return "mod bijgewerkt naar " + m.version;
}

SelfResult StageSingle(const Manifest& m, const std::wstring& stageDir, const std::wstring& iconSource,
                       const std::string& currentVersion) {
    if (NoSelfUpdate(currentVersion)) return SelfResult::NotNeeded;
    const std::wstring myGames = util::MyGamesDir();
    {
        FallbackPlan fb;
        if (ReadFallbackPlan(myGames, &fb) && !fb.version.empty() && !OlderThan(fb.version, m.version)) {
            util::Log(L"update", "update staat al in de cache (fallback), overgeslagen");
            return SelfResult::NotNeeded;
        }
    }
    const std::wstring exe = TargetExe();
    dat::Index index;
    if (!index.Load(exe, nullptr)) return SelfResult::Failed;

    util::CreateDirs(stageDir);
    const auto download = [&](const std::string& asset, const std::string& sha, uint64_t size, const std::wstring& to,
                              bool launcher) {
        std::string body;
        if (!Fetch(asset, &body, 64 * 1024 * 1024) || body.size() != size ||
            Sha256Hex(body.data(), body.size()) != LowerHex(sha)) {
            util::Log(L"update", "download mislukt of hash klopt niet: " + asset + ", update overgeslagen");
            return false;
        }
        if (launcher && !ValidLauncher(body)) {
            util::Log(L"update", "launcher-asset is geen geldige 32-bits PE: " + asset + ", update overgeslagen");
            return false;
        }
        if (!util::WriteTextFile(to, body)) {
            util::Log(L"update", "kan " + asset + " niet klaarzetten: " + util::Narrow(to));
            return false;
        }
        return true;
    };

    // Plan: "version <x>", "launcher <x>" + "head" when the launcher changes,
    // "file <path-in-dat> <name in stageDir> <sha256> <size>".
    std::string plan = "version " + m.version + "\n";
    const std::wstring helper = stageDir + L"\\launcher.exe";
    const bool newHead = !m.launcher.version.empty() && OlderThan(currentVersion, m.launcher.version);
    if (newHead) {
        if (!download(m.launcher.asset, m.launcher.sha256, m.launcher.size, helper, true)) {
            CleanStage(stageDir);
            return SelfResult::Failed;
        }
        // The game's icon comes from the user's own Swat4.exe in the data file.
        if (!util::FileExists(iconSource)) ExtractEntryTo(exe, "content\\system\\swat4.exe", iconSource);
        if (util::FileExists(iconSource) && BrandWithIcon(iconSource, helper) != 0)
            util::Log(L"update", "icoon zetten mislukt, launcher werkt zonder spelicoon");
        plan += "launcher " + m.launcher.version + "\nhead\n";
    }
    for (const ManifestFile& f : m.files) {
        const dat::Entry* e = index.Find(f.path);
        if (e && e->size == f.size && DatEntryHash(exe, *e) == f.sha256) continue;
        if (!download(f.asset, f.sha256, f.size, stageDir + L"\\" + util::Widen(f.asset), false)) {
            CleanStage(stageDir);
            return SelfResult::Failed;
        }
        plan += "file " + f.path + " " + f.asset + " " + f.sha256 + " " + std::to_string(f.size) + "\n";
    }
    if (plan == "version " + m.version + "\n") {
        util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
        util::Log(L"update", "alles is up-to-date (" + m.version + ")");
        CleanStage(stageDir);
        return SelfResult::NotNeeded;
    }
    if (!newHead) {
        // Only the mod changes: the launcher part of this exe does the work.
        HANDLE h = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            CleanStage(stageDir);
            return SelfResult::Failed;
        }
        std::string head(static_cast<size_t>(dat::kHeadSize), '\0');
        DWORD got = 0;
        const bool ok = ReadFile(h, head.data(), static_cast<DWORD>(head.size()), &got, nullptr) && got == head.size();
        CloseHandle(h);
        if (!ok || !util::WriteTextFile(helper, head)) {
            CleanStage(stageDir);
            return SelfResult::Failed;
        }
    }
    if (!util::WriteTextFile(stageDir + L"\\plan.txt", plan)) {
        CleanStage(stageDir);
        return SelfResult::Failed;
    }

    // The helper gets this command line back as is, after its own arguments.
    std::wstring cmd = L"\"" + helper + L"\" --apply-update \"" + exe + L"\" " + std::to_wstring(GetCurrentProcessId()) +
                       L" " + GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, stageDir.c_str(), &si, &pi)) {
        util::Log(L"update", "kan de update niet starten, fout " + std::to_string(GetLastError()));
        CleanStage(stageDir);
        return SelfResult::Failed;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return SelfResult::Restarting;
}

int ApplySingle(const std::wstring& target, DWORD parentPid, const std::wstring& stageDir) {
    const std::wstring myGames = util::MyGamesDir();
    if (HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parentPid)) {
        WaitForSingleObject(parent, 30000);
        CloseHandle(parent);
    }
    const std::string planText = util::ReadTextFile(stageDir + L"\\plan.txt");
    PlanData pd;
    const bool havePlan = ParsePlanText(planText, &pd);

    // A virus scanner or OneDrive can hold the file for a moment. A running game holds it for
    // longer; then this update waits for the next start.
    wchar_t test[8] = {};
    const bool quiet = GetEnvironmentVariableW(L"SWAT4ONLINE_TESTMODE", test, 8) != 0;
    bool writable = false;
    DWORD lastError = 0;
    while (!writable) {
        for (int i = 0; i < 20 && !writable; ++i) {
            HANDLE h = CreateFileW(target.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            writable = h != INVALID_HANDLE_VALUE;
            if (writable) {
                CloseHandle(h);
            } else {
                lastError = GetLastError();
                Sleep(250);
            }
        }
        if (writable || quiet) break;
        if (MessageBoxW(nullptr,
                        L"Er is een nieuwe versie van SWAT 4, maar de oude is nog in gebruik. Waarschijnlijk staat SWAT 4 nog "
                        L"open, misschien achter een foutmelding.\n\nSluit SWAT 4 en kies Opnieuw. Met Annuleren start de oude versie.",
                        L"SWAT 4", MB_RETRYCANCEL | MB_ICONWARNING | MB_SETFOREGROUND) != IDRETRY)
            break;
    }
    if (!writable) {
        const bool inUse = lastError == ERROR_SHARING_VIOLATION || lastError == ERROR_LOCK_VIOLATION || lastError == ERROR_BUSY;
        if (inUse) {
            util::Log(L"update", "de exe is in gebruik, update overgeslagen");
            CleanStage(stageDir);
            return 4;
        }
        // Read-only folder, read-only file or no rights: keep the update in the cache and
        // use it from there on the next start.
        if (havePlan && WriteFallbackFromStage(myGames, stageDir, pd)) {
            util::WriteTextFile(myGames + L"\\mod-version.txt", pd.version);
            util::Log(L"update", "de exe is niet schrijfbaar; update " + pd.version +
                                     " in de cache gezet (fallback), wordt bij de volgende start gebruikt");
            CleanStage(stageDir);
            return 0;
        }
        util::Log(L"update", "de exe is niet schrijfbaar en de update kon niet in de cache gezet worden");
        CleanStage(stageDir);
        return 4;
    }

    std::vector<std::pair<std::string, std::wstring>> files;
    for (const PlanFile& f : pd.files) files.emplace_back(f.path, stageDir + L"\\" + util::Widen(f.name));
    int rc = files.empty() ? 0 : AppendToDat(target, files);
    const bool appended = rc == 0 && !files.empty();
    if (rc == 0 && pd.head) rc = ReplaceHead(target, util::ModulePath(nullptr));
    if (appended || (rc == 0 && pd.head)) {
        // Remove the data blocks and indexes that this and earlier updates replaced.
        const int cc = CompactDat(target);
        if (cc != 0) util::Log(L"update", "opruimen van oude blokken mislukt, code " + std::to_string(cc));
    }
    if (rc == 0) {
        util::WriteTextFile(myGames + L"\\mod-version.txt", pd.version);
        util::Log(L"update", "bijgewerkt naar " + pd.version);
    } else {
        util::Log(L"update", "bijwerken mislukt, code " + std::to_string(rc));
    }
    CleanStage(stageDir);
    return rc;
}

}  // namespace update
