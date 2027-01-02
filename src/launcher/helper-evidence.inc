// Included only by helper.cpp, after Pins and HelperPin. No network or test key discovery.
namespace evidence {
using std::string;
using J = swat_channel::json::J;
namespace d = swat_channel::detail;
constexpr DWORD maxList = 2*1024*1024, maxManifest = 65536;

bool Hex(const string& s, size_t length = 64) {
    return s.size() == length && s.find_first_not_of("0123456789abcdef") == s.npos;
}

// The global publisher emits compact, sorted UTF-8. Re-encode to reject partial
// parses, duplicate keys, alternate number syntax, escapes and trailing data.
void Quote(string& out, const string& value) {
    out += '"';
    for (unsigned char c : value) {
        switch (c) {
        case '\\': case '"': out += '\\'; out += c; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default: out += c < 32 ? '?' : char(c);
        }
    }
    out += '"';
}

bool Canonical(const J& j, string& out) {
    switch (j.t) {
    case J::Obj: {
        out += '{';
        string last;
        for (auto& kv : j.o) {
            if (kv.first <= last) return false;
            if (!last.empty()) out += ',';
            last = kv.first;
            Quote(out,last);
            out += ':';
            if (!Canonical(kv.second,out)) return false;
        }
        out += '}';
        return true;
    }
    case J::Arr:
        out += '[';
        for (auto& item : j.a) {
            if (&item != &j.a.front()) out += ',';
            if (!Canonical(item,out)) return false;
        }
        out += ']';
        return true;
    case J::Num:
        if (!(j.n >= 0 && j.n < 1e15)) return false;
        out += std::to_string(uint64_t(j.n));
        return true;
    case J::Bool: out += j.n ? "true" : "false"; return true;
    case J::Str: Quote(out,j.s); return true;
    default: return false;
    }
}

struct List {
    string wire, bodyHash, manifestHash;
    DWORD manifestSize = 0;
    HelperPin pin{};
    d::Version version{};
    bool selected = false;
};

bool Select(const J& root, List& list) {
    auto repos = root.Get("repos");
    auto tf = repos ? repos->Get("twofly") : nullptr;
    auto rows = tf ? tf->Get("releases") : nullptr;
    if (root.o.size()!=4 || !root.Get("format") || root.Get("format")->t!=J::Num || root.Get("format")->n!=1 ||
        root.GetStr("time").empty() || !rows || rows->a.empty() || tf->o.size()!=4 || tf->GetStr("checked").empty() ||
        !tf->Get("more") || tf->Get("more")->t!=J::Bool) return false;
    auto& p = list.pin;
    p.version = tf->GetStr("latest");
    if (!d::version(p.version,list.version)) return false;
    const J* target = nullptr;
    std::set<string> versions;
    for (auto& row : rows->a) {
        auto v = row.GetStr("version");
        d::Version parsed;
        // Global format 1 includes assets only on the latest release.
        bool current = v == p.version;
        if (row.o.size()!=(current ? 5 : 4) || !d::version(v,parsed) || parsed > list.version || !versions.insert(v).second ||
            row.GetStr("tag") != "v"+v || !row.Get("notes") || row.Get("notes")->t!=J::Str ||
            row.GetStr("time").empty() || (current && (!row.Get("assets") || row.Get("assets")->t!=J::Arr))) return false;
        if (v == p.version) target = &row;
    }
    if (!target || target->Get("assets")->a.size()!=2) return false;
    for (auto& asset : target->Get("assets")->a) {
        auto n = asset.Get("size");
        auto hash = asset.GetStr("sha256");
        if (asset.o.size()!=3 || !Hex(hash) || !n || n->t!=J::Num || n->n<1 || n->n>128*1024*1024) return false;
        if (asset.GetStr("name")=="TwoFly.exe") {
            p.sha = hash;
            p.size = DWORD(n->n);
        } else if (asset.GetStr("name")=="twofly-manifest.txt" && n->n<=maxManifest) {
            list.manifestHash = hash;
            list.manifestSize = DWORD(n->n);
        } else return false;
    }
    return p.size && list.manifestSize;
}

bool Open(const string& wire, const string& key, List& list) {
    if (wire.size()<=139 || wire.size()>maxList || wire.compare(0,10,"updates 1 ") || wire[138]!='\n' ||
        !Hex(wire.substr(10,128),128)) return false;
    string body = wire.substr(139), encoded;
    J j;
    if (!d::SignatureOk(wire.substr(10,128),body.data(),body.size(),key) ||
        !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,body.data(),int(body.size()),nullptr,0) ||
        !swat_channel::json::ParseJson(body,&j) || !Canonical(j,encoded) || encoded!=body) return false;
    auto serial = j.Get("serial");
    if (!serial || serial->t!=J::Num || serial->n<1) return false;
    list.pin.serial = uint64_t(serial->n);
    list.wire = wire;
    list.bodyHash = d::sha(body);
    list.selected = Select(j,list);
    return Hex(list.bodyHash);
}

