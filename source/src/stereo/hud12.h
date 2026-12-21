#pragma once
#include <cstdint>

struct ID3D12Device;
struct ID3D12Resource;

namespace gowvr::stereo {

// GoWR sharp HUD (GoW 2018 D-104 sharpui.cpp, D3D12) - see hud12.cpp.
void Hud12OnDevice(ID3D12Device* dev);  // device created (d3d12_hooks): the device / list / resource hooks
// game thread, after View_Update of the 2D UI views g_views[2] / [3]: marked (stereo frames / the flat test / the
// probe); true = marked
bool Hud12MarkView(uint8_t* view, bool stereo);
bool Hud12Active();   // the sharp HUD draws the UI this frame (rvseam: the UI views are not scaled then)
// running totals: marked UI view updates, refused marks, UI draws seen, redirected, render-pass skips, size skips, layer
// resolves (the HUD peek's evidence: does the game draw its HUD at all, and where do the draws go)
void Hud12Counters(uint64_t c[7]);
float Hud12Aspect();  // the HUD image's width / height (the vertical fix of its paste / layer)
void Hud12Command(const char* what, const char* arg);  // `sharpui on|off|flat on|off|status`
void Hud12Probe(int frames);            // diagnostic `hudprobe [frames]`: where the UI's draws go, logged
void Hud12OnSubmit(void* queue, unsigned n, void* const* lists);  // ExecuteCommandLists (any queue), before the original
void Hud12OnPresent(void* swapChain);  // Present, before the screenshot / eye copy: the HUD pasted onto the back buffer
// GoW 2018 D-246 SharpUiHudLayer: this eye's HUD for its own OpenXR quad (xr.cpp, render thread): a texture in the
// headset's swapchain format, COPY_SOURCE, premultiplied; sx / sy = the HUD's size in the eye's frustum. False: none
// GoW 2018 D-329, Present after every headset copy: while the HUD goes to the headset as its own layer, the same HUD pasted
// into the back buffer for the desktop window (the game's picture has none then)
// GoWR owner 2026-12-06 ("make on desktop window show the sharp hud and bigger scale ... the full 16:9 scale"): `rect`
// (x, y, w, h in back-buffer pixels - the part the window shows - and its on-screen width / height) = the HUD drawn over
// it at the flat game's size, after the picture is cropped into it; nullptr = at the headset's UI scale about the back
// buffer's centre (2018 D-329)
void Hud12DesktopPaste(void* swapChain, const float* rect = nullptr);
bool Hud12Layer(int eye, ID3D12Resource** tex, uint32_t* w, uint32_t* h, float* sx, float* sy);

}  // namespace gowvr::stereo
