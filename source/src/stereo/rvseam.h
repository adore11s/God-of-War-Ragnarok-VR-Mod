#pragma once
#include "../core/mat.h"

namespace gowvr::stereo {

// GoWR camera-delivery seam (RE-05/RE-08): RenderView_Build(rv, kind, view, mask) 0x1404e87b0 is handed a modified
// COPY of view 0 when it builds the main RenderView 0x1439c01b0. The view object itself - shared by gameplay and
// rendering in GoWR (g_views[0] == g_views[1]) - is never written. Port of gowvr's mutate.cpp RenderView path.
bool RvSeamInstall();
// RE-08 instrument: for `frames` main-RenderView builds, rotate the camera by `yawDeg` about its own up axis and/or
// move it `offX` metres along its right axis (local delta pre-multiplied onto camera->world).
void RvMutate(float yawDeg, float offX, int frames);
void RvCamOffset(float right, float up, float back);
float RvGameNear();  // view 0's near plane as the game set it this frame (m)  // diagnostic `camoff`: view 0 camera moved (camera space, m)
// Head / eye camera: when `on`, every main RenderView build uses `delta` (local-space, pre-multiplied onto the game
// camera's camera->world) instead. Set by the head camera; not used by RvMutate windows.
void RvSetEyeDelta(bool on, const Mat4* delta);
// Head-tracked eye (game thread, around one kick): every main RenderView build uses C' = E * Level(C) (E = eye transform
// relative to the re-center origin, headcam_gowr) and, when tanX/tanY > 0, the symmetric frustum (tanX, tanY) written
// into every projection-derived field (D-007). `level` false keeps the game camera's pitch/roll.
void RvSetEyePose(bool on, const Mat4* eyeFromOrigin, float tanX, float tanY, bool level = true);
// D-009: head-centred camera (centre transform relative to the re-center origin, applied on Level(game camera)) and
// frustum written into view 0 at its next View_Update (set at kick N, used from frame N+1); the per-eye builds keep the
// game's camera as their base. RvViewHead switches the view-0 write (also applies RvMutate windows, for A/B tests).
void RvSetViewCenter(bool on, const Mat4* centerFromOrigin, float tanX, float tanY);
void RvViewHead(bool on);
// Logs the next n main-RenderView builds (camera position / forward / thread).
// D-083: scale of the 2D UI views (HUD / menus) about the centre while RvUiActive (stereo frames). `uiscale <s>`.
// First person: the eyes (and view 0's head centre) are built on `base` (world, yaw frame at the eye point) instead of
// Level(game camera). Game thread, per frame.
void RvSetBase(bool on, const Mat4* base);
// The game's own camera->world of this frame (view 0 before our writes). False before the first View_Update.
bool RvGameCamera(Mat4* out);
// playbook 11.5: this frame's "Camera closer (third person)" offset (world, metres, Y 0); false when the camera is not
// moved (first person, menus, camera_forward 0, the character not ahead). Any thread.
// The default without a camera_forward line in gowrvr.ini, metres (owner 2026-12-23: his own setting, 25 cm; was the
// playbook's 2 m) - the one place it is set in the code: the push (rvseam.cpp) and the panel's row both read it here
constexpr float kCameraForwardDefault = 0.25f;
bool RvThirdPersonPush(float out[3]);
// The head camera (eye midpoint, camera->world: looks down -Z, row 2 = back) written into view 0 this frame; false when
// none was written in the last 250 ms. Any thread.
bool RvHeadCamera(Mat4* out);
void RvUiScale(float s);
// the HUD's size now (third person / first person and aiming / the shop) and the headset's vertical stretch undone
// (GoW 2018 UiVerticalFix) for a UI of that width / height - hud12's paste
float RvUiScaleNow();
float RvUiVerticalFix(float uiAspect);
void RvUiActive(bool on);
void RvCamLog(int n);
// rvprobe: log the main-RenderView blocks of eye 1 that equal eye-0 blocks (previous <- current copies), n frames.
void RvProbe(int n);
void RvCensus(int n);  // log the next n RenderView_Build calls
// Per-eye previous-camera seeding in double frames with DLSS (gowrvr.ini eye_history, default 1): `eyehist on|off`.
void RvEyeHistory(bool on);
// Diagnostic: hold view 0's camera matrices fixed (View_Update hook) for comparable stills in animated menu scenes.
void RvFreeze(bool on);
// GoWR owner 2026-11-28 (Atreus' bow, Longbow-like): while the drawn bow aims (input/archery), the game's aim follows the
// arrow's line - view 0's reticle ray turned onto `dir` (world, unit). Fed every frame; a feed older than 150 ms is off
void BowAimOverride(bool on, const float dir[3]);

}  // namespace gowvr::stereo
