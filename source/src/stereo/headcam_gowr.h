#pragma once
#include "../vr/xr.h"
#include "../core/mat.h"

namespace gowvr::stereo {

// GoWR head camera (port of gowvr's headcam.cpp core, D-007 / D-009): OpenXR LOCAL-space eye poses -> rigid transforms
// relative to a re-center origin (head yaw + eye midpoint at re-center). Engine camera space is right-handed, +Y up,
// looking down -Z (P23 = -1), identical to OpenXR view space, so poses carry over without an axis swap. Units: metres.
//
// Game thread, before kick 1: take the latest located views (predicted one display period ahead), compute both eye
// transforms and the symmetric frustum covering both eyes' FoV (+ margin). False: no valid views yet.
bool HeadcamPrepare();
// The last prepare's eye transform (eye space -> re-center origin space), frustum tangents and the views + FoV the
// frame is rendered with (for the submitted layer).
bool HeadcamEye(int eye, Mat4* eyeFromOrigin, float* tanX, float* tanY);
// the same without the walls' shift, and the recenter origin of the last prepare (eye pose x originInv = the raw eye transform)
bool HeadcamEyeRaw(int eye, Mat4* rawEyeFromOrigin, Mat4* originInv);
// located views made as a prepare makes them (canted displays: both eyes along the head, D-275)
void HeadcamParallel(vr::EyeViews& v);
// the headset centre (eye midpoint, the eyes' orientation) relative to the origin, before the walls' shift (fp/walls)
bool HeadcamCenter(Mat4* centerFromOrigin);
bool HeadcamUsed(vr::EyeViews* used);
// Any thread: re-center at the next prepare (F8 / runtime recenter / `recenter`).
void HeadcamRecenter();
int HeadcamRecenterCount();  // increments on every performed re-center
void HeadcamLook(float pitchDeg, float yawDeg);  // diagnostic: the head camera turned (down < 0)
// Game thread, after a prepare: the controller grip poses in game world space for `base` (the same chain as the eyes:
// pose relative to the re-center origin composed onto the base), predicted for the eyes' display time. `smooth`: D-239
// One Euro filter (hand_smoothing, on by default) - only for the DRAWN hands; gestures read HeadcamHandsOrigin.
// weapon[hand] (GoW 2018 D-295, GoWR owner 2026-11-28 for every weapon): what the hand carries in gameplay F1 with motion
// controls - 0 nothing, 1 the axe, 2 a Blade, 3 the spear, 4 Atreus' bow, 5 the Blade of Olympus (2026-12-09, the
// heaviest: 2.6 / 2.0 Hz); the drawn hand follows its controller through a
// damped spring (the weapon's weight; always on, gowrvr.ini weapon_weight 0 = off). nullptr = none
void HeadcamHandsWorld(const Mat4& base, Mat4 out[2], bool valid[2], bool smooth = true, const int weapon[2] = nullptr);
// The raw grip poses relative to the re-center origin (no smoothing; gesture / swing detection), metres
bool HeadcamHandsOrigin(Mat4 out[2], bool valid[2]);
// Head (eye 0) yaw relative to the re-center origin, "back" axis convention; 0 before the first prepare
float HeadcamHeadYaw();
float HeadcamHeadPitch();  // radians, looking up > 0
// OpenXR pose -> row-vector rigid transform
Mat4 HeadcamFromPose(const vr::Pose& p);
void HeadcamOverscan(float marginDeg, int predictFrames);

}  // namespace gowvr::stereo
