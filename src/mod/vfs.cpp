// Virtual file system for Swat4.exe.
//
// The game runs from MyGames\cache (its fs_basepath). For every path inside that folder:
//   * writes and creates go to the same relative path under MyGames (profiles, configs,
//     logs, downloaded mods), with a copy-up when an existing file is opened for writing;
//   * reads come from MyGames first, then from real files in the cache, then from the .dat;
//   * directory listings merge all three sources.
// A file served from the .dat is a real handle on the .dat whose offsets are shifted by
// the hooks, so synchronous and overlapped I/O keep their normal semantics.
#include "vfs.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/dat.h"
#include "../common/util.h"

namespace vfs {
namespace {

std::wstring g_base;       // e.g. C:\Users\x\Documents\My Games\SWAT 4\cache
std::wstring g_baseLower;  // lowercase, for prefix tests
std::wstring g_home;
std::wstring g_dat;
dat::Index g_index;
FILETIME g_datTime{};

struct VFile {
    uint64_t base;
    uint64_t size;
};
std::shared_mutex g_fileLock;
std::unordered_map<HANDLE, VFile> g_files;

struct FindState {
    std::vector<WIN32_FIND_DATAW> items;
    size_t next = 0;
};
std::mutex g_findLock;
std::unordered_map<HANDLE, std::unique_ptr<FindState>> g_finds;

// ---- originals ---------------------------------------------------------------------
decltype(&CreateFileA) oCreateFileA;
decltype(&CreateFileW) oCreateFileW;
decltype(&ReadFile) oReadFile;
decltype(&ReadFileEx) oReadFileEx;
decltype(&SetFilePointer) oSetFilePointer;
decltype(&SetFilePointerEx) oSetFilePointerEx;
decltype(&GetFileSize) oGetFileSize;
decltype(&GetFileSizeEx) oGetFileSizeEx;
decltype(&GetFileInformationByHandle) oGetFileInformationByHandle;
decltype(&CloseHandle) oCloseHandle;
decltype(&GetFileAttributesA) oGetFileAttributesA;
decltype(&GetFileAttributesW) oGetFileAttributesW;
decltype(&GetFileAttributesExA) oGetFileAttributesExA;
decltype(&GetFileAttributesExW) oGetFileAttributesExW;
decltype(&FindFirstFileA) oFindFirstFileA;
decltype(&FindFirstFileW) oFindFirstFileW;
decltype(&FindFirstFileExA) oFindFirstFileExA;
decltype(&FindFirstFileExW) oFindFirstFileExW;
decltype(&FindNextFileA) oFindNextFileA;
decltype(&FindNextFileW) oFindNextFileW;
decltype(&FindClose) oFindClose;
decltype(&CreateDirectoryA) oCreateDirectoryA;
decltype(&CreateDirectoryW) oCreateDirectoryW;
decltype(&DeleteFileA) oDeleteFileA;
decltype(&DeleteFileW) oDeleteFileW;
decltype(&MoveFileA) oMoveFileA;
decltype(&MoveFileW) oMoveFileW;
decltype(&MoveFileExA) oMoveFileExA;
decltype(&MoveFileExW) oMoveFileExW;
decltype(&RemoveDirectoryA) oRemoveDirectoryA;
decltype(&RemoveDirectoryW) oRemoveDirectoryW;

// ---- path helpers ------------------------------------------------------------------
std::wstring Lower(std::wstring s) {
    CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

std::wstring FullPath(const wchar_t* p) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(p, MAX_PATH * 2, buf, nullptr);
    if (n == 0 || n >= MAX_PATH * 2) return p;
    std::wstring out(buf, n);
    for (auto& c : out)
        if (c == L'/') c = L'\\';
    return out;
}

// Returns true when path lies inside the game folder; rel gets the part after it ("" for the folder itself).
bool Relative(const wchar_t* path, std::wstring* rel) {
    if (!path || !*path) return false;
    std::wstring full = FullPath(path);
    std::wstring low = Lower(full);
    if (low.size() < g_baseLower.size() || low.compare(0, g_baseLower.size(), g_baseLower) != 0) return false;
    if (low.size() > g_baseLower.size() && low[g_baseLower.size()] != L'\\') return false;
    *rel = full.size() > g_baseLower.size() ? full.substr(g_baseLower.size() + 1) : std::wstring();
    while (!rel->empty() && rel->back() == L'\\') rel->pop_back();
    return true;
}

std::string DatKey(const std::wstring& rel) { return dat::NormalisePath(util::Narrow(rel)); }

std::wstring hostRel, hostFile;
std::wstring HomePath(const std::wstring& rel) {
    if (!hostRel.empty() && !_wcsicmp(rel.c_str(), hostRel.c_str())) return hostFile;
    return rel.empty() ? g_home : g_home + L"\\" + rel;
}
std::wstring BasePath(const std::wstring& rel) { return rel.empty() ? g_base : g_base + L"\\" + rel; }

DWORD RealAttr(const std::wstring& p) { return oGetFileAttributesW(p.c_str()); }
bool RealExists(const std::wstring& p) { return RealAttr(p) != INVALID_FILE_ATTRIBUTES; }

void EnsureParent(const std::wstring& p) {
    std::wstring parent = util::Parent(p);
    if (parent.empty() || RealExists(parent)) return;
    EnsureParent(parent);
    oCreateDirectoryW(parent.c_str(), nullptr);
}

bool ExtractFromDat(const dat::Entry& e, const std::wstring& target) {
    EnsureParent(target);
    HANDLE in = oCreateFileW(g_dat.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             0, nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    HANDLE out = oCreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = out != INVALID_HANDLE_VALUE;
    std::vector<char> buf(256 * 1024);
    uint64_t left = e.size, off = e.offset;
    while (ok && left) {
        DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(left, buf.size()));
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD got = 0, wrote = 0;
        ok = oReadFile(in, buf.data(), chunk, &got, &ov) && got == chunk &&
             WriteFile(out, buf.data(), chunk, &wrote, nullptr) && wrote == chunk;
        left -= chunk;
        off += chunk;
    }
    if (out != INVALID_HANDLE_VALUE) oCloseHandle(out);
    oCloseHandle(in);
    return ok;
}

// Makes sure the home copy exists before the game modifies a file.
void CopyUp(const std::wstring& rel) {
    std::wstring home = HomePath(rel);
    if (RealExists(home)) return;
    std::wstring base = BasePath(rel);
    DWORD a = RealAttr(base);
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        EnsureParent(home);
        CopyFileW(base.c_str(), home.c_str(), TRUE);
        return;
    }
    if (const dat::Entry* e = g_index.Find(DatKey(rel))) ExtractFromDat(*e, home);
}

bool WantsWrite(DWORD access, DWORD disposition) {
    if (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) return true;
    return disposition == CREATE_NEW || disposition == CREATE_ALWAYS || disposition == TRUNCATE_EXISTING;
}

VFile* Lookup(HANDLE h, VFile* copy) {
    std::shared_lock<std::shared_mutex> lock(g_fileLock);
    auto it = g_files.find(h);
    if (it == g_files.end()) return nullptr;
    *copy = it->second;
    return copy;
}

uint64_t CurrentPos(HANDLE h) {
    LARGE_INTEGER zero{}, pos{};
    oSetFilePointerEx(h, zero, &pos, FILE_CURRENT);
    return static_cast<uint64_t>(pos.QuadPart);
}

FILETIME DatTime() { return g_datTime; }

// ---- CreateFile --------------------------------------------------------------------
HANDLE OpenVirtual(const dat::Entry& e, DWORD flags, DWORD access) {
    DWORD cleanFlags = flags & ~(FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE |
                                 FILE_FLAG_BACKUP_SEMANTICS);
    (void)access;
    HANDLE h = oCreateFileW(g_dat.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            cleanFlags, nullptr);
    if (h == INVALID_HANDLE_VALUE) return h;
    LARGE_INTEGER to;
    to.QuadPart = static_cast<LONGLONG>(e.offset);
    oSetFilePointerEx(h, to, nullptr, FILE_BEGIN);
    std::unique_lock<std::shared_mutex> lock(g_fileLock);
    g_files[h] = VFile{e.offset, e.size};
    return h;
}

HANDLE WINAPI hkCreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                            DWORD flags, HANDLE tmpl) {
    std::wstring rel;
    if (!Relative(name, &rel) || rel.empty())
        return oCreateFileW(name, access, share, sa, disposition, flags, tmpl);

    std::wstring home = HomePath(rel);
    if (WantsWrite(access, disposition)) {
        if ((flags & FILE_FLAG_BACKUP_SEMANTICS) && disposition == OPEN_EXISTING && !RealExists(home)) {
            // The game opens its own folder for writing to see whether it may write there.
            const DWORD a = RealAttr(BasePath(rel));
            if (g_index.IsDirectory(DatKey(rel)) || (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))) {
                EnsureParent(home);
                oCreateDirectoryW(home.c_str(), nullptr);
            }
        }
        if (disposition == OPEN_EXISTING || disposition == OPEN_ALWAYS || disposition == TRUNCATE_EXISTING)
            if (disposition != TRUNCATE_EXISTING) CopyUp(rel);
        EnsureParent(home);
        return oCreateFileW(home.c_str(), access, share, sa, disposition, flags, tmpl);
    }
    if (RealExists(home)) return oCreateFileW(home.c_str(), access, share, sa, disposition, flags, tmpl);
    std::wstring base = BasePath(rel);
    if (RealExists(base)) return oCreateFileW(base.c_str(), access, share, sa, disposition, flags, tmpl);
    if (const dat::Entry* e = g_index.Find(DatKey(rel))) return OpenVirtual(*e, flags, access);
    if (g_index.IsDirectory(DatKey(rel)) && (flags & FILE_FLAG_BACKUP_SEMANTICS)) {
        // Directory handle on a virtual directory: hand out one on the cache folder itself.
        return oCreateFileW(g_base.c_str(), access, share, sa, disposition, flags, tmpl);
    }
    return oCreateFileW(name, access, share, sa, disposition, flags, tmpl);
}

