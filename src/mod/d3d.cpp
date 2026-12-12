// Owns all Direct3D 9 hooks: the version label, and the test mode's window and screenshots.
//
// The label is drawn with IDirect3DDevice9::Clear on small rectangles. That needs no textures,
// shaders or render states, so the game's device is never kept alive or left in another state.
#include "d3d.h"

#include <d3d9.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "borderless.h"
#include "engine.h"
#include "steam.h"
#include "testmode.h"
#include "version.h"

namespace d3d {
namespace {

using CreateFn = IDirect3D9*(WINAPI*)(UINT);
using CreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
                                                   IDirect3DDevice9**);
using ResetFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
CreateFn oDirect3DCreate9;
CreateDeviceFn oCreateDevice;
ResetFn oReset;
PresentFn oPresent;
bool g_testing = false;
std::wstring g_launcher;

// A line of text as rectangles, relative to its top left corner.
struct Line {
    std::wstring text;
    int size = 0;
    int width = 0, height = 0;
    std::vector<D3DRECT> runs;
};

void Rasterise(Line* line, const std::wstring& text, int size) {
    if (line->text == text && line->size == size) return;
    line->text = text;
    line->size = size;
    line->runs.clear();
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Tahoma");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SIZE extent{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
    line->width = extent.cx;
    line->height = extent.cy;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = extent.cx;
    bi.bmiHeader.biHeight = -extent.cy;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = extent.cx > 0 ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (bmp) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        SetBkColor(dc, 0);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutW(dc, 0, 0, text.c_str(), static_cast<int>(text.size()));
        GdiFlush();
        const DWORD* px = static_cast<const DWORD*>(bits);
        for (int y = 0; y < extent.cy; ++y)
            for (int x = 0; x < extent.cx; ++x) {
                if (!(px[y * extent.cx + x] & 0xFFFFFF)) continue;
                const int start = x;
                while (x < extent.cx && (px[y * extent.cx + x] & 0xFFFFFF)) ++x;
                line->runs.push_back({start, y, x, y + 1});
            }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
    }
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
}

void Draw(IDirect3DDevice9* dev, const Line& line, int x, int y, D3DCOLOR color) {
    if (line.runs.empty()) return;
    std::vector<D3DRECT> at = line.runs;
    for (D3DRECT& r : at) {
        r.x1 += x;
        r.x2 += x;
        r.y1 += y;
        r.y2 += y;
    }
    dev->Clear(static_cast<DWORD>(at.size()), at.data(), D3DCLEAR_TARGET, color, 1.0f, 0);
}

void DrawLabels(IDirect3DDevice9* dev) {
    const std::wstring notice = steam::Notice();
    const bool inMenu = engine::InMenu();
    if (!inMenu && notice.empty()) return;
    IDirect3DSurface9 *back = nullptr, *target = nullptr;
    D3DSURFACE_DESC d{};
    D3DVIEWPORT9 old{};
    DWORD scissor = FALSE;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && SUCCEEDED(back->GetDesc(&d)) &&
        SUCCEEDED(dev->GetRenderTarget(0, &target)) && SUCCEEDED(dev->GetViewport(&old))) {
        dev->GetRenderState(D3DRS_SCISSORTESTENABLE, &scissor);
        if (target != back) dev->SetRenderTarget(0, back);
        D3DVIEWPORT9 full{0, 0, d.Width, d.Height, 0.0f, 1.0f};
        dev->SetViewport(&full);
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        const int w = static_cast<int>(d.Width), h = static_cast<int>(d.Height);
        const int size = h > 768 ? 11 * h / 768 : 11, margin = size * 2 / 3;
        static Line label, message;
        if (inMenu) {
            // The rooms behind the menus are not finished beyond 16:9.
            const int side = (w - h * 16 / 9) / 2;
            if (side > 1) {
                const D3DRECT bars[] = {{0, 0, side, h}, {w - side, 0, w, h}};
                dev->Clear(2, bars, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
            }
            Rasterise(&label, std::wstring(L"swat4-online ") + util::Widen(SWAT4ONLINE_VERSION) +
                                  (steam::Ready() ? L"  |  Steam" : L"") + L"  |  F8: feedback", size);
            Draw(dev, label, w - label.width - margin, h - label.height - margin, 0xFF8C8C8C);
        }
        if (!notice.empty()) {
            Rasterise(&message, notice, size + 2);
            Draw(dev, message, (w - message.width) / 2, margin, 0xFFFFD34D);
        }
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, scissor);
        if (target != back) dev->SetRenderTarget(0, target);
        dev->SetViewport(&old);
    }
    if (target) target->Release();
    if (back) back->Release();
}

