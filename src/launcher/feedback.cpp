#include "feedback.h"

#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <regex>
#include <sstream>
#include <vector>

#include "../common/util.h"

namespace feedback {
namespace {

const char kIssuePage[] = "https://github.com/patatties/swat-4-online/issues/new";
// GitHub refuses addresses above about 8000 characters.
constexpr size_t kMaxUrl = 6500;
constexpr size_t kMaxReport = 50000;  // an issue holds 65536 characters

bool Testing() {
    wchar_t v[8] = {};
    return GetEnvironmentVariableW(L"SWAT4ONLINE_TESTMODE", v, 8) && v[0] == L'1';
}

std::string Escape(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else if (c == ' ') out += '+';
        else (out += '%') += {hex[c >> 4], hex[c & 15]};
    }
    return out;
}

void ReplaceWord(std::string* text, const std::string& word) {
    if (word.size() < 2) return;
    const std::string lower = [&] {
        std::string s = word;
        CharLowerBuffA(s.data(), static_cast<DWORD>(s.size()));
        return s;
    }();
    std::string all = *text;
    CharLowerBuffA(all.data(), static_cast<DWORD>(all.size()));
    auto letter = [&](size_t i) { return i < all.size() && isalnum(static_cast<unsigned char>(all[i])); };
    std::string out;
    size_t from = 0;
    for (size_t at = 0; (at = all.find(lower, at)) != std::string::npos; at += lower.size()) {
        if ((at > 0 && letter(at - 1)) || letter(at + lower.size())) continue;
        out += text->substr(from, at - from) + "<verborgen>";
        from = at + lower.size();
    }
    *text = out + text->substr(from);
}

std::string EnvVar(const wchar_t* name) {
    wchar_t v[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(name, v, MAX_PATH);
    return n > 0 && n < MAX_PATH ? util::Narrow(v) : std::string();
}

std::string Tail(const std::string& s, size_t max) {
    if (s.size() <= max) return s;
    const size_t line = s.find('\n', s.size() - max);
    return line == std::string::npos ? s.substr(s.size() - max) : s.substr(line + 1);
}

// The log of the last time the game ran, without the many registry lines.
std::vector<std::string> LastSession() {
    const std::string log = util::ReadTextFile(util::MyGamesDir() + L"\\logs\\mod.log");
    const size_t loaded = log.rfind(" geladen");
    const size_t start = loaded == std::string::npos ? std::string::npos : log.rfind('\n', loaded);
    std::istringstream in(start == std::string::npos ? log : log.substr(start + 1));
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line.find("registry:") == std::string::npos) lines.push_back(Redact(line));
    }
    return lines;
}

std::string FullReport() {
    const std::wstring logs = util::MyGamesDir() + L"\\logs\\";
    std::string out;
    for (const wchar_t* name : {L"crash.log", L"launcher.log", L"update.log", L"mod.log"}) {
        const std::string text = Tail(util::ReadTextFile(logs + name), kMaxReport / 4);
        if (!text.empty()) out += "== " + util::Narrow(name) + "\r\n" + text + "\r\n";
    }
    return Redact(out);
}

