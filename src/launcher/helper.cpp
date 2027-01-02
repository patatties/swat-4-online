#include "helper.h"
#include "channel.h"
#include "../common/lan.h"
#include <shlobj.h>
#include <cstring>

namespace helper {
namespace {
using std::wstring;

bool Allowed(Args a) {
    if (!a.empty() && a.front() == L"--debug") a.erase(a.begin());
    if (a.empty() || (a.size() == 1 && a.front() == L"--swat4")) return true;
    if (a.front() != L"--original" && a.front() != L"--tss") return false;
    if (a.size() == 1) return true;
    if (a[1] == L"--join-lan") return lan::Launcher(a);
    if (a[1] != L"--host-lan" || a.size() < 8) return false;
    const bool coop = a[2] == L"coop";
    const char* mode = coop ? "COOP" : a[2] == L"barricade" ? "BarricadedSuspects" :
                       a[2] == L"vip" ? "VIPEscort" : a[2] == L"rapid" ? "RapidDeployment" : nullptr;
    auto listed = [&](int i, std::initializer_list<const wchar_t*> choices) {
        return std::find(choices.begin(), choices.end(), a[i]) != choices.end();
    };
    if (!mode || a.size() != (coop ? 8 : 9) ||
        !listed(3, {L"FoodWall", L"FairfaxResidence", L"ConvenienceStore", L"ABomb", L"AutoGarage", L"RedLibrary",
                    L"Casino", L"JewelryHeist", L"Tenement", L"Hospital", L"ArmsDeal", L"Hotel", L"DNA"}) ||
        !listed(4, {L"0", L"0.5", L"1"}) || !listed(5, {L"0", L"300", L"600", L"900", L"1800"}) ||
        !listed(6, {L"1", L"3", L"5", L"10"}) || !listed(7, {L"0", L"1"}) ||
        (!coop && !listed(8, {L"0", L"1"}))) return false;
    return true;
}

wstring Packet(const Args& args, bool recovery) {
    if (!Allowed(args)) return {};
    wstring data;
    auto add = [&](const wstring& field) { data += field; data += L'\0'; };
    add(L"TF-SWAT-H1");
    add(recovery ? L"recover" : L"update");
    for (auto& field : args) add(field);
    return data.size() <= 512 ? data : wstring{};
}

struct Pins {
    std::vector<HANDLE> handles;
    Pins() = default;
    Pins(const Pins&) = delete;
    ~Pins() { for (auto h : handles) CloseHandle(h); }
    HANDLE keep(HANDLE h) {
        if (!h || h == INVALID_HANDLE_VALUE) return nullptr;
        handles.push_back(h);
        return h;
    }
    HANDLE file(const wstring& path) {
        if (path.size() >= MAX_PATH || path.size() < 4 || path.substr(1,2) != L":\\" ||
            path.find(L':',2) != path.npos || GetDriveTypeW(path.substr(0,3).c_str()) != DRIVE_FIXED) return nullptr;
        for (size_t pos = 2;;) {
            pos = path.find(L'\\',pos+1);
            bool dir = pos != path.npos;
            HANDLE h = keep(CreateFileW(path.substr(0,pos).c_str(), dir ? FILE_READ_ATTRIBUTES : GENERIC_READ,
                FILE_SHARE_READ | (dir ? FILE_SHARE_WRITE : 0), nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | (dir ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            if (!h || !GetFileInformationByHandle(h,&info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != dir) return nullptr;
            if (dir) continue;
            wchar_t name[MAX_PATH+5]{};
            DWORD n = GetFinalPathNameByHandleW(h,name,_countof(name),0);
            return info.nNumberOfLinks == 1 && n && n < _countof(name) && L"\\\\?\\" + path == name ? h : nullptr;
        }
    }
};

bool Registered(Pins& pins, const wstring& dir, const wstring& exe) {
    if (exe.substr(exe.find_last_of(L'\\')+1) != L"SWAT 4.exe" || !pins.file(exe)) return false;
    HANDLE reg = pins.file(dir + L"\\swat4-signed\\managed-v1");
    wchar_t data[MAX_PATH]{};
    DWORD n = 0;
    return reg && ReadFile(reg,data,sizeof(data),&n,nullptr) && n == exe.size()*sizeof(wchar_t) &&
           !memcmp(data,exe.data(),n);
}

BOOL CALLBACK Language(HMODULE, LPCWSTR, LPCWSTR, WORD lang, LONG_PTR context) {
    auto& count = *reinterpret_cast<int*>(context);
    count += lang == 0 ? 1 : 2;
    return TRUE;
}

bool Marker(const wstring& path) {
    // Never run entry points or resolve imports for identity inspection.
    HMODULE image = LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!image) return false;
    constexpr char marker[] = "TwoFly:TF-SWAT-H1";
    int count = 0;
    auto id = MAKEINTRESOURCEW(4013);
    auto resource = FindResourceExW(image,RT_RCDATA,id,0);
    auto bytes = resource ? LoadResource(image,resource) : nullptr;
    auto ptr = bytes ? LockResource(bytes) : nullptr;
    bool ok = ptr && EnumResourceLanguagesExW(image,RT_RCDATA,id,Language,reinterpret_cast<LONG_PTR>(&count),
        RESOURCE_ENUM_LN,0) && count == 1 && SizeofResource(image,resource) == sizeof(marker)-1 &&
        !memcmp(ptr,marker,sizeof(marker)-1);
    FreeLibrary(image);
    return ok;
}

// Separate role, never derived from a SWAT release, local file or registration.
struct HelperPin {
    std::string role, version;
    uint64_t serial;
    DWORD size;
    std::string sha, leaf;
};

const HelperPin* ApprovedHelper() {
    // No independently approved TwoFly variant or persistent helper floor yet.
    // Remain disabled until BOTH are available in the trusted client.
    return nullptr;
}

bool ExactBytes(HANDLE file, const HelperPin& pin) {
    namespace trust = swat_channel::detail;
    std::string bytes;
    return file && pin.size && pin.size <= 128*1024*1024 && pin.sha.size() == 64 &&
           trust::read(file,pin.size,bytes) && bytes.size() == pin.size && trust::sha(bytes) == pin.sha;
}

bool Authorized(Pins& pins, const wstring& path, const HelperPin& pin) {
    if (pin.role != "TwoFly:TF-SWAT-H1" || pin.version.empty() || !pin.serial || pin.leaf.size() != 64) return false;
    auto file = pins.file(path);
    return ExactBytes(file,pin) && swat_channel::detail::trusted(file,path,pin.leaf) && Marker(path);
}

wstring Verified(Pins& pins, const wstring& exe) {
    const auto* pin = ApprovedHelper();
    if (!pin) return {};
    HANDLE token = nullptr;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return {};
    pins.keep(token);
    if (!GetTokenInformation(token,TokenElevation,&elevation,sizeof(elevation),&size) || elevation.TokenIsElevated)
        return {};
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DONT_VERIFY,nullptr,&local))) return {};
    wstring dir = wstring(local) + L"\\TwoFly";
    CoTaskMemFree(local);
    if (!_wcsicmp(exe.substr(0,exe.find_last_of(L'\\')).c_str(),dir.c_str()) || !Registered(pins,dir,exe))
        return {};
    auto path = dir + L"\\TwoFly.exe";
    return Authorized(pins,path,*pin) ? path : wstring{};
}

struct Attributes {
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};

bool Exchange(const wstring& path, const wstring& data, DWORD timeout) {
    if (data.empty() || data.size() > 512) return false;
    Pins pins;
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    HANDLE reader, writer;
    if (!CreatePipe(&reader,&writer,&sa,4096)) return false;
    pins.keep(reader);
    DWORD n = 0, size = DWORD(data.size()*sizeof(wchar_t));
    bool sent = WriteFile(writer,data.data(),size,&n,nullptr) && n == size;
    CloseHandle(writer);
    if (!sent) return false;
    HANDLE pass[] = {pins.keep(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,TRUE,GetCurrentProcessId())),
        reader,pins.keep(CreateEventW(&sa,TRUE,FALSE,nullptr)),pins.keep(CreateEventW(&sa,TRUE,FALSE,nullptr))};
    wstring cmd = L"\"" + path + L"\" --swat4-handoff-v1";
    for (auto h : pass) {
        if (!h) return false;
        cmd += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(h));
    }
    SIZE_T length = 0;
    InitializeProcThreadAttributeList(nullptr,1,0,&length);
    std::vector<BYTE> storage(length);
    Attributes attributes;
    auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!length || !InitializeProcThreadAttributeList(list,1,0,&length)) return false;
    attributes.list = list;
    if (!UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,pass,sizeof(pass),nullptr,nullptr)) return false;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = list;
    PROCESS_INFORMATION pi{};
    wchar_t windows[MAX_PATH]{};
    DWORD len = GetWindowsDirectoryW(windows,MAX_PATH);
    if (!len || len >= MAX_PATH) return false;
    wstring env = wstring(L"SystemRoot=") + windows + L'\0'; // plus implicit final NUL
    if (!CreateProcessW(path.c_str(),cmd.data(),nullptr,nullptr,TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,env.data(),
        path.substr(0,path.find_last_of(L'\\')).c_str(),&si.StartupInfo,&pi)) return false;
    CloseHandle(pi.hThread);
    HANDLE wait[] = {pins.keep(pi.hProcess),pass[2]};
    return WaitForMultipleObjects(2,wait,FALSE,timeout) == WAIT_OBJECT_0+1 &&
           WaitForSingleObject(pi.hProcess,0) == WAIT_TIMEOUT && SetEvent(pass[3]);
}
} // namespace

bool Available(const wstring& exe, const Args& args) {
    Pins pins;
    return Allowed(args) && !Verified(pins,exe).empty();
}

bool Request(const wstring& exe, const Args& args, bool recovery) {
    auto packet = Packet(args,recovery);
    if (packet.empty()) return false;
    Pins pins;
    auto path = Verified(pins,exe);
    return !path.empty() && Exchange(path,packet,5000);
}
} // namespace helper
