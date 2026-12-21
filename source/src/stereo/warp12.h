#pragma once
#include "../core/mat.h"
#include "../vr/xr.h"
#include <cstdint>

struct ID3D12Resource;

namespace gowvr::stereo {

// The native mode's space warp (warp12.cpp; what it is for: warpmath.h). gowrvr.ini native_smooth: 2 (default) = every Present
// an OpenXR frame - the real pair (redrawn from the head pose located for its frame) and between two pairs the last one half a
// step on; 1 = the same with the real pair as it was rendered; 0 = off (one OpenXR frame per pair, as before). Read live.
// Native only (both eyes every frame), with the game's DLSS on (its depth and motion vectors are taken where it runs)

// rvseam (game thread), after every main RenderView build of a native pair: the eye's projection and camera->world as built, the
// camera the game's motion vectors of this build are from, the eye relative to the base (HeadcamEye)
void WarpRecord(uint64_t kick, int eye, const Mat4& proj, const Mat4& cam, const Mat4& prevCam, const Mat4& eyePose);
// any thread: the captures are wanted (native stereo, native_smooth >= 1)
bool WarpWanted();
// mvfix12, at eye `eye`'s DLSS evaluate on `cmd` (its depth and motion vectors in NON_PIXEL_SHADER_RESOURCE): records the
// capture of kick `kick`. own: the corrected vectors (from this eye's own camera of kick `ownKick`), null = only the game's.
// reset = a camera cut (the DLSS constants' reset)
void WarpCapture(void* cmd, int eye, uint64_t kick, ID3D12Resource* depth, ID3D12Resource* mv, ID3D12Resource* own, uint64_t ownKick, bool reset);

// The Present thread (eyes12):
bool WarpOn();  // the in-between frames run (the controller)
// pair `kick` (rendered with `used`) for the OpenXR frame being ended now: half a step on (between) or as it is, from the head
// pose located for that frame; w x h = the eye pictures' size. False: not possible (no capture / no pose) - as before
bool WarpPair(uint64_t kick, bool between, const vr::EyeViews& used, uint32_t w, uint32_t h, vr::EyeViews* out);
bool WarpLate();  // the real pair is redrawn too (native_smooth 2)
// after every native OpenXR frame: the controller, the log
void WarpFrame(bool between, const vr::EyeViews* used);
// the real pair's: the latest views' display time when its pose was predicted, the display time of the frame it is shown in
void WarpNoteLead(int64_t latestTime, int64_t shownTime);
// headcam (game thread): how far ahead of the latest views a pair's head pose is to be located (ns); 0 = the usual rule
int64_t WarpLead(int64_t period);
void WarpStatus();

}  // namespace gowvr::stereo
