// Background test mode (SWAT4ONLINE_TESTMODE=1).
//
// The launcher starts the game on its own invisible desktop. Here the mod makes sure nothing can
// reach the user's screen, mouse, speakers or network dialogs:
//   * the game refuses to run when it is on the user's own desktop after all;
//   * Direct3D 9 always gets a window, and display mode changes do nothing;
//   * the cursor is never moved or clipped, and the audio session is muted;
//   * listening sockets bind to 127.0.0.1, so the Windows firewall never asks anything.
// Scripts drive the game through <home>\test\cmd.txt (see tools\test.ps1).
#include "testmode.h"

#include <winsock2.h>
#include <windows.h>
#include <audiopolicy.h>
#include <d3d9.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <mmdeviceapi.h>

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace {

std::wstring g_testDir;
HWND g_window = nullptr;  // the window Direct3D draws in
std::mutex g_shotLock;
std::wstring g_shot;  // file name of a requested screenshot

// ---- cursor, display, sound, network --------------------------------------------------
decltype(&ClipCursor) oClipCursor;
decltype(&SetCursorPos) oSetCursorPos;
decltype(&GetCursorPos) oGetCursorPos;
decltype(&GetForegroundWindow) oGetForegroundWindow;
decltype(&ChangeDisplaySettingsA) oChangeA;
decltype(&ChangeDisplaySettingsW) oChangeW;
decltype(&ChangeDisplaySettingsExA) oChangeExA;
decltype(&ChangeDisplaySettingsExW) oChangeExW;
decltype(&bind) oBind;

POINT g_cursor{400, 300};  // the test's own cursor, in screen coordinates

BOOL WINAPI NoClip(const RECT*) { return TRUE; }
BOOL WINAPI FakeSetCursorPos(int x, int y) {
    g_cursor = {x, y};
    return TRUE;
}
BOOL WINAPI FakeGetCursorPos(LPPOINT p) {
    if (!p) return FALSE;
    *p = g_cursor;
    return TRUE;
}
// An inactive desktop has no foreground window; the game would think it lost focus.
HWND WINAPI FakeForeground() {
    HWND w = oGetForegroundWindow();
    return w ? w : g_window;
}
decltype(&mouse_event) oMouseEvent;
decltype(&SendInput) oSendInput;
void WINAPI NoMouseEvent(DWORD, DWORD, DWORD, DWORD, ULONG_PTR) {}
UINT WINAPI NoSendInput(UINT n, LPINPUT, int) { return n; }
// Two games on one pc test a network game; unnamed mutexes keep them from seeing each other.
decltype(&CreateMutexA) oCreateMutexA;
decltype(&CreateMutexW) oCreateMutexW;
HANDLE WINAPI OwnMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCSTR) { return oCreateMutexA(sa, owner, nullptr); }
HANDLE WINAPI OwnMutexW(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCWSTR) { return oCreateMutexW(sa, owner, nullptr); }
LONG WINAPI NoChangeA(DEVMODEA*, DWORD) { return DISP_CHANGE_SUCCESSFUL; }
LONG WINAPI NoChangeW(DEVMODEW*, DWORD) { return DISP_CHANGE_SUCCESSFUL; }
LONG WINAPI NoChangeExA(LPCSTR, DEVMODEA*, HWND, DWORD, LPVOID) { return DISP_CHANGE_SUCCESSFUL; }
LONG WINAPI NoChangeExW(LPCWSTR, DEVMODEW*, HWND, DWORD, LPVOID) { return DISP_CHANGE_SUCCESSFUL; }

int WSAAPI LoopbackBind(SOCKET s, const sockaddr* addr, int len) {
    if (addr && addr->sa_family == AF_INET && len >= static_cast<int>(sizeof(sockaddr_in))) {
        sockaddr_in a = *reinterpret_cast<const sockaddr_in*>(addr);
        a.sin_addr.s_addr = 0x0100007F;  // 127.0.0.1
        return oBind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    }
    return oBind(s, addr, len);
}

