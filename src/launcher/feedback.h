#pragma once

#include <string>

// Feedback becomes an issue on the GitHub page of the mod. This program holds no GitHub key:
// it opens the "new issue" page in the browser, filled in, and the player sends it.
namespace feedback {

// The form. Returns the exit code.
int ShowForm(const std::wstring& version);

// After a crash: keeps the game's crash report in logs\crash.log and offers the form once.
// system is the folder with the game's own log.
void AfterCrash(const std::wstring& system, const std::wstring& version);

// Without user name, computer name, IP addresses and Steam numbers.
std::string Redact(std::string text);

}  // namespace feedback