HANDLE WINAPI hkCreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                            DWORD flags, HANDLE tmpl) {
    if (!name) return oCreateFileA(name, access, share, sa, disposition, flags, tmpl);
    std::wstring w = util::Widen(name, CP_ACP);
    std::wstring rel;
    if (!Relative(w.c_str(), &rel)) return oCreateFileA(name, access, share, sa, disposition, flags, tmpl);
    return hkCreateFileW(w.c_str(), access, share, sa, disposition, flags, tmpl);
}

// ---- handle I/O --------------------------------------------------------------------
BOOL WINAPI hkReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD read, LPOVERLAPPED ov) {
    VFile vf;
    if (!Lookup(h, &vf)) return oReadFile(h, buf, n, read, ov);
    if (ov) {
        uint64_t off = (static_cast<uint64_t>(ov->OffsetHigh) << 32) | ov->Offset;
        if (off >= vf.size) {
            if (read) *read = 0;
            SetLastError(ERROR_HANDLE_EOF);
            return FALSE;
        }
        n = static_cast<DWORD>(std::min<uint64_t>(n, vf.size - off));
        uint64_t abs = vf.base + off;
        ov->Offset = static_cast<DWORD>(abs);
        ov->OffsetHigh = static_cast<DWORD>(abs >> 32);
        BOOL r = oReadFile(h, buf, n, read, ov);
        DWORD err = GetLastError();
        // The offset is captured when the request is issued, so restore it for the caller.
        ov->Offset = static_cast<DWORD>(off);
        ov->OffsetHigh = static_cast<DWORD>(off >> 32);
        SetLastError(err);
        return r;
    }
    uint64_t pos = CurrentPos(h);
    uint64_t off = pos >= vf.base ? pos - vf.base : 0;
    if (off >= vf.size) {
        if (read) *read = 0;
        return TRUE;
    }
    n = static_cast<DWORD>(std::min<uint64_t>(n, vf.size - off));
    return oReadFile(h, buf, n, read, nullptr);
}