DWORD WINAPI MuteLoop(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;; Sleep(200)) {
        IMMDeviceEnumerator* en = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(&en))))
            continue;
        IMMDevice* dev = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
            IAudioSessionManager* mgr = nullptr;
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(&mgr)))) {
                ISimpleAudioVolume* vol = nullptr;
                if (SUCCEEDED(mgr->GetSimpleAudioVolume(nullptr, FALSE, &vol))) {
                    vol->SetMute(TRUE, nullptr);
                    vol->Release();
                }
                mgr->Release();
            }
            dev->Release();
        }
        en->Release();
    }
}

// ---- Direct3D 9 -----------------------------------------------------------------------
using CreateFn = IDirect3D9*(WINAPI*)(UINT);
using CreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
                                                   IDirect3DDevice9**);
using ResetFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
CreateFn oDirect3DCreate9;
CreateDeviceFn oCreateDevice;
ResetFn oReset;
PresentFn oPresent;
volatile LONG g_frames = 0;

void LogParams(const char* what, const D3DPRESENT_PARAMETERS* p, HRESULT hr) {
    char line[200];
    std::snprintf(line, sizeof(line), "testmodus: %s %ux%u formaat %d -> 0x%08lX", what, p->BackBufferWidth,
                  p->BackBufferHeight, p->BackBufferFormat, static_cast<unsigned long>(hr));
    util::Log(L"mod", line);
}

void ForceWindowed(D3DPRESENT_PARAMETERS* p, HWND focus) {
    if (!p->Windowed && p->BackBufferFormat != D3DFMT_A8R8G8B8) p->BackBufferFormat = D3DFMT_UNKNOWN;
    p->Windowed = TRUE;
    p->FullScreen_RefreshRateInHz = 0;
    p->PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    if (p->hDeviceWindow || focus) g_window = p->hDeviceWindow ? p->hDeviceWindow : focus;
}

bool SaveBackBuffer(IDirect3DDevice9* dev, const std::wstring& path) {
    IDirect3DSurface9 *back = nullptr, *plain = nullptr, *sys = nullptr;
    bool ok = false;
    D3DSURFACE_DESC d{};
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && SUCCEEDED(back->GetDesc(&d)) &&
        SUCCEEDED(dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &plain, nullptr)) &&
        SUCCEEDED(dev->StretchRect(back, nullptr, plain, nullptr, D3DTEXF_NONE)) &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(plain, sys)) &&
        (d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8)) {
        D3DLOCKED_RECT r{};
        if (SUCCEEDED(sys->LockRect(&r, nullptr, D3DLOCK_READONLY))) {
            const DWORD row = d.Width * 4;
            BITMAPFILEHEADER fh{};
            BITMAPINFOHEADER ih{};
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(fh) + sizeof(ih);
            fh.bfSize = fh.bfOffBits + row * d.Height;
            ih.biSize = sizeof(ih);
            ih.biWidth = static_cast<LONG>(d.Width);
            ih.biHeight = -static_cast<LONG>(d.Height);
            ih.biPlanes = 1;
            ih.biBitCount = 32;
            if (FILE* f = _wfopen((path + L".tmp").c_str(), L"wb")) {
                std::fwrite(&fh, sizeof(fh), 1, f);
                std::fwrite(&ih, sizeof(ih), 1, f);
                for (UINT y = 0; y < d.Height; ++y)
                    std::fwrite(static_cast<char*>(r.pBits) + static_cast<size_t>(y) * r.Pitch, row, 1, f);
                std::fclose(f);
                ok = MoveFileExW((path + L".tmp").c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
            }
            sys->UnlockRect();
        }
    }
    if (sys) sys->Release();
    if (plain) plain->Release();
    if (back) back->Release();
    return ok;
}

HRESULT STDMETHODCALLTYPE hkPresent(IDirect3DDevice9* dev, const RECT* s, const RECT* d, HWND w, const RGNDATA* r) {
    InterlockedIncrement(&g_frames);
    std::wstring shot;
    {
        std::lock_guard<std::mutex> lock(g_shotLock);
        shot.swap(g_shot);
    }
    if (!shot.empty())
        util::Log(L"mod", (SaveBackBuffer(dev, shot) ? "testmodus: afdruk " : "testmodus: afdruk mislukt ") +
                              util::Narrow(shot));
    return oPresent(dev, s, d, w, r);
}

