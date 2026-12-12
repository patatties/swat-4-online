// Modern screens and frame rates.
//
// The game was made for 4:3. On a wider screen it stretches the menus and the HUD, picks fonts
// that do not fit, and cuts off the top and bottom of the view. Here:
//   * the camera keeps its 4:3 height and shows more to the left and right;
//   * menus and HUD are laid out on a 4:3 canvas in the middle of the screen. Pictures that
//     cover the whole canvas, such as menu backgrounds, still cover the whole screen;
//   * the mouse position is moved along, so buttons react where they are drawn.
// The offsets that differ between SWAT 4 and The Stetchkov Syndicate are read from the engine's
// own code. When that code looks different, the game keeps its original picture.
#include "display.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <vector>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace display {
namespace {

int g_fpsLimit = 0;

template <typename T>
T& At(void* object, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<char*>(object) + offset);
}

// ---- canvas ------------------------------------------------------------------------------
constexpr size_t kCanvasClipX = 0x40, kCanvasSizeX = 0x64, kCanvasUtil = 0xB0;
constexpr size_t kUtilVertices = 0x94, kVertexSize = 0x18;  // TArray of corners, x first
constexpr size_t kViewportMouseX = 0x3C;  // float, in pixels of the window
size_t g_canvasViewport = 0;              // UCanvas::Viewport
size_t g_viewportSizeX = 0;               // UViewport::SizeX, SizeY behind it
size_t g_viewportRender = 0;              // UViewport::RI, the render interface

void* g_canvas = nullptr;
float g_offset = 0;   // pixels left of the 4:3 canvas; 0 = nothing to do
float g_width = 0;    // width of the 4:3 canvas
float g_real = 0;     // width of the screen
bool g_inHud = false;
bool g_inPortal = false, g_portalPlaced = false;

using CanvasFn = void(__fastcall*)(void*, void*);
using TileFn = void(__fastcall*)(void*, void*, float, float, float, float, float, float, float, float, float, void*, DWORD);
using WithCanvasFn = void(__fastcall*)(void*, void*, void*);
using ScriptFn = void(__fastcall*)(void*, void*, void*, void*);
using SetViewportFn = void(__fastcall*)(void*, void*, int, int, int, int, float, float);
CanvasFn oUpdate;
TileFn oTile;
CanvasFn oFlush;
WithCanvasFn oPreRender, oHudPostRender;
ScriptFn oDrawPortal;
SetViewportFn oSetViewport;

void __fastcall hkUpdate(void* canvas, void* edx) {
    oUpdate(canvas, edx);
    void* viewport = At<void*>(canvas, g_canvasViewport);
    g_canvas = canvas;
    g_offset = 0;
    if (!viewport) return;
    const int w = At<int>(viewport, g_viewportSizeX), h = At<int>(viewport, g_viewportSizeX + 4);
    const int narrow = h * 4 / 3;
    if (w <= narrow + 2) return;
    g_real = static_cast<float>(w);
    g_width = static_cast<float>(narrow);
    g_offset = static_cast<float>((w - narrow) / 2);
    At<float>(canvas, kCanvasClipX) = g_width;
    At<int>(canvas, kCanvasSizeX) = narrow;
}

// The canvas' own drawing. The engine also draws whole-screen effects with other helpers.
bool IsCanvas(void* util) { return g_offset > 0 && g_canvas && At<void*>(g_canvas, kCanvasUtil) == util; }

