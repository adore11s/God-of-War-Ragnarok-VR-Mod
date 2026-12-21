#pragma once
// Square VR picture (port of gowvr frame/rendersize.cpp, GoW 2018 v0.2.0 / v0.2.1 "Auto"): while VR runs the game
// renders N x N - the size the headset asks for (gowrvr.ini render_size_auto=1) or render_size - whatever the monitor's
// resolution, and in Windowed mode its window on the monitor is a small square (gowrvr.ini desktop_window). The
// headset's eyes are close to square, so a 16:9 frame wasted width.
#include <cstddef>
#include <cstdint>

struct IDXGISwapChain;

namespace gowvr::frame {

// DllMain: GoWR.exe's GetWindowPlacement import (the window as the player had it while it is small)
void InstallRenderSize();
// Render thread, each Present: the game window (the swapchain's), square on while VR runs, the small window kept.
// flat2D: this frame is a flat 2D screen (pause menu / loading) - those keep the window's own size
void RenderSizeTick(IDXGISwapChain* sc, bool vrRunning, bool flat2D);
// Render thread: the frame size a stereo (flatFrame false) or flat 2D screen frame should have now - a frame of another
// size is from the switch between them (the game resizes a frame or two later). False = any.
bool RenderSizeExpected(bool flatFrame, uint32_t* w, uint32_t* h);
// xr.cpp, each session: the larger side of the eye image the runtime asks for
void SetRuntimeEyeSize(int px);
int AutoRenderSize();
// GoW 2018 D-329 (v0.3.0), render thread: the desktop window's real client size while it is the mod's (VR, Windowed; the
// player may resize it, 16:9) - the picture is fitted into it (desktopview12). False = the game's own window.
bool DesktopWindowClient(int* w, int* h);
// D-329c, render thread: the game renders the square stereo view now (not a flat screen)
bool SquareViewNow();
// GoWR owner 2026-11-28 ("fix desktop window, when i try to resize it kind of break"): the back buffer the window shows,
// each Present (desktopview12) - with DXGI_SCALING_NONE the window can show no more than it, so it caps the window's size
void NoteBackBufferSize(uint32_t w, uint32_t h, bool unscaled);
// GoWR owner 2026-11-28 ("it only crashed when i closed the window"): the game's window is closing (WM_CLOSE / WM_DESTROY)
bool RenderSizeClosing();
void RenderSizeDiagText(char* out, size_t n);

}  // namespace gowvr::frame