HRESULT STDMETHODCALLTYPE hkReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* p) {
    ForceWindowed(p, nullptr);
    HRESULT hr = oReset(dev, p);
    LogParams("Reset", p, hr);
    return hr;
}

// Ex devices have no managed pool; dynamic resources in the default pool behave the same for the game.
void Unmanage(DWORD& usage, D3DPOOL& pool) {
    if (pool != D3DPOOL_MANAGED) return;
    pool = D3DPOOL_DEFAULT;
    usage |= D3DUSAGE_DYNAMIC;
}
using Dev = IDirect3DDevice9;
HRESULT(STDMETHODCALLTYPE* oCreateTexture)(Dev*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**, HANDLE*);
HRESULT(STDMETHODCALLTYPE* oCreateVolume)(Dev*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*);
HRESULT(STDMETHODCALLTYPE* oCreateCube)(Dev*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9**, HANDLE*);
HRESULT(STDMETHODCALLTYPE* oCreateVb)(Dev*, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
HRESULT(STDMETHODCALLTYPE* oCreateIb)(Dev*, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*);
HRESULT STDMETHODCALLTYPE hkCreateTexture(Dev* d, UINT w, UINT h, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DTexture9** o, HANDLE* s) {
    Unmanage(u, p);
    return oCreateTexture(d, w, h, l, u, f, p, o, s);
}
HRESULT STDMETHODCALLTYPE hkCreateVolume(Dev* d, UINT w, UINT h, UINT z, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DVolumeTexture9** o, HANDLE* s) {
    Unmanage(u, p);
    return oCreateVolume(d, w, h, z, l, u, f, p, o, s);
}
HRESULT STDMETHODCALLTYPE hkCreateCube(Dev* d, UINT e, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DCubeTexture9** o, HANDLE* s) {
    Unmanage(u, p);
    return oCreateCube(d, e, l, u, f, p, o, s);
}
HRESULT STDMETHODCALLTYPE hkCreateVb(Dev* d, UINT n, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer9** o, HANDLE* s) {
    Unmanage(u, p);
    return oCreateVb(d, n, u, fvf, p, o, s);
}
HRESULT STDMETHODCALLTYPE hkCreateIb(Dev* d, UINT n, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DIndexBuffer9** o, HANDLE* s) {
    Unmanage(u, p);
    return oCreateIb(d, n, u, f, p, o, s);
}

template <typename T>
void HookVtable(void* object, int slot, T detour, T* original) {
    void* target = (*reinterpret_cast<void***>(object))[slot];
    if (MH_CreateHook(target, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original)) == MH_OK)
        MH_EnableHook(target);
}

HRESULT STDMETHODCALLTYPE hkCreateDevice(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                         D3DPRESENT_PARAMETERS* p, IDirect3DDevice9** out) {
    ForceWindowed(p, focus);
    HRESULT hr = oCreateDevice(d3d, adapter, type, focus, flags, p, out);
    LogParams("CreateDevice", p, hr);
    if (SUCCEEDED(hr) && out && *out && !oReset) {
        HookVtable(*out, 16, &hkReset, &oReset);
        HookVtable(*out, 17, &hkPresent, &oPresent);
        HookVtable(*out, 23, &hkCreateTexture, &oCreateTexture);
        HookVtable(*out, 24, &hkCreateVolume, &oCreateVolume);
        HookVtable(*out, 25, &hkCreateCube, &oCreateCube);
        HookVtable(*out, 26, &hkCreateVb, &oCreateVb);
        HookVtable(*out, 27, &hkCreateIb, &oCreateIb);
    }
    return hr;
}