void __fastcall hkTile(void* self, void* edx, float x1, float y1, float x2, float y2, float u1, float v1, float u2,
                       float v2, float z, void* material, DWORD color) {
    if (!IsCanvas(self)) {
        // The black area behind a camera picture has its own helper.
        const float by = g_inPortal ? g_offset : 0;
        return oTile(self, edx, x1 + by, y1, x2 + by, y2, u1, v1, u2, v2, z, material, color);
    }
    if (x1 > 1.0f || x2 < g_width - 1.0f)
        return oTile(self, edx, x1, y1, x2, y2, u1, v1, u2, v2, z, material, color);
    const float left = -g_offset, right = g_real - g_offset;
    if (!g_inHud) return oTile(self, edx, left, y1, right, y2, u1, v1, u2, v2, z, material, color);
    // A mask over the view, such as a rifle scope: keep its shape and continue its edges.
    const float texel = u2 > u1 ? 0.5f : -0.5f;
    oTile(self, edx, left, y1, x1, y2, u1 + texel, v1, u1 + texel, v2, z, material, color);
    oTile(self, edx, x1, y1, x2, y2, u1, v1, u2, v2, z, material, color);
    oTile(self, edx, x2, y1, right, y2, u2 - texel, v1, u2 - texel, v2, z, material, color);
}

// Everything on the canvas, text included, waits here as corners on the 4:3 canvas.
void __fastcall hkFlush(void* self, void* edx) {
    if (IsCanvas(self)) {
        char* vertex = At<char*>(self, kUtilVertices);
        for (int n = At<int>(self, kUtilVertices + 4); vertex && n > 0; --n, vertex += kVertexSize)
            *reinterpret_cast<float*>(vertex) += g_offset;
    }
    oFlush(self, edx);
}

// The menus copy the mouse position here, once per frame.
void __fastcall hkPreRender(void* self, void* edx, void* canvas) {
    void* viewport = canvas && g_offset > 0 ? At<void*>(canvas, g_canvasViewport) : nullptr;
    if (!viewport) return oPreRender(self, edx, canvas);
    const float mouse = At<float>(viewport, kViewportMouseX);
    At<float>(viewport, kViewportMouseX) = mouse - g_offset;
    oPreRender(self, edx, canvas);
    At<float>(viewport, kViewportMouseX) = mouse;
}

void __fastcall hkHudPostRender(void* self, void* edx, void* canvas) {
    const bool before = g_inHud;
    g_inHud = true;
    oHudPostRender(self, edx, canvas);
    g_inHud = before;
}

// A camera picture inside the HUD (team mates, snipers): its first SetViewport places it.
void __fastcall hkSetViewport(void* self, void* edx, int x, int y, int w, int h, float z0, float z1) {
    if (g_inPortal && !g_portalPlaced) {
        g_portalPlaced = true;
        x += static_cast<int>(g_offset);
    }
    oSetViewport(self, edx, x, y, w, h, z0, z1);
}

void __fastcall hkDrawPortal(void* canvas, void* edx, void* stack, void* result) {
    void* viewport = g_offset > 0 ? At<void*>(canvas, g_canvasViewport) : nullptr;
    void* render = viewport ? At<void*>(viewport, g_viewportRender) : nullptr;
    if (render && !oSetViewport) {
        void* target = (*static_cast<void***>(render))[4];
        if (MH_CreateHook(target, reinterpret_cast<void*>(&hkSetViewport), reinterpret_cast<void**>(&oSetViewport)) == MH_OK)
            MH_EnableHook(target);
    }
    g_inPortal = render != nullptr;
    g_portalPlaced = false;
    oDrawPortal(canvas, edx, stack, result);
    g_inPortal = false;
}

// ---- camera ------------------------------------------------------------------------------
struct Three {
    DWORD v[3];
};
using CameraFn = void*(__fastcall*)(void*, void*, void*, void*, void*, Three, Three, float);
CameraFn oCamera;

void* __fastcall hkCamera(void* self, void* edx, void* viewport, void* target, void* actor, Three at, Three rotation,
                          float fov) {
    // Only for the screen itself, which is a part of the viewport object; not for mirrors,
    // shadows, security screens and other pictures with their own shape.
    const char *vp = static_cast<char*>(viewport), *rt = static_cast<char*>(target);
    if (vp && rt > vp && rt < vp + 0x400 && !g_inPortal) {
        const float w = static_cast<float>(At<int>(viewport, g_viewportSizeX));
        const float h = static_cast<float>(At<int>(viewport, g_viewportSizeX + 4));
        const float wider = h > 0 ? w / h * 0.75f : 1.0f;
        constexpr float kHalfDegree = 3.14159265f / 360.0f;
        if (wider > 1.01f && fov > 1.0f && fov < 170.0f)
            fov = std::atan(std::tan(fov * kHalfDegree) * wider) / kHalfDegree;
    }
    return oCamera(self, edx, viewport, target, actor, at, rotation, fov);
}