BOOL WINAPI hkReadFileEx(HANDLE h, LPVOID buf, DWORD n, LPOVERLAPPED ov, LPOVERLAPPED_COMPLETION_ROUTINE cb) {
    VFile vf;
    if (!ov || !Lookup(h, &vf)) return oReadFileEx(h, buf, n, ov, cb);
    uint64_t off = (static_cast<uint64_t>(ov->OffsetHigh) << 32) | ov->Offset;
    if (off >= vf.size) {
        SetLastError(ERROR_HANDLE_EOF);
        return FALSE;
    }
    n = static_cast<DWORD>(std::min<uint64_t>(n, vf.size - off));
    uint64_t abs = vf.base + off;
    ov->Offset = static_cast<DWORD>(abs);
    ov->OffsetHigh = static_cast<DWORD>(abs >> 32);
    BOOL r = oReadFileEx(h, buf, n, ov, cb);
    DWORD err = GetLastError();
    ov->Offset = static_cast<DWORD>(off);
    ov->OffsetHigh = static_cast<DWORD>(off >> 32);
    SetLastError(err);
    return r;
}

bool Seek(HANDLE h, const VFile& vf, int64_t dist, DWORD method, uint64_t* newRel) {
    int64_t target;
    switch (method) {
        case FILE_BEGIN: target = static_cast<int64_t>(vf.base) + dist; break;
        case FILE_CURRENT: target = static_cast<int64_t>(CurrentPos(h)) + dist; break;
        case FILE_END: target = static_cast<int64_t>(vf.base + vf.size) + dist; break;
        default: SetLastError(ERROR_INVALID_PARAMETER); return false;
    }
    if (target < static_cast<int64_t>(vf.base)) {
        SetLastError(ERROR_NEGATIVE_SEEK);
        return false;
    }
    LARGE_INTEGER to;
    to.QuadPart = target;
    if (!oSetFilePointerEx(h, to, nullptr, FILE_BEGIN)) return false;
    *newRel = static_cast<uint64_t>(target) - vf.base;
    return true;
}