// Plain Direct3D 9 refuses to work on an invisible desktop, the Ex variant does not.
IDirect3D9* WINAPI hkDirect3DCreate9(UINT sdk) {
    IDirect3D9Ex* d3d = nullptr;
    if (FAILED(Direct3DCreate9Ex(sdk, &d3d))) return nullptr;
    if (d3d && !oCreateDevice) HookVtable(d3d, 16, &hkCreateDevice, &oCreateDevice);
    return d3d;
}

// ---- DirectInput mouse ----------------------------------------------------------------
// The real mouse belongs to the user, so the game only ever sees what the test script sends.
std::mutex g_inputLock;
std::vector<DIDEVICEOBJECTDATA> g_mouseData;  // buffered events, oldest first
LONG g_mouseX = 0, g_mouseY = 0;              // movement since the last GetDeviceState
BYTE g_buttons[8] = {};
DWORD g_sequence = 0;
HANDLE g_inputEvent = nullptr;

void MouseEvent(DWORD offset, DWORD data) {
    std::lock_guard<std::mutex> lock(g_inputLock);
    DIDEVICEOBJECTDATA d{};
    d.dwOfs = offset;
    d.dwData = data;
    d.dwTimeStamp = GetTickCount();
    d.dwSequence = ++g_sequence;
    g_mouseData.push_back(d);
    if (offset == DIMOFS_X) g_mouseX += static_cast<LONG>(data);
    if (offset == DIMOFS_Y) g_mouseY += static_cast<LONG>(data);
    if (offset >= DIMOFS_BUTTON0 && offset < DIMOFS_BUTTON0 + 8) g_buttons[offset - DIMOFS_BUTTON0] = static_cast<BYTE>(data);
    if (g_inputEvent) SetEvent(g_inputEvent);
}

using DiDevice = IDirectInputDevice8W;
HRESULT(STDMETHODCALLTYPE* oAcquire)(DiDevice*);
HRESULT(STDMETHODCALLTYPE* oGetState)(DiDevice*, DWORD, LPVOID);
HRESULT(STDMETHODCALLTYPE* oGetData)(DiDevice*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
HRESULT(STDMETHODCALLTYPE* oSetEvent)(DiDevice*, HANDLE);
HRESULT(STDMETHODCALLTYPE* oSetCoop)(DiDevice*, HWND, DWORD);
HRESULT(STDMETHODCALLTYPE* oDiCreateDevice)(IDirectInput8W*, REFGUID, DiDevice**, LPUNKNOWN);
HRESULT(WINAPI* oDirectInput8Create)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

HRESULT STDMETHODCALLTYPE hkAcquire(DiDevice*) { return DI_OK; }
HRESULT STDMETHODCALLTYPE hkSetCoop(DiDevice*, HWND, DWORD) { return DI_OK; }
HRESULT STDMETHODCALLTYPE hkSetEvent(DiDevice*, HANDLE e) {
    g_inputEvent = e;
    return DI_OK;
}
HRESULT STDMETHODCALLTYPE hkGetState(DiDevice*, DWORD size, LPVOID out) {
    ZeroMemory(out, size);
    std::lock_guard<std::mutex> lock(g_inputLock);
    if (size == sizeof(DIMOUSESTATE) || size == sizeof(DIMOUSESTATE2)) {
        auto* m = static_cast<DIMOUSESTATE*>(out);
        m->lX = g_mouseX;
        m->lY = g_mouseY;
        g_mouseX = g_mouseY = 0;
        CopyMemory(m->rgbButtons, g_buttons, 4);
    }
    return DI_OK;
}
HRESULT STDMETHODCALLTYPE hkGetData(DiDevice*, DWORD size, LPDIDEVICEOBJECTDATA out, LPDWORD count, DWORD flags) {
    std::lock_guard<std::mutex> lock(g_inputLock);
    const DWORD n = *count < g_mouseData.size() ? *count : static_cast<DWORD>(g_mouseData.size());
    if (out)
        for (DWORD i = 0; i < n; ++i) CopyMemory(reinterpret_cast<BYTE*>(out) + static_cast<size_t>(i) * size, &g_mouseData[i], size);
    if (!(flags & DIGDD_PEEK)) g_mouseData.erase(g_mouseData.begin(), g_mouseData.begin() + n);
    *count = n;
    return DI_OK;
}
HRESULT STDMETHODCALLTYPE hkDiCreateDevice(IDirectInput8W* di, REFGUID id, DiDevice** out, LPUNKNOWN outer) {
    HRESULT hr = oDiCreateDevice(di, id, out, outer);
    if (SUCCEEDED(hr) && out && *out && !oAcquire) {
        HookVtable(*out, 7, &hkAcquire, &oAcquire);
        HookVtable(*out, 9, &hkGetState, &oGetState);
        HookVtable(*out, 10, &hkGetData, &oGetData);
        HookVtable(*out, 12, &hkSetEvent, &oSetEvent);
        HookVtable(*out, 13, &hkSetCoop, &oSetCoop);
    }
    return hr;
}
HRESULT WINAPI hkDirectInput8Create(HINSTANCE inst, DWORD version, REFIID iid, LPVOID* out, LPUNKNOWN outer) {
    HRESULT hr = oDirectInput8Create(inst, version, iid, out, outer);
    if (SUCCEEDED(hr) && out && *out && !oDiCreateDevice) HookVtable(*out, 3, &hkDiCreateDevice, &oDiCreateDevice);
    return hr;
}

// ---- commands from scripts ------------------------------------------------------------
void Key(WPARAM vk, bool down) {
    const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC)) << 16;
    PostMessageA(g_window, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? (scan | 1) : (scan | 0xC0000001));
}

