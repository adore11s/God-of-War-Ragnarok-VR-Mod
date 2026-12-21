#pragma once

namespace gowvr::stereo {

// The right eye's skinned previous pose (skinprev.cpp; GoW 2018 skin_per_frame): DllMain installs the palette hook.
bool SkinPrevInstall();
// diagnostic `posetiming [kicks]` (GoWR owner: "when I move, the left eye shows a second copy of my body, misaligned with
// the axe"): for the next kicks, when the player Kratos' render pose copy and his skinning palette builds run - the kick,
// the stereo phase (1 eye 0, 2 between, 3 eye 1, 4 other kick work, 0 outside), the thread, the frame epoch
void PoseTiming(int kicks);
// drawbody: a copy of the hero (slot 0), the axe (1) or the shield (2); their palette builds are then traced too
void PoseTimingNote(int slot, const char* what, const void* ro, const void* inst, const float* root);

}  // namespace gowvr::stereo
