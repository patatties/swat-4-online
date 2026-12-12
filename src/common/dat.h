// swat4-online .bin container format.
//
// Layout (all integers little-endian):
//   [file data blocks, each aligned to 4096 bytes]
//   [index]
//   [trailer, 32 bytes]
//
// Index:   u32 count, then per entry: u16 pathLen, pathLen bytes (UTF-8, lowercase,
//          backslash separators, relative to the game root), u64 offset, u64 size.
// Trailer: char[8] "SW4OIDX1", u64 indexOffset, u64 indexSize, char[8] "SW4OEND1".
//
// The container can also sit inside the launcher itself (one exe, no .bin): the launcher takes
// the first kHeadSize bytes, padded with zeros, and the data blocks follow.
//
// Updates append new data blocks plus a complete new index and trailer at the end
// of the file. Readers use the last complete trailer, so an interrupted update leaves
// the previous index valid.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace dat {

constexpr uint64_t kAlign = 4096;
constexpr uint64_t kHeadSize = 4 * 1024 * 1024;
constexpr char kTrailerHead[8] = {'S', 'W', '4', 'O', 'I', 'D', 'X', '1'};
constexpr char kTrailerTail[8] = {'S', 'W', '4', 'O', 'E', 'N', 'D', '1'};
constexpr uint32_t kTrailerSize = 32;

struct Entry {
    std::string path;  // normalised relative path
    uint64_t offset = 0;
    uint64_t size = 0;
};

// Lowercase, forward slashes to backslashes, strip leading ".\" and "\".
std::string NormalisePath(const std::string& p);

class Index {
public:
    bool Load(const std::wstring& datPath, std::string* error);
    const Entry* Find(const std::string& normalisedPath) const;
    bool IsDirectory(const std::string& normalisedPath) const;
    const std::vector<Entry>& Entries() const { return entries_; }
    uint64_t EndOfData() const { return endOfData_; }

    // Serialise an index + trailer for the given entries, to be written at indexOffset.
    static std::vector<uint8_t> Serialise(const std::vector<Entry>& entries, uint64_t indexOffset);

private:
    std::vector<Entry> entries_;
    std::unordered_map<std::string, size_t> byPath_;
    std::unordered_map<std::string, bool> dirs_;
    uint64_t endOfData_ = 0;  // offset where the current index starts
};

}  // namespace dat
