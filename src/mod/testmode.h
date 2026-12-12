#pragma once
#include <string>

// The invisible desktop the launcher starts background tests on.
constexpr wchar_t kTestDesktop[] = L"swat4-online-test";

// Returns false when the game could disturb the user; it must not run then.
bool EnableTestMode(const std::wstring& home);
