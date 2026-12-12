#pragma once

#include <string>

// Copies the first icon group (and its images) of iconSourceExe into targetExe. 0 = ok.
int BrandWithIcon(const std::wstring& iconSourceExe, const std::wstring& targetExe);