bool Matches(const List& list, const string& text) {
    return list.selected && text.size()==list.manifestSize && d::sha(text)==list.manifestHash;
}

std::optional<HelperPin> Manifest(const List& list, const string& text) {
    if (!Matches(list,text)) return {};
    auto pin = list.pin;
    pin.role = "TwoFly:TF-SWAT-H1";
    string prefix = "version "+pin.version+"\nlauncher "+pin.version+" "+pin.sha+" "+std::to_string(pin.size)+
                    " TwoFly.exe\nhelper "+pin.role+" public ";
    if (text.size()!=prefix.size()+65 || text.compare(0,prefix.size(),prefix) || text.back()!='\n') return {};
    pin.leaf = text.substr(prefix.size(),64);
    if (!Hex(pin.leaf)) return {};
    return pin;
}

bool Same(const List& a, const List& b) {
    return a.selected && b.selected && a.version == b.version && a.pin.sha == b.pin.sha &&
           a.pin.size == b.pin.size && a.manifestHash == b.manifestHash && a.manifestSize == b.manifestSize;
}

// A fresh directory is the only bootstrap. Missing/corrupt state in an existing
// directory is not an invitation to trust incoming data as a new floor.
bool PrivateDirectory(Pins& pins, const wstring& dir, bool& fresh) {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    pins.keep(token);
    DWORD size = 0;
    GetTokenInformation(token,TokenUser,nullptr,0,&size);
    std::vector<BYTE> buffer(size);
    if (!size || !GetTokenInformation(token,TokenUser,buffer.data(),size,&size)) return false;
    auto sid = reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid;
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(sid,&text)) return false;
    wstring sddl = wstring(L"O:")+text+L"D:P(A;OICI;FA;;;"+text+L")";
    LocalFree(text);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&sd,nullptr)) return false;
    SECURITY_ATTRIBUTES sa{sizeof(sa),sd,FALSE};
    fresh = CreateDirectoryW(dir.c_str(),&sa) != FALSE;
    DWORD error = GetLastError();
    LocalFree(sd);
    if (!fresh && error != ERROR_ALREADY_EXISTS) return false;
    auto h = pins.keep(CreateFileW(dir.c_str(),READ_CONTROL | FILE_READ_ATTRIBUTES,FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!h || !GetFileInformationByHandle(h,&info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    PSID owner = nullptr;
    PACL acl = nullptr;
    if (GetSecurityInfo(h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner,nullptr,&acl,nullptr,&sd)!=ERROR_SUCCESS) return false;
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    void* entry = nullptr;
    bool ok = owner && EqualSid(owner,sid) && GetSecurityDescriptorControl(sd,&control,&revision) &&
              (control & SE_DACL_PROTECTED) && acl && acl->AceCount==1 && GetAce(acl,0,&entry);
    if (ok) {
        auto ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
        ok = ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE && ace->Header.AceFlags==(OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE) &&
             ace->Mask==FILE_ALL_ACCESS && EqualSid(&ace->SidStart,sid);
    }
    LocalFree(sd);
    return ok;
}

struct Floor {
    List latest, peak;
    string manifest;
    bool denied = false;

    string encode() const {
        string data = denied ? "D" : "A";
        for (const string* part : {&latest.wire,&peak.wire,&manifest}) {
            DWORD n = DWORD(part->size());
            data.append(reinterpret_cast<const char*>(&n),sizeof(n));
            data += *part;
        }
        return d::sha(data)+data;
    }
    bool decode(const string& data,const string& key) {
        if (data.size()<77 || data.substr(0,64)!=d::sha(data.substr(64))) return false;
        denied = data[64]=='D';
        if (!denied && data[64]!='A') return false;
        size_t pos = 65;
        string a,b;
        for (string* part : {&a,&b,&manifest}) {
            DWORD n;
            if (data.size()-pos<sizeof(n)) return false;
            memcpy(&n,data.data()+pos,sizeof(n));
            pos += sizeof(n);
            if (n>data.size()-pos) return false;
            *part = data.substr(pos,n);
            pos += n;
        }
        if (pos!=data.size() || !Open(a,key,latest) || (!manifest.empty() && !Matches(latest,manifest))) return false;
        if (!b.empty() && (!Open(b,key,peak) || !peak.selected || peak.pin.serial>latest.pin.serial)) return false;
        return denied || Same(latest,peak);
    }
    bool advance(const List& next) {
        if (next.pin.serial < latest.pin.serial) return false;
        if (next.pin.serial == latest.pin.serial) {
            if (next.bodyHash != latest.bodyHash) denied = true;
            return true;
        }
        // A signed withdrawal or conflicting replacement cannot be undone by
        // merely refreshing the global serial. Require a higher helper version.
        if (next.selected && (!peak.selected || next.version > peak.version)) {
            peak = next;
            denied = false;
        } else if (!Same(next,peak)) denied = true;
        latest = next;
        manifest.clear();
        return true;
    }
};

// Unlike the download writer, a failed floor write is evidence. Never unlink
// an incomplete file: even zero bytes must block the next process.
bool WriteOnce(const wstring& path, const string& bytes) {
    HANDLE h = CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                           FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h,bytes.data(),DWORD(bytes.size()),&n,nullptr) && n==bytes.size() && FlushFileBuffers(h);
    return CloseHandle(h) && ok;
}

bool BeginChange(const wstring& pending, HANDLE lock, const List& next) {
    string record = std::to_string(next.pin.serial)+" "+next.bodyHash+"\n";
    if (WriteOnce(pending,record)) return true;
    // Directory creation of a new file can fail even while the existing
    // exclusive lock remains writable. Any nonempty lock is a permanent stop.
    DWORD n = 0;
    WriteFile(lock,record.data(),DWORD(record.size()),&n,nullptr);
    FlushFileBuffers(lock);
    return false;
}
} // namespace evidence

