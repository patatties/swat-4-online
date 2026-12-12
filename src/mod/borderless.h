#pragma once

#include <d3d9.h>

// Full screen without touching the resolution of Windows: a window without a border that covers
// the monitor. The picture is scaled to fit, with black bars when the shape differs.
namespace borderless {

// Before MH_EnableHook.
bool Install();

// Before CreateDevice and Reset: turns a full-screen request into the window.
void Prepare(D3DPRESENT_PARAMETERS* p, HWND focus);

// When the video card refuses that: the plainest request there is.
void Simplify(D3DPRESENT_PARAMETERS* p);

// After CreateDevice.
void OnDevice(IDirect3DDevice9* dev);

// Applies the brightness, contrast and gamma settings to the finished picture.
void DrawGamma(IDirect3DDevice9* dev);

// Where Present puts the picture; nullptr = the whole window.
const RECT* Target();

// From pixels of the window to pixels of the picture.
void ScaleMouse(float* x, float* y);

}  // namespace borderless
