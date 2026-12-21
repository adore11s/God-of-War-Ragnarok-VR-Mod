#pragma once
// The first-person draw plan: what the game thread (fp_gowr.cpp, once per frame before the kick) wants the drawn Kratos
// to look like, applied by the render pose copy hook (drawbody_gowr.cpp) on the render jobs. Draw time only: the game's
// own pose, physics and hit volumes are never written.
#include "../core/mat.h"
#include <cstdint>

namespace gowvr::fp {

struct DrawPlan {
    uint8_t* heroObj = nullptr;  // HeroA00 game object
    uint8_t* skel = nullptr;     // its skeleton
    bool headHide = false;       // F1 / F3: head + face collapsed in the drawing
    bool bodyTurn = false;       // F1: the drawn body faces bodyYaw (turned about its eyes)
    float bodyYaw = 0.f;         // drawn facing, world, "back" axis convention (yaw of the +Z row)
    bool arm[2] = {false, false};  // 0 left, 1 right: the hand follows the controller (two-bone IK)
    // the target HAND frame, world: rows = lateral (index -> little finger), palm normal (the way the palm faces),
    // forward (wrist -> knuckles), row 3 = the wrist joint's position
    Mat4 hand[2]{};
    bool fingers[2] = {false, false};  // drive the fingers from the controller (else the animation's, e.g. a held weapon)
    float curl[2][5] = {};             // thumb, index, middle, ring, little: 0 open .. 1 fist
    // GoWR owner 2026-11-30 12:41 ("make a custom finger pose for when pulling the bow string"): a hand pose by each finger
    // segment's own bend (deg - the phi of drawbody's finger pass: thumb .. little x the segments from the hand out), mixed
    // over the curl's bend by fingerPoseW (0 = the curl alone)
    float fingerDeg[2][5][3] = {};
    float fingerPoseW[2] = {0.f, 0.f};
    // 2018 FreezeLocal (D-062 HOLD / D-028 throw / D-232 / D-233 hits): the weight of the held pose - the pose of the
    // last frame with weight 0 (the game still moves him; the arms stay on the controllers). 0 = the game's pose
    float holdW = 0.f;
    // GoW 2018 arms.cpp g_ikWeight (arm_blend_ms): the motion-control weight of the arms - 1 controllers, 0 the game's
    // animation (an ANIMATE move, both hands in an interaction, motion controls off), eased between
    float armW = 1.f;
    // GoW 2018 body.cpp D-065 / D-088: the drawn body moved onto a held attack's spot (world, added to the drawn root)
    float rootShift[3] = {0.f, 0.f, 0.f};
    // GoW 2018 D-114: the VIEW's eye point (world) - the drawn body is turned about its own eye and, while its pose is
    // held, moved horizontally so that eye stays under the view's (at most 0.5 m)
    float viewEye[3] = {0.f, 0.f, 0.f};
    bool viewEyeValid = false;
    // [ROOMSCALE 2026-12-09] Detroit's body under the head (fp/roomscalerules.h; owner: "the body follows where your head is
    // and physical crouching"): the drawn body moved by the headset's horizontal lean (world, at most 0.5 m) and down by the
    // physical crouch asked for (m; drawbody caps it where the legs cannot follow and bends them). 0 = off
    float lean[3] = {0.f, 0.f, 0.f};
    float crouch = 0.f;
    // GoW 2018 D-307 / D-308 (fp/manual_gowr): climbing / rowing by hand draws the body in a held pose - 1 the standing pose
    // (taken while Kratos stands still on the ground, standCalm), 2 the seated pose (taken when rowing by hand starts) - with
    // this weight; it wins over holdW when larger (2018 body.cpp FreezeLocal's manual source)
    float manualW = 0.f;
    int manualKind = 0;
    bool standCalm = false;
    // GoW 2018 D-308b .. D-308e (fp/paddlerules.h; GoWR owner 2026-12-10 "the stick paddle in hands"): rowing by hand with both
    // arms on the controllers - the paddle's side (1 his right, 0 his left), the shaft's direction from the top hand to the
    // lower one (world, unit, smoothed) and the boat's bow (world, level): drawbody puts both wrists on the paddle's grips (the
    // game's own hold) and the paddle object in the drawn top fist
    bool rowPaddle = false;
    int rowSide = 1;
    float rowDir[3] = {0.f, -1.f, 0.f};
    float rowBow[3] = {0.f, 0.f, -1.f};
    uint64_t seq = 0;
};

void PublishPlan(const DrawPlan& p);
bool CurrentPlan(DrawPlan* out);  // false: nothing to change in the drawing
// GoW 2018 D-181 / D-219c (GoWR 2026-12-10): the eye midpoint of the seated pose rowing by hand holds (taken when the row
// starts), relative to Kratos' root (world = rootLocal x root). false = none taken for this rig
bool SeatPoseEye(float rootLocal[3]);

// Results of the drawing for the game thread / input (published by the hero's pose copy)
struct BodyDrawState {
    bool valid = false;
    bool holding[2] = {false, false};  // that hand carries an item (on a weapon point it carries, or at the hand)
    bool axeInRight = false;           // the axe in the right hand (its weapon point with an item, or the axe at the hand)
    bool shieldOnLeft = false;         // the shield on the left arm (its weapon point with an item, or the shield at it)
    float reachShort[2] = {0.f, 0.f};  // how far the drawn wrist stayed short of its target (m)
    uint64_t heroCopies = 0, itemsMoved = 0, itemsKept = 0;
};
BodyDrawState CurrentBodyState();

bool DrawBodyInstall();   // DllMain: the render pose copy hook
void DrawBodyStatus();
void DrawBodyHideTest(bool on);  // diagnostic: head hide on any Kratos-rig skeleton (title scene)
void DrawBodyItemDiag(int copies);
// the skinning palette build (stereo/skinprev hk_Palette), before the game reads the instance's matrices: the shield's
// fold applied there when its pose copy's fold has not landed yet
void ShieldPaletteFold(void* inst, void* ro);
void ShieldPsdHold(void* psd);  // the blend shape solve (stereo/skinprev hk_PsdSolve): the shield's drivers held closed
bool IsShieldObject(const void* obj);
bool ShieldSoundMuted();  // (stereo/audio_gowr hk_EmitterPlay)
bool ShieldCloseIsReal();  // the player held a block within the last 1.5 s
bool ShieldBlockWindow();
void DrawBodyHandDump(const char* tag, int samples = 1, int everyMs = 0);  // diagnostic `handdump <tag>`: both hands' joints -> hands_<tag>.txt
void DrawBodyFxCensus(int seconds);  // diagnostic `fxcensus [s]`: who reads Kratos' / the axe's joints
uint64_t DrawBodyHeroPoses();  // the player Kratos' render pose copies so far (any mode)
// GoW 2018 D-072 chainsync port (r1gowr hk_Kick, main thread, after FpTick and before the kick): the Blades' ropes updated
// this frame moved onto this frame's drawn hands (their next update takes it back). gowrvr.ini blades_chain_carry
void BladesChainCarryTick();
// GoWR owner 2026-11-28: Atreus' animal form whose rig was drawn (pose copy, in view or not) within the last ms - 0 none,
// 1 the bear (AtreusBear00), 2 the wolf (AtreusWolf00); agoMs = how long ago. Any thread
int AtreusAnimalDrawn(unsigned ms, unsigned* agoMs = nullptr);
void DrawBodyKDump();  // diagnostic `kdump`: the fields of Kratos' object / render component that changed
void DrawBodyKratos2(int mode);  // diagnostic `kratos2 hide|show|off` (2 / 1 / 0): the second, parented Kratos model  // diagnostic `itemdiag`: the objects on / near Kratos' hands, logged once each
// a game object's name (the game's own lookup, as its render pose copy does for "Add_AtreusPlayable00"), "" if none
const char* GameObjectName(uint8_t* obj);
void DrawBodyCullLog();  // F1, every frame: every 10 s the game's draw decisions for Kratos / the axe / the shield
// GoW 2018 combat.cpp D-081 / D-153 / D-185 in GoWR's design (the game's hit spheres stay on its animated arms): per
// hand (0 left, 1 right), the game's wrist and the drawn wrist (world) of the latest hero copy (previous = the copy before
// it); false = that arm was not motion controlled in that copy. Any thread
bool DrawnHandCorrection(int hand, bool previous, Mat4* gameWrist, Mat4* drawnWrist);
// GoW 2018 AxeHitSegment / BladeHitSegments: slot 0 the axe, 1 / 2 the left / right hand's weapon, grip -> head as drawn
bool WeaponHitSegment(int slot, float cur[2][3], float prev[2][3]);
bool InBoat();                             // GoW 2018: Kratos is in the boat (its docking state machine) - any thread
// GoW 2018 D-298 (v0.2.9) for GoWR: Kratos' own HUD (HUD_Playable_Kratos_Group / rage_bar UI objects) was drawn with a
// visible root in the last hud_bars_seen_ms (400) - the hand bars (xr.cpp) only then. True as well while the draw hook has
// never seen those objects this session (the gate never hides the bars because the objects are not found). Any thread
bool HudBarsShown();
// GoWR 2026-12-10 (vr/hudcuts.h): a DLC challenge HUD (the challenge list / the trial HUD) / the choice cards (the upgrade choice,
// the chest compare) drawn on the HUD within ms - the headset's HUD is not cut across them (hud_dlc_whole 0 = always false)
bool HudChallengeShownWithin(unsigned ms);
bool HudChoiceShownWithin(unsigned ms);
// D-326's boss bar lift (boss_bar_up UI units) when a visible boss bar was drawn in VR stereo in the last 250 ms, else 0 -
// hud12 moves the bar's box (bar + name) up by it in the headset's HUD. Any thread
float BossBarLiftNow();
// GoWR owner 2026-12-07 (finishers only for ordinary enemies): a visible boss health bar (r_ui.wad bossHealthMeter - the
// named bosses' and the mini-bosses' bar) drawn in the last ms milliseconds, whatever boss_bar_up says. Any thread
bool BossBarSeenWithin(unsigned ms);
void NarrativeCarryPoll(uint8_t* creature);  // game update of Kratos' controller: his "NarrativeCarry" tag
bool NarrativeCarry();                     // the story carry (GoW 2018 arms.cpp: the left hand authored) - any thread

}  // namespace gowvr::fp