std::string IssueUrl(const std::string& text, bool logs, const std::wstring& version) {
    std::string title = text.substr(0, text.find_first_of("\r\n"));
    if (title.size() > 80) {
        title.resize(80);
        while (!title.empty() && (title.back() & 0xC0) == 0x80) title.pop_back();  // no half characters
        if (!title.empty() && (title.back() & 0x80)) title.pop_back();
        title += "...";
    }
    if (title.empty()) title = "Feedback";
    // The player's own words are sent as typed, but a very long text would not fit.
    std::string words = text;
    while (Escape(words).size() > kMaxUrl - 1500) words.resize(words.size() * 3 / 4);
    while (!words.empty() && (words.back() & 0x80)) words.pop_back();

    std::vector<std::string> crash, lines;
    if (logs) {
        std::istringstream in(Redact(Tail(util::ReadTextFile(util::MyGamesDir() + L"\\logs\\crash.log"), 900)));
        for (std::string line; std::getline(in, line);) crash.push_back(line.substr(0, line.find('\r')));
        lines = LastSession();
    }
    for (;;) {
        std::string body = words + "\n\nswat4-online " + util::Narrow(version) + "\n";
        auto block = [&](const char* head, const std::vector<std::string>& what) {
            if (what.empty()) return;
            body += std::string("\n**") + head + "**\n```\n";
            for (const std::string& l : what) body += l + "\n";
            body += "```\n";
        };
        block("Laatste crash", crash);
        block("Laatste keer gespeeld", lines);
        const std::string url = std::string(kIssuePage) + "?title=" + Escape(title) + "&body=" + Escape(body);
        if (url.size() <= kMaxUrl) return url;
        // The start (screen, version) and the end (what went wrong) matter most.
        if (lines.size() > 8) lines.erase(lines.begin() + 8);
        else if (!lines.empty()) lines.pop_back();
        else if (!crash.empty()) crash.pop_back();
        else return url;
    }
}

void CopyText(HWND owner, const std::string& text) {
    const std::wstring wide = util::Widen(text);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t));
    if (!mem) return;
    memcpy(GlobalLock(mem), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    if (OpenClipboard(owner)) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, mem)) mem = nullptr;
        CloseClipboard();
    }
    if (mem) GlobalFree(mem);
}

bool OpenBrowser(const std::string& url) {
    if (Testing()) return util::WriteTextFile(util::MyGamesDir() + L"\\test\\feedback-url.txt", url);
    // ShellExecute cuts off long addresses, so the browser is started directly when possible.
    wchar_t command[2048];
    DWORD size = 2048;
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_COMMAND, L"https", L"open", command, &size))) {
        std::wstring line = command;
        const size_t at = line.find(L"%1");
        if (at != std::wstring::npos) {
            line.replace(at, 2, util::Widen(url));
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return true;
            }
        }
    }
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", util::Widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

// ---- the form ----------------------------------------------------------------------------
enum : int { kText = 100, kLogs, kView, kSend };
std::wstring g_version;
int g_dpi = 96;
int Px(int v) { return MulDiv(v, g_dpi, 96); }

std::wstring ReportPath() { return util::MyGamesDir() + L"\\feedback\\rapport.txt"; }

void Send(HWND w) {
    HWND edit = GetDlgItem(w, kText);
    std::wstring text(GetWindowTextLengthW(edit) + 1, L'\0');
    text.resize(GetWindowTextW(edit, text.data(), static_cast<int>(text.size())));
    if (text.find_first_not_of(L" \r\n\t") == std::wstring::npos) {
        MessageBoxW(w, L"Vertel eerst kort wat er gebeurde.", L"Feedback", MB_ICONINFORMATION);
        return;
    }
    const bool logs = IsDlgButtonChecked(w, kLogs) == BST_CHECKED;
    if (!OpenBrowser(IssueUrl(util::Narrow(text), logs, g_version))) {
        MessageBoxW(w, L"De browser kan niet geopend worden.", L"Feedback", MB_ICONERROR);
        return;
    }
    if (logs && !Testing()) CopyText(w, "```\r\n" + FullReport() + "```\r\n");
    util::Log(L"launcher", "feedback: issue klaargezet");
    DestroyWindow(w);
}

LRESULT CALLBACK FormProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            if (LOWORD(wp) == kSend) Send(w);
            if (LOWORD(wp) == kView && util::WriteTextFile(ReportPath(), FullReport()) && !Testing())
                ShellExecuteW(w, L"open", ReportPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (LOWORD(wp) == IDCANCEL) DestroyWindow(w);
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

}  // namespace

std::string Redact(std::string text) {
    ReplaceWord(&text, EnvVar(L"USERNAME"));
    ReplaceWord(&text, EnvVar(L"COMPUTERNAME"));
    const std::string profile = EnvVar(L"USERPROFILE");
    ReplaceWord(&text, profile.substr(profile.find_last_of('\\') + 1));
    text = std::regex_replace(text, std::regex("(UserName|ComputerName): *[^\r\n]*"), "$1: <verborgen>");
    text = std::regex_replace(text, std::regex("\\b\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\b"), "<ip>");
    return std::regex_replace(text, std::regex("\\b7656\\d{13}\\b"), "<steam>");
}