std::optional<HelperPin> ApprovedHelper(Pins& pins,const wstring& base,const std::string& key) {
    using namespace evidence;
    string raw, text;
    List next;
    auto list = pins.file(base+L"\\incoming\\list.json");
    if (!list || !d::read(list,maxList,raw) || !Open(raw,key,next)) return {};
    auto manifest = pins.file(base+L"\\incoming\\twofly-manifest.txt");
    bool matched = manifest && d::read(manifest,maxManifest,text) && Matches(next,text);
    auto dir = base+L"\\floor";
    bool fresh = false;
    if (!PrivateDirectory(pins,dir,fresh)) return {};
    auto lock = pins.keep(CreateFileW((dir+L"\\lock").c_str(),GENERIC_READ | GENERIC_WRITE,0,nullptr,
        fresh ? CREATE_NEW : OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!lock || !GetFileInformationByHandle(lock,&info) || info.nNumberOfLinks!=1 || info.nFileSizeHigh || info.nFileSizeLow ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    Floor floor;
    auto state = dir+L"\\state";
    auto tmp = dir+L"\\state.new";
    if (GetFileAttributesW(tmp.c_str())!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND) return {};
    auto pending = dir+L"\\pending";
    if (GetFileAttributesW(pending.c_str())!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND) return {};
    string prior;
    if (!fresh) {
        Pins read;
        auto h = read.file(state);
        if (!h || !d::read(h,2*maxList+maxManifest+77,prior) || !floor.decode(prior,key)) return {};
    }
    // Arm before applying any newer list, equal-serial conflict or completed
    // manifest. A clean identical replay need not write anything.
    if (next.pin.serial < floor.latest.pin.serial) return {};
    bool change = next.pin.serial != floor.latest.pin.serial || next.bodyHash != floor.latest.bodyHash ||
                  (matched && floor.manifest != text);
    if (change && !BeginChange(pending,lock,next)) return {};
    if (!floor.advance(next)) return {};
    if (matched && next.bodyHash==floor.latest.bodyHash) floor.manifest = text;
    auto bytes = floor.encode();
    if (bytes != prior) {
        if (!change || !WriteOnce(tmp,bytes) || !MoveFileExW(tmp.c_str(),state.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return {};
    }
    string saved;
    auto h = pins.file(state);
    if (!h || !d::read(h,DWORD(bytes.size()),saved) || saved!=bytes) return {};
    // Disarm only after write-through replacement and exact pinned readback.
    if (change && !DeleteFileW(pending.c_str())) return {};
    if (floor.denied || !matched) return {};
    return Manifest(next,text); // never authorize from the saved copy
}
