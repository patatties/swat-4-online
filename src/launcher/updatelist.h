// The signed update list, shared by all our own updaters. Header-only. One file for all games: only the settings below differ, so change
// it in one place and copy it (first made for Call of Duty 2, launcher\updatelist.h).
//
// One small file on a public address of our own names the newest releases of every mod, with the size and SHA-256 of their
// files, and the files are next to it. Order: the list, else GitHub exactly as before, else the game starts with what is there.
//   "updates 1 <128 hex>\n" + JSON   signature: ECDSA P-256 (r and s) over the SHA-256 of everything after the first line
//   {"format":1,"serial":7,"base":"https://.../","repos":{"<repo>":{"latest","checked","more","releases":[{"version","tag",
//    "time","pre","notes","assets":[{"name","size","sha256"}]}]}}};   files: <base>r/<repo>/<version>/<name>
// Not an answer: a wrong signature, a lower serial than the last list, half a file. A file with another size or SHA-256 is fetched from
// GitHub instead, and has to be the same file there.
// A release that is on GitHub but not on the list yet: "checked" is when the maker last compared the two. When that is more than
// a day ago, GitHub is asked as well (once a day), and when it has another version it counts until the list is newer.
//
// Feed() gives the answer in the form of GitHub's API, so what reads it did not change. The files are asked for by their address
// at GitHub (Get). An updater that asks GitHub for releases/latest/download/<name> uses NewestFiles() and Get.
// Http() is the read loop: all questions of one start together wait about 10 s at most for servers that are silent or slow.
// Tests (<T> = kTest below): <T>UPDATES=http://127.0.0.1:<port>/.../ + <T>UPDATES_KEY (128 hex), <T>UPDATES_GITHUB=http://127.0.0.1:<port>/.../
// (stands in for github.com/patatties/<repo>/releases/download/<tag>/), <T>UNREACHABLE (Blocked). With a test feed (kFeeds)
// and without <T>UPDATES there is no list.
#pragma once
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <functional>
#include <map>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <time.h>
#include "json_ver.h"
#ifdef _MSC_VER
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winhttp.lib")
#endif

namespace updatelist {
// ---- settings: the only lines that differ per game
static const char* kRepo = "swat-4-online";
static const char* kDownloads = "https://github.com/patatties/swat-4-online/releases/download/";
static const char* kTest = "SWAT4ONLINE_TEST_";   // in front of the names of the test variables
static const wchar_t* const kFeeds[] = {L"SWAT4ONLINE_UPDATE_URL", L"SWAT4ONLINE_UPDATEDIR"};   // addresses of a test feed
static const wchar_t* kAgent = L"swat4-online-updater";
static const bool kPreToo = false;   // a pre-release is an update as well
// ---- end of the settings

typedef void (*LogFn)(const char* fmt, ...);
// GET into memory: false = no answer, not 200, or not whole. The caller's own (time-outs, progress window).
typedef std::function<bool(const std::wstring& url, size_t maxBytes, std::string& body)> GetFn;

static const char* kAddress = "https://pub-6d88bf66a8a74ce9a05b48099553c365.r2.dev/";
static const char* kPublicKey = "32a3d645d74101cfa100f4fd55c67a3ca9a30290baceace904590ab5bd858453922c042fdbd487bb6a402ba1cffed54eb8225924af4520872d1f02051fe3d412";
static const long long kDay = 24 * 3600;
static const DWORD kPurse = 10000, kOnce = 4000;   // ms: what all questions of one start may wait together, and one of them

struct File { std::string at, version, tag, name, sha; uint64_t size = 0; };
struct State {
    bool tried = false, good = false; Json repo; std::string base; std::map<std::string, File> files;   // files: by address at GitHub
    long long purse = kPurse, once = kOnce; unsigned pace = 64; std::vector<std::wstring> silent;         // Http: ms left (in all, one question), bytes per ms, servers that let us wait for nothing
};
inline State& S() { static State s; return s; }
inline SRWLOCK& Lock() { static SRWLOCK l = SRWLOCK_INIT; return l; }
// A new look (a program that stays open looks again later). patient: nobody waits for a game to start (--update-only), so a slow line is fine.
inline void Again(bool patient = false) { AcquireSRWLockExclusive(&Lock()); S() = State(); if (patient) { S().purse = 2 * kPurse; S().pace = 4; } ReleaseSRWLockExclusive(&Lock()); }
// From here on a long download that the player sees, from a server that did answer: a hiccup or a slow line may cost more.
inline void Patient() { AcquireSRWLockExclusive(&Lock()); S().purse = 6 * kPurse; S().once = 2 * kPurse; S().pace = 4; ReleaseSRWLockExclusive(&Lock()); }

inline std::string Env(const wchar_t* n) {   // ASCII only
    wchar_t b[1024]; DWORD k = GetEnvironmentVariableW(n, b, 1024); std::string r; if (k && k < 1024) for (DWORD i = 0; i < k; i++) r += b[i] < 128 ? (char)b[i] : '?'; return r;
}
inline std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }   // ASCII only
inline bool Local(const std::string& u) { return u.compare(0, 17, "http://127.0.0.1:") == 0; }
inline std::string Test(const char* n) { return Env(Wide(std::string(kTest) + n).c_str()); }
inline std::string TestAddress() { std::string t = Test("UPDATES"); return Local(t) && t.back() == '/' ? t : std::string(); }
inline bool Off() {
    if (!TestAddress().empty()) return false;
    for (const wchar_t* f : kFeeds) if (GetEnvironmentVariableW(f, nullptr, 0)) return true;
    return false;
}