DWORD WINAPI hkSetFilePointer(HANDLE h, LONG lo, PLONG hi, DWORD method) {
    VFile vf;
    if (!Lookup(h, &vf)) return oSetFilePointer(h, lo, hi, method);
    int64_t dist = hi ? ((static_cast<int64_t>(*hi) << 32) | static_cast<uint32_t>(lo)) : lo;
    uint64_t rel = 0;
    if (!Seek(h, vf, dist, method, &rel)) return INVALID_SET_FILE_POINTER;
    if (hi) *hi = static_cast<LONG>(rel >> 32);
    SetLastError(NO_ERROR);
    return static_cast<DWORD>(rel);
}

BOOL WINAPI hkSetFilePointerEx(HANDLE h, LARGE_INTEGER dist, PLARGE_INTEGER newPos, DWORD method) {
    VFile vf;
    if (!Lookup(h, &vf)) return oSetFilePointerEx(h, dist, newPos, method);
    uint64_t rel = 0;
    if (!Seek(h, vf, dist.QuadPart, method, &rel)) return FALSE;
    if (newPos) newPos->QuadPart = static_cast<LONGLONG>(rel);
    return TRUE;
}

DWORD WINAPI hkGetFileSize(HANDLE h, LPDWORD hi) {
    VFile vf;
    if (!Lookup(h, &vf)) return oGetFileSize(h, hi);
    if (hi) *hi = static_cast<DWORD>(vf.size >> 32);
    SetLastError(NO_ERROR);
    return static_cast<DWORD>(vf.size);
}

BOOL WINAPI hkGetFileSizeEx(HANDLE h, PLARGE_INTEGER size) {
    VFile vf;
    if (!Lookup(h, &vf)) return oGetFileSizeEx(h, size);
    size->QuadPart = static_cast<LONGLONG>(vf.size);
    return TRUE;
}

BOOL WINAPI hkGetFileInformationByHandle(HANDLE h, LPBY_HANDLE_FILE_INFORMATION info) {
    BOOL r = oGetFileInformationByHandle(h, info);
    VFile vf;
    if (r && Lookup(h, &vf)) {
        info->nFileSizeHigh = static_cast<DWORD>(vf.size >> 32);
        info->nFileSizeLow = static_cast<DWORD>(vf.size);
        info->dwFileAttributes = FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY;
        // Distinct index per virtual file, so CRT code comparing files is not fooled.
        info->nFileIndexLow ^= static_cast<DWORD>(vf.base >> 12);
    }
    return r;
}

BOOL WINAPI hkCloseHandle(HANDLE h) {
    {
        std::shared_lock<std::shared_mutex> lock(g_fileLock);
        if (g_files.empty() || g_files.find(h) == g_files.end()) goto real;
    }
    {
        std::unique_lock<std::shared_mutex> lock(g_fileLock);
        g_files.erase(h);
    }
real:
    return oCloseHandle(h);
}

// ---- attributes ---------------------------------------------------------------------
DWORD VirtualAttr(const std::wstring& rel) {
    std::wstring home = HomePath(rel);
    DWORD a = RealAttr(home);
    if (a != INVALID_FILE_ATTRIBUTES) return a;
    a = RealAttr(BasePath(rel));
    if (a != INVALID_FILE_ATTRIBUTES) return a;
    std::string key = DatKey(rel);
    if (g_index.Find(key)) return FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY;
    if (g_index.IsDirectory(key)) return FILE_ATTRIBUTE_DIRECTORY;
    SetLastError(ERROR_FILE_NOT_FOUND);
    return INVALID_FILE_ATTRIBUTES;
}

