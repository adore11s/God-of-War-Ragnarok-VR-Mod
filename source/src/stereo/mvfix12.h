#pragma once
#include "../core/mat.h"
#include <cstdint>

namespace gowvr::stereo {

// Per-eye DLSS motion vectors (mvfix12.cpp). rvseam (game thread), after every main RenderView build of a stereo kick
// (double kick or AFR): the eye's projection and camera->world as built, the camera the game's own previous-camera fields
// get without seeding (the last build's), and this eye's own last camera (`ownFresh` false = none in the last 4 kicks; ownKick =
// the kick it is from). eyePose: the eye relative to the player's base (HeadcamEye), null = AFR / no head pose; jitter: the
// RenderView's jitter translation of this build (NDC).
void MvFixRecord(uint64_t kick, int eye, const Mat4& proj, const Mat4& cur, const Mat4& prevLast, const Mat4& prevOwn,
                 bool ownFresh, uint64_t ownKick, const Mat4* eyePose, const float jitter[2]);
// rvseam: true while the fix is in charge - the RenderView keeps the game's previous camera (its single shading
// histories match it) and DLSS gets each eye's own camera motion from the corrected copy. False = rvseam seeds the
// per-eye camera into the RenderView as before (eyehist).
bool MvFixActive();
// sleyes hk_Evaluate, before a DLSS evaluate on `cmd` for `eye`'s own DLSS (viewport 0 / 1): may record the correction
// pass on `cmd` and point the motion-vector tag in `inputs` (the caller's copy) at the corrected image. cam / reset: the
// sl::Constants this thread sent last - 12 floats from +0x178 (cameraPos, cameraUp, cameraRight, cameraFwd), jitterOffset (+0x160,
// for the log) and reset (+0x1bf). True = `inputs` changed.
bool MvFixBeforeEvaluate(void* cmd, int eye, const void** inputs, uint32_t n, const float* cam, const float* jitter, bool reset);
// `mvfix on|off|check`: 1 = on (verify, then active), 0 = off (the per-eye camera seeding), 2 = a check of both eyes now
void MvFixCommand(int what);
// fp/drawbody (the render pose copies): a held item's root as the mod drew it - the copy's joint 0 (world), in the frame allocator's
// `epoch` (the game frame both eyes' kicks share). The vectors of its pixels are made from it (mvfixshader.h, the held items)
void MvFixItemPlaced(const void* obj, const Mat4& root, uint32_t epoch, bool axe);
// stereo/skinprev (the axe's palette builds): the root recorded for `obj` in `epoch`; false = none
bool MvFixItemRootAt(const void* obj, uint32_t epoch, Mat4* root);

}  // namespace gowvr::stereo
