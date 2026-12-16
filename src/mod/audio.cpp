// Keeps the game off the "communications" audio devices.
//
// The voice chat of The Stetchkov Syndicate (and speech recognition) open a microphone. When that ends up on
// the communications device, or on a fixed device number, Windows switches a Bluetooth headset to its
// hands-free mode: mono, telephone quality. Here every request goes to the default devices instead, the ones
// under Settings, Sound. If the default microphone is the headset, the headset is used, as Windows intends.
//
// Routes to a device, all sent to the Windows default:
//   * MMDevAPI (DirectSound, WASAPI, SAPI and OpenAL all end here): the role eCommunications becomes eConsole.
//     The method lives in mmdevapi.dll, which is loaded later, so it is hooked as soon as the first
//     MMDeviceEnumerator exists: through CoCreateInstance(Ex), or else from a thread started here.
//   * waveInOpen/waveOutOpen: any device number becomes WAVE_MAPPER, without the communications flag.
//   * DirectSound(Capture)Create(8), and Initialize of DirectSound made through COM: a chosen device (such
//     as the voice device {DEF00002-...}) becomes the default device.
// Each choice is written to mod.log ("audio: ..."), with the default devices of Windows at the start.
#include "audio.h"

#include <windows.h>

#include <mmdeviceapi.h>
#include <objbase.h>
#include <mmsystem.h>
#include <dsound.h>

#include <atomic>
#include <mutex>
#include <set>
#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

#ifndef WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE
#define WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE 0x0010
#endif

namespace audio {
namespace {

// ---- logging -----------------------------------------------------------------------------
// Every distinct device choice is logged once, so a mod.log shows where sound and microphone go.
std::mutex g_noteLock;
std::set<std::string> g_noted;
void Note(const std::string& line) {
    {
        std::lock_guard<std::mutex> lock(g_noteLock);
        if (g_noted.size() >= 200 || !g_noted.insert(line).second) return;
    }
    util::Log(L"mod", "audio: " + line);
}

// PKEY_Device_FriendlyName, here so no extra library is needed.
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

std::string Name(IMMDevice* dev) {
    if (!dev) return "(geen)";
    std::string name = "(onbekend)";
    IPropertyStore* props = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            name = util::Narrow(v.pwszVal);
        PropVariantClear(&v);
        props->Release();
    }
    return name;
}

std::string GuidText(const GUID* g) {
    if (!g) return "standaard";
    wchar_t text[64] = {};
    StringFromGUID2(*g, text, 64);
    return util::Narrow(text);
}

const char* FlowText(EDataFlow flow) { return flow == eCapture ? "microfoon" : flow == eRender ? "geluid" : "alles"; }
const char* RoleText(ERole role) {
    return role == eCommunications ? "communicatie" : role == eMultimedia ? "multimedia" : "standaard";
}

// ---- MMDevAPI ----------------------------------------------------------------------------
using GetDefaultFn = HRESULT(STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, EDataFlow, ERole, IMMDevice**);
GetDefaultFn oGetDefault;
std::atomic<bool> g_enumHooked{false};
std::mutex g_enumLock;
thread_local bool t_inside = false;  // our own lookups are not logged

HRESULT STDMETHODCALLTYPE hkGetDefault(IMMDeviceEnumerator* self, EDataFlow flow, ERole role, IMMDevice** out) {
    const ERole asked = role;
    if (role == eCommunications) role = eConsole;
    const HRESULT hr = oGetDefault(self, flow, role, out);
    if (!t_inside) {
        t_inside = true;
        Note(std::string("MMDevAPI ") + FlowText(flow) + ", gevraagd " + RoleText(asked) + ", gegeven " +
             (SUCCEEDED(hr) && out ? Name(*out) : "fout " + std::to_string(hr)));
        t_inside = false;
    }
    return hr;
}

// Hooks GetDefaultAudioEndpoint through the vtable of an enumerator. All enumerators share the code.
void HookEnumerator(IMMDeviceEnumerator* en) {
    if (!en || g_enumHooked) return;
    std::lock_guard<std::mutex> lock(g_enumLock);
    if (g_enumHooked) return;
    void* target = (*reinterpret_cast<void***>(en))[4];  // IUnknown (3), EnumAudioEndpoints, GetDefaultAudioEndpoint
    if (MH_CreateHook(target, reinterpret_cast<void*>(&hkGetDefault), reinterpret_cast<void**>(&oGetDefault)) ==
            MH_OK &&
        MH_EnableHook(target) == MH_OK) {
        g_enumHooked = true;
        util::Debug("audio: MMDevAPI vastgehaakt");
    } else {
        util::Log(L"mod", "audio: MMDevAPI niet vastgehaakt");
    }
}

// DirectSound made through COM (CoCreateInstance, then Initialize with a device GUID, such as the voice device):
// Initialize gets no GUID, so the default device.
using InitFn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, const GUID*);
InitFn oDsInit, oDsCaptureInit;
std::mutex g_dsLock;