DWORD WINAPI hkGetFileAttributesW(LPCWSTR name) {
    std::wstring rel;
    if (!Relative(name, &rel) || rel.empty()) return oGetFileAttributesW(name);
    return VirtualAttr(rel);
}

DWORD WINAPI hkGetFileAttributesA(LPCSTR name) {
    if (!name) return oGetFileAttributesA(name);
    std::wstring w = util::Widen(name, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel) || rel.empty()) return oGetFileAttributesA(name);
    return VirtualAttr(rel);
}

bool FillAttrData(const std::wstring& rel, WIN32_FILE_ATTRIBUTE_DATA* d) {
    std::wstring home = HomePath(rel), base = BasePath(rel);
    if (RealExists(home)) return oGetFileAttributesExW(home.c_str(), GetFileExInfoStandard, d);
    if (RealExists(base)) return oGetFileAttributesExW(base.c_str(), GetFileExInfoStandard, d);
    std::string key = DatKey(rel);
    const dat::Entry* e = g_index.Find(key);
    if (!e && !g_index.IsDirectory(key)) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return false;
    }
    ZeroMemory(d, sizeof(*d));
    d->dwFileAttributes = e ? (FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY) : FILE_ATTRIBUTE_DIRECTORY;
    d->ftCreationTime = d->ftLastAccessTime = d->ftLastWriteTime = DatTime();
    if (e) {
        d->nFileSizeHigh = static_cast<DWORD>(e->size >> 32);
        d->nFileSizeLow = static_cast<DWORD>(e->size);
    }
    return true;
}

BOOL WINAPI hkGetFileAttributesExW(LPCWSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    std::wstring rel;
    if (level != GetFileExInfoStandard || !Relative(name, &rel) || rel.empty())
        return oGetFileAttributesExW(name, level, info);
    return FillAttrData(rel, static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info));
}

BOOL WINAPI hkGetFileAttributesExA(LPCSTR name, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    if (!name || level != GetFileExInfoStandard) return oGetFileAttributesExA(name, level, info);
    std::wstring w = util::Widen(name, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel) || rel.empty()) return oGetFileAttributesExA(name, level, info);
    return FillAttrData(rel, static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info));
}

// ---- directory listings -------------------------------------------------------------
void AddReal(const std::wstring& pattern, std::map<std::wstring, WIN32_FIND_DATAW>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = oFindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring key = Lower(fd.cFileName);
        if (!out.count(key)) out[key] = fd;
    } while (oFindNextFileW(h, &fd));
    oFindClose(h);
}

HANDLE BuildFind(const std::wstring& fullPattern, WIN32_FIND_DATAW* first) {
    std::wstring dirPart = util::Parent(fullPattern);
    std::wstring spec = fullPattern.substr(dirPart.size() + 1);
    std::wstring relDir;
    Relative(dirPart.c_str(), &relDir);

    std::map<std::wstring, WIN32_FIND_DATAW> items;
    AddReal(HomePath(relDir) + L"\\" + spec, items);
    AddReal(BasePath(relDir) + L"\\" + spec, items);

    std::string dirKey = DatKey(relDir);
    std::string prefix = dirKey.empty() ? std::string() : dirKey + "\\";
    std::map<std::string, bool> seenDirs;
    for (const dat::Entry& e : g_index.Entries()) {
        if (e.path.compare(0, prefix.size(), prefix) != 0) continue;
        if (e.path.rfind("__mod__\\", 0) == 0) continue;
        std::string rest = e.path.substr(prefix.size());
        size_t slash = rest.find('\\');
        bool isDir = slash != std::string::npos;
        std::string name = isDir ? rest.substr(0, slash) : rest;
        if (isDir) {
            if (seenDirs[name]) continue;
            seenDirs[name] = true;
        }
        std::wstring wname = util::Widen(name);
        if (!PathMatchSpecW(wname.c_str(), spec.c_str())) continue;
        std::wstring key = Lower(wname);
        if (items.count(key)) continue;
        WIN32_FIND_DATAW fd{};
        fd.dwFileAttributes = isDir ? FILE_ATTRIBUTE_DIRECTORY : (FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY);
        fd.ftCreationTime = fd.ftLastAccessTime = fd.ftLastWriteTime = DatTime();
        if (!isDir) {
            fd.nFileSizeHigh = static_cast<DWORD>(e.size >> 32);
            fd.nFileSizeLow = static_cast<DWORD>(e.size);
        }
        lstrcpynW(fd.cFileName, wname.c_str(), MAX_PATH);
        items[key] = fd;
    }
    if (items.empty()) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    auto state = std::make_unique<FindState>();
    for (auto& kv : items) state->items.push_back(kv.second);
    *first = state->items[0];
    state->next = 1;
    // A unique, never-dereferenced value that cannot collide with a kernel handle.
    HANDLE h = reinterpret_cast<HANDLE>(reinterpret_cast<uintptr_t>(state.get()) | 1);
    std::lock_guard<std::mutex> lock(g_findLock);
    g_finds[h] = std::move(state);
    return h;
}

