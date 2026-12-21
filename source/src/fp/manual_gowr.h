#pragma once
// GoW 2018 D-307 manual climbing / D-308 manual rowing (gowvr src/fp/manual.cpp, v0.2.9 / GOW_VR_MOD 2026-11-04) in GoWR.
// VR settings rows "Manual climbing (first person)" / "Manual rowing (first person)" (gowrvr.ini manual_climb / manual_row,
// default off). Gameplay first person with motion controls only.
//
// GoWR STATIC (decompile 2026-11-08):
//  - The per-creature traversal records are a list at 0x1425744c0 (the address is the sentinel; node +0 = next), found by
//    FUN_1409f8f00(key): node +0x18 = the key - the player's transform object (*(0x145b923f0 + 8), as FUN_1409a2630 asks
//    it). node +0x20 = the handle of the climb path Kratos is on (OnActiveTraversePath = FUN_1409fae20: FUN_1405e3490(node
//    + 0x20) != 0), +0x30 = the best climb choice's handle, +0x38 its data (0 = none), +0x40 / +0x50 / +0x60 / +0x70 its
//    frame: left / up / forward / position (LuaInteract GetBestTraversePathChoiceLeft FUN_140c46680, Up FUN_140c46790,
//    Forward FUN_140c46570, Position FUN_140c46460; FUN_1409fbc90 resets them to an identity frame). 2018's layout was the
//    same with the frame 0x10 further on (+0x50 ..) and the key at +0x30.
//  - Climbing animation names are 2018's: navClimbWall*, navClimbWallFace*, navClimbOverhang*, navRopeVertical*,
//    navClimbTrans*, navClimbEnter* (gowrvr_movenames.txt).
//  - The boat: GoWR's boat anims ARE 2018's navBoat* names (the owner's 2026-12-09 17:43 log: navBoatIdleL / R,
//    navBoatRowStartLFEnter, navBoatRowSlowRF, navBoatRowCrossLFtoRF, navBoatRowRFExit - r_heroa00.as); the boat's docking
//    state machine (drawbody hk_BoatDock, FUN_140c01960: 2 = seated) decides "seated".
// 2018 D-308b..e (GoWR 2026-12-10): the paddle in the fists - fp/paddlerules.h with the game's own hold (fp/paddlegrips.h,
// tools/re/paddle_gowr.py): ManualRowShaft hands drawbody the shaft's direction; drawbody puts both wrists on the paddle's
// grips and the paddle (rig paddle00 on Kratos' JOMeleeWeapon2, 109) in the drawn top fist. The strokes are read on the
// drawn blade's middle (1.21 / 1.18 m from the top hand) against the game's water line (paddlegrips::kWaterBelowView, 1.11 m
// under the view - decoded from the game's own strokes).
#include "../core/mat.h"
#include <cstdint>
struct _XINPUT_GAMEPAD;
namespace gowvr::vr { struct InputSnapshot; }
namespace gowvr::fp {

// What fp_gowr hands in each gameplay-F1 frame (game thread)
struct ManualFrame {
    Mat4 root{};                 // Kratos' game root (world)
    float rootYaw = 0.f;         // its yaw ("back" axis convention)
    float camYaw = 0.f;          // the game camera's yaw (the stick's frame)
    const char* prim = "";       // Kratos' primary animation
    bool palmValid[2] = {false, false};
    float palm[2][3] = {};       // Kratos' ANIMATED palms (the holds his own climbing puts his hands on)
    bool shoulderValid[2] = {false, false};
    float shoulder[2][3] = {};   // his animated upper-arm joints (the arm's reach)
};

// Game thread, every gameplay-F1 view update, with the controllers' grip poses in the game world (before the wall clamp and
// the arm plan): pins gripping hands on the climbing surface, turns their pulls into the stick, sends the entry press and
// turns paddle strokes into the boat's stick. wallsSkip[h]: the hand is held on a climbing surface - no wall push-back.
// head = the headset's pose in the world (the view: centre x base) - D-307b: the climbing body follows it
void ManualHands(Mat4 hands[2], const bool valid[2], bool wallsSkip[2], const Mat4& base, const Mat4& head, const ManualFrame& f);
void ManualIdle();          // not in gameplay F1 this frame
bool ManualClimbActive();   // climbing by hand: arms on the controllers, body held straight, the stick from the pulls
bool ManualRowActive();     // rowing by hand: arms on the controllers in the boat, body held seated
// rowing by hand with both controllers tracked: the shaft's direction from the top hand to the lower one (world, unit,
// smoothed) and the paddle's side (1 his right, 0 his left - Y flips it). false = none this frame
bool ManualRowShaft(float dir[3], int* side);
bool ManualRowMode();       // the option is on and Kratos is in the boat (Y flips the paddle)
float ManualPoseWeight();   // 0..1 the held body pose (drawbody's freeze)
int ManualPoseKind();       // 1 climbing (the standing pose), 2 rowing (the seated pose taken at the start)
bool ManualStandingCalm();  // Kratos stands still on the ground (the standing pose may be taken)
float ManualHook(int h);    // 0..1 fingers hooked over a ledge
float ManualFist(int h);    // 0..1 closed fist (the rope, a hold on the wall, the paddle)
bool ManualBodyOffset(float out[3]);  // D-307b: the drawn body's world offset toward the head; false = none
bool ManualViewPush(float out[3]);    // D-307c: the view pushed back from the rope / wall (world, added to the eye point)
// pad thread (vrmap_gowr): the stick / buttons of manual climbing and rowing laid over the mapped pad. climbButton = the
// game's button for its climb (Evade's, as the climb prompt shows it - 2018 D-307; A when unmapped)
void ManualPad(const vr::InputSnapshot& s, _XINPUT_GAMEPAD* g, unsigned short climbButton);
bool ManualClimbAnim(const char* anim);  // a climb Kratos is on (rope / wall / ledge) with manual climbing on

}  // namespace gowvr::fp
