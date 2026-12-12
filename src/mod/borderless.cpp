#include "borderless.h"

#include <windows.h>
#include <d3dcompiler.h>
#include <ddraw.h>

#include <cstring>
#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace borderless {
namespace {

// ---- window ------------------------------------------------------------------------------
HWND g_window = nullptr;
WNDPROC g_gameProc = nullptr;
bool g_on = false;
RECT g_monitor{};  // the window, on the desktop
RECT g_target{};   // the picture, in the window
int g_width = 0, g_height = 0;  // the picture itself
bool g_bars = false;
bool g_focusChange = false;

// The game minimises its window when it loses the focus, as exclusive full screen needs. The
// original SWAT 4 does that already while it starts, and then stays minimised.
decltype(&ShowWindow) oShowWindow;
BOOL WINAPI hkShowWindow(HWND w, int how) {
    if (g_on && w == g_window && (how == SW_MINIMIZE || how == SW_SHOWMINIMIZED || how == SW_SHOWMINNOACTIVE || how == SW_FORCEMINIMIZE)) {
        util::Debug("venster: minimaliseren tegengehouden");
        return TRUE;
    }
    return oShowWindow(w, how);
}

LRESULT CALLBACK WindowProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    auto game = [&] {
        return IsWindowUnicode(w) ? CallWindowProcW(g_gameProc, w, msg, wp, lp) : CallWindowProcA(g_gameProc, w, msg, wp, lp);
    };
    if (msg == WM_DISPLAYCHANGE)
        util::Log(L"mod", "beeld: Windows meldt resolutie " + std::to_string(LOWORD(lp)) + "x" + std::to_string(HIWORD(lp)));
    if (msg == WM_ACTIVATEAPP || msg == WM_SIZE || msg == WM_KILLFOCUS || msg == WM_SETFOCUS || msg == WM_CLOSE)
        util::Debug("venster: bericht " + std::to_string(msg) + ", " + std::to_string(wp) + ", " + std::to_string(lp));
    if (!g_on) return game();
    switch (msg) {
        case WM_WINDOWPOSCHANGING: {
            // The game still sizes its window to the chosen resolution, and puts it above all others.
            const LRESULT r = game();
            auto* pos = reinterpret_cast<WINDOWPOS*>(lp);
            if (!IsIconic(w)) {
                pos->x = g_monitor.left;
                pos->y = g_monitor.top;
                pos->cx = g_monitor.right - g_monitor.left;
                pos->cy = g_monitor.bottom - g_monitor.top;
                pos->flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
            }
            if (pos->hwndInsertAfter == HWND_TOPMOST) pos->hwndInsertAfter = HWND_TOP;
            return r;
        }
        case WM_STYLECHANGING: {
            const LRESULT r = game();
            auto* style = reinterpret_cast<STYLESTRUCT*>(lp);
            if (static_cast<int>(wp) == GWL_STYLE)
                style->styleNew = (style->styleNew & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZE)) | WS_POPUP;
            else
                style->styleNew &= ~(WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE | WS_EX_DLGMODALFRAME);
            return r;
        }
        case WM_KILLFOCUS:
        case WM_ACTIVATE:
        case WM_ACTIVATEAPP: {
            const bool before = g_focusChange;
            g_focusChange = true;
            const LRESULT r = game();
            g_focusChange = before;
            return r;
        }
        case WM_SIZE:
            return 0;  // else the game takes the size of the window as its resolution
        case WM_ERASEBKGND: {
            RECT all{};
            GetClientRect(w, &all);
            FillRect(reinterpret_cast<HDC>(wp), &all, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            return 1;
        }
    }
    return game();
}

// The game leaves full screen when it loses the focus. A window can simply stay where it is.
using EndFn = void(__fastcall*)(void*, void*);
EndFn oEndFullscreen;
void __fastcall hkEndFullscreen(void* self, void* edx) {
    if (g_on && g_focusChange) return;
    oEndFullscreen(self, edx);
}

// ---- the resolution of Windows -----------------------------------------------------------
// Nothing in this process may change it. Besides Direct3D there are two other ways: the video
// player (binkw32.dll) and DirectDraw. Both are told that it worked.
void LogOnce(const char* what) {
    static volatile LONG lines = 0;
    if (InterlockedIncrement(&lines) <= 12) util::Log(L"mod", std::string("beeld: resolutiewijziging tegengehouden: ") + what);
}