void ToA(const WIN32_FIND_DATAW& w, WIN32_FIND_DATAA* a) {
    ZeroMemory(a, sizeof(*a));
    a->dwFileAttributes = w.dwFileAttributes;
    a->ftCreationTime = w.ftCreationTime;
    a->ftLastAccessTime = w.ftLastAccessTime;
    a->ftLastWriteTime = w.ftLastWriteTime;
    a->nFileSizeHigh = w.nFileSizeHigh;
    a->nFileSizeLow = w.nFileSizeLow;
    WideCharToMultiByte(CP_ACP, 0, w.cFileName, -1, a->cFileName, MAX_PATH, nullptr, nullptr);
}

bool IsOurFind(HANDLE h) {
    std::lock_guard<std::mutex> lock(g_findLock);
    return g_finds.count(h) != 0;
}

HANDLE WINAPI hkFindFirstFileW(LPCWSTR pattern, LPWIN32_FIND_DATAW fd) {
    std::wstring rel;
    if (!pattern || !Relative(pattern, &rel) || rel.empty()) return oFindFirstFileW(pattern, fd);
    return BuildFind(FullPath(pattern), fd);
}

HANDLE WINAPI hkFindFirstFileA(LPCSTR pattern, LPWIN32_FIND_DATAA fd) {
    if (!pattern) return oFindFirstFileA(pattern, fd);
    std::wstring w = util::Widen(pattern, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel) || rel.empty()) return oFindFirstFileA(pattern, fd);
    WIN32_FIND_DATAW wfd;
    HANDLE h = BuildFind(FullPath(w.c_str()), &wfd);
    if (h != INVALID_HANDLE_VALUE) ToA(wfd, fd);
    return h;
}

HANDLE WINAPI hkFindFirstFileExW(LPCWSTR pattern, FINDEX_INFO_LEVELS lvl, LPVOID data, FINDEX_SEARCH_OPS op,
                                 LPVOID filter, DWORD flags) {
    std::wstring rel;
    if (!pattern || op != FindExSearchNameMatch || !Relative(pattern, &rel) || rel.empty())
        return oFindFirstFileExW(pattern, lvl, data, op, filter, flags);
    return BuildFind(FullPath(pattern), static_cast<WIN32_FIND_DATAW*>(data));
}

HANDLE WINAPI hkFindFirstFileExA(LPCSTR pattern, FINDEX_INFO_LEVELS lvl, LPVOID data, FINDEX_SEARCH_OPS op,
                                 LPVOID filter, DWORD flags) {
    if (!pattern || op != FindExSearchNameMatch) return oFindFirstFileExA(pattern, lvl, data, op, filter, flags);
    std::wstring w = util::Widen(pattern, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel) || rel.empty()) return oFindFirstFileExA(pattern, lvl, data, op, filter, flags);
    WIN32_FIND_DATAW wfd;
    HANDLE h = BuildFind(FullPath(w.c_str()), &wfd);
    if (h != INVALID_HANDLE_VALUE) ToA(wfd, static_cast<WIN32_FIND_DATAA*>(data));
    return h;
}

bool NextOurs(HANDLE h, WIN32_FIND_DATAW* out) {
    std::lock_guard<std::mutex> lock(g_findLock);
    auto it = g_finds.find(h);
    FindState& s = *it->second;
    if (s.next >= s.items.size()) {
        SetLastError(ERROR_NO_MORE_FILES);
        return false;
    }
    *out = s.items[s.next++];
    return true;
}

BOOL WINAPI hkFindNextFileW(HANDLE h, LPWIN32_FIND_DATAW fd) {
    if (!IsOurFind(h)) return oFindNextFileW(h, fd);
    return NextOurs(h, fd);
}

