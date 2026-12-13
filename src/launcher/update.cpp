// Incremental mod and launcher updates from the GitHub releases of patatties/swat-4-online.
//
// Each release carries "mod-manifest.txt" plus the mod files as assets. Only mod files
// are ever published; game files never leave the user's own .dat.
//
// mod-manifest.txt:
//   version <x.y.z>
//   file <sha256-hex> <size> <path-in-dat> <asset-name>
//   launcher <x.y.z> <sha256-hex> <size> <asset-name>
//   feedback <discord-webhook-url>          (optional, replaces the built-in one)
//
// The launcher asset is our own code only (no game icon); the icon is added locally.
#include "update.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <cstdio>
#include <sstream>
#include <vector>

#include "../common/dat.h"
#include "../common/util.h"
#include "brand.h"
#include "pack.h"

namespace update {
namespace {

const wchar_t kHost[] = L"github.com";
const wchar_t kManifestPath[] = L"/patatties/swat-4-online/releases/latest/download/mod-manifest.txt";
const wchar_t kAssetPrefix[] = L"/patatties/swat-4-online/releases/latest/download/";
constexpr DWORD kTimeoutMs = 3000;

bool HttpGet(const std::wstring& path, std::string* body, size_t maxBytes) {
    // For tests: a local folder with the assets of a release that is not published yet.
    wchar_t dir[MAX_PATH];
    const DWORD dirLen = GetEnvironmentVariableW(L"SWAT4ONLINE_UPDATEDIR", dir, MAX_PATH);
    if (dirLen > 0 && dirLen < MAX_PATH) {
        *body = util::ReadTextFile(std::wstring(dir) + L"\\" + path.substr(path.find_last_of(L'/') + 1));
        return !body->empty() && body->size() <= maxBytes;
    }
    HINTERNET session = WinHttpOpen(L"swat4-online-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"swat4-online-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return false;
    }
    WinHttpSetTimeouts(session, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs * 10);
    bool ok = false;
    HINTERNET conn = WinHttpConnect(session, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &len, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail)) { ok = false; break; }
                if (avail == 0) break;
                size_t old = body->size();
                if (old + avail > maxBytes) { ok = false; break; }
                body->resize(old + avail);
                DWORD got = 0;
                if (!WinHttpReadData(req, body->data() + old, avail, &got)) { ok = false; break; }
                body->resize(old + got);
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok;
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

}  // namespace

bool OlderThan(const std::string& a, const std::string& b) {
    int x[3] = {}, y[3] = {};
    std::sscanf(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
    std::sscanf(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i]) return x[i] < y[i];
    return false;
}

bool FetchManifest(Manifest* m) {
    std::string text;
    if (!HttpGet(kManifestPath, &text, 64 * 1024)) {
        util::Log(L"update", "geen update-informatie (offline of geen release)");
        return false;
    }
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
            if (f.sha256.size() == 64 && f.path.rfind("__mod__\\", 0) == 0 && f.path.find("..") == std::string::npos &&
                SafeAssetName(f.asset))
                m->files.push_back(f);
        } else if (kind == "feedback") {
            ls >> m->feedbackUrl;
        } else if (kind == "launcher") {
            LauncherAsset l;
            ls >> l.version >> l.sha256 >> l.size >> l.asset;
            if (!l.version.empty() && l.sha256.size() == 64 && l.size > 0 && SafeAssetName(l.asset)) m->launcher = l;
        }
    }
    m->ok = !m->version.empty();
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

    const std::wstring exe = util::ModulePath(nullptr);
    const std::wstring fresh = exe + L".new", old = exe + L".old";
    std::string body;
    if (!HttpGet(kAssetPrefix + util::Widen(m.launcher.asset), &body, 64 * 1024 * 1024) ||
        body.size() != m.launcher.size || Sha256Hex(body.data(), body.size()) != m.launcher.sha256) {
        util::Log(L"update", "launcher-download mislukt of hash klopt niet, launcher niet bijgewerkt");
        return SelfResult::Failed;
    }
    if (!util::WriteTextFile(fresh, body)) {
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
        return SelfResult::Failed;
    }
    if (!MoveFileExW(fresh.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        util::Log(L"update", "kan de nieuwe launcher niet plaatsen, oude teruggezet");
        MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);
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
    dat::Index index;
    if (!index.Load(datPath, nullptr)) return "databestand niet leesbaar";

    const std::wstring staging = myGames + L"\\update-staging";
    util::CreateDirs(staging);
    std::vector<std::pair<std::string, std::wstring>> toAppend;
    for (const ManifestFile& f : m.files) {
        const dat::Entry* e = index.Find(f.path);
        if (e && e->size == f.size && DatEntryHash(datPath, *e) == f.sha256) continue;
        std::string body;
        if (!HttpGet(kAssetPrefix + util::Widen(f.asset), &body, 64 * 1024 * 1024) || body.size() != f.size ||
            Sha256Hex(body.data(), body.size()) != f.sha256) {
            util::Log(L"update", "download mislukt of hash klopt niet: " + f.asset + ", update overgeslagen");
            return "mod-update mislukt (zie logs)";  // all or nothing
        }
        std::wstring local = staging + L"\\" + util::Widen(f.asset);
        util::WriteTextFile(local, body);
        toAppend.emplace_back(f.path, local);
    }
    if (toAppend.empty()) {
        util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
        util::Log(L"update", "mod is up-to-date (" + m.version + ")");
        return "mod is up-to-date";
    }
    int rc = AppendToDat(datPath, toAppend);
    for (const auto& f : toAppend) DeleteFileW(f.second.c_str());
    if (rc != 0) {
        util::Log(L"update", "bijwerken mislukt, code " + std::to_string(rc));
        return "mod-update mislukt (zie logs)";
    }
    util::WriteTextFile(myGames + L"\\mod-version.txt", m.version);
    util::Log(L"update", "bijgewerkt naar " + m.version);
    return "mod bijgewerkt naar " + m.version;
}