decltype(&ChangeDisplaySettingsA) oChangeA;
decltype(&ChangeDisplaySettingsW) oChangeW;
decltype(&ChangeDisplaySettingsExA) oChangeExA;
decltype(&ChangeDisplaySettingsExW) oChangeExW;
LONG WINAPI NoChangeA(DEVMODEA*, DWORD) { return LogOnce("ChangeDisplaySettingsA"), DISP_CHANGE_SUCCESSFUL; }
LONG WINAPI NoChangeW(DEVMODEW*, DWORD) { return LogOnce("ChangeDisplaySettingsW"), DISP_CHANGE_SUCCESSFUL; }
LONG WINAPI NoChangeExA(LPCSTR, DEVMODEA*, HWND, DWORD, LPVOID) { return LogOnce("ChangeDisplaySettingsExA"), DISP_CHANGE_SUCCESSFUL; }
LONG WINAPI NoChangeExW(LPCWSTR, DEVMODEW*, HWND, DWORD, LPVOID) { return LogOnce("ChangeDisplaySettingsExW"), DISP_CHANGE_SUCCESSFUL; }

using LevelFn = HRESULT(STDMETHODCALLTYPE*)(void*, HWND, DWORD);
using Mode1Fn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, DWORD, DWORD);
using Mode7Fn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, DWORD, DWORD, DWORD, DWORD);
using QueryFn = HRESULT(STDMETHODCALLTYPE*)(void*, REFIID, void**);
// One set for IDirectDraw and one for IDirectDraw2, 4 and 7.
LevelFn oLevel1, oLevel2, oLevel4, oLevel7;
Mode1Fn oMode1;
Mode7Fn oMode2, oMode4, oMode7;
QueryFn oQuery;

template <LevelFn* original>
HRESULT STDMETHODCALLTYPE hkLevel(void* dd, HWND w, DWORD flags) {
    if (!(flags & DDSCL_EXCLUSIVE)) return (*original)(dd, w, flags);
    LogOnce("DirectDraw SetCooperativeLevel");
    return (*original)(dd, w, DDSCL_NORMAL);
}
HRESULT STDMETHODCALLTYPE hkMode1(void*, DWORD, DWORD, DWORD) { return LogOnce("DirectDraw SetDisplayMode"), DD_OK; }
HRESULT STDMETHODCALLTYPE hkMode7(void*, DWORD, DWORD, DWORD, DWORD, DWORD) { return LogOnce("DirectDraw SetDisplayMode"), DD_OK; }

template <typename T>
void HookVtable(void* object, int slot, T detour, T* original) {
    void* target = (*reinterpret_cast<void***>(object))[slot];
    if (MH_CreateHook(target, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original)) == MH_OK)
        MH_EnableHook(target);
}

void HookDirectDraw(REFIID id, void* dd) {
    if (id == IID_IDirectDraw2 && !oMode2) HookVtable(dd, 20, &hkLevel<&oLevel2>, &oLevel2), HookVtable(dd, 21, &hkMode7, &oMode2);
    if (id == IID_IDirectDraw4 && !oMode4) HookVtable(dd, 20, &hkLevel<&oLevel4>, &oLevel4), HookVtable(dd, 21, &hkMode7, &oMode4);
    if (id == IID_IDirectDraw7 && !oMode7) HookVtable(dd, 20, &hkLevel<&oLevel7>, &oLevel7), HookVtable(dd, 21, &hkMode7, &oMode7);
}
HRESULT STDMETHODCALLTYPE hkQuery(void* dd, REFIID id, void** out) {
    const HRESULT hr = oQuery(dd, id, out);
    if (SUCCEEDED(hr) && out && *out) HookDirectDraw(id, *out);
    return hr;
}

decltype(&DirectDrawCreate) oDirectDrawCreate;
HRESULT WINAPI hkDirectDrawCreate(GUID* guid, LPDIRECTDRAW* out, IUnknown* outer) {
    const HRESULT hr = oDirectDrawCreate(guid, out, outer);
    if (SUCCEEDED(hr) && out && *out && !oMode1) {
        HookVtable(*out, 0, &hkQuery, &oQuery);
        HookVtable(*out, 20, &hkLevel<&oLevel1>, &oLevel1);
        HookVtable(*out, 21, &hkMode1, &oMode1);
    }
    return hr;
}
decltype(&DirectDrawCreateEx) oDirectDrawCreateEx;
HRESULT WINAPI hkDirectDrawCreateEx(GUID* guid, LPVOID* out, REFIID id, IUnknown* outer) {
    const HRESULT hr = oDirectDrawCreateEx(guid, out, id, outer);
    if (SUCCEEDED(hr) && out && *out) HookDirectDraw(id, *out);
    return hr;
}