BOOL WINAPI hkFindNextFileA(HANDLE h, LPWIN32_FIND_DATAA fd) {
    if (!IsOurFind(h)) return oFindNextFileA(h, fd);
    WIN32_FIND_DATAW w;
    if (!NextOurs(h, &w)) return FALSE;
    ToA(w, fd);
    return TRUE;
}

BOOL WINAPI hkFindClose(HANDLE h) {
    {
        std::lock_guard<std::mutex> lock(g_findLock);
        auto it = g_finds.find(h);
        if (it != g_finds.end()) {
            g_finds.erase(it);
            return TRUE;
        }
    }
    return oFindClose(h);
}

// ---- mutations always land in the profile folder ------------------------------------
BOOL WINAPI hkCreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa) {
    std::wstring rel;
    if (!Relative(name, &rel) || rel.empty()) return oCreateDirectoryW(name, sa);
    std::wstring home = HomePath(rel);
    EnsureParent(home);
    return oCreateDirectoryW(home.c_str(), sa);
}

BOOL WINAPI hkCreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES sa) {
    if (!name) return oCreateDirectoryA(name, sa);
    std::wstring w = util::Widen(name, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel)) return oCreateDirectoryA(name, sa);
    return hkCreateDirectoryW(w.c_str(), sa);
}

BOOL WINAPI hkDeleteFileW(LPCWSTR name) {
    std::wstring rel;
    if (!Relative(name, &rel) || rel.empty()) return oDeleteFileW(name);
    return oDeleteFileW(HomePath(rel).c_str());
}

BOOL WINAPI hkDeleteFileA(LPCSTR name) {
    if (!name) return oDeleteFileA(name);
    std::wstring w = util::Widen(name, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel)) return oDeleteFileA(name);
    return hkDeleteFileW(w.c_str());
}

BOOL WINAPI hkRemoveDirectoryW(LPCWSTR name) {
    std::wstring rel;
    if (!Relative(name, &rel) || rel.empty()) return oRemoveDirectoryW(name);
    return oRemoveDirectoryW(HomePath(rel).c_str());
}

BOOL WINAPI hkRemoveDirectoryA(LPCSTR name) {
    if (!name) return oRemoveDirectoryA(name);
    std::wstring w = util::Widen(name, CP_ACP), rel;
    if (!Relative(w.c_str(), &rel)) return oRemoveDirectoryA(name);
    return hkRemoveDirectoryW(w.c_str());
}

std::wstring MapForMove(LPCWSTR p, bool source) {
    std::wstring rel;
    if (!p || !Relative(p, &rel) || rel.empty()) return p ? p : L"";
    if (source) CopyUp(rel);
    std::wstring home = HomePath(rel);
    EnsureParent(home);
    return home;
}

BOOL WINAPI hkMoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags) {
    std::wstring f = MapForMove(from, true), t = MapForMove(to, false);
    return oMoveFileExW(f.c_str(), to ? t.c_str() : nullptr, flags);
}

BOOL WINAPI hkMoveFileW(LPCWSTR from, LPCWSTR to) {
    std::wstring f = MapForMove(from, true), t = MapForMove(to, false);
    return oMoveFileW(f.c_str(), t.c_str());
}

BOOL WINAPI hkMoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {
    std::wstring f = from ? util::Widen(from, CP_ACP) : L"", t = to ? util::Widen(to, CP_ACP) : L"";
    return hkMoveFileExW(from ? f.c_str() : nullptr, to ? t.c_str() : nullptr, flags);
}

BOOL WINAPI hkMoveFileA(LPCSTR from, LPCSTR to) {
    std::wstring f = from ? util::Widen(from, CP_ACP) : L"", t = to ? util::Widen(to, CP_ACP) : L"";
    return hkMoveFileW(f.c_str(), t.c_str());
}

template <typename T>
bool Hook(const wchar_t* module, const char* name, T detour, T* original) {
    MH_STATUS s = MH_CreateHookApi(module, name, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original));
    if (s != MH_OK) {
        util::Log(L"mod", std::string("hook mislukt: ") + name + " (" + MH_StatusToString(s) + ")");
        return false;
    }
    return true;
}

}  // namespace

void HostSettings(const std::wstring& rel, const std::wstring& file) {
    hostRel = rel;
    hostFile = file;
}

