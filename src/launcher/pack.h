#pragma once

#include <string>
#include <utility>
#include <vector>

// Packs installDir (plus modDir under __mod__\) into outPath. Returns 0 on success.
int PackDat(const std::wstring& installDir, const std::wstring& modDir, const std::wstring& outPath);

// Appends (relative path, source file) pairs to an existing .dat with a new index.
int AppendToDat(const std::wstring& datPath, const std::vector<std::pair<std::string, std::wstring>>& files);

// Writes one exe: launcherExe, padded to dat::kHeadSize, followed by everything in datPath.
// Data that updates have replaced is left out. Returns 0 on success.
int BuildSingle(const std::wstring& launcherExe, const std::wstring& datPath, const std::wstring& outPath);

// Replaces the launcher at the start of a single exe. The exe must not be running.
int ReplaceHead(const std::wstring& singleExe, const std::wstring& launcherExe);

// True when the bytes are a complete, 32-bit (x86) Windows PE image.
bool IsPe32(const std::string& bytes);

// Moves the live blocks of a .dat or single exe together and writes a fresh index, so
// data blocks and indexes that updates replaced do not stay behind in the file.
// Blocks that are already in place are not copied. The file must not be running. 0 = ok.
int CompactDat(const std::wstring& datPath);