int ShowForm(const std::wstring& version) {
    g_version = version;
    WNDCLASSW wc{};
    wc.lpfnWndProc = FormProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = L"swat4online_feedback";
    RegisterClassW(&wc);
    HDC screen = GetDC(nullptr);
    g_dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    const DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP;
    RECT r{0, 0, Px(520), Px(372)};
    AdjustWindowRect(&r, style, FALSE);
    const int width = r.right - r.left, height = r.bottom - r.top;
    HWND w = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"SWAT 4 feedback", style, (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
                             (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, nullptr, nullptr, wc.hInstance, nullptr);
    if (!w) return 1;
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
    HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
    auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD s, int id, int x, int y, int cw, int ch) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | s, Px(x), Px(y), Px(cw), Px(ch), w,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), wc.hInstance, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return c;
    };
    add(L"STATIC", L"Wat ging er mis, of wat kan beter?", 0, 0, 16, 14, 488, 20);
    HWND edit = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, kText, 16, 38, 488, 150);
    add(L"BUTTON", L"Logs meesturen", WS_TABSTOP | BS_AUTOCHECKBOX, kLogs, 16, 198, 300, 22);
    CheckDlgButton(w, kLogs, BST_CHECKED);
    add(L"STATIC",
        L"Je browser opent een ingevuld issue op GitHub. Dat issue is openbaar, en je verstuurt het daar zelf. Je hebt een "
        L"GitHub-account nodig.\r\n\r\nGebruikersnaam, pc-naam, IP-adressen en Steam-nummers worden uit de logs gehaald. Het volledige log "
        L"komt ook op je klembord; plak het in het issue als de logs erin zijn ingekort.",
        0, 0, 16, 226, 488, 100);
    add(L"BUTTON", L"Logs bekijken", WS_TABSTOP, kView, 16, 330, 120, 28);
    add(L"BUTTON", L"Annuleren", WS_TABSTOP, IDCANCEL, 264, 330, 110, 28);
    add(L"BUTTON", L"Issue klaarzetten", WS_TABSTOP | BS_DEFPUSHBUTTON, kSend, 384, 330, 120, 28);
    ShowWindow(w, SW_SHOW);
    SetForegroundWindow(w);
    SetFocus(edit);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(w, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    DeleteObject(font);
    return 0;
}

void AfterCrash(const std::wstring& system, const std::wstring& version) {
    for (const wchar_t* name : {L"\\Swat4X.log", L"\\Swat4.log"}) {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW((system + name).c_str(), GetFileExInfoStandard, &info)) continue;
        const std::string stamp = std::to_string(info.ftLastWriteTime.dwHighDateTime) + "-" + std::to_string(info.ftLastWriteTime.dwLowDateTime);
        const std::wstring seen = util::MyGamesDir() + L"\\feedback\\laatste-crash.txt";
        if (util::ReadTextFile(seen) == stamp) return;
        const std::string log = util::ReadTextFile(system + name);
        const size_t at = log.find("Critical: ");
        if (at == std::string::npos) return;
        util::WriteTextFile(seen, stamp);
        std::istringstream in(log.substr(at, 3000));
        for (std::string line; std::getline(in, line);)
            if (line.rfind("Critical: ", 0) == 0 && line.size() > 11) util::Log(L"crash", line.substr(10, line.find('\r') - 10));
        util::Log(L"launcher", "het spel is de vorige keer gestopt met een fout, zie crash.log");
        if (!Testing() && MessageBoxW(nullptr, L"SWAT 4 is de vorige keer gestopt met een fout.\n\nWil je dat melden? De logs gaan mee.",
                                      L"SWAT 4", MB_ICONQUESTION | MB_YESNO | MB_SETFOREGROUND) == IDYES)
            ShowForm(version);
        return;
    }
}

}  // namespace feedback
