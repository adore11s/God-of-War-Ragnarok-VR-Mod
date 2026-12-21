#pragma once
#include <cstdint>
#include <dxgiformat.h>

struct ID3D12Device;
struct ID3D12Resource;

namespace gowvr::stereo {

// Fixed foveated rendering (GoWR owner 2026-11-28: "yes build fixed foveated") - D3D12 variable rate shading (VRS tier 2)
// inside the game's own scene passes, so it works the same on every headset and runtime. See foveated12.cpp.
void FovOnDevice(ID3D12Device* dev);  // hud12 Hud12OnDevice: the GPU's VRS support
// Recording thread (hud12's OMSetRenderTargets / BeginRenderPass hooks, after the game bound its targets): the
// shading-rate image to bind for this pass, nullptr = none (the full rate). nRt = bound render targets, w / h / fmt =
// the first one's, bbTarget = it is the back-buffer-sized image of the back buffer's format (the game's UI / the
// upscaled picture - never foveated), bbW / bbH = the back buffer's size
ID3D12Resource* FovWant(uint32_t nRt, uint64_t w, uint32_t h, DXGI_FORMAT fmt, bool hasDsv, bool bbTarget, uint32_t bbW,
                        uint32_t bbH);
void FovCounted(bool bound);  // a list's shading-rate image was bound (true) / unbound (false) - counters for the log
void FovGameUsesVrs(const char* what);  // the game called RSSetShadingRate* itself: the mod's foveation steps aside
void FovOnPresent();  // render thread, each Present before the headset copies: settings, the images, the log
void FovCommand(const char* arg);  // `foveated 0..3 | flat on|off | status`
float FovPreset();  // the active preset (0 off .. 3), for the summary / panel
// the 4x4 ring's start (elliptical radius over the eyes' half field of view, 1 = the lens edge) while foveated rendering
// is on, 1 when off - the desktop window's merged picture stays inside it (frame/desktopview12)
float FovOuterRadius();

}  // namespace gowvr::stereo
