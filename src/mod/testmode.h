#pragma once
#include <windows.h>
#include <d3d9.h>

#include <string>

// The invisible desktop the launcher starts background tests on.
constexpr wchar_t kTestDesktop[] = L"swat4-online-test";

// Returns false when the game could disturb the user; it must not run then.
bool EnableTestMode(const std::wstring& home);

// Called by the Direct3D hooks (d3d.cpp) while testing.
namespace testmode {
IDirect3D9* CreateD3D(UINT sdk);
void ForceWindowed(D3DPRESENT_PARAMETERS* p, HWND focus);
void OnDevice(IDirect3DDevice9* dev);
void BeforePresent(IDirect3DDevice9* dev);
}  // namespace testmode