void Run(const std::string& line) {
    char word[32] = {}, text[400] = {};
    int x = 0, y = 0;
    std::sscanf(line.c_str(), "%31s", word);
    const std::string cmd = word;
    if (cmd == "shot" && std::sscanf(line.c_str(), "%*s %399s", text) == 1) {
        std::lock_guard<std::mutex> lock(g_shotLock);
        g_shot = g_testDir + L"\\" + util::Widen(text);
    } else if ((cmd == "move" || cmd == "click") && std::sscanf(line.c_str(), "%*s %d %d", &x, &y) == 2) {
        POINT p{x, y};
        ClientToScreen(g_window, &p);
        g_cursor = p;
        const LPARAM at = MAKELPARAM(x, y);
        PostMessageA(g_window, WM_MOUSEMOVE, 0, at);
        if (cmd == "click") {
            Sleep(250);
            MouseEvent(DIMOFS_BUTTON0, 0x80);
            PostMessageA(g_window, WM_LBUTTONDOWN, MK_LBUTTON, at);
            Sleep(120);
            MouseEvent(DIMOFS_BUTTON0, 0);
            PostMessageA(g_window, WM_LBUTTONUP, 0, at);
        }
    } else if (cmd == "turn" && std::sscanf(line.c_str(), "%*s %d %d", &x, &y) == 2) {
        MouseEvent(DIMOFS_X, static_cast<DWORD>(x));
        MouseEvent(DIMOFS_Y, static_cast<DWORD>(y));
    } else if (cmd == "hold" && std::sscanf(line.c_str(), "%*s %i %d", &x, &y) == 2) {
        Key(static_cast<WPARAM>(x), true);
        Sleep(static_cast<DWORD>(y));
        Key(static_cast<WPARAM>(x), false);
    } else if (cmd == "key" && std::sscanf(line.c_str(), "%*s %i", &x) == 1) {
        Key(static_cast<WPARAM>(x), true);
        Sleep(80);
        Key(static_cast<WPARAM>(x), false);
    } else if (cmd == "text" && std::sscanf(line.c_str(), "%*s %399[^\r\n]", text) == 1) {
        for (const char* c = text; *c; ++c) PostMessageA(g_window, WM_CHAR, static_cast<unsigned char>(*c), 1);
    } else if (cmd == "wait" && std::sscanf(line.c_str(), "%*s %d", &x) == 1) {
        Sleep(static_cast<DWORD>(x));
    } else if (cmd == "quit") {
        PostMessageA(g_window, WM_CLOSE, 0, 0);
    }
}