template <typename T>
bool HookApi(const wchar_t* module, const char* name, T detour, T* original) {
    LoadLibraryW(module);
    const bool ok = MH_CreateHookApi(module, name, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original)) == MH_OK;
    if (!ok) util::Log(L"mod", std::string("beeld: hook mislukt: ") + name);
    return ok;
}

// ---- brightness --------------------------------------------------------------------------
// The game sets brightness with the gamma ramp of the screen. That does nothing for a window, or
// changes the whole desktop, so the picture itself gets the same correction.
WORD g_ramp[3][256];
bool g_rampSet = false, g_rampNew = false;

IDirect3DDevice9* g_dev = nullptr;
IDirect3DTexture9 *g_copy = nullptr, *g_table = nullptr;
IDirect3DPixelShader9* g_shader = nullptr;
IDirect3DStateBlock9* g_states = nullptr;
ULONG g_ownRefs = 0;  // what the objects above hold of the device
bool g_failed = false;

using GammaFn = void(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, DWORD, const D3DGAMMARAMP*);
using ReleaseFn = ULONG(STDMETHODCALLTYPE*)(IDirect3DDevice9*);
GammaFn oSetGammaRamp;
ReleaseFn oRelease;
decltype(&SetDeviceGammaRamp) oSetDeviceGammaRamp;

void KeepRamp(const void* ramp) {
    if (g_rampSet && std::memcmp(g_ramp, ramp, sizeof(g_ramp)) == 0) return;
    std::memcpy(g_ramp, ramp, sizeof(g_ramp));
    g_rampSet = false;
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < 256; ++i)
            if (std::abs(g_ramp[c][i] / 257 - i) > 1) g_rampSet = true;
    g_rampNew = true;
}

void STDMETHODCALLTYPE hkSetGammaRamp(IDirect3DDevice9*, UINT, DWORD, const D3DGAMMARAMP* ramp) {
    if (ramp) KeepRamp(ramp);
}
BOOL WINAPI hkSetDeviceGammaRamp(HDC, LPVOID ramp) {
    if (ramp) KeepRamp(ramp);
    return TRUE;
}

template <typename T>
void Drop(T** object) {
    if (*object) (*object)->Release();
    *object = nullptr;
}

void DropAll() {
    g_dev = nullptr;
    g_ownRefs = 0;
    Drop(&g_copy);
    Drop(&g_table);
    Drop(&g_shader);
    Drop(&g_states);
}

// The device stays alive as long as our objects do: let go when the game has let go.
ULONG STDMETHODCALLTYPE hkRelease(IDirect3DDevice9* dev) {
    const ULONG left = oRelease(dev);
    if (dev != g_dev || !g_ownRefs || left != g_ownRefs) return left;
    DropAll();
    return 0;
}

ULONG Refs(IDirect3DDevice9* dev) {
    dev->AddRef();
    return oRelease(dev);
}

const char kShader[] =
    "sampler picture : register(s0); sampler table : register(s1);"
    "float4 main(float2 uv : TEXCOORD0) : COLOR {"
    "  float3 c = tex2D(picture, uv).rgb * (255.0 / 256) + 0.5 / 256;"
    "  return float4(tex2D(table, float2(c.r, 0.5)).r, tex2D(table, float2(c.g, 0.5)).g,"
    "                tex2D(table, float2(c.b, 0.5)).b, 1); }";

bool Create(IDirect3DDevice9* dev, const D3DSURFACE_DESC& d) {
    HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll");
    auto compile = dll ? reinterpret_cast<pD3DCompile>(GetProcAddress(dll, "D3DCompile")) : nullptr;
    ID3DBlob* code = nullptr;
    if (!compile || FAILED(compile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "main", "ps_2_0", 0, 0, &code, nullptr)))
        return false;
    const ULONG before = Refs(dev);
    const bool ok =
        SUCCEEDED(dev->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &g_shader)) &&
        SUCCEEDED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format, D3DPOOL_DEFAULT, &g_copy, nullptr)) &&
        SUCCEEDED(dev->CreateTexture(256, 1, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_table, nullptr)) &&
        SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL, &g_states));
    code->Release();
    g_dev = dev;
    g_ownRefs = Refs(dev) - before;
    g_rampNew = true;
    return ok;
}