HRESULT STDMETHODCALLTYPE hkDsInit(IUnknown* self, const GUID* device) {
    const HRESULT hr = oDsInit(self, nullptr);
    Note("DirectSound (COM) gevraagd " + GuidText(device) + ", gegeven standaard" +
         (FAILED(hr) ? ", fout " + std::to_string(hr) : ""));
    return hr;
}
HRESULT STDMETHODCALLTYPE hkDsCaptureInit(IUnknown* self, const GUID* device) {
    const HRESULT hr = oDsCaptureInit(self, nullptr);
    Note("DirectSoundCapture (COM) gevraagd " + GuidText(device) + ", gegeven standaard" +
         (FAILED(hr) ? ", fout " + std::to_string(hr) : ""));
    return hr;
}

// The game's sound library hands DirectSound the window before there is one (0). DirectSound then refuses
// (E_INVALIDARG), and the game falls back to waveOut, which goes silent after a few blocks. The desktop window
// is a valid owner for that.
using CoopFn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, HWND, DWORD);
CoopFn oDsCoop;
HRESULT STDMETHODCALLTYPE hkDsCoop(IUnknown* self, HWND window, DWORD level) {
    const bool none = !window || !IsWindow(window);
    const HRESULT hr = oDsCoop(self, none ? GetDesktopWindow() : window, level);
    Note(std::string("DirectSound venster ") + (none ? "ontbrak, bureaublad gebruikt" : "ok") +
         (FAILED(hr) ? ", fout " + std::to_string(hr) : ""));
    return hr;
}

template <typename Fn>
void HookSlot(IUnknown* object, REFIID iid, size_t slot, void* detour, Fn* original) {
    IUnknown* itf = nullptr;
    if (!object || FAILED(object->QueryInterface(iid, reinterpret_cast<void**>(&itf)))) return;
    void* target = (*reinterpret_cast<void***>(itf))[slot];
    itf->Release();
    std::lock_guard<std::mutex> lock(g_dsLock);
    if (*original) return;
    if (MH_CreateHook(target, detour, reinterpret_cast<void**>(original)) != MH_OK || MH_EnableHook(target) != MH_OK)
        util::Log(L"mod", "audio: DirectSound (COM) niet vastgehaakt");
}

// Called for every object made through COM.
void Created(REFCLSID clsid, IUnknown* object) {
    if (!object) return;
    if (!g_enumHooked && IsEqualCLSID(clsid, __uuidof(MMDeviceEnumerator))) {
        IMMDeviceEnumerator* en = nullptr;
        if (SUCCEEDED(object->QueryInterface(__uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en)))) {
            HookEnumerator(en);
            en->Release();
        }
    } else if (!oDsInit && (IsEqualCLSID(clsid, CLSID_DirectSound) || IsEqualCLSID(clsid, CLSID_DirectSound8))) {
        // IUnknown (3), CreateSoundBuffer, GetCaps, DuplicateSoundBuffer, SetCooperativeLevel, Compact,
        // GetSpeakerConfig, SetSpeakerConfig, Initialize
        HookSlot(object, IID_IDirectSound, 6, reinterpret_cast<void*>(&hkDsCoop), &oDsCoop);
        HookSlot(object, IID_IDirectSound, 10, reinterpret_cast<void*>(&hkDsInit), &oDsInit);
    } else if (!oDsCaptureInit &&
               (IsEqualCLSID(clsid, CLSID_DirectSoundCapture) || IsEqualCLSID(clsid, CLSID_DirectSoundCapture8))) {
        // IUnknown (3), CreateCaptureBuffer, GetCaps, Initialize
        HookSlot(object, IID_IDirectSoundCapture, 5, reinterpret_cast<void*>(&hkDsCaptureInit),
                       &oDsCaptureInit);
    }
}

