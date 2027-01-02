// Guarded Windows test: signed list fixture, public test key and two PE blobs
// in the disposable working directory. Never start a PE or contact an origin.
#include <windows.h>
#include <winhttp.h>
#include <cstdlib>
#include <iostream>
#include <fstream>
inline HINTERNET WINAPI noNetwork(LPCWSTR,DWORD,LPCWSTR,LPCWSTR,DWORD) { std::abort(); }
#define WinHttpOpen noNetwork
#include "../src/launcher/update.cpp"
#undef WinHttpOpen
#define REQUIRE(x) do { if (!(x)) { std::cerr << "failed line " << __LINE__ << '\n'; return 1; } } while (0)
namespace sc = swat_channel;
using sc::Status;
using update::Outcome;

struct Fixture {
    std::string key = util::ReadTextFile(L"pub");
    std::string list = util::ReadTextFile(L"pair");
    std::string exe = util::ReadTextFile(L"blob0"), dll = util::ReadTextFile(L"blob1");
    bool offline = false, corrupt = false;
    int checks = 0, downloads = 0;
    sc::Result resolve(const std::wstring& dir, const std::string& local) {
        return sc::detail::resolve([&](auto, size_t) {
            return offline ? sc::detail::Reply{Status::unreachable, {}} : sc::detail::Reply{Status::ok,list};
        }, key, dir, local);
    }
    Status check(const std::wstring& dir, const sc::Release& r, const sc::Paths& paths) {
        ++checks;
        auto status = sc::detail::accept(dir,r,key,nullptr);
        if (status != Status::ok) return status;
        return sc::detail::verify(paths,r,r.signer) ? Status::ok : Status::integrity;
    }
    Status fetch(const std::wstring& dir, const sc::Release& r, const sc::Paths& paths) {
        return sc::detail::fetch([&](const std::string& url, size_t) {
            ++downloads;
            return sc::detail::Reply{Status::ok, url.find("launcher.exe") != url.npos ? exe :
                                      (corrupt ? dll.substr(0,dll.size()-1) : dll)};
        }, key, dir, r, paths);
    }
};

int main() {
    Fixture f;
    REQUIRE(!f.key.empty() && !f.exe.empty() && !f.dll.empty());
    auto root = util::ModuleDir(nullptr);
    const auto exe = root + L"\\installed.exe", bin = root + L"\\installed.bin";
    REQUIRE(util::WriteTextFile(exe,f.exe));
    auto archive = [&](const std::string& body) {
        std::string data(dat::kHeadSize, '\0');
        data += body;
        auto index = dat::Index::Serialise({{"__mod__\\swat4online.dll", dat::kHeadSize, body.size()}},data.size());
        data.append(reinterpret_cast<const char*>(index.data()),index.size());
        return util::WriteTextFile(bin,data);
    };
    REQUIRE(archive(f.dll));
    auto dir = update::StateDir();
    REQUIRE(!dir.empty() && dir == std::wstring(_wgetenv(L"LOCALAPPDATA")) + L"\\TwoFly\\swat4-signed");
    int seen = 0;
    auto receive = [&](const sc::Release& r, const sc::Paths& paths) {
        if (r.version != "0.1.15" || paths[1] != util::Parent(paths[0])+L"\\swat4online.dll" ||
            util::ReadTextFile(paths[0]) != f.exe || util::ReadTextFile(paths[1]) != f.dll) std::abort();
        ++seen;
    };
    auto run = [&] { return update::Prepare(f,dir,exe,bin,"0.1.15",receive); };
    auto legacy = util::ReadTextFile(L"legacy");
    REQUIRE(!legacy.empty() && !sc::detail::parse(legacy,f.key,"0.1.13"));
    REQUIRE(util::WriteTextFile(dir+L"\\swat4-signed.state",legacy));
    REQUIRE(run() == Outcome::current && f.checks == 1 && !f.downloads);
    REQUIRE(util::FileExists(dir+L"\\swat4-signed.state"));
    REQUIRE(update::Prepare(f,dir,exe,bin,"0.1.13",receive) == Outcome::staged && seen == 1);
    REQUIRE(update::Prepare(f,dir,exe,bin,"0.1.13",receive,false) == Outcome::deferred && seen == 1);
    REQUIRE(archive("stale"));
    REQUIRE(update::Prepare(f,dir,exe,bin,"0.1.15",receive,false) == Outcome::blocked);
    const auto before = util::ReadTextFile(bin);
    REQUIRE(run() == Outcome::repair && seen == 2 && f.downloads == 4);
    REQUIRE(util::ReadTextFile(bin) == before);
    REQUIRE(archive(f.dll) && util::WriteTextFile(exe,"bad"));
    REQUIRE(run() == Outcome::repair && seen == 3 && util::ReadTextFile(exe) == "bad");
    f.corrupt = true;
    REQUIRE(run() == Outcome::blocked && seen == 3);
    REQUIRE(util::WriteTextFile(exe,f.exe));
    f.offline = true;
    REQUIRE(run() == Outcome::offline && seen == 3);
    f.offline = false;
    f.list.back() ^= 1;
    REQUIRE(run() == Outcome::blocked && seen == 3);
    REQUIRE(util::WriteTextFile(exe+L".tf-swat.lock", "occupied"));
    { update::LaunchGuard guard; REQUIRE(!guard.acquire(exe,bin) && !guard.needsRecovery()); }
    REQUIRE(DeleteFileW((exe+L".tf-swat.lock").c_str()));
    REQUIRE(CreateDirectoryW((exe+L".tf-swat").c_str(),nullptr));
    { update::LaunchGuard guard; REQUIRE(!guard.acquire(exe,bin) && guard.needsRecovery()); }
    REQUIRE(RemoveDirectoryW((exe+L".tf-swat").c_str()));
    { update::LaunchGuard guard; REQUIRE(guard.acquire(exe,bin)); }
    std::cout << "OK: format 2, V1 state only, shared state, active pair, stage only, stale archive/exe, short data, offline, invalid signature, lock, recovery\n";
}