bool Install(const std::wstring& baseDir, const std::wstring& homeDir, const std::wstring& datPath) {
    g_base = baseDir;
    while (!g_base.empty() && g_base.back() == L'\\') g_base.pop_back();
    g_baseLower = Lower(g_base);
    g_home = homeDir;
    g_dat = datPath;
    std::string err;
    if (!g_index.Load(g_dat, &err)) {
        util::Log(L"mod", "vfs: .dat niet geladen: " + err);
        return false;
    }
    // One old date for every game file. With the date of the .dat, the game finds the settings of
    // the player "out of date" after each update and starts again from Default.ini.
    const SYSTEMTIME released{2005, 4, 5, 8};
    SystemTimeToFileTime(&released, &g_datTime);

    const wchar_t* k32 = L"kernel32";
    bool ok = true;
    ok &= Hook(k32, "CreateFileA", &hkCreateFileA, &oCreateFileA);
    ok &= Hook(k32, "CreateFileW", &hkCreateFileW, &oCreateFileW);
    ok &= Hook(k32, "ReadFile", &hkReadFile, &oReadFile);
    ok &= Hook(k32, "ReadFileEx", &hkReadFileEx, &oReadFileEx);
    ok &= Hook(k32, "SetFilePointer", &hkSetFilePointer, &oSetFilePointer);
    ok &= Hook(k32, "SetFilePointerEx", &hkSetFilePointerEx, &oSetFilePointerEx);
    ok &= Hook(k32, "GetFileSize", &hkGetFileSize, &oGetFileSize);
    ok &= Hook(k32, "GetFileSizeEx", &hkGetFileSizeEx, &oGetFileSizeEx);
    ok &= Hook(k32, "GetFileInformationByHandle", &hkGetFileInformationByHandle, &oGetFileInformationByHandle);
    ok &= Hook(k32, "CloseHandle", &hkCloseHandle, &oCloseHandle);
    ok &= Hook(k32, "GetFileAttributesA", &hkGetFileAttributesA, &oGetFileAttributesA);
    ok &= Hook(k32, "GetFileAttributesW", &hkGetFileAttributesW, &oGetFileAttributesW);
    ok &= Hook(k32, "GetFileAttributesExA", &hkGetFileAttributesExA, &oGetFileAttributesExA);
    ok &= Hook(k32, "GetFileAttributesExW", &hkGetFileAttributesExW, &oGetFileAttributesExW);
    ok &= Hook(k32, "FindFirstFileA", &hkFindFirstFileA, &oFindFirstFileA);
    ok &= Hook(k32, "FindFirstFileW", &hkFindFirstFileW, &oFindFirstFileW);
    ok &= Hook(k32, "FindFirstFileExA", &hkFindFirstFileExA, &oFindFirstFileExA);
    ok &= Hook(k32, "FindFirstFileExW", &hkFindFirstFileExW, &oFindFirstFileExW);
    ok &= Hook(k32, "FindNextFileA", &hkFindNextFileA, &oFindNextFileA);
    ok &= Hook(k32, "FindNextFileW", &hkFindNextFileW, &oFindNextFileW);
    ok &= Hook(k32, "FindClose", &hkFindClose, &oFindClose);
    ok &= Hook(k32, "CreateDirectoryA", &hkCreateDirectoryA, &oCreateDirectoryA);
    ok &= Hook(k32, "CreateDirectoryW", &hkCreateDirectoryW, &oCreateDirectoryW);
    ok &= Hook(k32, "DeleteFileA", &hkDeleteFileA, &oDeleteFileA);
    ok &= Hook(k32, "DeleteFileW", &hkDeleteFileW, &oDeleteFileW);
    ok &= Hook(k32, "MoveFileA", &hkMoveFileA, &oMoveFileA);
    ok &= Hook(k32, "MoveFileW", &hkMoveFileW, &oMoveFileW);
    ok &= Hook(k32, "MoveFileExA", &hkMoveFileExA, &oMoveFileExA);
    ok &= Hook(k32, "MoveFileExW", &hkMoveFileExW, &oMoveFileExW);
    ok &= Hook(k32, "RemoveDirectoryA", &hkRemoveDirectoryA, &oRemoveDirectoryA);
    ok &= Hook(k32, "RemoveDirectoryW", &hkRemoveDirectoryW, &oRemoveDirectoryW);
    util::Log(L"mod", std::string("vfs: ") + std::to_string(g_index.Entries().size()) + " bestanden in .dat, hooks " +
                          (ok ? "ok" : "deels mislukt"));
    return ok;
}

}  // namespace vfs
