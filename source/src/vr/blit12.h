#pragma once
#include <cstdint>
#include <dxgiformat.h>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12Resource;
struct ID3D12GraphicsCommandList;

namespace gowvr::vr::blit {

// D3D12 full-screen-triangle blit for the OpenXR swapchains (GoWR). Our own root signature / PSOs / descriptor rings /
// command lists, executed on the game's queue right before its Present, so queue order makes the game's frame
// complete before we sample it and the runtime (which waits on the same queue when an image is released) sees our
// writes. Render thread only.
bool Init(ID3D12Device* dev, ID3D12CommandQueue* queue);
bool Ready();
void Prewarm(DXGI_FORMAT fmt);  // build the eye images' pipelines (normal + low-health vignette) now, not at first use
// Starts this Present's recording (waits for the GPU to finish the context recorded 4 Presents ago). False: skip.
bool Begin();
// Draws `src` (any state the game leaves a presentable / sampled texture in: COMMON == PRESENT) into `dst` (an
// OpenXR swapchain image: RENDER_TARGET on acquire and on release, per XR_KHR_D3D12_enable). `linearize`: the
// source holds gamma-encoded SDR and the target is an _SRGB format. `dither`: +-0.5 of an 8-bit step, a fixed
// per-pixel pattern (GoW 2018 12856db: no banding in fog / god rays for a Quest stream to turn into flicker).
// `srcRect` (u0, v0, width, height in the source, null = all of it): the Quest Link crop to the eye's own frustum.
bool Draw(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, bool linearize,
          bool dither = false, const float* srcRect = nullptr);
// GoW 2018 D-329: `src` drawn into dstRect (x, y, w, h pixels of `dst`, which may reach past it - clipped), after a black
// clear of `dst` when clearBlack (the desktop window's letterbox / crop, frame/desktopview12)
bool DrawFit(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, const float* srcRect,
             const float dstRect[4], bool clearBlack);
// `src`'s srcRect drawn ONLY into dstRect (x, y, w, h pixels) of `dst` - the rest of `dst` untouched (DrawFit draws the
// whole target first). GoWR owner 2026-11-28: the desktop window's two eyes side by side
bool DrawRect(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, const float* srcRect,
              const float dstRect[4]);
// GoW 2018 D-310: AFR's stale eye `src` (rendered with frustum srcTan, tan l r u d) drawn as seen from this frame's
// orientation with frustum outTan; rot = the rows of was^T x now (eye now -> eye as rendered), row-major 3 x 3
bool DrawReproject(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, bool linearize,
                   bool dither, const float outTan[4], const float srcTan[4], const float rot[9]);
bool ReprojectReady();
// GoWR owner 2026-11-30 23:00: `src` (an eye's picture) redrawn by the native space warp (stereo/warpshader.h): `data` = its capture
// (readable by every shader), k = the shader's 60 values, viewport x, y, w, h (pixels; may reach past the target)
bool DrawWarp(ID3D12Resource* src, ID3D12Resource* data, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h,
              const float k[60], bool dither, const float viewport[4]);
bool WarpReady();
// GoW 2018 D-267: the low-health vignette over `dst` (an eye image in RENDER_TARGET, after its Draw) - from innerRad to
// outerRad off the axis of the frustum tanLRUD (tan left, right, up, down), dark red `red`, up to `strength` alpha
bool Vignette(ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, const float tanLRUD[4], float strength,
              float innerRad, float outerRad, float red);
// Copies 0xAARRGGBB pixels (w x h, sRGB) into `dst` (a swapchain image in RENDER_TARGET) - the VR settings panel.
// `rgba`: the target's byte order is R, G, B, A (R8G8B8A8) rather than B, G, R, A.
bool Upload(ID3D12Resource* dst, const uint32_t* argb, uint32_t w, uint32_t h, bool rgba);
// Closes the recording and executes it on the queue (every source back in COMMON / PRESENT).
void Submit();
// The command list of the current recording (null outside Begin/Submit) - for copies of our own (HMD capture).
ID3D12GraphicsCommandList* List();
void Shutdown();

}  // namespace gowvr::vr::blit