// ---- frame rate --------------------------------------------------------------------------
using RateFn = float(__fastcall*)(void*, void*);
RateFn oRate;

int ScreenRate() {
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &m) || m.dmDisplayFrequency < 60) return 60;
    return static_cast<int>(m.dmDisplayFrequency);
}

// 0 means no limit. The game has none alone, 60 as a host and at most 90 as a client.
float __fastcall hkRate(void* self, void* edx) {
    const float game = oRate(self, edx);
    if (g_fpsLimit < 0) return game;  // "original"
    static const int screen = ScreenRate();
    return static_cast<float>(g_fpsLimit > 0 ? g_fpsLimit : screen);
}

// ---- finding the functions ---------------------------------------------------------------
// The exports are jumps to the real functions.
BYTE* Target(HMODULE dll, const char* name) {
    BYTE* p = reinterpret_cast<BYTE*>(GetProcAddress(dll, name));
    if (p && *p == 0xE9) p += 5 + *reinterpret_cast<int*>(p + 1);
    return p;
}

// Finds bytes in the first part of a function; -1 matches anything.
BYTE* Find(BYTE* from, size_t length, std::initializer_list<int> bytes) {
    for (size_t i = 0; from && i + bytes.size() <= length; ++i) {
        size_t k = 0;
        for (int b : bytes) {
            if (b >= 0 && from[i + k] != b) break;
            ++k;
        }
        if (k == bytes.size()) return from + i;
    }
    return nullptr;
}

bool FindOffsets(HMODULE engine) {
    // mov esi,[ebx+Viewport]; fild [esi+SizeX]; fst [ebx+40h] ... mov [ebx+64h],eax
    BYTE* p = Find(Target(engine, "?Update@UCanvas@@UAEXXZ"), 0x100,
                   {0x8B, 0xB3, -1, -1, 0, 0, 0xDB, 0x86, -1, -1, 0, 0, 0xD9, 0x53, 0x40, 0xE8, -1, -1, -1, -1, 0x89, 0x43, 0x64});
    if (!p) return false;
    g_canvasViewport = *reinterpret_cast<DWORD*>(p + 2);
    g_viewportSizeX = *reinterpret_cast<DWORD*>(p + 8);
    // mov eax,[ebx+B0h]; test eax,eax
    if (!Find(p, 0x40, {0x8B, 0x83, kCanvasUtil, 0, 0, 0, 0x85, 0xC0})) return false;
    // push 18h; lea esi,[ebx+94h]
    if (!Find(Target(engine, "?DrawTile@FCanvasUtil@@QAEXMMMMMMMMMPAVUMaterial@@VFColor@@@Z"), 0x100,
              {0x6A, kVertexSize, 0x8D, 0xB3, kUtilVertices, 0, 0, 0}))
        return false;
    // mov ecx,[edi+Viewport]; mov ecx,[ecx+RI]; mov edx,[ecx]; call [edx]
    p = Find(Target(engine, "?execDrawPortal@UCanvas@@QAEXAAUFFrame@@QAX@Z"), 0x400,
             {0x8B, 0x8F, static_cast<int>(g_canvasViewport & 0xFF), 0, 0, 0, 0x8B, 0x89, -1, -1, 0, 0, 0x8B, 0x11, 0xFF, 0x12});
    if (!p) return false;
    g_viewportRender = *reinterpret_cast<DWORD*>(p + 8);
    return true;
}

