// Disposable, isolated working directory only. IPC stand-in is this very test,
// never the registered helper. No discovery, resolver or transaction calls.
// Fault injection only in the isolated helper-test translation unit. Real
// filesystem and process boundaries; only the selected operation fails.
#include <windows.h>
#include <string>
namespace fault {
std::wstring mode;
HANDLE stage = INVALID_HANDLE_VALUE, marker = INVALID_HANDLE_VALUE;
bool hit = false;
bool fail(const wchar_t* name) {
    if (mode != name) return false;
    hit = true;
    SetLastError(ERROR_WRITE_FAULT);
    return true;
}
HANDLE create(LPCWSTR path,DWORD access,DWORD share,LPSECURITY_ATTRIBUTES sa,DWORD how,DWORD flags,HANDLE tpl) {
    std::wstring name(path);
    name = name.substr(name.find_last_of(L'\\')+1);
    bool s = how==CREATE_NEW && name==L"state.new", m = how==CREATE_NEW && name==L"pending";
    if ((s && fail(L"create")) || (m && fail(L"marker-create"))) return INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileW(path,access,share,sa,how,flags,tpl);
    if (s) stage = h;
    if (m) marker = h;
    return h;
}
BOOL write(HANDLE h,LPCVOID data,DWORD n,LPDWORD done,LPOVERLAPPED ov) {
    if (h==stage && fail(L"write")) return FALSE;
    if (h==stage && fail(L"partial")) n /= 2;
    if (h==marker && h!=stage && fail(L"marker-write")) return FALSE;
    return WriteFile(h,data,n,done,ov);
}
BOOL flush(HANDLE h) {
    if ((h==stage && fail(L"flush")) || (h==marker && h!=stage && fail(L"marker-flush"))) return FALSE;
    return FlushFileBuffers(h);
}
BOOL move(LPCWSTR from,LPCWSTR to,DWORD flags) {
    return !fail(L"replace") && MoveFileExW(from,to,flags);
}
BOOL remove(LPCWSTR path) {
    if (std::wstring(path).find(L"\\pending")!=std::wstring::npos && fail(L"marker-clear")) return FALSE;
    return DeleteFileW(path);
}
}
#define CreateFileW ::fault::create
#define WriteFile ::fault::write
#define FlushFileBuffers ::fault::flush
#define MoveFileExW ::fault::move
#define DeleteFileW ::fault::remove
#include "../src/launcher/helper.cpp"
#undef CreateFileW
#undef WriteFile
#undef FlushFileBuffers
#undef MoveFileExW
#undef DeleteFileW
#include <fstream>
#include <iostream>
#define REQUIRE(x) do { if (!(x)) { std::cerr << "failed line " << __LINE__ << '\n'; return 1; } } while (0)
using namespace helper;

