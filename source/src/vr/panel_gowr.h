#pragma once
// VR settings panel (port of gowvr vr/panel.cpp; GoW 2018 owner 2026-10-17: "a new VR menu panel next to the flat
// screen, to the right"). Ragnarok colours (owner 2026-10-20: "the same as the GoW 2018 panel, but dark blue like the
// Ragnarok logo"). Shown next to the flat 2D screen while the game's pause menu is open. Point with either controller and
// pull its trigger: turning (smooth + speed / snap + angle), rendering method (Native / AFR), first person in gameplay
// and cutscenes, VR off - each saved in gowrvr.ini at once.
#include "xr.h"
#include <cstdint>

namespace gowvr::vr {

struct PanelLayer {
    Pose pose{};             // the panel quad (LOCAL space)
    float w = 0.f, h = 0.f;  // metres
    const uint32_t* pixels = nullptr;  // pw x ph, 0xAARRGGBB (sRGB) - new content when dirty
    int pw = 0, ph = 0;
    bool dirty = false;
    bool cursor = false;     // a controller points at the panel: the dot
    Pose cursorPose{};
    float cursorSize = 0.f;
};

// Render thread, a flat 2D screen frame: the panel for this frame next to the screen (its pose and size) for the head
// at `head`; false = no panel (the pause menu is closed). Handles pointing and clicks.
bool PanelFrame(const InputSnapshot& in, const Pose& screen, float screenW, const float head[3], PanelLayer* out);
// GoWR owner 2026-12-09: the ENABLE CHEATS window - shown whenever the panel is, to the LEFT of the screen (the panel's place
// mirrored), the panel's design; false = not shown. Render thread, a flat 2D screen frame, after PanelFrame
bool CheatsFrame(const InputSnapshot& in, const Pose& screen, float screenW, const float head[3], PanelLayer* out);
// No panel this frame (not a flat screen frame): pointing state reset (the cheats window's too)
void PanelHidden();
// The 64 x 64 cursor dot (0xAARRGGBB premultiplied, sRGB)
const uint32_t* PanelCursorPixels();
// Pad thread (vpad): hand 0 left / 1 right points at the panel - its trigger belongs to the panel, not the game
bool PanelCapturesTrigger(int hand);

// GoW 2018 D-318 welcome windows (v0.3.0, playbook 11.4: WELCOME / KO-FI SUPPORTER / VR CONTROLS), once per welcome
// version (gowrvr.ini welcome_seen): render thread, every 3D (stereo) frame: ~3 s into the 3D view (not in a cutscene)
// the current window, following the head slowly, with pointing / clicks (CONTINUE, START); false = none this frame.
// head / headFwd: LOCAL space.
bool WelcomeFrame(const InputSnapshot& in, const float head[3], const float headFwd[3], PanelLayer* out);
void WelcomeFlatFrame();  // a 2D screen frame: the window hides, the 3 s count starts again
bool WelcomeActive();     // any thread: a welcome window is up - the controllers drive only it (mandatory)
// D-331b, any thread: Enter belongs to the welcome window now (one is up, or Enter is still held from closing the last
// one) - the game must not get it (input/vpad_gowr.cpp: raw input and window messages)
bool WelcomeTakesEnter();
// GoWR owner 2026-12-09: the panel's "VR controls - Show again" - FIRST PERSON, ATREUS' BOW, VR CONTROLS shown again once the
// game's 3D view is back (render thread); pending = asked and not on screen yet
void WelcomeReplayControls();
bool WelcomeReplayPending();
// GoWR owner 2026-12-09: the panel's PlayStation button - the PLAYSTATION BUTTONS window (the touchpad = all four face buttons
// held, the PSVR2 Toolkit's haptics / adaptive triggers) once the game's 3D view is back (any thread)
void WelcomeShowPlayStation();

}  // namespace gowvr::vr
