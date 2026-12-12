#include "testmode.h"

#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace {

decltype(&SetForegroundWindow) oSetForegroundWindow;
decltype(&SetActiveWindow) oSetActiveWindow;
decltype(&ClipCursor) oClipCursor;
decltype(&SetCursorPos) oSetCursorPos;
decltype(&ShowWindow) oShowWindow;
BOOL WINAPI NoForeground(HWND) { return TRUE; }
HWND WINAPI NoActivate(HWND) { return nullptr; }
BOOL WINAPI NoClip(const RECT*) { return TRUE; }
BOOL WINAPI NoCursorPos(int, int) { return TRUE; }
BOOL WINAPI ShowNoActivate(HWND w, int cmd) {
    if (cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINNOACTIVE && cmd != SW_FORCEMINIMIZE) cmd = SW_SHOWNA;
    return oShowWindow(w, cmd);
}
decltype(&SetFocus) oSetFocus;
decltype(&BringWindowToTop) oBringWindowToTop;
decltype(&SetWindowPos) oSetWindowPos;
HWND WINAPI NoFocus(HWND) { return nullptr; }
BOOL WINAPI NoBringToTop(HWND) { return TRUE; }
BOOL WINAPI SetWindowPosNoActivate(HWND w, HWND after, int x, int y, int cx, int cy, UINT flags) {
    if (after == HWND_TOP || after == HWND_TOPMOST) flags |= SWP_NOZORDER;
    return oSetWindowPos(w, after, x, y, cx, cy, flags | SWP_NOACTIVATE);
}

DWORD WINAPI MuteLoop(LPVOID) {
    // Mute this process's audio session (the game keeps a working DirectSound device).
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (int i = 0; i < 3000; ++i) {
        Sleep(200);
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
    return 0;
}

decltype(&CreateWindowExA) oCreateWindowExA;
HWND WINAPI NoActivateCreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    bool visible = (style & WS_VISIBLE) && !parent;
    if (!parent) ex |= WS_EX_NOACTIVATE;
    HWND wnd = oCreateWindowExA(ex, cls, name, visible ? (style & ~WS_VISIBLE) : style, x, y, w, h, parent, menu, inst,
                                param);
    if (wnd && visible) oShowWindow(wnd, SW_SHOWNOACTIVATE);
    return wnd;
}

}  // namespace

void EnableTestMode() {
    MH_CreateHookApi(L"user32", "SetForegroundWindow", reinterpret_cast<LPVOID>(&NoForeground),
                     reinterpret_cast<LPVOID*>(&oSetForegroundWindow));
    MH_CreateHookApi(L"user32", "SetActiveWindow", reinterpret_cast<LPVOID>(&NoActivate),
                     reinterpret_cast<LPVOID*>(&oSetActiveWindow));
    MH_CreateHookApi(L"user32", "ClipCursor", reinterpret_cast<LPVOID>(&NoClip), reinterpret_cast<LPVOID*>(&oClipCursor));
    MH_CreateHookApi(L"user32", "SetCursorPos", reinterpret_cast<LPVOID>(&NoCursorPos),
                     reinterpret_cast<LPVOID*>(&oSetCursorPos));
    MH_CreateHookApi(L"user32", "ShowWindow", reinterpret_cast<LPVOID>(&ShowNoActivate),
                     reinterpret_cast<LPVOID*>(&oShowWindow));
    MH_CreateHookApi(L"user32", "SetFocus", reinterpret_cast<LPVOID>(&NoFocus), reinterpret_cast<LPVOID*>(&oSetFocus));
    MH_CreateHookApi(L"user32", "BringWindowToTop", reinterpret_cast<LPVOID>(&NoBringToTop),
                     reinterpret_cast<LPVOID*>(&oBringWindowToTop));
    MH_CreateHookApi(L"user32", "SetWindowPos", reinterpret_cast<LPVOID>(&SetWindowPosNoActivate),
                     reinterpret_cast<LPVOID*>(&oSetWindowPos));
    LockSetForegroundWindow(LSFW_LOCK);
    MH_CreateHookApi(L"user32", "CreateWindowExA", reinterpret_cast<LPVOID>(&NoActivateCreateWindowExA),
                     reinterpret_cast<LPVOID*>(&oCreateWindowExA));
    CreateThread(nullptr, 0, MuteLoop, nullptr, 0, nullptr);
    util::Log(L"mod", "testmodus: geen geluid, geen focus of muis pakken");
}