int wmain(int argc, wchar_t** argv) {
    Args join{L"--debug",L"--tss",L"--join-lan",L"127.0.0.1:4567"};
    if (argc == 6 && wstring(argv[1]) == L"--swat4-handoff-v1") {
        auto h = [&](int i) { return reinterpret_cast<HANDLE>(uintptr_t(std::stoull(argv[i]))); };
        REQUIRE(GetProcessId(h(2)) && !GetEnvironmentVariableW(L"SWAT4ONLINE_HOME",nullptr,0));
        wchar_t buf[513]; DWORD n = 0;
        REQUIRE(ReadFile(h(3),buf,sizeof(buf),&n,nullptr) && n <= 1024 && !(n%2));
        wstring got(buf,n/2);
        REQUIRE(!ReadFile(h(3),buf,sizeof(buf),&n,nullptr) && GetLastError() == ERROR_BROKEN_PIPE);
        if (got == Packet({},false)) return 4; // refuse
        if (got == Packet({},true)) {
            Sleep(300);
            REQUIRE(SetEvent(h(4)) && WaitForSingleObject(h(5),300) == WAIT_TIMEOUT);
            std::ofstream("inert") << "ok";
            return 0;
        }
        REQUIRE(got == Packet(join,false) && SetEvent(h(4)));
        REQUIRE(WaitForSingleObject(h(5),5000) == WAIT_OBJECT_0 && WaitForSingleObject(h(2),5000) == WAIT_OBJECT_0);
        DWORD rc = 1;
        REQUIRE(GetExitCodeProcess(h(2),&rc) && !rc);
        std::ofstream("resumed") << "ok";
        return 0;
    }
    if ((argc == 2 || argc == 3) && wstring(argv[1]) == L"evidence") {
        if (argc == 3) fault::mode = argv[2];
        wchar_t cwd[MAX_PATH]{};
        REQUIRE(GetCurrentDirectoryW(MAX_PATH,cwd) < MAX_PATH);
        std::string key;
        std::ifstream("pub") >> key;
        REQUIRE(key.size() == 128);
        Pins pins;
        auto base = wstring(cwd) + L"\\helper-v1";
        Pins production;
        REQUIRE(!ApprovedHelper(production,base,swat_channel::detail::kPublicKey));
        auto pin = ApprovedHelper(pins,base,key);
        if (argc == 3 && !fault::hit) return 8;
        if (!pin) return 7;
        REQUIRE(pin->role == "TwoFly:TF-SWAT-H1" && pin->leaf == std::string(64,'a'));
        REQUIRE(!DeleteFileW((base+L"\\incoming\\list.json").c_str()));
        REQUIRE(!DeleteFileW((base+L"\\incoming\\twofly-manifest.txt").c_str()));
        Pins contender;
        REQUIRE(!ApprovedHelper(contender,base,key));
        return 0;
    }
    REQUIRE(argc == 1);
    wchar_t path[MAX_PATH]{};
    REQUIRE(GetModuleFileNameW(nullptr,path,MAX_PATH) < MAX_PATH);
    auto dir = wstring(path).substr(0,wstring(path).find_last_of(L'\\'));
    auto game = dir + L"\\SWAT 4.exe";
    for (auto ed : {L"--original",L"--tss"}) {
        REQUIRE(Allowed({ed,L"--host-lan",L"coop",L"FoodWall",L"0",L"900",L"5",L"1"}));
        REQUIRE(Allowed({ed,L"--join-lan",L"127.0.0.1:1024"}));
        REQUIRE(!Allowed({ed,L"--join-lan",L"127.0.0.1:1024?extra"}));
        REQUIRE(!Allowed({ed,L"--host-lan",L"coop",L"..",L"0",L"900",L"5",L"1"}));
        REQUIRE(!Allowed({ed,L"--no-update"}));
    }
    REQUIRE(!Allowed({L"--debug",L"--debug"}) && !Allowed({L"--apply-update"}));
    constexpr wchar_t expected[] = L"TF-SWAT-H1\0update\0--debug\0--tss\0--join-lan\0" L"127.0.0.1:4567";
    REQUIRE(Packet(join,false) == wstring(expected,_countof(expected)));
    REQUIRE(GetFileAttributesW(L"SWAT 4.exe") == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
    REQUIRE(CreateDirectoryW(L"swat4-signed",nullptr));
    std::ofstream("SWAT 4.exe") << "dummy";
    { Pins p; REQUIRE(!Registered(p,dir,game)); }
    auto reg = [&](wstring v) { std::ofstream("swat4-signed/managed-v1",std::ios::binary).write((char*)v.data(),v.size()*2); };
    reg(game+L'\0');
    { Pins p; REQUIRE(!Registered(p,dir,game)); }
    reg(game);
    { Pins p; REQUIRE(Registered(p,dir,game)); REQUIRE(!DeleteFileW(L"swat4-signed/managed-v1")); }
    REQUIRE(CreateHardLinkW(L"alias",L"SWAT 4.exe",nullptr));
    { Pins p; REQUIRE(!Registered(p,dir,game)); }
    namespace trust = swat_channel::detail;
    constexpr char fixtureLeaf[] = "ec5b09cdb2877fa09b060985e8d0b4bdccf30d1287831afe86162a804e1aa9c4";

    { Pins p; auto file = p.file(path); REQUIRE(file && !trust::trusted(file,path,fixtureLeaf) && Marker(path)); }
    auto other = dir + L"\\publisher.dll";
    { Pins p; auto file = p.file(other); REQUIRE(file && trust::trusted(file,other,fixtureLeaf));
      REQUIRE(!trust::trusted(file,other,std::string(64,'0')) && !Marker(other)); }
    { Pins p; auto file = p.file(other); std::string bytes;
      REQUIRE(file && trust::read(file,16*1024*1024,bytes));
      HelperPin pin{"TwoFly:TF-SWAT-H1","fixture",1,DWORD(bytes.size()),trust::sha(bytes),fixtureLeaf};
      REQUIRE(!Authorized(p,other,pin)); // exact publisher DLL is not a helper
      REQUIRE(ExactBytes(p.file(other),pin));
      pin.size++;
      REQUIRE(!ExactBytes(p.file(other),pin));
      pin.size--; pin.sha[0] ^= 1;
      REQUIRE(!ExactBytes(p.file(other),pin)); }
    REQUIRE(!Exchange(path,Packet({},false),5000));
    REQUIRE(!Exchange(path,Packet({},true),50));
    REQUIRE(Exchange(path,Packet(join,false),5000));
    std::cout << "OK: grammar, registration, pins, publisher, marker, refusal, timeout, delegation\n";
}
