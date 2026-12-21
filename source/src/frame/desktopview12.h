#pragma once
// GoW 2018 D-329 (v0.3.0, playbook 08.2 / 08.4) for GoWR (D3D12): the desktop window's picture while VR runs (owner 2018,
// 2026-11-15: "make the window resizable; nothing may break", "the default size HD", "16:9 with crop, no black bars", "in
// the desktop window I cannot see the HUD", "two views left and right are fighting over which one should show").
struct IDXGISwapChain3;

namespace gowvr::frame {
// Render thread, each Present, LAST - after every headset copy (eyes12 / xr) and the screenshot, right before the game's
// own Present. `eye` = the eye this Present's back buffer holds (stereo::EyesPacketEye before the Present handler: 0 /
// 1, -1 mono / flat). While the window is the mod's (rendersize_gowr DesktopWindowClient):
//  1. the HUD the headset got as its own layer pasted into the back buffer (hud12 Hud12DesktopPaste);
//  2. GoWR owner 2026-11-28 ("both eyes combined, instead of one ... dont forget about the sharp hud"): desktop_eyes 2
//     (default) - both eyes side by side, each half the part of that eye's latest picture (HUD included) its lens shows,
//     cut to fill the half; 1 - one eye steadily (08.2): each left picture kept, each right one replaced by it; 0 - each
//     Present's eye as it comes (also the old desktop_one_eye 0);
//  3. otherwise the picture fitted into the window's shape: the square 3D view cropped to fill it (no bars), flat screens
//     whole with black bars (DXGI stretches the back buffer onto the client area).
// gowrvr.ini desktop_fit 0 = no fit, desktop_crop 0 = bars in 3D too.
void DesktopViewOnPresent(IDXGISwapChain3* sc, int eye);
}  // namespace gowvr::frame
