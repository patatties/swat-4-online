// Builds a .dat from an installed SWAT 4 folder plus the mod folder.
#include "pack.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../common/dat.h"
#include "../common/util.h"

namespace {

struct Source {
    std::wstring fullPath;
    std::string relPath;  // normalised
    uint64_t size;
};

bool SkipDir(const std::string& rel) {
    // User state and dead services never go into the .dat.
    static const char* kSkip[] = {"__mod__", "__support", "__redist", "commonappdata", "tmp", "app"};
    for (const char* s : kSkip)
        if (rel == s) return true;
    return false;
}

bool SkipFile(const std::string& rel) {
    auto ends = [&](const char* suf) {
        size_t n = std::strlen(suf);
        return rel.size() >= n && rel.compare(rel.size() - n, n, suf) == 0;
    };
    if (ends(".log") || ends(".tmp") || ends(".dmp")) return true;
    size_t slash = rel.find_last_of('\\');
    std::string name = slash == std::string::npos ? rel : rel.substr(slash + 1);
    if (name.rfind("unins", 0) == 0 || name.rfind("goggame-", 0) == 0) return true;
    if (rel == "swat4_sdk.zip" || rel == "webcache.zip") return true;
    if (name == "thumbs.db" || name == "desktop.ini") return true;
    return false;
}

void Walk(const std::wstring& root, const std::wstring& dir, const std::string& relDir, std::vector<Source>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        std::string rel = dat::NormalisePath(relDir.empty() ? util::Narrow(name) : relDir + "\\" + util::Narrow(name));
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (relDir.empty() && SkipDir(rel)) continue;
            Walk(root, dir + L"\\" + name, rel, out);
        } else {
            if (SkipFile(rel)) continue;
            uint64_t size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            out.push_back({dir + L"\\" + name, rel, size});
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool CopyInto(HANDLE out, const std::wstring& src, uint64_t expected, std::vector<char>& buf) {
    HANDLE in = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    uint64_t total = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(in, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) break;
        if (got == 0) break;
        DWORD written = 0;
        if (!WriteFile(out, buf.data(), got, &written, nullptr) || written != got) break;
        total += got;
    }
    CloseHandle(in);
    return total == expected;
}

void Pad(HANDLE out, uint64_t& pos) {
    uint64_t rem = pos % dat::kAlign;
    if (rem == 0) return;
    std::vector<char> zeros(static_cast<size_t>(dat::kAlign - rem), 0);
    DWORD written;
    WriteFile(out, zeros.data(), static_cast<DWORD>(zeros.size()), &written, nullptr);
    pos += zeros.size();
}

}  // namespace

int PackDat(const std::wstring& installDir, const std::wstring& modDir, const std::wstring& outPath) {
    std::vector<Source> files;
    Walk(installDir, installDir, "", files);
    bool hasExe = std::any_of(files.begin(), files.end(), [](const Source& s) { return s.relPath == "content\\system\\swat4.exe"; });
    if (!hasExe) {
        std::fprintf(stderr, "Geen Content\\System\\Swat4.exe gevonden in de installatiemap.\n");
        return 2;
    }
    if (!modDir.empty()) {
        std::vector<Source> mod;
        Walk(modDir, modDir, "", mod);
        for (Source& s : mod) {
            s.relPath = "__mod__\\" + s.relPath;
            files.push_back(std::move(s));
        }
    }
    std::sort(files.begin(), files.end(), [](const Source& a, const Source& b) { return a.relPath < b.relPath; });

    std::wstring tmp = outPath + L".building";
    HANDLE out = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "Kan %ls niet schrijven.\n", tmp.c_str());
        return 3;
    }
    std::vector<char> buf(4 * 1024 * 1024);
    std::vector<dat::Entry> entries;
    uint64_t pos = 0;
    uint64_t totalBytes = 0;
    for (const Source& s : files) totalBytes += s.size;
    uint64_t done = 0;
    int lastPct = -1;
    for (const Source& s : files) {
        Pad(out, pos);
        if (!CopyInto(out, s.fullPath, s.size, buf)) {
            std::fprintf(stderr, "Fout bij lezen van %ls\n", s.fullPath.c_str());
            CloseHandle(out);
            DeleteFileW(tmp.c_str());
            return 4;
        }
        entries.push_back({s.relPath, pos, s.size});
        pos += s.size;
        done += s.size;
        int pct = totalBytes ? static_cast<int>(done * 100 / totalBytes) : 100;
        if (pct != lastPct) {
            std::printf("\r%3d%%  %s", pct, s.relPath.c_str());
            std::fflush(stdout);
            lastPct = pct;
        }
    }
    Pad(out, pos);
    std::vector<uint8_t> index = dat::Index::Serialise(entries, pos);
    DWORD written;
    WriteFile(out, index.data(), static_cast<DWORD>(index.size()), &written, nullptr);
    CloseHandle(out);
    if (!MoveFileExW(tmp.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::fprintf(stderr, "\nKan %ls niet plaatsen.\n", outPath.c_str());
        return 5;
    }
    util::Log(L"launcher", "--pack klaar: " + std::to_string(entries.size()) + " bestanden");
    std::printf("\nKlaar: %zu bestanden, %.2f GB -> %ls\n", entries.size(), (pos + index.size()) / 1073741824.0,
                outPath.c_str());
    return 0;
}

int AppendToDat(const std::wstring& datPath, const std::vector<std::pair<std::string, std::wstring>>& files) {
    dat::Index index;
    std::string err;
    if (!index.Load(datPath, &err)) return 1;
    std::vector<dat::Entry> entries = index.Entries();

    HANDLE out = CreateFileW(datPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return 2;
    // Append after the current trailer so the old index stays valid until the new
    // trailer is fully written.
    LARGE_INTEGER end{};
    GetFileSizeEx(out, &end);
    LARGE_INTEGER zero{};
    SetFilePointerEx(out, zero, nullptr, FILE_END);
    uint64_t pos = static_cast<uint64_t>(end.QuadPart);
    std::vector<char> buf(1024 * 1024);
    for (const auto& f : files) {
        Pad(out, pos);
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(f.second.c_str(), GetFileExInfoStandard, &fa)) {
            CloseHandle(out);
            return 3;
        }
        uint64_t size = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
        if (!CopyInto(out, f.second, size, buf)) {
            CloseHandle(out);
            return 4;
        }
        std::string rel = dat::NormalisePath(f.first);
        auto it = std::find_if(entries.begin(), entries.end(), [&](const dat::Entry& e) { return e.path == rel; });
        if (it != entries.end()) {
            it->offset = pos;
            it->size = size;
        } else {
            entries.push_back({rel, pos, size});
        }
        pos += size;
    }
    Pad(out, pos);
    std::vector<uint8_t> idx = dat::Index::Serialise(entries, pos);
    DWORD written = 0;
    BOOL ok = WriteFile(out, idx.data(), static_cast<DWORD>(idx.size()), &written, nullptr);
    FlushFileBuffers(out);
    CloseHandle(out);
    return ok && written == idx.size() ? 0 : 5;
}