// ---- settings ----------------------------------------------------------------------------
struct Size {
    int w, h;
    bool operator<(const Size& o) const { return w != o.w ? w < o.w : h < o.h; }
};

Size Desktop() {
    wchar_t test[32] = {};
    int w = 0, h = 0;
    if (GetEnvironmentVariableW(L"SWAT4ONLINE_TESTSCREEN", test, 32) && swscanf(test, L"%dx%d", &w, &h) == 2) return {w, h};
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &m) && m.dmPelsWidth >= 800)
        return {static_cast<int>(m.dmPelsWidth), static_cast<int>(m.dmPelsHeight)};
    return {GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

// Sets "key=value" on the first line with that key. Returns false when there is none.
bool SetFirst(std::string* ini, const std::string& key, const std::string& value) {
    size_t at = ini->find("\n" + key + "=");
    if (at == std::string::npos) return false;
    at += key.size() + 2;
    ini->replace(at, ini->find_first_of("\r\n", at) - at, value);
    return true;
}

void PrepareResolution(const std::wstring& dir, const std::wstring& homeDir, const wchar_t* file, std::string* own) {
    const std::string marker = "screen_" + util::Narrow(file);
    if (!util::IniGet(*own, marker).empty()) return;
    std::string ini = util::ReadTextFile(homeDir + L"\\" + file);
    const bool first = ini.empty();
    if (first) ini = util::ReadTextFile(dir + L"\\Default.ini");
    const Size s = Desktop();
    const std::string w = std::to_string(s.w), h = std::to_string(s.h);
    // FirstRun=0 makes the game choose 1024x768 again at every start.
    if (!SetFirst(&ini, "FirstRun", "1") || !SetFirst(&ini, "FullscreenViewportX", w) ||
        !SetFirst(&ini, "FullscreenViewportY", h))
        return;
    SetFirst(&ini, "WindowedViewportX", w);
    SetFirst(&ini, "WindowedViewportY", h);
    if (first) {
        // What the game itself chooses on any video card of the last fifteen years.
        SetFirst(&ini, "RenderDetail", "3");
        SetFirst(&ini, "FirstRun", "1\r\nBestGuessDefaultRenderDetail=3\r\nBestGuessDefaultAllow20Shaders=1\r\n"
                                   "BestGuessDefaultResolutionX=" + w + "\r\nBestGuessDefaultResolutionY=" + h);
    } else {
        SetFirst(&ini, "BestGuessDefaultResolutionX", w);
        SetFirst(&ini, "BestGuessDefaultResolutionY", h);
    }
    util::CreateDirs(homeDir);
    if (!util::WriteTextFile(homeDir + L"\\" + file, ini)) return;
    *own += marker + "=" + w + "x" + h + "\r\n";
    util::Log(L"mod", "beeld: ingesteld op " + w + "x" + h);
}

void PrepareChoices(const std::wstring& dir, const std::wstring& homeDir) {
    const std::wstring target = homeDir + L"\\SwatGUIState.ini";
    std::string ini = util::ReadTextFile(target);
    if (ini.empty()) ini = util::ReadTextFile(dir + L"\\DefSwatGUIState.ini");
    const std::string key = "\nScreenResolutionChoices=";
    const size_t at = ini.find(key);
    if (at == std::string::npos) return;

    std::set<Size> sizes{Desktop()};
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &m); ++i)
        if (m.dmBitsPerPel == 32 && m.dmPelsWidth >= 800 && m.dmPelsHeight >= 600)
            sizes.insert({static_cast<int>(m.dmPelsWidth), static_cast<int>(m.dmPelsHeight)});
    std::string lines;
    for (const Size& s : sizes) lines += key.substr(1) + std::to_string(s.w) + "x" + std::to_string(s.h) + "\r\n";

    std::string out = ini.substr(0, at + 1) + lines;
    for (size_t pos = at + 1; pos < ini.size();) {
        size_t end = ini.find('\n', pos);
        end = end == std::string::npos ? ini.size() : end + 1;
        if (ini.compare(pos, key.size() - 1, key, 1, key.size() - 1) != 0) out += ini.substr(pos, end - pos);
        pos = end;
    }
    if (out == ini) return;
    util::CreateDirs(homeDir);
    util::WriteTextFile(target, out);
}

}  // namespace

