// Keeps the game off the "communications" audio devices.
//
// The voice chat of The Stetchkov Syndicate (and speech recognition) open a microphone. When that ends up on
// the communications device, or on a fixed device number, Windows switches a Bluetooth headset to its
// hands-free mode: mono, telephone quality. Here every request goes to the default devices instead, the ones
// under Settings, Sound. If the default microphone is the headset, the headset is used, as Windows intends.
//
// Three routes lead to a device:
//   * MMDevAPI (DirectSound, WASAPI, SAPI and OpenAL all end here): the role eCommunications becomes eConsole.
//     The method lives in mmdevapi.dll, which is loaded later, so it is hooked as soon as the first
//     MMDeviceEnumerator exists: through CoCreateInstance(Ex), or else from a thread started here.
//   * waveInOpen: any microphone becomes WAVE_MAPPER, the default microphone.
//   * waveInOpen/waveOutOpen: the flag for the default communications device is dropped.
#include "audio.h"

#include <windows.h>

#include <mmdeviceapi.h>
#include <mmsystem.h>

#include <atomic>
#include <mutex>
#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

#ifndef WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE
#define WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE 0x0010
#endif

namespace audio {
namespace {

// ---- MMDevAPI ----------------------------------------------------------------------------
using GetDefaultFn = HRESULT(STDMETHODCALLTYPE*)(IMMDeviceEnumerator*, EDataFlow, ERole, IMMDevice**);
GetDefaultFn oGetDefault;
std::atomic<bool> g_enumHooked{false};
std::mutex g_enumLock;
std::atomic<bool> g_loggedRole{false};

HRESULT STDMETHODCALLTYPE hkGetDefault(IMMDeviceEnumerator* self, EDataFlow flow, ERole role, IMMDevice** out) {
    if (role == eCommunications) {
        if (!g_loggedRole.exchange(true))
            util::Log(L"mod", std::string("audio: communicatieapparaat gevraagd (") +
                                  (flow == eCapture ? "microfoon" : "geluid") + "), standaardapparaat gebruikt");
        role = eConsole;
    }
    return oGetDefault(self, flow, role, out);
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

using CoCreateFn = decltype(&CoCreateInstance);
using CoCreateExFn = decltype(&CoCreateInstanceEx);
CoCreateFn oCoCreate;
CoCreateExFn oCoCreateEx;

HRESULT WINAPI hkCoCreate(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID* out) {
    const HRESULT hr = oCoCreate(clsid, outer, ctx, iid, out);
    if (SUCCEEDED(hr) && !g_enumHooked && out && *out && IsEqualCLSID(clsid, __uuidof(MMDeviceEnumerator))) {
        IMMDeviceEnumerator* en = nullptr;
        if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(__uuidof(IMMDeviceEnumerator),
                                                                    reinterpret_cast<void**>(&en)))) {
            HookEnumerator(en);
            en->Release();
        }
    }
    return hr;
}

HRESULT WINAPI hkCoCreateEx(REFCLSID clsid, IUnknown* outer, DWORD ctx, COSERVERINFO* server, DWORD count,
                            MULTI_QI* results) {
    const HRESULT hr = oCoCreateEx(clsid, outer, ctx, server, count, results);
    if (SUCCEEDED(hr) && !g_enumHooked && results && IsEqualCLSID(clsid, __uuidof(MMDeviceEnumerator))) {
        for (DWORD i = 0; i < count; ++i) {
            if (FAILED(results[i].hr) || !results[i].pItf) continue;
            IMMDeviceEnumerator* en = nullptr;
            if (SUCCEEDED(results[i].pItf->QueryInterface(__uuidof(IMMDeviceEnumerator),
                                                          reinterpret_cast<void**>(&en)))) {
                HookEnumerator(en);
                en->Release();
                break;
            }
        }
    }
    return hr;
}

// Makes an enumerator once the process runs, for when the game reaches MMDevAPI without CoCreateInstance.
DWORD WINAPI HookLater(LPVOID) {
    if (g_enumHooked) return 0;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en)))) {
        HookEnumerator(en);
        en->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return 0;
}

// ---- winmm ---------------------------------------------------------------------------------
using WaveInOpenFn = decltype(&waveInOpen);
using WaveOutOpenFn = decltype(&waveOutOpen);
WaveInOpenFn oWaveInOpen;
WaveOutOpenFn oWaveOutOpen;

MMRESULT WINAPI hkWaveInOpen(LPHWAVEIN handle, UINT device, LPCWAVEFORMATEX format, DWORD_PTR callback,
                             DWORD_PTR instance, DWORD flags) {
    if (device != WAVE_MAPPER || (flags & WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE)) {
        util::Debug("audio: waveInOpen naar de standaardmicrofoon (was " + std::to_string(static_cast<int>(device)) +
                    ", vlaggen " + std::to_string(flags) + ")");
        device = WAVE_MAPPER;
        flags &= ~static_cast<DWORD>(WAVE_MAPPED | WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE);
    }
    return oWaveInOpen(handle, device, format, callback, instance, flags);
}

MMRESULT WINAPI hkWaveOutOpen(LPHWAVEOUT handle, UINT device, LPCWAVEFORMATEX format, DWORD_PTR callback,
                              DWORD_PTR instance, DWORD flags) {
    flags &= ~static_cast<DWORD>(WAVE_MAPPED_DEFAULT_COMMUNICATION_DEVICE);
    return oWaveOutOpen(handle, device, format, callback, instance, flags);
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