// <T>UNREACHABLE=<part of a server name>[;<part>] (tests): as if those servers were gone.
inline bool Blocked(const std::wstring& host) {
    const std::wstring all = Wide(Test("UNREACHABLE"));
    for (size_t b = 0, e; b < all.size(); b = e + 1) { e = all.find(L';', b); if (e == std::wstring::npos) e = all.size(); if (e > b && host.find(all.substr(b, e - b)) != std::wstring::npos) return true; }
    return false;
}

// ---- one GET. Never throws; false = no answer, not 200 (206 with a Range), or not whole. http is for this PC only (tests).
// A server costs a start time in two ways: it says nothing, or it sends a little now and then. Both count as waiting: the time in which less than
// `pace` bytes per ms came in. One question may wait kOnce, all together kPurse; a real download that keeps coming in is not cut off.
// WinHTTP's own time limits start again with every byte and every step, so a second thread keeps the time and closes the request when it is up.
struct Answer { DWORD status = 0; uint64_t length = 0, whole = 0; bool sized = false; };   // length: of this answer, when the server says it (sized); whole: of the file, with a Range
typedef std::function<bool(const char* p, size_t n, const Answer& a)> PutFn;
struct Watch {
    HINTERNET req; HANDLE done; ULONGLONG last; long long waited, limit; unsigned pace; bool cut; SRWLOCK l;
    long long Now() const { return waited + (long long)(GetTickCount64() - last); }
    void Got(size_t n) {   // what comes in fast saves up 1 s for a hiccup, not more
        AcquireSRWLockExclusive(&l); waited = Now() - (long long)(n / pace); if (waited < -1000) waited = -1000; last = GetTickCount64(); ReleaseSRWLockExclusive(&l);
    }
    static DWORD WINAPI Go(void* p) {
        Watch& w = *(Watch*)p;
        for (;;) {
            AcquireSRWLockExclusive(&w.l); const long long left = w.limit - w.Now(); if (left <= 0) w.cut = true; ReleaseSRWLockExclusive(&w.l);
            if (left <= 0) { WinHttpCloseHandle(w.req); return 0; }   // the call that waits on it returns
            if (WaitForSingleObject(w.done, (DWORD)left) == WAIT_OBJECT_0) return 0;
        }
    }
};
inline bool Http(const std::wstring& url, const std::wstring& headers, const PutFn& put, Answer* answer = nullptr) {
    Answer own; Answer& a = answer ? *answer : own; a = Answer();
    wchar_t h[256], p[2048], x[2048]; URL_COMPONENTSW uc = {}; uc.dwStructSize = sizeof uc;
    uc.lpszHostName = h; uc.dwHostNameLength = 256; uc.lpszUrlPath = p; uc.dwUrlPathLength = 2048; uc.lpszExtraInfo = x; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) return false;
    const std::wstring host(h, uc.dwHostNameLength), path = std::wstring(p, uc.dwUrlPathLength) + std::wstring(x, uc.dwExtraInfoLength), who = host + L":" + std::to_wstring(uc.nPort);
    const bool https = uc.nScheme == INTERNET_SCHEME_HTTPS, part = headers.find(L"Range:") != std::wstring::npos;
    if ((!https && host != L"127.0.0.1" && host != L"localhost") || Blocked(host)) return false;
    AcquireSRWLockExclusive(&Lock()); long long limit = S().purse < S().once ? S().purse : S().once; const unsigned pace = S().pace;
    for (auto& s : S().silent) if (s == who) limit = 0;   // it let us wait for nothing just now: not again in this start
    ReleaseSRWLockExclusive(&Lock()); if (limit < 100) return false;
    const ULONGLONG t0 = GetTickCount64();
    HINTERNET ses = WinHttpOpen(kAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), con = nullptr, req = nullptr;
    if (!ses) ses = WinHttpOpen(kAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);   // before Windows 8.1
    if (ses) { WinHttpSetTimeouts(ses, (int)limit, (int)limit, (int)limit, (int)limit); con = WinHttpConnect(ses, host.c_str(), uc.nPort, 0); }
    if (con) req = WinHttpOpenRequest(con, L"GET", path.empty() ? L"/" : path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_REFRESH | (https ? WINHTTP_FLAG_SECURE : 0));
    bool ok = false; Watch w = {req, nullptr, t0, 0, limit, pace, false, SRWLOCK_INIT}; HANDLE t = nullptr;
    if (req && (w.done = CreateEventW(nullptr, TRUE, FALSE, nullptr)) != nullptr) t = CreateThread(nullptr, 0, Watch::Go, &w, 0, nullptr);
    if (t && WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
        DWORD n = sizeof a.status, len = 0; wchar_t r[128];
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &a.status, &n, WINHTTP_NO_HEADER_INDEX);
        n = sizeof len; a.sized = WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &len, &n, WINHTTP_NO_HEADER_INDEX) != 0; a.length = len;
        n = sizeof r; if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, r, &n, WINHTTP_NO_HEADER_INDEX)) if (const wchar_t* s = wcschr(r, L'/')) a.whole = _wcstoui64(s + 1, nullptr, 10);
        uint64_t sum = 0; char buf[16384]; ok = a.status == (part ? 206u : 200u);
        while (ok) {
            // only what is there: a read of a full buffer waits for all of it
            DWORD there = 0, got = 0; if (!WinHttpQueryDataAvailable(req, &there)) { ok = false; break; }
            if (there && !WinHttpReadData(req, buf, there < sizeof buf ? there : (DWORD)sizeof buf, &got)) { ok = false; break; }
            if (!got) break;
            w.Got(got); sum += got; if (!put(buf, got, a)) ok = false;
        }
        if (ok && a.sized && sum != a.length) ok = false;   // half a file
    }
    if (t) { SetEvent(w.done); WaitForSingleObject(t, INFINITE); CloseHandle(t); }
    if (w.done) CloseHandle(w.done);
    if (w.cut) ok = false; else if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    // an answer that takes as long as answers do costs nothing (a part of a file: many of them, each with its own connection)
    const long long waited = w.Now(), cost = ok ? waited - (part ? 1500 : 500) : waited;
    AcquireSRWLockExclusive(&Lock()); if (cost > 0) S().purse -= cost; if (!ok && !a.status && waited > 2500) S().silent.push_back(who); else if (w.cut) S().silent.push_back(who); ReleaseSRWLockExclusive(&Lock());
    return ok;
}
// Http as the GetFn of the functions below. status (may be null): of the last question. progress: bytes so far and the size (0 = not known).
typedef std::function<void(uint64_t done, uint64_t size)> ProgressFn;
inline GetFn Getter(DWORD* status = nullptr, const ProgressFn& progress = nullptr) {
    return [status, progress](const std::wstring& url, size_t maxBytes, std::string& body) {
        Answer a; body.clear();
        const bool ok = Http(url, L"Accept: application/vnd.github+json, application/octet-stream, */*\r\n", [&](const char* p, size_t n, const Answer& now) {
            if (body.size() + n > maxBytes) return false;
            body.append(p, n); if (progress) progress(body.size(), now.length); return true;
        }, &a);
        if (status) *status = a.status;
        return ok;
    };
}

