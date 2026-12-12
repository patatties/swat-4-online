#pragma once

#include <string>
#include <utility>
#include <vector>

// Packs installDir (plus modDir under __mod__\) into outPath. Returns 0 on success.
int PackDat(const std::wstring& installDir, const std::wstring& modDir, const std::wstring& outPath);

// Appends (relative path, source file) pairs to an existing .dat with a new index.
int AppendToDat(const std::wstring& datPath, const std::vector<std::pair<std::string, std::wstring>>& files);