void FillTable() {
    D3DLOCKED_RECT lock{};
    if (FAILED(g_table->LockRect(0, &lock, nullptr, D3DLOCK_DISCARD))) return;
    auto* out = static_cast<DWORD*>(lock.pBits);
    for (int i = 0; i < 256; ++i) out[i] = D3DCOLOR_XRGB(g_ramp[0][i] >> 8, g_ramp[1][i] >> 8, g_ramp[2][i] >> 8);
    g_table->UnlockRect(0);
    g_rampNew = false;
}

}  // namespace

bool Install() {
    bool ok = HookApi(L"gdi32.dll", "SetDeviceGammaRamp", &hkSetDeviceGammaRamp, &oSetDeviceGammaRamp);
    ok &= HookApi(L"user32.dll", "ShowWindow", &hkShowWindow, &oShowWindow);
    ok &= HookApi(L"user32.dll", "ChangeDisplaySettingsA", &NoChangeA, &oChangeA);
    ok &= HookApi(L"user32.dll", "ChangeDisplaySettingsW", &NoChangeW, &oChangeW);
    ok &= HookApi(L"user32.dll", "ChangeDisplaySettingsExA", &NoChangeExA, &oChangeExA);
    ok &= HookApi(L"user32.dll", "ChangeDisplaySettingsExW", &NoChangeExW, &oChangeExW);
    ok &= HookApi(L"ddraw.dll", "DirectDrawCreate", &hkDirectDrawCreate, &oDirectDrawCreate);
    ok &= HookApi(L"ddraw.dll", "DirectDrawCreateEx", &hkDirectDrawCreateEx, &oDirectDrawCreateEx);

    HMODULE drv = GetModuleHandleW(L"WinDrv.dll");
    if (!drv) drv = LoadLibraryW(L"WinDrv.dll");
    FARPROC end = drv ? GetProcAddress(drv, "?EndFullscreen@UWindowsViewport@@QAEXXZ") : nullptr;
    const bool focus = end && MH_CreateHook(reinterpret_cast<LPVOID>(end), reinterpret_cast<LPVOID>(&hkEndFullscreen),
                                         reinterpret_cast<LPVOID*>(&oEndFullscreen)) == MH_OK;
    if (!focus) util::Log(L"mod", "beeld: hook op EndFullscreen mislukt");
    return ok && focus;
}

void Prepare(D3DPRESENT_PARAMETERS* p, HWND focus) {
    DropAll();
    g_failed = false;
    g_on = !p->Windowed;
    if (!g_on) return;
    HWND w = p->hDeviceWindow ? p->hDeviceWindow : focus;
    if (w != g_window) {
        g_window = w;
        g_gameProc = reinterpret_cast<WNDPROC>(IsWindowUnicode(w) ? SetWindowLongW(w, GWL_WNDPROC, reinterpret_cast<LONG>(&WindowProc))
                                                                  : SetWindowLongA(w, GWL_WNDPROC, reinterpret_cast<LONG>(&WindowProc)));
    }
    MONITORINFO m{};
    m.cbSize = sizeof(m);
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &m);
    g_monitor = m.rcMonitor;
    const int sw = g_monitor.right - g_monitor.left, sh = g_monitor.bottom - g_monitor.top;
    g_width = static_cast<int>(p->BackBufferWidth);
    g_height = static_cast<int>(p->BackBufferHeight);
    int tw = sw, th = MulDiv(sw, g_height, g_width);
    if (th > sh) {
        th = sh;
        tw = MulDiv(sh, g_width, g_height);
    }
    g_target = {(sw - tw) / 2, (sh - th) / 2, (sw - tw) / 2 + tw, (sh - th) / 2 + th};
    g_bars = tw != sw || th != sh;

    // The window procedure above corrects both.
    SetWindowLongW(w, GWL_STYLE, GetWindowLongW(w, GWL_STYLE));
    SetWindowLongW(w, GWL_EXSTYLE, GetWindowLongW(w, GWL_EXSTYLE));
    SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOACTIVATE);
    InvalidateRect(w, nullptr, TRUE);
    RECT r{};
    GetWindowRect(w, &r);
    util::Log(L"mod", "beeld: " + std::to_string(g_width) + "x" + std::to_string(g_height) + " op venster " + std::to_string(r.left) + "," +
                          std::to_string(r.top) + " " + std::to_string(r.right - r.left) + "x" + std::to_string(r.bottom - r.top));

    p->Windowed = TRUE;
    p->FullScreen_RefreshRateInHz = 0;
    p->BackBufferCount = 1;
    if (g_bars) {
        p->SwapEffect = D3DSWAPEFFECT_COPY;  // the only one that allows a target in Present
        p->MultiSampleType = D3DMULTISAMPLE_NONE;  // and it does not go with anti-aliasing
        p->MultiSampleQuality = 0;
    }
}

