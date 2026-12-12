// Stand-in for the game: checks that files come from the .bin and that writes and registry
// values end up in My Games. Contains no game code.
#include <windows.h>
#include <cstdio>
#include <string>

static std::string Read(const char* p) {
    std::string s;
    if (FILE* f = fopen(p, "rb")) { char b[256]; size_t n; while ((n = fread(b, 1, 256, f)) > 0) s.append(b, n); fclose(f); }
    return s;
}
int main() {
    std::string out;
    auto check = [&](const char* name, bool ok) { out += std::string(ok ? "OK   " : "FAIL ") + name + "\n"; };
    check("lees uit bin", Read("..\\Maps\\test.s4m") == "kaartdata");
    { FILE* f = fopen("..\\Maps\\test.s4m", "rb"); bool ok = false;
      if (f) { char b[5] = {}; fseek(f, 5, SEEK_SET); fread(b, 1, 4, f); ok = std::string(b) == "data"; fclose(f); }
      check("seek in bin", ok); }
    { WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA("..\\Maps\\*.s4m", &fd);
      check("map doorzoeken", h != INVALID_HANDLE_VALUE && !_stricmp(fd.cFileName, "test.s4m")); if (h != INVALID_HANDLE_VALUE) FindClose(h); }
    { FILE* f = fopen("Swat4.ini", "ab"); if (f) { fputs("+extra", f); fclose(f); } check("ini aanvullen", Read("Swat4.ini") == "origineel+extra"); }
    { HKEY k; DWORD v = 42, t, n = 4, r = 0;
      RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Irrational Games\\SWAT 4 Probe", 0, 0, 0, KEY_ALL_ACCESS, 0, &k, 0);
      RegSetValueExA(k, "Getal", 0, REG_DWORD, (BYTE*)&v, 4); RegCloseKey(k);
      bool ok = RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Irrational Games\\SWAT 4 Probe", 0, KEY_READ, &k) == 0 &&
                RegQueryValueExA(k, "getal", 0, &t, (BYTE*)&r, &n) == 0 && r == 42;
      check("registry naar My Games", ok); }
    FILE* f = fopen("probe.log", "wb"); fputs(out.c_str(), f); fclose(f);
    return 0;
}
