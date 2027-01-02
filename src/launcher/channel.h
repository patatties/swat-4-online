#pragma once
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <array>
#include <optional>
#include <cstdint>
#include "channel_json.h"

namespace swat_channel {
using std::string;
enum class Status { ok, unreachable, integrity, state, io };
enum class Origin { r2, github };
using Paths=std::array<std::wstring,2>;
// Trusted client constants for first migration, never read from the index.
struct BridgePins { string version, launcher, dll, signer; };
struct Asset { uint32_t size; string sha256; };
struct Release {
    string version, bodyHash, signer;
    uint64_t serial;
    std::array<Asset,2> assets;
    Origin origin = Origin::r2;
};
struct Result { Status status; std::optional<Release> release; };
namespace detail {
inline constexpr char kAddress[] = "https://pub-6d88bf66a8a74ce9a05b48099553c365.r2.dev/";
// The other half is only on the PC that makes the releases.
inline constexpr char kPublicKey[] = "32a3d645d74101cfa100f4fd55c67a3ca9a30290baceace904590ab5bd858453922c042fdbd487bb6a402ba1cffed54eb8225924af4520872d1f02051fe3d412";

inline constexpr const char* names[]={"swat4-signed-launcher.exe","swat4-signed-mod.dll"};
inline bool hash(const char* data,size_t n,unsigned char* out){
    BCRYPT_ALG_HANDLE alg=nullptr;
    BCRYPT_HASH_HANDLE h=nullptr;
    if(n>0xffffffffu || BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)) return false;
    bool ok=!BCryptCreateHash(alg,&h,nullptr,0,nullptr,0,0) &&
        !BCryptHashData(h,(PUCHAR)data,(ULONG)n,0) && !BCryptFinishHash(h,out,32,0);
    if(h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg,0);
    return ok;
}
inline string sha(const string& data){
    unsigned char d[32]; string result;
    if(hash(data.data(),data.size(),d)) for(auto b:d){
        constexpr char hex[]="0123456789abcdef";
        result+=hex[b>>4]; result+=hex[b&15];
    }
    return result;
}
// Adapted from TwoFly src/updates.cpp (same P-256 pin as SWAT updatelist.h).
inline bool Unhex(const std::string& s, size_t bytes, unsigned char* out) {
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    if (s.size() != bytes * 2) return false;
    for (size_t i = 0; i < bytes; ++i) {
        const int a = digit(s[i * 2]), b = digit(s[i * 2 + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (unsigned char)(a << 4 | b);
    }
    return true;
}

// Windows' own code; Wine has it as well, from the same library that it needs for https.
inline bool SignatureOk(const std::string& hex, const char* data, size_t size, const std::string& publicKey) {
    struct {
        BCRYPT_ECCKEY_BLOB head;
        unsigned char xy[64];
    } blob{{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}, {}};
    unsigned char sig[64], digest[32];
    if (!Unhex(hex, 64, sig) || !Unhex(publicKey, 64, blob.xy)) return false;
    if (!hash(data,size,digest)) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    LONG status = BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    if (status == 0) status = BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, (PUCHAR)&blob, sizeof blob, 0);
    if (status == 0) {
        status = BCryptVerifySignature(key, nullptr, digest, sizeof digest, sig, sizeof sig, 0);
    }
    if (key) BCryptDestroyKey(key);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return status == 0;
}

using Version=std::array<int,3>;
inline bool version(const string& text,Version& out){
    size_t i=0;
    for(int k=0;k<3;k++){
        if(k && (i==text.size() || text[i++]!='.')) return false;
        auto start=i; out[k]=0;
        while(i<text.size() && text[i]>='0' && text[i]<='9'){
            if(i-start>=6) return false;
            out[k]=10*out[k]+text[i++]-'0';
        }
        if(i==start || (i-start>1 && text[start]=='0')) return false;
    }
    return i==text.size();
}
inline std::optional<Release> parse(const string& wire,const string& key,const string& local,bool stateOnly=false){
    if(wire.size()<=139 || wire.size()>65536 || wire.compare(0,10,"updates 1 ") || wire[138]!='\n') return {};
    string body=wire.substr(139);
    if(!SignatureOk(wire.substr(10,128),body.data(),body.size(),key)) return {};
    json::J j;
    if(!json::ParseJson(body,&j)) return {};
    auto s=j.Get("serial"), repos=j.Get("repos");
    auto e=repos?repos->Get("swat4-signed"):nullptr;
    auto rows=e?e->Get("releases"):nullptr;
    if(!s || !(s->n>=1 && s->n<1e15) || !rows || rows->a.size()!=1) return {};
    auto a=rows->a.front().Get("assets");
    if(!a || a->a.size()!=2) return {};
    Release r{}; r.serial=uint64_t(s->n); r.version=e->GetStr("latest");
    Version target,installed;
    if(!version(r.version,target) || target<Version{0,1,13} || !version(local,installed) || target<installed) return {};
    // Re-encode only validated digits and lowercase hex, never arbitrary strings.
    // Exact equality rejects duplicates, coercions, extraneous fields and trailing bytes.
    const auto& row=rows->a.front();
    const bool legacy=stateOnly && j.Get("format") && j.Get("format")->n==1;
    r.signer=row.GetStr("signer");
    unsigned char tmpSigner[32];
    if(!legacy && !Unhex(r.signer,32,tmpSigner)) return {};
    string canonical=string(legacy?R"({"format":1,)":R"({"format":2,)")+R"("repos":{"swat4-signed":{"latest":")"+r.version+R"(","releases":[{)";
    canonical+=R"("assets":[)";
    for(int i=0;i<2;++i){
        auto& item=a->a[i]; auto size=item.Get("size");
        auto& f=r.assets[i]; f.sha256=item.GetStr("sha256"); unsigned char tmp[32];
        if(!size || !(size->n>=1 && size->n<=67108864) || !Unhex(f.sha256,32,tmp)) return {};
        f.size=uint32_t(size->n);
        if(i) canonical+=',';
        canonical+=string(R"({"name":")")+names[i]+R"(","sha256":")"+f.sha256+R"(","size":)"+std::to_string(f.size)+"}";
    }
    canonical+=']';
    if(!legacy) canonical+=R"(,"signer":")"+r.signer+'"';
    canonical+=R"(,"tag":"swat4-signed-v)"+r.version+R"(","version":")"+r.version+R"("}]}},"serial":)"+std::to_string(r.serial)+"}";
    r.bodyHash=sha(body);
    if(body!=canonical || r.bodyHash.empty()) return {};
    return r;
}

struct File {
    HANDLE h;
    explicit File(HANDLE file):h(file){}
    File(const File&)=delete;
    ~File(){close();}
    void close(){if(h!=INVALID_HANDLE_VALUE) CloseHandle(h);h=INVALID_HANDLE_VALUE;}
    explicit operator bool() const {return h!=INVALID_HANDLE_VALUE;}
};
inline bool read(HANDLE f,DWORD cap,string& bytes){
    LARGE_INTEGER n{}; DWORD done=0;
    if(!GetFileSizeEx(f,&n) || n.QuadPart<=0 || n.QuadPart>cap) return false;
    bytes.resize(size_t(n.QuadPart));
    return ReadFile(f,bytes.data(),DWORD(bytes.size()),&done,nullptr) && done==bytes.size();
}
inline bool create(const std::wstring& path,const string& bytes){
    File f(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!f) return false;
    DWORD done=0;
    if(WriteFile(f.h,bytes.data(),DWORD(bytes.size()),&done,nullptr) && done==bytes.size() && FlushFileBuffers(f.h)) return true;
    f.close(); DeleteFileW(path.c_str()); return false;
}
// Keep the signed evidence, not just an unverified decimal serial.
inline Status accept(const std::wstring& dir,const Release& r,const string& key,const string* wire){
    if(dir.empty()) return Status::state;
    auto path=dir+L"\\swat4-signed.state";
    File lock(CreateFileW((path+L".lock").c_str(),GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!lock) return Status::state;
    File last(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(last){
        string data;
        if(!read(last.h,65536,data)) return Status::state;
        auto prev=parse(data,key,"0.1.13",true);
        if(!prev) return Status::state;
        if(prev->serial==r.serial){
            if(r.signer.empty() || prev->signer!=r.signer || prev->bodyHash!=r.bodyHash || prev->version!=r.version) return Status::integrity;
            for(int i=0;i<2;++i) if(prev->assets[i].sha256!=r.assets[i].sha256 || prev->assets[i].size!=r.assets[i].size) return Status::integrity;
            return Status::ok;
        }
        if(prev->version==r.version || prev->serial>r.serial || !wire || !parse(*wire,key,prev->version)) return Status::integrity;
        last.close();
    }else if(GetLastError()!=ERROR_FILE_NOT_FOUND || !wire) return Status::state;
    auto tmp=path+L".new";
    if(!create(tmp,*wire)) return Status::state;
    if(MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return Status::ok;
    DeleteFileW(tmp.c_str());return Status::state;
}
inline constexpr char gh[]="https://github.com/patatties/swat-4-online/releases/download/swat4-signed-";
struct Reply {Status status; string bytes;};
template<class Get> inline Reply request(Get& get,Origin& origin,const string& r2,const string& github,size_t cap){
    if(origin==Origin::r2){
        auto reply=get(kAddress+r2,cap);
        if(reply.status!=Status::unreachable) return reply;
        if(!reply.bytes.empty()) return {Status::integrity,{}};
        origin=Origin::github;
    }
    auto reply=get(gh+github,cap);
    if(reply.status==Status::unreachable && !reply.bytes.empty()) return {Status::integrity,{}};
    return reply;
}
template<class Get> inline Result resolve(Get get,const string& key,const std::wstring& dir,const string& local,const BridgePins* bridge=nullptr){
    Version installed{};
    if(!version(local,installed) || (installed<Version{0,1,13} && !bridge)) return {Status::integrity,{}};
    Origin origin=Origin::r2;
    auto response=request(get,origin,"channels/swat4-signed/list.json","index/swat4-signed-list.json",65536);
    if(response.status!=Status::ok) return {response.status,{}};
    auto r=parse(response.bytes,key,local);
    if(!r) return {Status::integrity,{}};
    if(bridge && (r->version!=bridge->version || r->signer!=bridge->signer ||
                  r->assets[0].sha256!=bridge->launcher || r->assets[1].sha256!=bridge->dll))
        return {Status::integrity,{}};
    r->origin=origin;
    auto st=accept(dir,*r,key,&response.bytes);
    return {st,st==Status::ok?r:std::nullopt};
}

inline constexpr char subjectDER[]="b2818d6a739b738ea9e65849be5299ddd6da232ccff23e3b41f7616d86af9eb2";
inline bool policyOk(CRYPT_PROVIDER_SGNR* signer,CRYPT_PROVIDER_SGNR* stamp,const string& pin,const string& expectedSubject){
    if(signer && !signer->dwError && signer->csCertChain && stamp && !stamp->dwError && stamp->csCertChain &&
       stamp->pasCertChain[0].pCert && !stamp->pasCertChain[0].dwError){
        auto cert=signer->pasCertChain[0].pCert;
        const auto timeCert=stamp->pasCertChain[0].pCert;
        const auto validChain=[](CRYPT_PROVIDER_SGNR* s){
            return s->pChainContext && s->pChainContext->TrustStatus.dwErrorStatus==CERT_TRUST_NO_ERROR;
        };
        return cert && validChain(signer) && validChain(stamp) && !signer->pasCertChain[0].dwError &&
           !CertVerifyTimeValidity(&signer->sftVerifyAsOf,cert->pCertInfo) &&
           !CertVerifyTimeValidity(&signer->sftVerifyAsOf,timeCert->pCertInfo) &&
           sha(string((const char*)cert->pCertInfo->Subject.pbData,cert->pCertInfo->Subject.cbData))==expectedSubject &&
           pin.size()==64 && sha(string((const char*)cert->pbCertEncoded,cert->cbCertEncoded))==pin;
    }
    return false;
}
inline bool trusted(HANDLE f,const std::wstring& path,const string& pin){
    WINTRUST_FILE_INFO file{};file.cbStruct=sizeof(file);file.pcwszFilePath=path.c_str();file.hFile=f;
    WINTRUST_DATA data{};data.cbStruct=sizeof(data);data.dwUIChoice=WTD_UI_NONE;
    data.fdwRevocationChecks=WTD_REVOKE_NONE;data.dwProvFlags=WTD_CACHE_ONLY_URL_RETRIEVAL;
    data.dwUnionChoice=WTD_CHOICE_FILE;data.pFile=&file;data.dwStateAction=WTD_STATEACTION_VERIFY;
    GUID policy=WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool ok=false;
    if(WinVerifyTrust((HWND)INVALID_HANDLE_VALUE,&policy,&data)==ERROR_SUCCESS){
        auto provider=WTHelperProvDataFromStateData(data.hWVTStateData);
        auto signer=provider?WTHelperGetProvSignerFromChain(provider,0,FALSE,0):nullptr;
        auto stamp=signer && signer->csCounterSigners?WTHelperGetProvSignerFromChain(provider,0,TRUE,0):nullptr;
        ok=policyOk(signer,stamp,pin,subjectDER);
    }
    data.dwStateAction=WTD_STATEACTION_CLOSE;WinVerifyTrust((HWND)INVALID_HANDLE_VALUE,&policy,&data);
    return ok;
}
inline bool verify(const Paths& paths,const Release& release,const string& pin){
    for(int i=0;i<2;++i){
        File file(CreateFileW(paths[i].c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        const auto& a=release.assets[i]; string bytes;
        if(!file || !read(file.h,a.size,bytes) || bytes.size()!=a.size || sha(bytes)!=a.sha256 || !trusted(file.h,paths[i],pin)) return false;
    }
    return true;
}
template<class Get> inline Status fetch(Get get,const string& key,const std::wstring& dir,const Release& r,const Paths& paths){
    auto st=accept(dir,r,key,nullptr);
    if(st!=Status::ok) return st;
    struct Cleanup {
        const Paths& paths;int created=0;
        ~Cleanup(){while(created>0) DeleteFileW(paths[--created].c_str());}
    } cleanup{paths};
    for(int i=0;i<2;++i){
        Origin origin=r.origin;
        const auto& a=r.assets[i];
        auto tail=r.version+"/"+names[i];
        auto reply=request(get,origin,"r/swat4-signed/"+tail,"v"+tail,a.size);
        if(reply.status!=Status::ok) return reply.status;
        if(reply.bytes.size()!=a.size || sha(reply.bytes)!=a.sha256) return Status::integrity;
        if(!create(paths[i],reply.bytes)) return Status::io;
        ++cleanup.created;
    }
    if(!verify(paths,r,r.signer)) return Status::integrity;
    st=accept(dir,r,key,nullptr);
    if(st==Status::ok) cleanup.created=0;
    return st;
}
inline Status classify(DWORD error,bool answered){
    if(!answered && (error==ERROR_WINHTTP_TIMEOUT || error==ERROR_WINHTTP_CANNOT_CONNECT || error==ERROR_WINHTTP_NAME_NOT_RESOLVED)) return Status::unreachable;
    return Status::integrity;
}
inline bool allowed(const string& url,bool redirected){
    if(url.size()>8192) return false;
    for(unsigned char c:url) if(c<33 || c>126 || c=='\\' || c=='#') return false;
    if(redirected) return url.rfind("https://release-assets.githubusercontent.com/",0)==0;
    return url.rfind(gh,0)==0 || url.rfind(kAddress,0)==0;
}

struct Internet {
    HINTERNET h;
    explicit Internet(HINTERNET p):h(p){}
    Internet(const Internet&)=delete;
    ~Internet(){if(h) WinHttpCloseHandle(h);}
};
// Synchronous requests only. Once any response is observed a timeout cannot
// authorize a second origin, even for an intermediate HTTP response.
inline void CALLBACK observe(HINTERNET,DWORD_PTR context,DWORD event,void* info,DWORD length){
    if(context && (event==WINHTTP_CALLBACK_STATUS_INTERMEDIATE_RESPONSE ||
       (event==WINHTTP_CALLBACK_STATUS_RESPONSE_RECEIVED && length==sizeof(DWORD) && info && *static_cast<DWORD*>(info))))
        *reinterpret_cast<bool*>(context)=true;
}
inline Reply http(const string& initial,size_t cap){
    const Reply bad{Status::integrity,{}};
    if(!allowed(initial,false)) return bad;
    Internet session(WinHttpOpen(L"Channel/1",WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,0));
    if(!session.h || !WinHttpSetTimeouts(session.h,3500,3500,5000,8000)) return {Status::io,{}};
    string url=initial; bool answered=false;
    auto failed=[&](){return Reply{classify(GetLastError(),answered),{}};};
    for(int hop=0;hop<=1;++hop){
        if(!allowed(url,hop!=0)) return bad;
        auto split=url.find('/',8);
        std::wstring host(url.begin()+8,url.begin()+split),path(url.begin()+split,url.end());
        Internet conn(WinHttpConnect(session.h,host.c_str(),INTERNET_DEFAULT_HTTPS_PORT,0));
        if(!conn.h) return failed();
        Internet req(WinHttpOpenRequest(conn.h,L"GET",path.c_str(),nullptr,nullptr,nullptr,WINHTTP_FLAG_SECURE|WINHTTP_FLAG_ESCAPE_DISABLE));
        DWORD disable=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION;
        if(!req.h || !WinHttpSetOption(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)) ||
           WinHttpSetStatusCallback(req.h,observe,WINHTTP_CALLBACK_STATUS_RESPONSE_RECEIVED|WINHTTP_CALLBACK_STATUS_INTERMEDIATE_RESPONSE,0)==WINHTTP_INVALID_STATUS_CALLBACK) return {Status::io,{}};
        if(!WinHttpSendRequest(req.h,nullptr,0,nullptr,0,0,reinterpret_cast<DWORD_PTR>(&answered)) || !WinHttpReceiveResponse(req.h,nullptr)) return failed();
        answered=true;
        DWORD code=0,n=sizeof(code);
        if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&code,&n,nullptr)) return bad;
        if(!hop && initial.rfind(gh,0)==0 && (code==302 || code==307)){
            wchar_t location[8193];n=sizeof(location);
            if(!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_LOCATION,nullptr,location,&n,nullptr)) return bad;
            url.clear();
            for(DWORD i=0;i<n/sizeof(wchar_t);++i){if(location[i]>127) return bad;url+=char(location[i]);}
            continue;
        }
        if(code!=200) return bad;
        DWORD expected=0;n=sizeof(expected);
        bool known=!!WinHttpQueryHeaders(req.h,WINHTTP_QUERY_CONTENT_LENGTH|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&expected,&n,nullptr);
        if(known?(!expected || expected>cap):GetLastError()!=ERROR_WINHTTP_HEADER_NOT_FOUND) return bad;
        string body; char block[16384]; auto start=GetTickCount();
        for(;;){
            DWORD count=0;
            if(GetTickCount()-start>120000 || !WinHttpReadData(req.h,block,sizeof(block),&count) || body.size()+count>cap) return bad;
            if(!count) break;
            body.append(block,count);
        }
        if(body.empty() || (known && expected!=body.size())) return bad;
        return {Status::ok,std::move(body)};
    }
    return bad;
}
} // detail
inline Result resolveChannel(const std::wstring& dir,const string& local,const BridgePins* bridge=nullptr){
    return detail::resolve(detail::http,detail::kPublicKey,dir,local,bridge);
}
inline Status checkPair(const std::wstring& dir,const Release& release,const Paths& paths){
    auto status=detail::accept(dir,release,detail::kPublicKey,nullptr);
    if(status!=Status::ok) return status;
    return detail::verify(paths,release,release.signer)?Status::ok:Status::integrity;
}
inline Status fetchPair(const std::wstring& dir,const Release& release,const Paths& paths){
    return detail::fetch(detail::http,detail::kPublicKey,dir,release,paths);
}
} // swat_channel