DWORD WINAPI CommandLoop(LPVOID) {
    const std::wstring file = g_testDir + L"\\cmd.txt", busy = g_testDir + L"\\cmd.busy";
    DWORD lastBeat = 0;
    for (;; Sleep(100)) {
        if (GetTickCount() - lastBeat > 1000) {
            lastBeat = GetTickCount();
            // Scripts use this to see whether the game still draws.
            util::WriteTextFile(g_testDir + L"\\frames.txt", std::to_string(g_frames));
        }
        if (!g_window || !MoveFileExW(file.c_str(), busy.c_str(), MOVEFILE_REPLACE_EXISTING)) continue;
        const std::string all = util::ReadTextFile(busy);
        for (size_t pos = 0; pos < all.size();) {
            size_t eol = all.find('\n', pos);
            if (eol == std::string::npos) eol = all.size();
            Run(all.substr(pos, eol - pos));
            pos = eol + 1;
        }
        DeleteFileW(busy.c_str());
    }
}

template <typename T>
bool Hook(const wchar_t* module, const char* name, T detour, T* original) {
    LoadLibraryW(module);
    const bool ok = MH_CreateHookApi(module, name, reinterpret_cast<LPVOID>(detour),
                                     reinterpret_cast<LPVOID*>(original)) == MH_OK;
    if (!ok) util::Log(L"mod", std::string("testmodus: hook mislukt: ") + name);
    return ok;
}

}  // namespace

bool EnableTestMode(const std::wstring& home) {
    wchar_t desktop[64] = {};
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop, sizeof(desktop), nullptr);
    if (_wcsicmp(desktop, kTestDesktop) != 0) {
        util::Log(L"mod", "testmodus: niet op het testbureaublad maar op '" + util::Narrow(desktop) + "', gestopt");
        return false;
    }
    g_testDir = home + L"\\test";
    util::CreateDirs(g_testDir);
    DeleteFileW((g_testDir + L"\\cmd.txt").c_str());
    bool ok = true;
    ok &= Hook(L"user32.dll", "ClipCursor", &NoClip, &oClipCursor);
    ok &= Hook(L"user32.dll", "SetCursorPos", &FakeSetCursorPos, &oSetCursorPos);
    ok &= Hook(L"user32.dll", "GetCursorPos", &FakeGetCursorPos, &oGetCursorPos);
    ok &= Hook(L"user32.dll", "GetForegroundWindow", &FakeForeground, &oGetForegroundWindow);
    ok &= Hook(L"user32.dll", "ChangeDisplaySettingsA", &NoChangeA, &oChangeA);
    ok &= Hook(L"user32.dll", "ChangeDisplaySettingsW", &NoChangeW, &oChangeW);
    ok &= Hook(L"user32.dll", "ChangeDisplaySettingsExA", &NoChangeExA, &oChangeExA);
    ok &= Hook(L"user32.dll", "ChangeDisplaySettingsExW", &NoChangeExW, &oChangeExW);
    ok &= Hook(L"kernel32.dll", "CreateMutexA", &OwnMutexA, &oCreateMutexA);
    ok &= Hook(L"kernel32.dll", "CreateMutexW", &OwnMutexW, &oCreateMutexW);
    ok &= Hook(L"ws2_32.dll", "bind", &LoopbackBind, &oBind);
    ok &= Hook(L"dinput8.dll", "DirectInput8Create", &hkDirectInput8Create, &oDirectInput8Create);
    ok &= Hook(L"user32.dll", "mouse_event", &NoMouseEvent, &oMouseEvent);
    ok &= Hook(L"user32.dll", "SendInput", &NoSendInput, &oSendInput);
    ok &= Hook(L"d3d9.dll", "Direct3DCreate9", &hkDirect3DCreate9, &oDirect3DCreate9);
    if (!ok) return false;  // never run half protected
    CreateThread(nullptr, 0, MuteLoop, nullptr, 0, nullptr);
    CreateThread(nullptr, 0, CommandLoop, nullptr, 0, nullptr);
    util::Log(L"mod", "testmodus: onzichtbaar bureaublad, venster, geen geluid, geen muis");
    return true;
}
