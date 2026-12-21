#pragma once

struct _XINPUT_GAMEPAD;

namespace gowvr::input {

// GoW 2018's input/vrmap.cpp in GoWR (vrmap_gowr.cpp, 1:1): the motion controllers mapped to a gamepad - gestures,
// swings, the attack gate, draw / put away, recall, the head gesture, the four-button chord, the stick chords. False =
// neutral / not available. The pad thread (vpad_gowr).
bool VrGamepad(struct _XINPUT_GAMEPAD* out);
void VrControllersEnable(bool on);
void SetHeavyByStrength(bool on);  // D-148: gowrvr.ini heavy_by_strength (off by default, as 2018 D-152)
void GateTest(bool rt, bool animate, int holdMs);
void SetStanceCancel(int mode);
void GateSpam(int n, int intervalMs);
// GoW 2018 D-311: the left hand is held at the left side of the head (gameplay first person, Compass = Head) - the compass
// is shown meanwhile (stereo/rvseam CompassTick). Any thread.
bool LeftHandAtHead();
bool VrAiming();   // D-204: the aim latch (left trigger), for fp's walking line
bool FistsClosed();  // D-293: controllers without finger sensing - the fists switched on with Y, no weapon out
void LogBindings();  // `bindings`: the game's live button per control (GoWR action table)
// GoWR owner 2026-11-28 late (Atreus' bow): the archery state for the drawn bow / arrow (fp/drawbody_gowr: the string, the
// arrow object) - input/archery.h State (0 idle, 1 arrow in hand, 2 nocked, 3 drawing, 4 released), the time since the last
// shot (ms, -1 none) and its draw (m, the controllers'). Any thread
bool ArcheryVisual(int* state, double* msSinceRelease, float* releasePull);
// GoWR owner 2026-11-30 ("the bow starts shaking and there is an offset once i start pulling the string"; his 30 Nov log: "aim:
// headset aiming on" at every press of the left trigger that took an arrow, and the head camera steering the game's camera
// up to 232 deg/s while it was held): whether the LEFT controller's trigger is an aim trigger now. False while Atreus'
// archery owns it (as Atreus in gameplay first person with motion controls the trigger holds the arrow / the string - his
// aim is the archery's own L2, which input::PlayerAimInput sees) unless the archery aims or a shot is out. The raw-trigger
// aim tests (fp_gowr's camera sync and facing line, rvseam's UI and headset aiming) ask this. Any thread
bool LeftTriggerIsAim();
// GoW 2018 D-307 / D-308: a grip held on that controller (0 left, 1 right; the gestures' hysteresis 0.55 / 0.40). Any thread
bool GripHeld(int h);

// vpad_gowr (GoWR's turning / locomotion, set by fp_gowr): the right stick X while turning in F1 (smooth: scaled by
// turn_speed; snap: only the camera steer), the camera steer alone, the locomotion yaw
float TurnStickX(float x);
float CameraSteerX();
float CameraSteerY();  // the camera steer's pitch (2018 CamSync while aiming)
float LocomotionYaw();

}  // namespace gowvr::input