using CoCreateFn = decltype(&CoCreateInstance);
using CoCreateExFn = decltype(&CoCreateInstanceEx);
CoCreateFn oCoCreate;
CoCreateExFn oCoCreateEx;

HRESULT WINAPI hkCoCreate(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID* out) {
    const HRESULT hr = oCoCreate(clsid, outer, ctx, iid, out);
    if (SUCCEEDED(hr) && out) Created(clsid, static_cast<IUnknown*>(*out));
    return hr;
}

HRESULT WINAPI hkCoCreateEx(REFCLSID clsid, IUnknown* outer, DWORD ctx, COSERVERINFO* server, DWORD count,
                            MULTI_QI* results) {
    const HRESULT hr = oCoCreateEx(clsid, outer, ctx, server, count, results);
    if (SUCCEEDED(hr) && results)
        for (DWORD i = 0; i < count; ++i)
            if (SUCCEEDED(results[i].hr) && results[i].pItf) {
                Created(clsid, results[i].pItf);
                break;
            }
    return hr;
}

// ---- winmm ---------------------------------------------------------------------------------
using WaveInOpenFn = decltype(&waveInOpen);
using WaveOutOpenFn = decltype(&waveOutOpen);
WaveInOpenFn oWaveInOpen;
WaveOutOpenFn oWaveOutOpen;

std::string WaveText(UINT device, DWORD flags) {
    return (device == WAVE_MAPPER ? std::string("standaard") : "nummer " + std::to_string(device)) +
           ((flags & WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE) ? " (communicatie)" : "");
}

MMRESULT WINAPI hkWaveInOpen(LPHWAVEIN handle, UINT device, LPCWAVEFORMATEX format, DWORD_PTR callback,
                             DWORD_PTR instance, DWORD flags) {
    if (!(flags & WAVE_FORMAT_QUERY)) Note("waveIn gevraagd " + WaveText(device, flags) + ", gegeven standaard");
    device = WAVE_MAPPER;
    flags &= ~static_cast<DWORD>(WAVE_MAPPED | WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE);
    return oWaveInOpen(handle, device, format, callback, instance, flags);
}

MMRESULT WINAPI hkWaveOutOpen(LPHWAVEOUT handle, UINT device, LPCWAVEFORMATEX format, DWORD_PTR callback,
                              DWORD_PTR instance, DWORD flags) {
    if (!(flags & WAVE_FORMAT_QUERY)) Note("waveOut gevraagd " + WaveText(device, flags) + ", gegeven standaard");
    device = WAVE_MAPPER;
    flags &= ~static_cast<DWORD>(WAVE_MAPPED | WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE);
    return oWaveOutOpen(handle, device, format, callback, instance, flags);
}

// ---- DirectSound ---------------------------------------------------------------------------
// A chosen device (a GUID from the device list, or the voice device) becomes the default device.
using DsCreateFn = HRESULT(WINAPI*)(const GUID*, void**, IUnknown*);
DsCreateFn oDsCreate, oDsCreate8, oDsCapture, oDsCapture8;

HRESULT DsCall(DsCreateFn original, const char* what, const GUID* device, void** out, IUnknown* outer) {
    const HRESULT hr = original(nullptr, out, outer);
    Note(std::string(what) + " gevraagd " + GuidText(device) + ", gegeven standaard" +
         (FAILED(hr) ? ", fout " + std::to_string(hr) : ""));
    return hr;
}
HRESULT WINAPI hkDsCreate(const GUID* g, void** o, IUnknown* u) { return DsCall(oDsCreate, "DirectSound", g, o, u); }
HRESULT WINAPI hkDsCreate8(const GUID* g, void** o, IUnknown* u) { return DsCall(oDsCreate8, "DirectSound8", g, o, u); }
HRESULT WINAPI hkDsCapture(const GUID* g, void** o, IUnknown* u) {
    return DsCall(oDsCapture, "DirectSoundCapture", g, o, u);
}
HRESULT WINAPI hkDsCapture8(const GUID* g, void** o, IUnknown* u) {
    return DsCall(oDsCapture8, "DirectSoundCapture8", g, o, u);
}