inline bool Sha(const char* p, size_t n, unsigned char out[32]) {
    BCRYPT_ALG_HANDLE a = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(a, &h, nullptr, 0, nullptr, 0, 0) == 0 &&
              BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0) == 0 && BCryptFinishHash(h, out, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}
inline std::string ShaHex(const std::string& s) {
    unsigned char d[32]; std::string r; if (!Sha(s.data(), s.size(), d)) return r;
    for (unsigned char c : d) { r += "0123456789abcdef"[c >> 4]; r += "0123456789abcdef"[c & 15]; } return r;
}
inline bool Unhex(const std::string& s, size_t n, unsigned char* out) {
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    if (s.size() != n * 2) return false;
    for (size_t i = 0; i < n; i++) { int a = v(s[i * 2]), b = v(s[i * 2 + 1]); if (a < 0 || b < 0) return false; out[i] = (unsigned char)(a << 4 | b); }
    return true;
}
inline bool Plain(const std::string& s) {   // a file name: no path, nothing that an address or JSON needs an escape for
    if (s.empty() || s.size() > 100 || s[0] == '.' || s.find("..") != std::string::npos) return false;
    for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '_')) return false;
    return true;
}
inline long long Time(const std::string& s) {   // 2026-12-31T02:00:00Z
    struct tm t = {}; if (s.size() != 20 || sscanf_s(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return 0;
    t.tm_year -= 1900; t.tm_mon -= 1; return (long long)_mkgmtime64(&t);
}
// The JSON in a signed list; false + why when it is not ours or cannot be read.
inline bool Open(const std::string& raw, const std::string& key, Json& j, const char*& why) {
    const size_t head = 10, body = head + 128 + 1;
    why = "this is not a list"; if (raw.size() <= body || raw.compare(0, head, "updates 1 ") != 0 || raw[body - 1] != '\n') return false;
    struct { BCRYPT_ECCKEY_BLOB h; unsigned char xy[64]; } blob = {{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}, {}};
    unsigned char sig[64], d[32]; BCRYPT_ALG_HANDLE a = nullptr; BCRYPT_KEY_HANDLE k = nullptr;
    why = "its signature is wrong"; if (!Unhex(raw.substr(head, 128), 64, sig) || !Unhex(key, 64, blob.xy) || !Sha(raw.data() + body, raw.size() - body, d)) return false;
    LONG st = BCryptOpenAlgorithmProvider(&a, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    if (st == 0) st = BCryptImportKeyPair(a, nullptr, BCRYPT_ECCPUBLIC_BLOB, &k, (PUCHAR)&blob, sizeof blob, 0);
    if (st != 0) why = "this system cannot check its signature";
    else st = BCryptVerifySignature(k, nullptr, d, 32, sig, 64, 0);
    if (k) BCryptDestroyKey(k);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    if (st != 0) return false;
    why = "it cannot be read"; const Json *f, *s;
    return JParse(raw.substr(body), j) && (f = j.Get("format")) && f->n == 1 && (s = j.Get("serial")) && s->n >= 1 && j.Get("repos");
}

inline std::string ReadAll(const std::wstring& p, unsigned* age = nullptr) {
    std::string s; HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return s;
    if (age) {
        FILETIME w = {}, n; GetFileTime(h, nullptr, nullptr, &w); GetSystemTimeAsFileTime(&n);
        unsigned long long a = ((unsigned long long)w.dwHighDateTime << 32) | w.dwLowDateTime, b = ((unsigned long long)n.dwHighDateTime << 32) | n.dwLowDateTime;
        *age = b >= a && (b - a) / 10000000 < 1000000 ? (unsigned)((b - a) / 10000000) : 1000000;
    }
    char b[65536]; DWORD g; while (s.size() < (4u << 20) && ReadFile(h, b, sizeof b, &g, nullptr) && g) s.append(b, g);
    CloseHandle(h); return s;
}
inline void WriteAll(const std::wstring& dir, const wchar_t* name, const std::string& d) {   // whole or not at all; a failure costs only a request later
    for (size_t i = 3; i <= dir.size(); i++) if (i == dir.size() || dir[i] == L'\\') CreateDirectoryW(dir.substr(0, i).c_str(), nullptr);
    std::wstring p = dir + L"\\" + name, t = p + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp"; DWORD w = 0;
    HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return;
    bool ok = WriteFile(h, d.data(), (DWORD)d.size(), &w, nullptr) && w == d.size(); CloseHandle(h);
    if (!ok || !MoveFileExW(t.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(t.c_str());
}

// Asks for the list, once per program; one that another program of ours got less than a minute ago is good too (a start of
// the game is the launcher, the prelauncher and the launcher again).
inline bool Load(const std::wstring& dir, const GetFn& get, LogFn log) {
    State& s = S(); if (s.tried) return s.good;
    s.tried = true; if (Off() || dir.empty()) return false;
    const std::string key = TestAddress().empty() ? kPublicKey : Test("UPDATES_KEY"), first = TestAddress().empty() ? kAddress : TestAddress();
    unsigned age = 1000000; const char* why = ""; Json old, now;
    auto baseOf = [&](const Json& l) { std::string b = l.Str("base"); return (b.compare(0, 8, "https://") == 0 || (Local(b) && Local(first))) && b.back() == '/' && b.size() < 200 ? b : first; };
    bool have = Open(ReadAll(dir + L"\\updates-list.json", &age), key, old, why), fresh = have && age < 60;
    if (fresh) now = old;
    else {
        std::vector<std::string> at{have ? baseOf(old) : first}; if (at[0] != first) at.push_back(first);
        for (auto& a : at) {
            std::string raw; Json j;
            if (!get(Wide(a + "list.json"), 4u << 20, raw)) { log("updates: no list"); continue; }
            if (!Open(raw, key, j, why)) { log("updates: the list is not used: %s", why); continue; }
            if (have && j.Get("serial")->n < old.Get("serial")->n) { log("updates: the list is not used: serial %.0f is older than %.0f", j.Get("serial")->n, old.Get("serial")->n); continue; }
            now = j; fresh = true; WriteAll(dir, L"updates-list.json", raw); break;
        }
    }
    const Json* r = fresh ? now.Get("repos")->Get(kRepo) : nullptr; std::vector<int> v;
    if (!r || !r->Get("releases") || r->Get("releases")->t != 4 || !ParseVer(r->Str("latest"), v)) return false;
    s.repo = *r; s.base = baseOf(now); s.good = true;
    log("updates: list %.0f, newest %s", now.Get("serial")->n, r->Str("latest").c_str());
    return true;
}
inline std::string Quote(const std::string& s) {
    std::string r = "\""; char b[8];
    for (unsigned char c : s) { if (c == '"' || c == '\\') { r += '\\'; r += (char)c; } else if (c < 32) { sprintf_s(b, "\\u%04x", c); r += b; } else r += (char)c; }
    return r + "\"";
}
// all: every release (the prelauncher), else the one with this tag ("" = the latest). "" = not on the list.
inline std::string Make(bool all, const std::string& tag) {
    State& s = S(); std::string out; const std::string latest = s.repo.Str("latest");
    for (auto& x : s.repo.Get("releases")->a) {
        const std::string ver = x.Str("version"), t = x.Str("tag"); std::vector<int> v; if (!ParseVer(t, v) || !Plain(t) || !Plain(ver)) continue;
        if (!all && (tag.empty() ? ver != latest : t != tag)) continue;
        std::string files; const Json* as = x.Get("assets"), *pre = x.Get("pre");
        if (as) for (auto& a : as->a) {
            File f; f.version = ver; f.tag = t; f.name = a.Str("name"); f.sha = a.Str("sha256"); const Json* sz = a.Get("size"); unsigned char d[32];
            if (!Plain(f.name) || !Unhex(f.sha, 32, d) || !sz || sz->n < 0 || sz->n > (256 << 20)) continue;
            f.size = (uint64_t)sz->n; f.at = kDownloads + t + "/" + f.name; s.files[f.at] = f;
            files += (files.empty() ? "" : ",") + ("{\"name\":" + Quote(f.name) + ",\"size\":" + std::to_string(f.size) + ",\"digest\":\"sha256:" + f.sha + "\",\"browser_download_url\":" + Quote(f.at) + "}");
        }
        if (!all && files.empty()) return "";   // only its notes: the files are on GitHub
        std::string e = "{\"tag_name\":" + Quote(t) + ",\"published_at\":" + Quote(x.Str("time")) + ",\"draft\":false,\"prerelease\":" + (pre && pre->n ? "true" : "false") +
                        ",\"body\":" + Quote(x.Str("notes")) + ",\"assets\":[" + files + "]}";
        if (!all) return e;
        out += (out.empty() ? "" : ",") + e;
    }
    return all && !out.empty() ? "[" + out + "]" : "";
}
// The newest release in an answer of GitHub's API (a pre-release only when kPreToo).
inline std::string Newest(const std::string& body) {
    Json j; std::vector<int> v, best; if (!JParse(body, j)) return "";
    auto look = [&](const Json& e) { const Json* p = e.Get("prerelease"); if ((kPreToo || !(p && p->n)) && ParseVer(e.Str("tag_name"), v) && (best.empty() || VerCmp(v, best) > 0)) best = v; };
    if (j.t == 4) for (auto& e : j.a) look(e); else look(j);
    return best.empty() ? "" : VerStr(best);
}

// The releases as GitHub's API gives them (all) or one release (tag, "" = the latest). github: asks GitHub itself, as before.
inline bool Feed(const std::wstring& dir, bool all, const std::string& tag, const GetFn& get, LogFn log, const std::function<bool(std::string& body)>& github, std::string& body) {
    std::string mine; if (Load(dir, get, log)) mine = Make(all, tag);
    if (mine.empty()) return github(body);
    if (tag.empty()) {   // cache\updates-github.txt: "<time> <newest version>" of the last look at GitHub
        const std::string note = ReadAll(dir + L"\\updates-github.txt"), latest = S().repo.Str("latest"); const long long now = (long long)_time64(nullptr), checked = Time(S().repo.Str("checked"));
        long long at = _strtoi64(note.c_str(), nullptr, 10); if (at > now) at = 0;
        const size_t sp = note.find(' '); const std::string there = sp == std::string::npos ? "" : note.substr(sp + 1);
        const bool counts = at > checked && !there.empty() && there != latest;
        if (counts || now - (at > checked ? at : checked) > kDay) {
            std::string g, ver; if (github(g)) ver = Newest(g);
            if (!ver.empty()) {
                WriteAll(dir, L"updates-github.txt", std::to_string(now) + " " + ver);
                if (ver != latest) { log("updates: GitHub has %s, the list %s: GitHub counts", ver.c_str(), latest.c_str()); body = g; return true; }
            }
        }
    }
    body = mine; return true;
}
// Where a file of GitHub is asked: in a test with a list always on this PC, never at the real GitHub.
inline std::wstring AtGitHub(const std::wstring& url) {
    const std::wstring d = Wide(kDownloads); if (TestAddress().empty() || url.compare(0, d.size(), d) != 0) return url;
    const std::string t = Test("UPDATES_GITHUB"); return Local(t) ? Wide(t) + url.substr(url.rfind(L'/') + 1) : L"http://127.0.0.1:9/";
}
inline const File* Find(const std::wstring& url) { for (auto& f : S().files) if (Wide(f.first) == url) return &f.second; return nullptr; }
// The address of a file next to the list, for a caller that reads it in parts (""= not on the list). The caller checks the SHA-256 of the whole.
inline std::wstring Place(const std::wstring& url) { const File* f = Find(url); return f ? Wide(S().base + "r/" + kRepo + "/" + f->version + "/" + f->name) : std::wstring(); }
// A file by its address at GitHub: from the address of the list when it is on it, else (or when that one is not right) from GitHub.
inline bool Get(const std::wstring& url, size_t maxBytes, const GetFn& get, LogFn log, std::string& body) {
    const File* f = Find(url); body.clear(); if (!f) return get(AtGitHub(url), maxBytes, body);
    if (f->size <= maxBytes) {
        bool ok = get(Place(url), (size_t)f->size + 1, body);
        if (ok && body.size() == f->size && ShaHex(body) == f->sha) { log("updates: %s %s from the list's address, SHA-256 is right", f->name.c_str(), f->version.c_str()); return true; }
        log("updates: %s %s is not right there (%u of %u bytes), GitHub is next", f->name.c_str(), f->version.c_str(), (unsigned)body.size(), (unsigned)f->size);
    }
    body.clear(); return get(AtGitHub(url), maxBytes, body) && body.size() == f->size && ShaHex(body) == f->sha;
}
// For an updater that asks GitHub for releases/latest/download/<name>, without the API: the address of the newest release's files, for Get.
// "" = no list, or GitHub has another version (github gives it, "" = no answer): then as before.
inline std::string NewestFiles(const std::wstring& dir, const GetFn& get, LogFn log, const std::function<std::string()>& github) {
    if (!Load(dir, get, log)) return "";
    std::string body; Json j;
    if (!Feed(dir, false, "", get, log, [&](std::string& b) { const std::string v = github(); if (!v.empty()) b = "{\"tag_name\":" + Quote(v) + "}"; return !v.empty(); }, body)) return "";
    return JParse(body, j) && j.Get("assets") ? kDownloads + j.Str("tag_name") + "/" : std::string();
}
// An address that Feed() made (the callers check where a file comes from).
inline bool Knows(const std::wstring& url) { return Find(url) != nullptr; }
} // namespace updatelist
