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

namespace {

// The launcher padded with zeros to the fixed head size. Empty when it is not a valid
// 32-bit PE or does not fit.
std::string PaddedHead(const std::wstring& launcherExe) {
    std::string head = util::ReadTextFile(launcherExe);
    if (head.size() > dat::kHeadSize || !IsPe32(head)) return {};
    head.resize(static_cast<size_t>(dat::kHeadSize), '\0');
    return head;
}

}  // namespace

int BuildSingle(const std::wstring& launcherExe, const std::wstring& datPath, const std::wstring& outPath) {
    const std::string head = PaddedHead(launcherExe);
    if (head.empty()) return 2;
    dat::Index index;
    if (!index.Load(datPath, nullptr)) return 1;
    uint64_t total = dat::kHeadSize;
    for (const dat::Entry& e : index.Entries()) total += e.size + dat::kAlign;
    // Windows does not start programs of 4 GB or more.
    if (total >= 0xF0000000ull) return 6;

    const std::wstring tmp = outPath + L".building";
    HANDLE in = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE out = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD n = 0;
    bool ok = in != INVALID_HANDLE_VALUE && out != INVALID_HANDLE_VALUE &&
              WriteFile(out, head.data(), static_cast<DWORD>(head.size()), &n, nullptr) && n == head.size();
    uint64_t pos = dat::kHeadSize;
    std::vector<char> buf(4 * 1024 * 1024);
    std::vector<dat::Entry> entries;
    for (const dat::Entry& e : index.Entries()) {
        if (!ok) break;
        Pad(out, pos);
        LARGE_INTEGER at{};
        at.QuadPart = static_cast<LONGLONG>(e.offset);
        ok = SetFilePointerEx(in, at, nullptr, FILE_BEGIN) != 0;
        for (uint64_t left = e.size; ok && left > 0;) {
            const DWORD len = static_cast<DWORD>(std::min<uint64_t>(left, buf.size()));
            DWORD got = 0;
            ok = ReadFile(in, buf.data(), len, &got, nullptr) && got == len &&
                 WriteFile(out, buf.data(), len, &n, nullptr) && n == len;
            left -= len;
        }
        entries.push_back({e.path, pos, e.size});
        pos += e.size;
    }
    if (ok) {
        Pad(out, pos);
        const std::vector<uint8_t> idx = dat::Index::Serialise(entries, pos);
        ok = WriteFile(out, idx.data(), static_cast<DWORD>(idx.size()), &n, nullptr) && n == idx.size();
    }
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (!ok || !MoveFileExW(tmp.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return 5;
    }
    return 0;
}

int ReplaceHead(const std::wstring& singleExe, const std::wstring& launcherExe) {
    const std::string head = PaddedHead(launcherExe);
    if (head.empty()) return 2;
    dat::Index index;
    if (!index.Load(singleExe, nullptr)) return 1;
    for (const dat::Entry& e : index.Entries())
        if (e.offset < dat::kHeadSize) return 3;  // not a single exe: never overwrite game data
    HANDLE out = CreateFileW(singleExe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return 4;
    DWORD n = 0;
    const bool ok = WriteFile(out, head.data(), static_cast<DWORD>(head.size()), &n, nullptr) && n == head.size();
    FlushFileBuffers(out);
    CloseHandle(out);
    return ok ? 0 : 5;
}

bool IsPe32(const std::string& b) {
    if (b.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, b.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER))) return false;
    const uint64_t ntAt = static_cast<uint64_t>(dos.e_lfanew);
    if (ntAt + sizeof(IMAGE_NT_HEADERS32) > b.size()) return false;
    IMAGE_NT_HEADERS32 nt{};
    std::memcpy(&nt, b.data() + ntAt, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE) return false;
    if (nt.FileHeader.Machine != IMAGE_FILE_MACHINE_I386) return false;  // SWAT 4 is 32-bit
    if (nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 96) return false;
    if (nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return false;
    if (nt.OptionalHeader.SizeOfImage == 0 || nt.OptionalHeader.SizeOfHeaders < sizeof(IMAGE_DOS_HEADER)) return false;
    if (nt.OptionalHeader.SizeOfHeaders > b.size()) return false;
    const uint64_t sectionsAt =
        ntAt + 4 + nt.FileHeader.SizeOfOptionalHeader + static_cast<uint64_t>(nt.FileHeader.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER);
    return sectionsAt <= b.size();
}

int CompactDat(const std::wstring& datPath) {
    dat::Index index;
    if (!index.Load(datPath, nullptr)) return 1;
    std::vector<dat::Entry> entries = index.Entries();
    if (entries.empty()) return 0;

    HANDLE h = CreateFileW(datPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return 2;

    // A single exe keeps its launcher in the first kHeadSize bytes; a plain .bin starts at 0.
    char magic[2] = {};
    DWORD got = 0;
    uint64_t base = 0;
    if (ReadFile(h, magic, 2, &got, nullptr) && got == 2 && magic[0] == 'M' && magic[1] == 'Z') base = dat::kHeadSize;

    std::sort(entries.begin(), entries.end(),
              [](const dat::Entry& a, const dat::Entry& b) { return a.offset < b.offset; });
    const auto align = [](uint64_t v) { return (v + dat::kAlign - 1) & ~(dat::kAlign - 1); };
    const auto readAt = [&](uint64_t off, char* dst, DWORD len) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD n = 0;
        return ReadFile(h, dst, len, &n, &ov) && n == len;
    };
    const auto writeAt = [&](uint64_t off, const char* src, DWORD len) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD n = 0;
        return WriteFile(h, src, len, &n, &ov) && n == len;
    };
    for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].offset < base) { CloseHandle(h); return 3; }
        if (i > 0 && entries[i].offset < entries[i - 1].offset + entries[i - 1].size) { CloseHandle(h); return 3; }
    }

    // Find the largest run of blocks that already lie tightly packed behind each other. That
    // is the game data of a single exe; it stays where it is and is never copied. Only the
    // other blocks (the mod files a release replaced) are moved. The run with the most files
    // wins: a single new mod block is large, but it is not the game data.
    size_t bestA = 0, bestB = 0, bestCount = 0;
    uint64_t bestBytes = 0;
    for (size_t i = 0; i < entries.size();) {
        size_t j = i;
        uint64_t bytes = entries[i].size;
        while (j + 1 < entries.size() && entries[j + 1].offset == align(entries[j].offset + entries[j].size)) {
            ++j;
            bytes += entries[j].size;
        }
        const size_t count = j - i + 1;
        if (count > bestCount || (count == bestCount && bytes > bestBytes)) {
            bestCount = count;
            bestBytes = bytes;
            bestA = i;
            bestB = j;
        }
        i = j + 1;
    }
    const uint64_t runStart = entries[bestA].offset;
    const uint64_t runEnd = entries[bestB].offset + entries[bestB].size;

    struct Move {
        size_t index;
        std::string data;
    };
    std::vector<Move> moves;
    uint64_t moveBytes = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (i >= bestA && i <= bestB) continue;
        const dat::Entry& e = entries[i];
        if (e.size > 64ull * 1024 * 1024 || moveBytes + e.size > 256ull * 1024 * 1024) {
            CloseHandle(h);  // too much to move in memory: leave the file as it is
            return 6;
        }
        Move m;
        m.index = i;
        m.data.resize(static_cast<size_t>(e.size));
        if (!m.data.empty() && !readAt(e.offset, m.data.data(), static_cast<DWORD>(e.size))) {
            CloseHandle(h);
            return 5;
        }
        moveBytes += e.size;
        moves.push_back(std::move(m));
    }

    // Movable blocks go into the hole in front of the game data when they fit, otherwise
    // directly behind it. Nothing else is left over.
    const auto pickTarget = [&](const dat::Entry& e, uint64_t& holeCursor, bool& inHole) {
        const uint64_t t = align(holeCursor);
        inHole = t <= runStart && e.size <= runStart - t;
        return inHole ? t : 0;
    };
    uint64_t holeCursor = base;
    uint64_t tailCursor = align(runEnd);
    uint64_t maxEnd = runEnd;
    // Smallest blocks first gets the most out of a hole that is a little too small.
    std::vector<size_t> order(moves.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return entries[moves[a].index].size < entries[moves[b].index].size; });
    std::vector<uint64_t> targets(moves.size(), 0);
    for (size_t k : order) {
        const dat::Entry& e = entries[moves[k].index];
        bool inHole = false;
        uint64_t t = pickTarget(e, holeCursor, inHole);
        if (inHole) {
            holeCursor = t + e.size;
            targets[k] = t;
        } else {
            targets[k] = align(tailCursor);
            tailCursor = targets[k] + e.size;
        }
        if (targets[k] + e.size > maxEnd) maxEnd = targets[k] + e.size;
    }

    bool ok = true;
    for (size_t k = 0; k < moves.size() && ok; ++k) {
        const dat::Entry& e = entries[moves[k].index];
        const uint64_t t = targets[k];
        if (t == e.offset) continue;
        ok = moves[k].data.empty() || writeAt(t, moves[k].data.data(), static_cast<DWORD>(moves[k].data.size()));
    }
    if (ok) {
        for (size_t k = 0; k < moves.size(); ++k) entries[moves[k].index].offset = targets[k];
        std::sort(entries.begin(), entries.end(),
                  [](const dat::Entry& a, const dat::Entry& b) { return a.path < b.path; });
        const uint64_t indexOffset = align(maxEnd);
        const std::vector<uint8_t> idx = dat::Index::Serialise(entries, indexOffset);
        ok = writeAt(indexOffset, reinterpret_cast<const char*>(idx.data()), static_cast<DWORD>(idx.size()));
        if (ok) {
            LARGE_INTEGER end{};
            end.QuadPart = static_cast<LONGLONG>(indexOffset + idx.size());
            ok = SetFilePointerEx(h, end, nullptr, FILE_BEGIN) != 0;
            if (ok) ok = FlushFileBuffers(h) != 0;
            if (ok) ok = SetEndOfFile(h) != 0;
        }
    }
    CloseHandle(h);
    return ok ? 0 : 5;
}
