#pragma once

namespace gowvr::stereo {

// D-008 (GoW 2018): depth of field off in VR - forces the post-effect DoF enable and CoC scale to 0 after the engine
// computes them (FUN_1404dd6f0), the engine's own DoF-disabled state. Installed at load, idle until NoDepthOfField(true).
bool PostFxInstall();
void NoDepthOfField(bool on);

}  // namespace gowvr::stereo
