#include "update.h"
#include <objbase.h>
#include <bcrypt.h>
#include <sstream>
#include "../common/dat.h"
#include "../common/util.h"
#include "channel.h"

namespace update {
namespace sc = swat_channel;
using sc::Status;
namespace {

bool Absent(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
}

// Only use local absolute directories without junctions or symlinks.
bool LocalDirectory(const std::wstring& path) {
    if (path.size() < 3 || path.substr(1,2) != L":\\" || GetDriveTypeW(path.substr(0,3).c_str()) != DRIVE_FIXED)
        return false;
    wchar_t full[MAX_PATH]{};
    DWORD n = GetFullPathNameW(path.c_str(), MAX_PATH, full, nullptr);
    if (!n || n >= MAX_PATH || path != full) return false;
    for (size_t pos = 2;;) {
        pos = path.find(L'\\', pos + 1);
        DWORD attr = GetFileAttributesW(path.substr(0,pos).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
        if (pos == path.npos) return true;
    }
}

std::wstring StateDir() {
    wchar_t local[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA",local,MAX_PATH);
    if (!n || n >= MAX_PATH || !LocalDirectory(local)) return {};
    std::wstring path(local);
    for (auto part : {L"\\TwoFly", L"\\swat4-signed"}) {
        path += part;
        if (!CreateDirectoryW(path.c_str(),nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
        if (!LocalDirectory(path)) return {};
    }
    return path;
}

struct Scratch {
    std::wstring dir;
    sc::Paths files;
    Scratch() = default;
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    bool create(const std::wstring& parent) {
        GUID id{};
        wchar_t name[40]{};
        if (!LocalDirectory(parent) || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id,name,40)) return false;
        auto path = parent + L"\\.swat-" + name;
        if (path.size() + 18 >= MAX_PATH || !CreateDirectoryW(path.c_str(),nullptr)) return false;
        dir = path;
        files = {dir + L"\\SWAT 4.exe", dir + L"\\swat4online.dll"};
        return LocalDirectory(dir);
    }
    ~Scratch() {
        if (dir.empty()) return;
        for (auto& f : files) DeleteFileW(f.c_str());
        RemoveDirectoryW(dir.c_str());
    }
};

struct ReadOnly {
    HANDLE h;
    explicit ReadOnly(const std::wstring& path) : h(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)) {}
    ~ReadOnly() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    ReadOnly(const ReadOnly&) = delete;
    ReadOnly& operator=(const ReadOnly&) = delete;
};

// Never use a cache stamp or extracted game cache as installation evidence.
Status IndexedMod(const std::wstring& bin, const std::wstring& dest) {
    ReadOnly file(bin);
    if (file.h == INVALID_HANDLE_VALUE) return Status::io;
    dat::Index index;
    if (!index.Load(bin,nullptr)) return Status::integrity;
    const auto* entry = index.Find("__mod__\\swat4online.dll");
    if (!entry || !entry->size || entry->size > 16*1024*1024 || entry->offset > index.EndOfData() ||
        entry->size > index.EndOfData() - entry->offset) return Status::integrity;
    for (const auto& e : index.Entries())
        if (&e != entry && dat::NormalisePath(e.path) == entry->path) return Status::integrity;
    OVERLAPPED at{};
    at.Offset = DWORD(entry->offset);
    at.OffsetHigh = DWORD(entry->offset >> 32);
    std::string dll(size_t(entry->size), '\0');
    DWORD got = 0;
    if (!ReadFile(file.h,dll.data(),DWORD(dll.size()),&got,&at) || got != dll.size() ||
        !util::WriteTextFile(dest,dll)) return Status::io;
    return Status::ok;
}

struct Channel {
    static sc::Result resolve(const std::wstring& dir, const std::string& local) {
        return sc::resolveChannel(dir,local);
    }
    static Status check(const std::wstring& dir,const sc::Release& r,const sc::Paths& paths) {
        return sc::checkPair(dir,r,paths);
    }
    static Status fetch(const std::wstring& dir,const sc::Release& r,const sc::Paths& paths) {
        return sc::fetchPair(dir,r,paths);
    }
};

enum class Outcome { offline, current, deferred, staged, repair, blocked };

// The callback borrows the pair only while both verified files remain pinned.
// It cannot declare success: activation requires a separate, recoverable helper.
template<class Api, class Receive>
Outcome Prepare(Api& api, const std::wstring& state, const std::wstring& exe, const std::wstring& bin,
                const std::string& local, Receive receive, bool canStage = true) {
    if (state.empty()) return Outcome::blocked;
    auto result = api.resolve(state,local);
    if (result.status == Status::unreachable) return Outcome::offline;
    if (result.status != Status::ok || !result.release) return Outcome::blocked;
    const auto& target = *result.release;
    if (target.assets[0].size > dat::kHeadSize || target.assets[1].size > 16*1024*1024) return Outcome::blocked;
    const bool repair = target.version == local;
    if (repair) {
        Scratch active;
        if (!active.create(state)) return Outcome::blocked;
        auto status = IndexedMod(bin,active.files[1]);
        if (status == Status::ok) status = api.check(state,target,{exe,active.files[1]});
        if (status == Status::ok) return Outcome::current;
        if (status != Status::integrity) return Outcome::blocked;
    }
    if (!canStage) return repair ? Outcome::blocked : Outcome::deferred;
    Scratch stage;
    if (!stage.create(util::Parent(exe))) return Outcome::blocked;
    auto status = api.fetch(state,target,stage.files);
    if (!repair && status == Status::unreachable) return Outcome::offline;
    if (status != Status::ok) return Outcome::blocked;
    ReadOnly launcher(stage.files[0]), mod(stage.files[1]);
    if (launcher.h == INVALID_HANDLE_VALUE || mod.h == INVALID_HANDLE_VALUE ||
        api.check(state,target,stage.files) != Status::ok) return Outcome::blocked;
    receive(target,stage.files);
    return repair ? Outcome::repair : Outcome::staged;
}

} // namespace

LaunchGuard::~LaunchGuard() {
    for (HANDLE h : {bin_,exe_,lock_}) if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

bool LaunchGuard::acquire(const std::wstring& exe, const std::wstring& bin) {
    auto journal = exe + L".tf-swat", lock = journal + L".lock";
    lock_ = CreateFileW(lock.c_str(),GENERIC_WRITE | DELETE,0,nullptr,CREATE_NEW,FILE_FLAG_DELETE_ON_CLOSE,nullptr);
    if (lock_ == INVALID_HANDLE_VALUE) {
        // Read-only installs cannot create the lock. Deny rename/write instead,
        // then rule out collisions and recovery state before any discovery.
        DWORD error = GetLastError();
        if (error != ERROR_ACCESS_DENIED && error != ERROR_WRITE_PROTECT) return false;
        exe_ = CreateFileW(exe.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        bin_ = CreateFileW(bin.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        if (exe_ == INVALID_HANDLE_VALUE || bin_ == INVALID_HANDLE_VALUE || !Absent(lock)) return false;
    }
    if (Absent(journal)) return true;
    DWORD attr = GetFileAttributesW(journal.c_str());
    recovery_ = ownsLock() && attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
                !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
    return false;
}

Decision Check(const std::wstring& exe, const std::wstring& bin, const helper::Args& args, const LaunchGuard& guard) {
    Channel channel;
    bool delegated = false;
    auto result = Prepare(channel,StateDir(),exe,bin,SWAT4ONLINE_VERSION,
        [&](const sc::Release&,const sc::Paths&) {
            // No stage path or authorization crosses the process boundary.
            delegated = helper::Request(exe,args,false);
        }, guard.ownsLock() && helper::Available(exe,args));
    if (delegated) return Decision::delegated;
    if (result == Outcome::blocked || result == Outcome::repair) return Decision::blocked;
    if (result == Outcome::deferred || result == Outcome::staged)
        util::Log(L"update", "update uitgesteld; niet geïnstalleerd");
    return Decision::proceed;
}

std::string Sha256Hex(const void* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        bool ok = !BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0) &&
                  !BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
        if (!ok) { BCryptCloseAlgorithmProvider(alg, 0); return {}; }
    } else { BCryptCloseAlgorithmProvider(alg, 0); return {}; }
    BCryptCloseAlgorithmProvider(alg, 0);
    char hex[65];
    for (int i = 0; i < 32; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 64);
}

bool PairedMod(const std::string& body) {
#ifdef SWAT4ONLINE_PAIR_SHA256
    return Sha256Hex(body.data(),body.size()) == SWAT4ONLINE_PAIR_SHA256;
#else
    return true; // Local development: archive byte comparison and version still required.
#endif
}

std::wstring FallbackDir(const std::wstring& myGames) { return myGames + L"\\cache\\fallback"; }

// A writable plan is not a trust anchor. Only the exact post-signing DLL
// paired with this launcher at release time can replace the archive entry.
bool PairedFallback(const std::wstring& home, const std::string& body) {
#ifdef SWAT4ONLINE_PAIR_SHA256
    constexpr char digest[] = SWAT4ONLINE_PAIR_SHA256;
    if (!PairedMod(body)) return false;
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

}  // namespace update