void PrepareSettings(const std::wstring& baseDir, const std::wstring& home) {
    const std::wstring ownPath = home + L"\\swat4online.ini";
    std::string own = util::ReadTextFile(ownPath);
    const std::string before = own;
    if (own.empty())
        own = "# swat4-online\r\n"
              "# fps_limit: 0 = verversingssnelheid van het scherm, -1 = zoals het oude spel, of een getal\r\n"
              "fps_limit=0\r\n";
    g_fpsLimit = std::atoi(util::IniGet(own, "fps_limit").c_str());
    if (g_fpsLimit > 0) g_fpsLimit = std::max(30, g_fpsLimit);

    const std::wstring exe = util::ModulePath(nullptr);
    const bool tss = _wcsicmp(exe.substr(exe.find_last_of(L'\\') + 1).c_str(), L"Swat4X.exe") == 0;
    const std::wstring sub = tss ? L"\\ContentExpansion\\System" : L"\\Content\\System";
    PrepareResolution(baseDir + sub, home + sub, tss ? L"Swat4X.ini" : L"Swat4.ini", &own);
    PrepareChoices(baseDir + sub, home + sub);
    if (own != before) util::WriteTextFile(ownPath, own);
}

bool Install() {
    HMODULE engine = GetModuleHandleW(L"Engine.dll");
    if (!engine) return false;
    auto hook = [&](const char* name, auto detour, auto* original) {
        FARPROC target = GetProcAddress(engine, name);
        return target && MH_CreateHook(reinterpret_cast<LPVOID>(target), reinterpret_cast<LPVOID>(detour),
                                       reinterpret_cast<LPVOID*>(original)) == MH_OK;
    };
    bool ok = hook("?GetMaxTickRate@UGameEngine@@UAEMXZ", &hkRate, &oRate);
    if (!ok) util::Log(L"mod", "beeld: framerate blijft zoals het spel hem kiest");
    const bool wide =
        FindOffsets(engine) && hook("?Update@UCanvas@@UAEXXZ", &hkUpdate, &oUpdate) &&
        hook("?DrawTile@FCanvasUtil@@QAEXMMMMMMMMMPAVUMaterial@@VFColor@@@Z", &hkTile, &oTile) &&
        hook("?Flush@FCanvasUtil@@QAEXXZ", &hkFlush, &oFlush) &&
        hook("?MasterProcessPreRender@UInteractionMaster@@QAEXPAVUCanvas@@@Z", &hkPreRender, &oPreRender) &&
        hook("?eventPostRender@AHUD@@QAEXPAVUCanvas@@@Z", &hkHudPostRender, &oHudPostRender) &&
        hook("?execDrawPortal@UCanvas@@QAEXAAUFFrame@@QAX@Z", &hkDrawPortal, &oDrawPortal) &&
        hook("??0FCameraSceneNode@@QAE@PAVUViewport@@PAVFRenderTarget@@PAVAActor@@VFVector@@VFRotator@@M@Z", &hkCamera,
             &oCamera);
    if (!wide) util::Log(L"mod", "beeld: breedbeeld niet beschikbaar, onbekende versie van Engine.dll");
    return ok && wide;
}

void FixRefreshRate(D3DPRESENT_PARAMETERS* p) {
    if (p->Windowed) return;
    DWORD best = 0;
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &m); ++i)
        if (m.dmBitsPerPel == 32 && m.dmPelsWidth == p->BackBufferWidth && m.dmPelsHeight == p->BackBufferHeight)
            best = std::max(best, m.dmDisplayFrequency);
    if (best > p->FullScreen_RefreshRateInHz) p->FullScreen_RefreshRateInHz = best;
}

}  // namespace display