template <typename Fn>
bool HookNow(HMODULE dll, const char* name, Fn detour, Fn* original) {
    FARPROC target = dll ? GetProcAddress(dll, name) : nullptr;
    return target &&
           MH_CreateHook(reinterpret_cast<LPVOID>(target), reinterpret_cast<LPVOID>(detour),
                         reinterpret_cast<LPVOID*>(original)) == MH_OK &&
           MH_EnableHook(reinterpret_cast<LPVOID>(target)) == MH_OK;
}

// Runs once the process runs: hooks MMDevAPI and DirectSound (both loaded later by the game), and logs which
// devices Windows has as default.
DWORD WINAPI HookLater(LPVOID) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en)))) {
        HookEnumerator(en);
        if (oGetDefault) {
            t_inside = true;
            for (EDataFlow flow : {eRender, eCapture})
                for (ERole role : {eConsole, eCommunications}) {
                    IMMDevice* dev = nullptr;
                    const HRESULT hr = oGetDefault(en, flow, role, &dev);
                    util::Log(L"mod", std::string("audio: Windows ") + FlowText(flow) + " " + RoleText(role) + ": " +
                                          (SUCCEEDED(hr) ? Name(dev) : "(geen)"));
                    if (dev) dev->Release();
                }
            t_inside = false;
        }
        en->Release();
    }
    // Hook Initialize of DirectSound's COM objects before the game makes its own.
    for (const CLSID* clsid : {&CLSID_DirectSound, &CLSID_DirectSoundCapture}) {
        IUnknown* object = nullptr;
        if (SUCCEEDED(CoCreateInstance(*clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IUnknown,
                                       reinterpret_cast<void**>(&object)))) {
            Created(*clsid, object);
            object->Release();
        }
    }
    if (SUCCEEDED(init)) CoUninitialize();
    const HMODULE ds = LoadLibraryW(L"dsound.dll");
    const bool ok = HookNow(ds, "DirectSoundCreate", &hkDsCreate, &oDsCreate) &
                    HookNow(ds, "DirectSoundCreate8", &hkDsCreate8, &oDsCreate8) &
                    HookNow(ds, "DirectSoundCaptureCreate", &hkDsCapture, &oDsCapture) &
                    HookNow(ds, "DirectSoundCaptureCreate8", &hkDsCapture8, &oDsCapture8);
    if (!ok) util::Log(L"mod", "audio: DirectSound niet vastgehaakt");
    return 0;
}

template <typename Fn>
bool Hook(HMODULE dll, const char* name, Fn detour, Fn* original) {
    FARPROC target = dll ? GetProcAddress(dll, name) : nullptr;
    return target && MH_CreateHook(reinterpret_cast<LPVOID>(target), reinterpret_cast<LPVOID>(detour),
                                   reinterpret_cast<LPVOID*>(original)) == MH_OK;
}

}  // namespace

void Install() {
    // combase holds the real CoCreateInstance; ole32 only forwards to it on current Windows.
    HMODULE com = GetModuleHandleW(L"combase.dll");
    if (!com) com = GetModuleHandleW(L"ole32.dll");
    const bool comOk = Hook(com, "CoCreateInstance", &hkCoCreate, &oCoCreate) &
                       Hook(com, "CoCreateInstanceEx", &hkCoCreateEx, &oCoCreateEx);
    // GetProcAddress follows winmm's forwarders to winmmbase.
    const HMODULE winmm = GetModuleHandleW(L"winmm.dll");
    const bool waveOk = Hook(winmm, "waveInOpen", &hkWaveInOpen, &oWaveInOpen) &
                        Hook(winmm, "waveOutOpen", &hkWaveOutOpen, &oWaveOutOpen);
    if (!comOk || !waveOk) util::Log(L"mod", "audio: niet alle functies gevonden");
    // Threads started here run once the loader is done, well before the game opens any sound.
    CloseHandle(CreateThread(nullptr, 0, HookLater, nullptr, 0, nullptr));
}

}  // namespace audio