void OnDevice(IDirect3DDevice9* dev) {
    if (oRelease) return;
    HookVtable(dev, 2, &hkRelease, &oRelease);
    HookVtable(dev, 21, &hkSetGammaRamp, &oSetGammaRamp);
}

void DrawGamma(IDirect3DDevice9* dev) {
    if (!g_rampSet || g_failed || !oRelease) return;
    IDirect3DSurface9 *back = nullptr, *copy = nullptr, *target = nullptr, *depth = nullptr;
    D3DSURFACE_DESC d{};
    D3DVIEWPORT9 view{};
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) return;
    back->GetDesc(&d);
    if (dev != g_dev) {
        DropAll();
        if (!Create(dev, d)) {
            g_failed = true;
            util::Log(L"mod", "beeld: helderheid kan niet worden toegepast");
        }
    }
    if (!g_failed && SUCCEEDED(g_copy->GetSurfaceLevel(0, &copy)) &&
        SUCCEEDED(dev->StretchRect(back, nullptr, copy, nullptr, D3DTEXF_NONE))) {
        if (g_rampNew) FillTable();
        dev->GetRenderTarget(0, &target);
        dev->GetDepthStencilSurface(&depth);
        dev->GetViewport(&view);
        g_states->Capture();
        dev->SetRenderTarget(0, back);
        dev->SetDepthStencilSurface(nullptr);
        const DWORD states[][2] = {{D3DRS_ZENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE},
                                   {D3DRS_STENCILENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_FOGENABLE, FALSE},
                                   {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FILLMODE, D3DFILL_SOLID},
                                   {D3DRS_SRGBWRITEENABLE, FALSE}, {D3DRS_COLORWRITEENABLE, 0xF}, {D3DRS_CLIPPLANEENABLE, 0}};
        for (const auto& s : states) dev->SetRenderState(static_cast<D3DRENDERSTATETYPE>(s[0]), s[1]);
        for (DWORD i = 0; i < 2; ++i) {
            dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            dev->SetSamplerState(i, D3DSAMP_SRGBTEXTURE, FALSE);
            dev->SetTextureStageState(i, D3DTSS_TEXCOORDINDEX, i);
            dev->SetTextureStageState(i, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        }
        dev->SetTexture(0, g_copy);
        dev->SetTexture(1, g_table);
        dev->SetVertexShader(nullptr);
        dev->SetPixelShader(g_shader);
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
        const float w = static_cast<float>(d.Width) - 0.5f, h = static_cast<float>(d.Height) - 0.5f;
        const float quad[4][6] = {{-0.5f, -0.5f, 0, 1, 0, 0}, {w, -0.5f, 0, 1, 1, 0}, {-0.5f, h, 0, 1, 0, 1}, {w, h, 0, 1, 1, 1}};
        if (SUCCEEDED(dev->BeginScene())) {
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
            dev->EndScene();
        }
        if (target) dev->SetRenderTarget(0, target);
        dev->SetDepthStencilSurface(depth);
        g_states->Apply();
        dev->SetViewport(&view);
    }
    if (depth) depth->Release();
    if (target) target->Release();
    if (copy) copy->Release();
    back->Release();
}

void Simplify(D3DPRESENT_PARAMETERS* p) {
    g_bars = false;
    p->Windowed = TRUE;
    p->FullScreen_RefreshRateInHz = 0;
    p->BackBufferCount = 1;
    p->BackBufferFormat = D3DFMT_UNKNOWN;
    p->SwapEffect = D3DSWAPEFFECT_DISCARD;
    p->MultiSampleType = D3DMULTISAMPLE_NONE;
    p->MultiSampleQuality = 0;
    p->PresentationInterval = D3DPRESENT_INTERVAL_DEFAULT;
}

const RECT* Target() { return g_on && g_bars ? &g_target : nullptr; }

void ScaleMouse(float* x, float* y) {
    if (!g_on || g_target.right <= g_target.left || g_target.bottom <= g_target.top) return;
    *x = (*x - g_target.left) * g_width / (g_target.right - g_target.left);
    *y = (*y - g_target.top) * g_height / (g_target.bottom - g_target.top);
}

}  // namespace borderless