// Every five minutes, so that the log of a long session shows whether something leaks.
void LogMemory() {
    static DWORD last = GetTickCount();
    if (GetTickCount() - last < 5 * 60 * 1000) return;
    last = GetTickCount();
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    DWORD handles = 0;
    GlobalMemoryStatusEx(&m);
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    util::Log(L"mod", "geheugen: " + std::to_string((m.ullTotalVirtual - m.ullAvailVirtual) >> 20) + " van " +
                          std::to_string(m.ullTotalVirtual >> 20) + " MB, " + std::to_string(handles) + " handles");
}

std::string Hex(HRESULT hr) {
    char t[16];
    std::snprintf(t, sizeof(t), "%08lx", static_cast<unsigned long>(hr));
    return t;
}

// F8 in the menu opens the feedback form of the launcher.
void FeedbackKey() {
    static bool was = false;
    const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    const bool pressed = down && !was;
    was = down;
    if (!pressed || !engine::InMenu()) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid == GetCurrentProcessId()) OpenFeedback();
}

HRESULT STDMETHODCALLTYPE hkPresent(IDirect3DDevice9* dev, const RECT* s, const RECT* d, HWND w, const RGNDATA* r) {
    engine::Pump();
    LogMemory();
    FeedbackKey();
    DrawLabels(dev);
    borderless::DrawGamma(dev);
    if (g_testing) testmode::BeforePresent(dev);
    const RECT* target = borderless::Target();
    const HRESULT hr = target ? oPresent(dev, nullptr, target, nullptr, nullptr) : oPresent(dev, s, d, w, r);
    static HRESULT last = D3D_OK;
    if (FAILED(hr) && hr != last) util::Log(L"mod", "beeld: Present geeft " + Hex(hr));
    last = hr;
    return hr;
}

std::string Describe(const D3DPRESENT_PARAMETERS& p) {
    char t[256];
    std::snprintf(t, sizeof(t), "%ux%u formaat %d buffers %u aa %d/%lu wissel %d venster %d diepte %d/%d vlaggen %lx hz %u interval %lx",
                  p.BackBufferWidth, p.BackBufferHeight, p.BackBufferFormat, p.BackBufferCount, p.MultiSampleType, p.MultiSampleQuality,
                  p.SwapEffect, p.Windowed, p.EnableAutoDepthStencil, p.AutoDepthStencilFormat, p.Flags, p.FullScreen_RefreshRateInHz,
                  p.PresentationInterval);
    return t;
}

// Video card and screen, for feedback.
void LogCard(IDirect3D9* d3d) {
    D3DADAPTER_IDENTIFIER9 id{};
    D3DDISPLAYMODE mode{};
    if (FAILED(d3d->GetAdapterIdentifier(0, 0, &id)) || FAILED(d3d->GetAdapterDisplayMode(0, &mode))) return;
    util::Log(L"mod", std::string("beeld: ") + id.Description + ", driver " + std::to_string(LOWORD(id.DriverVersion.LowPart)) + ", scherm " +
                          std::to_string(mode.Width) + "x" + std::to_string(mode.Height) + "@" + std::to_string(mode.RefreshRate) + ", " +
                          std::to_string(d3d->GetAdapterCount()) + " scherm(en)");
}