SelfResult StageSingle(const Manifest& m, const std::wstring& stageDir, const std::wstring& iconSource,
                       const std::string& currentVersion) {
    if (NoSelfUpdate(currentVersion)) return SelfResult::NotNeeded;
    const std::wstring exe = util::ModulePath(nullptr);
    dat::Index index;
    if (!index.Load(exe, nullptr)) return SelfResult::Failed;

    util::CreateDirs(stageDir);
    const auto download = [&](const std::string& asset, const std::string& sha, uint64_t size, const std::wstring& to) {
        std::string body;
        if (HttpGet(kAssetPrefix + util::Widen(asset), &body, 64 * 1024 * 1024) && body.size() == size &&
            Sha256Hex(body.data(), body.size()) == sha && util::WriteTextFile(to, body))
            return true;
        util::Log(L"update", "download mislukt of hash klopt niet: " + asset + ", update overgeslagen");
        return false;
    };

    // Plan: "version <x>", "head" when the launcher changes, "file <path-in-dat> <name in stageDir>".
    std::string plan;
    const std::wstring helper = stageDir + L"\\launcher.exe";
    const bool newHead = !m.launcher.version.empty() && OlderThan(currentVersion, m.launcher.version);
    if (newHead) {
        if (!download(m.launcher.asset, m.launcher.sha256, m.launcher.size, helper)) return SelfResult::Failed;
        if (util::FileExists(iconSource) && BrandWithIcon(iconSource, helper) != 0)
            util::Log(L"update", "icoon zetten mislukt, launcher werkt zonder spelicoon");
        plan += "head\n";
    }
    for (const ManifestFile& f : m.files) {
        const dat::Entry* e = index.Find(f.path);
        if (e && e->size == f.size && DatEntryHash(exe, *e) == f.sha256) continue;
        if (!download(f.asset, f.sha256, f.size, stageDir + L"\\" + util::Widen(f.asset))) return SelfResult::Failed;
        plan += "file " + f.path + " " + f.asset + "\n";
    }
    if (plan.empty()) {
        util::Log(L"update", "alles is up-to-date (" + m.version + ")");
        return SelfResult::NotNeeded;
    }
    if (!newHead) {
        // Only the mod changes: the launcher part of this exe does the work.
        HANDLE h = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return SelfResult::Failed;
        std::string head(static_cast<size_t>(dat::kHeadSize), '\0');
        DWORD got = 0;
        const bool ok = ReadFile(h, head.data(), static_cast<DWORD>(head.size()), &got, nullptr) && got == head.size();
        CloseHandle(h);
        if (!ok || !util::WriteTextFile(helper, head)) return SelfResult::Failed;
    }
    if (!util::WriteTextFile(stageDir + L"\\plan.txt", "version " + m.version + "\n" + plan)) return SelfResult::Failed;

    // The helper gets this command line back as is, after its own arguments.
    std::wstring cmd = L"\"" + helper + L"\" --apply-update \"" + exe + L"\" " + std::to_wstring(GetCurrentProcessId()) +
                       L" " + GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, stageDir.c_str(), &si, &pi)) {
        util::Log(L"update", "kan de update niet starten, fout " + std::to_string(GetLastError()));
        return SelfResult::Failed;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return SelfResult::Restarting;
}

int ApplySingle(const std::wstring& target, DWORD parentPid, const std::wstring& stageDir) {
    if (HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parentPid)) {
        WaitForSingleObject(parent, 30000);
        CloseHandle(parent);
    }
    // A virus scanner or OneDrive can hold the file for a moment. A running game holds it for
    // longer; then this update waits for the next start.
    wchar_t test[8] = {};
    const bool quiet = GetEnvironmentVariableW(L"SWAT4ONLINE_TESTMODE", test, 8) != 0;
    bool writable = false;
    while (!writable) {
        for (int i = 0; i < 20 && !writable; ++i) {
            HANDLE h = CreateFileW(target.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            writable = h != INVALID_HANDLE_VALUE;
            if (writable) CloseHandle(h); else Sleep(250);
        }
        if (writable || quiet) break;
        if (MessageBoxW(nullptr,
                        L"Er is een nieuwe versie van SWAT 4, maar de oude is nog in gebruik. Waarschijnlijk staat SWAT 4 nog "
                        L"open, misschien achter een foutmelding.\n\nSluit SWAT 4 en kies Opnieuw. Met Annuleren start de oude versie.",
                        L"SWAT 4", MB_RETRYCANCEL | MB_ICONWARNING | MB_SETFOREGROUND) != IDRETRY)
            break;
    }
    if (!writable) {
        util::Log(L"update", "de exe is in gebruik of alleen-lezen, update overgeslagen");
        return 4;
    }
    std::istringstream in(util::ReadTextFile(stageDir + L"\\plan.txt"));
    std::string kind, version;
    bool head = false;
    std::vector<std::pair<std::string, std::wstring>> files;
    while (in >> kind) {
        if (kind == "version") in >> version;
        if (kind == "head") head = true;
        if (kind == "file") {
            std::string path, name;
            in >> path >> name;
            files.emplace_back(path, stageDir + L"\\" + util::Widen(name));
        }
    }
    int rc = files.empty() ? 0 : AppendToDat(target, files);
    if (rc == 0 && head) rc = ReplaceHead(target, util::ModulePath(nullptr));
    util::Log(L"update", rc == 0 ? "bijgewerkt naar " + version : "bijwerken mislukt, code " + std::to_string(rc));
    return rc;
}

}  // namespace update
