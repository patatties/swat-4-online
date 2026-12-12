#include "dat.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace dat {

std::string NormalisePath(const std::string& p) {
    std::string out;
    out.reserve(p.size());
    for (char c : p) {
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c == '\\' && !out.empty() && out.back() == '\\') continue;
        out.push_back(c);
    }
    while (out.rfind(".\\", 0) == 0) out.erase(0, 2);
    while (!out.empty() && out.front() == '\\') out.erase(0, 1);
    while (!out.empty() && out.back() == '\\') out.pop_back();
    return out;
}

namespace {

bool ReadAt(HANDLE h, uint64_t off, void* buf, DWORD len) {
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(off);
    ov.OffsetHigh = static_cast<DWORD>(off >> 32);
    DWORD got = 0;
    return ReadFile(h, buf, len, &got, &ov) && got == len;
}

template <typename T>
T Get(const uint8_t*& p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    p += sizeof(T);
    return v;
}

template <typename T>
void Put(std::vector<uint8_t>& out, T v) {
    const auto* b = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), b, b + sizeof(T));
}

// Position just after the last complete trailer, or 0. Normally that is the end of the file;
// after an interrupted update there are unfinished bytes behind it.
uint64_t FindEnd(HANDLE h, uint64_t fileSize) {
    auto valid = [&](uint64_t end) {
        uint8_t t[kTrailerSize];
        if (end < kTrailerSize || !ReadAt(h, end - kTrailerSize, t, kTrailerSize)) return false;
        uint64_t indexOffset, indexSize;
        std::memcpy(&indexOffset, t + 8, 8);
        std::memcpy(&indexSize, t + 16, 8);
        return std::memcmp(t, kTrailerHead, 8) == 0 && std::memcmp(t + 24, kTrailerTail, 8) == 0 &&
               indexOffset < end && indexSize < end && indexOffset + indexSize + kTrailerSize == end;
    };
    if (valid(fileSize)) return fileSize;
    constexpr uint64_t kChunk = 1024 * 1024, kMaxScan = 64 * kChunk;
    // A file without any container (the bare launcher) is small, so this stays quick.
    std::vector<uint8_t> buf(static_cast<size_t>(kChunk + 7));
    const uint64_t stop = fileSize > kMaxScan ? fileSize - kMaxScan : 0;
    for (uint64_t hi = fileSize; hi > stop;) {
        const uint64_t lo = hi - stop > kChunk ? hi - kChunk : stop;
        const uint64_t len = std::min<uint64_t>(hi + 7, fileSize) - lo;
        if (!ReadAt(h, lo, buf.data(), static_cast<DWORD>(len))) return 0;
        for (int64_t i = static_cast<int64_t>(len) - 8; i >= 0; --i)
            if (buf[i] == 'S' && std::memcmp(&buf[i], kTrailerTail, 8) == 0 && valid(lo + i + 8)) return lo + i + 8;
        hi = lo;
    }
    return 0;
}

}  // namespace

bool Index::Load(const std::wstring& datPath, std::string* error) {
    entries_.clear();
    byPath_.clear();
    dirs_.clear();

    HANDLE h = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "kan .dat niet openen";
        return false;
    }
    LARGE_INTEGER fsize{};
    GetFileSizeEx(h, &fsize);
    bool ok = false;
    do {
        const uint64_t fileEnd = FindEnd(h, static_cast<uint64_t>(fsize.QuadPart));
        if (fileEnd == 0) break;
        uint8_t trailer[kTrailerSize];
        if (!ReadAt(h, fileEnd - kTrailerSize, trailer, kTrailerSize)) break;
        if (std::memcmp(trailer, kTrailerHead, 8) != 0 || std::memcmp(trailer + 24, kTrailerTail, 8) != 0) break;
        uint64_t indexOffset, indexSize;
        std::memcpy(&indexOffset, trailer + 8, 8);
        std::memcpy(&indexSize, trailer + 16, 8);
        if (indexOffset + indexSize + kTrailerSize != fileEnd) break;
        if (indexSize > 256ull * 1024 * 1024) break;
        std::vector<uint8_t> buf(static_cast<size_t>(indexSize));
        if (!ReadAt(h, indexOffset, buf.data(), static_cast<DWORD>(indexSize))) break;
        const uint8_t* p = buf.data();
        const uint8_t* end = p + buf.size();
        if (end - p < 4) break;
        uint32_t count = Get<uint32_t>(p);
        entries_.reserve(count);
        bool bad = false;
        for (uint32_t i = 0; i < count; ++i) {
            if (end - p < 2) { bad = true; break; }
            uint16_t len = Get<uint16_t>(p);
            if (end - p < len + 16) { bad = true; break; }
            Entry e;
            e.path.assign(reinterpret_cast<const char*>(p), len);
            p += len;
            e.offset = Get<uint64_t>(p);
            e.size = Get<uint64_t>(p);
            if (e.offset + e.size > indexOffset) { bad = true; break; }
            entries_.push_back(std::move(e));
        }
        if (bad) break;
        endOfData_ = indexOffset;
        ok = true;
    } while (false);
    CloseHandle(h);

    if (!ok) {
        entries_.clear();
        if (error) *error = "ongeldige of beschadigde .dat";
        return false;
    }
    for (size_t i = 0; i < entries_.size(); ++i) {
        byPath_[entries_[i].path] = i;
        const std::string& path = entries_[i].path;
        for (size_t pos = path.find('\\'); pos != std::string::npos; pos = path.find('\\', pos + 1))
            dirs_[path.substr(0, pos)] = true;
    }
    return true;
}

const Entry* Index::Find(const std::string& normalisedPath) const {
    auto it = byPath_.find(normalisedPath);
    return it == byPath_.end() ? nullptr : &entries_[it->second];
}

bool Index::IsDirectory(const std::string& normalisedPath) const {
    return normalisedPath.empty() || dirs_.count(normalisedPath) != 0;
}

std::vector<uint8_t> Index::Serialise(const std::vector<Entry>& entries, uint64_t indexOffset) {
    std::vector<uint8_t> out;
    Put<uint32_t>(out, static_cast<uint32_t>(entries.size()));
    for (const Entry& e : entries) {
        Put<uint16_t>(out, static_cast<uint16_t>(e.path.size()));
        out.insert(out.end(), e.path.begin(), e.path.end());
        Put<uint64_t>(out, e.offset);
        Put<uint64_t>(out, e.size);
    }
    uint64_t indexSize = out.size();
    out.insert(out.end(), kTrailerHead, kTrailerHead + 8);
    Put<uint64_t>(out, indexOffset);
    Put<uint64_t>(out, indexSize);
    out.insert(out.end(), kTrailerTail, kTrailerTail + 8);
    return out;
}

}  // namespace dat
