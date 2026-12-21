#pragma once
#include <cstdint>

namespace gowvr::stereo {

// R1 (native re-entry) for GoWR: hook on FrameGraph_BuildAndKick 0x14038a3a0 (r1gowr.cpp, docs/FRAME_MAP.md).
bool R1Install();
void R1Observe(int frames);   // log the next n kicks with the render-side counters
void R1Double(int frames, unsigned mask = 0xfb);  // zero-delta double kick for n frames (between-eyes mask)
uint64_t R1Kicks();
int R1ListSet(const void* list);  // chunk-context set (0 / 1) a command list belongs to, -1 none
int R1CtxSet();                   // the chunk-context set selected now (1 from between the eyes until the next kick)
bool R1Doubling();
void R1Eyes(float sep);
void R1Vr(bool on);           // VR stereo: continuous double kick with head-tracked eyes (headcam_gowr, eyes12)
bool R1VrOn();
// D-241 AFR rendering: the eye the current single-kick frame renders (0 / 1), -1 = not AFR (double kick or flat)
int R1AfrEye();
bool R1MonoNow();  // GoW 2018 D-294: this frame is one picture from the head's centre for both eyes
// the game's pause menu is open (byte 0x1439bfe27, Lua SetInPauseMenu) - the VR settings panel shows then
bool PauseMenuOpen();
// playbook 10.6: the game's Options screen opened from the main menu (UI_Hooks_EnterSettingsFromFrontEnd .. Exit)
bool FrontEndOptionsOpen();
// GoWR owner 2026-12-09: the game's main menu is up (vr/welcomerules.h MainMenu: its shell's named event until a loading screen,
// the pause menu or 5 s of gameplay) - the welcome windows show there too (any thread)
bool R1MainMenu();
int R1LoadsFinished();  // GoW 2018 D-271: loading states ended this session
bool R1Flat2DNow();  // the last kick was a flat 2D screen frame (pause menu / loading) in VR
void R1Screen2D(int mode);  // 0 off, 1 auto (pause menu / loading), 2 force       // eye separation (metres) for double frames; 0 = zero delta

}  // namespace gowvr::stereo
