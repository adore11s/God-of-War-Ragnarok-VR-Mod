#pragma once
// D-104 sharp HUD: the game draws its UI unscaled into a mod-owned transparent target, which is mip-filtered and pasted
// into each eye image at the HUD scale (ui_scale) - with the aiming reticle region at its own scale.
#include <cstdint>
#include <d3d11.h>

namespace gowvr::stereo {

void SharpUiInstall(ID3D11DeviceContext* ctx);  // device creation (after cbprobe): immediate-context hooks
// Game thread, from UiScaleView: true = this 2D UI view is drawn unscaled and marked for the composite (the caller then
// does not scale it); false = sharp HUD off / not working - the caller scales the view as before
bool SharpUiMarkView(uint8_t* view);
// Render thread, right before an eye image is copied from the backbuffer and at Present: paste this eye's HUD
void SharpUiFinish(ID3D11DeviceContext* ctx, ID3D11Texture2D* bb);
void SharpUiOnResize();              // swapchain ResizeBuffers: drop our view of the backbuffer
void SharpUiEnable(bool on);         // command "sharpui on|off", gowrvr.ini sharp_ui
void SharpUiReticleScale(float s);   // command "uireticle <s>", gowrvr.ini ui_reticle_scale
void SharpUiProbe(int frames);       // command "sharpui probe [frames]": where the UI view data goes (log)
void SharpUiHudShot();              // command "sharpui hudshot": HUD target read back (log + shots/hud_target.png)
bool SharpUiActive();                // the HUD is drawn by the sharp HUD now (on, hooks complete, not fallen back)
void SharpUiPresentTick();           // Present (render thread), before SharpUiFinish

}  // namespace gowvr::stereo