HRESULT STDMETHODCALLTYPE hkReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* p) {
    D3DDEVICE_CREATION_PARAMETERS made{};
    dev->GetCreationParameters(&made);
    borderless::Prepare(p, made.hFocusWindow);
    if (g_testing) testmode::ForceWindowed(p, nullptr);
    util::Debug("beeld: Reset " + Describe(*p));
    HRESULT hr = oReset(dev, p);
    if (hr == D3DERR_INVALIDCALL && p->Windowed) {
        util::Log(L"mod", "beeld: Reset geweigerd, eenvoudiger geprobeerd: " + Describe(*p));
        borderless::Simplify(p);
        hr = oReset(dev, p);
    }
    if (FAILED(hr)) util::Log(L"mod", "beeld: Reset geeft " + Hex(hr));
    return hr;
}

template <typename T>
void HookVtable(void* object, int slot, T detour, T* original) {
    void* target = (*reinterpret_cast<void***>(object))[slot];
    if (MH_CreateHook(target, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original)) == MH_OK)
        MH_EnableHook(target);
}

HRESULT STDMETHODCALLTYPE hkCreateDevice(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                         D3DPRESENT_PARAMETERS* p, IDirect3DDevice9** out) {
    const bool full = !p->Windowed;
    util::Debug("beeld: gevraagd " + Describe(*p));
    borderless::Prepare(p, focus);
    if (g_testing) testmode::ForceWindowed(p, focus);
    util::Debug("beeld: gemaakt " + Describe(*p));
    HRESULT hr = oCreateDevice(d3d, adapter, type, focus, flags, p, out);
    if (FAILED(hr) && full) {
        util::Log(L"mod", "beeld: CreateDevice geeft " + Hex(hr) + ", eenvoudiger geprobeerd: " + Describe(*p));
        borderless::Simplify(p);
        hr = oCreateDevice(d3d, adapter, type, focus, flags, p, out);
    }
    util::Log(L"mod", "beeld: " + std::to_string(p->BackBufferWidth) + "x" + std::to_string(p->BackBufferHeight) +
                          (full ? " in een venster zonder rand" : " venster") + (SUCCEEDED(hr) ? "" : " MISLUKT " + Hex(hr)));
    if (SUCCEEDED(hr) && out && *out) borderless::OnDevice(*out);
    if (SUCCEEDED(hr) && out && *out && !oReset) {
        HookVtable(*out, 16, &hkReset, &oReset);
        HookVtable(*out, 17, &hkPresent, &oPresent);
        if (g_testing) testmode::OnDevice(*out);
    }
    return hr;
}

IDirect3D9* WINAPI hkDirect3DCreate9(UINT sdk) {
    IDirect3D9* d3d = g_testing ? testmode::CreateD3D(sdk) : oDirect3DCreate9(sdk);
    if (d3d && !oCreateDevice) {
        LogCard(d3d);
        HookVtable(d3d, 16, &hkCreateDevice, &oCreateDevice);
    }
    return d3d;
}

}  // namespace

void OpenFeedback() {
    std::wstring cmd = L"\"" + g_launcher + L"\" --feedback";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(g_launcher.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, util::Parent(g_launcher).c_str(), &si, &pi)) {
        util::Log(L"mod", "feedback: formulier niet geopend, fout " + std::to_string(GetLastError()));
        return;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

bool Install(bool testing, const std::wstring& bin) {
    g_testing = testing;
    g_launcher = bin.substr(0, bin.find_last_of(L'.')) + L".exe";
    LoadLibraryW(L"d3d9.dll");
    const bool ok = MH_CreateHookApi(L"d3d9.dll", "Direct3DCreate9", reinterpret_cast<LPVOID>(&hkDirect3DCreate9),
                                     reinterpret_cast<LPVOID*>(&oDirect3DCreate9)) == MH_OK;
    if (!ok) util::Log(L"mod", "beeld: hook op Direct3DCreate9 mislukt");
    return ok;
}

}  // namespace d3d
