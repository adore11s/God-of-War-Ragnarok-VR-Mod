#pragma once
#include <cstdint>

namespace gowvr::input {

// GoWR virtual pad (vpad_gowr.cpp): the exported XInputGetState / XInputSetState of the xinput1_4 proxy merge the VR
// controllers into user 0 and send the game's rumble to them. On by default (`vpad on|off`).
void VpadEnable(bool on);
uint64_t VpadPolls();
// DllMain: the game's libScePad look-ups (GetProcAddress) - the PlayStation pad mode
void VpadInstall();
// D-111 / D-217: 0 Xbox (XInput user 0), 1 PlayStation (the game's own PlayStation pad: PlayStation button prompts);
// saved in gowrvr.ini pad_mode. The VR settings panel's "Controller buttons", F10 / F11.
void SetPadMode(int mode);
// diagnostic (harness): this pad state merged into XInput user 0 for `ms`
void PadInject(unsigned buttons, int ms, float lx = 0, float ly = 0, float rx = 0, float ry = 0, float lt = 0, float rt = 0);
int PadMode();
// what the game got from XInput user 0 last (2018 vpad): the left stick (-1 .. 1) and whether the block button (L1) is held
void PlayerLeftStick(float* x, float* y);
void ImportWatch();  // D-287: the game's pad import slots taken back from a module that hooked over them (1 Hz)
bool GameBlockHeld();
float GameLeftTrigger();  // D-078: the left trigger (aim) the game last received, 0..1
// D-245: aiming / looking with any device - the aim input (VR / Xbox LT, a PlayStation pad's L2, the aim_key Left Ctrl in
// the game's foreground) and a real pad's right stick / the mouse turning the camera (the last 150 ms)
bool PlayerAimInput();
bool ExternalLookActive();
// GoW 2018 D-331: a real gamepad's A (Xbox, Steam Input's virtual pad) / Cross (PlayStation) held now - the welcome windows
bool PadConfirmHeld();
// (D-262's HUD peek as a finger on the touchpad - SetHudTouch / HudTouchPossible - removed with the head peek, GoW 2018
// D-311 / v0.2.9)

}  // namespace gowvr::input
