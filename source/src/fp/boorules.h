#pragma once
// GoWR owner 2026-12-09 ("Blade of Olympus ... make it work for first person motion controls just like the axe? No combos,
// effects caused by weapon stay on weapon, the weapon hit is actually where weapon is hit in space, no heavy attacks ...
// visualisations that it stays correctly in hand. No holster, no language pack."; then "the heavy attacks are R2 attacks").
// The Blade of Olympus is a Spartan Rage mode of Ragnarok's Valhalla (r_heroa00.wad: kWeaponRageModeOlympus, the creature
// state RageModeOlympus, Perk_RageMode_Olympus, IsInRageOlympus; the asset z:/int9/gameart/characters/valhalla/wobjects/
// olympusblade00). STATIC, all from the game's files (tools/re/boomoves_gowr.py -> docs/BLADE_OF_OLYMPUS.md):
//  - the weapon's name: Kratos' main.lua compares GetCurrentWeapon() (the Lua binding FUN_140c7bdf0 -> FUN_14098aa30, the
//    name combat_gowr's WeaponNameSeh reads) with "BOO" before GetBOOWeapon() - the mod's weapon 4;
//  - the sword object olympusBlade00 (goProtoolympusBlade00, MESH_olympusblade00_0): 16 joints, root hash 88285cc3f22e45c8,
//    the grip at the root, the blade along its local -Z: hitSurfaceJoint (joint 6) at z -2.401, the trail / hit joints 8 .. 15
//    (two families under JORigScale1, z -2.393 .. -0.060); the model spans z -2.413 .. +0.335 (the handle behind the grip);
//    its bounds record MG_olympusblade00_0: radius 1.374 round z -1.039. A 2.75 m sword: GoW 2018 D-153's hit segment rule
//    (the root -> the farthest joint within 1.5 m) would end it at joint 14 (z -1.432) - the tip is taken by name here;
//  - its moves (wad_r_heroa.dcb, the move graph's button commands: 0x1e R1, 0x1f R2, 0x19 the evade, 0x1c the block
//    breaker / parry, 0x1d the aim): the light combo attBOOLightCombo01b_blend -> 02a -> 04b -> attBOOLightComboFinisher01,
//    R1 held attBOOLightHold01, the heavies attBOOHeavy01a / attBOOHeavy02 and the Rage's own R2 attRagePowerDunk (0x1f from
//    every Rage entry), attBOOBeam_blend_b, attBOOSamuraiSlide01, attBOOPrefall* (in the air), the parry defBOOParryWhiff /
//    defBOOParryDeflect and attBOOBlockBreaker00 (0x1c), the entry attBOORageEnter (5 copies, 1024 ways in), the story's
//    BOOAcquire -> BOOAquireRageIntro (from the crank envStraightCrankIdle00 / narRBRHelComesHome010), the walk
//    RageWalk#navRageBOORun* / RageStop#navRageBOORun*Stop, the idle navCombatRageIdleBOO.
// The mod: in first person with motion controls the sword is held in the right VR hand as the spear is (a grip learned from
// the game's own still hold, drawbody_gowr BooGripFrame), its effects / trail / hit reads answered on the drawn sword, the hit
// re-test along the drawn blade (grip -> hitSurfaceJoint), swings = R1 only (input/swingrules.h: no R2 in this mode), the
// first attack of the combo each time (vrmap's gate, D-062), no throw, no left-hand attacks, no holster.
// Pure, shared with tools/bootest.
//
// GoWR owner 2026-12-10 ("can you fix the blade of olympus not satying in my hand during the light attacks swinging my motion
// arms? like it just gets out of my hand and displays at one position in air and stays there"). Measured / decoded:
//  - the game draws the sword at 0.70 of its rig file's size: the owner's 12-10 19:14 log measured the drawn blade, grip ->
//    hitSurfaceJoint, 1.68 m ("combat: Blade of Olympus hits - a capsule round the whole weapon: 1.68 m grip -> its hit
//    point"; the rig file: 2.401 m). The 12-09 grip rule learned only from a sword of 0.95 .. 1.05 of its model (it took the
//    Rage entry's growing sword for the only size change) - so in the whole session it never learned one ("no Blade of
//    Olympus grip in gowrvr.ini yet" -> "placed the game's way - no grip yet", no "learned" line after it), and the sword
//    was carried by whatever joint the game hung it on;
//  - in the light attacks the game hangs it on Kratos' LEFT wrist holster JOMeleeHolster1_JOLeftWrist1_0 (joint 1163, under
//    JOLeftWrist1; the log: "the Blade of Olympus is not in the right hand (Kratos joint 1163, 0.61 .. 0.72 m from the game's
//    right wrist)", then after every light attack "the left hand no longer carries 'the item on Kratos joint 1163'"), and its
//    clips ANIMATE that joint across to the right hand (r_heroa00.wad, decoded with the game's own decoder -
//    tools/re/boohandoff_gowr.py: attBOOLightHold01 holds joint 1163 0.13 .. 1.49 m from the left wrist and 0.05 .. 0.28 m from
//    the right one; attBOOLightComboFinisher01 up to 1.21 m from the left wrist). Carried by that joint, the drawn sword sat
//    that animated offset away from the drawn LEFT wrist - in the air beside the left controller, not in the swinging right
//    hand; it stayed there while the left controller stayed still.
// The rules (drawbody_gowr BooGripFrame / BooGripPlace / ItemCopy; tools/bootest G):
//  - the grip is the sword's root in the game's right wrist frame WITHOUT its size (rows unit); the drawn sword takes the
//    game's own size of this frame (SizeOf) - learned once the size holds steady (SizeSteady: 6 frames within 0.4 % a frame;
//    a growing sword is not taken), whatever that size is;
//  - its idle hold is learned only where it hangs in the right hand (Learnable: a joint under the right wrist, or no joint
//    with its root at the right game hand) - never on the left holster;
//  - on a joint of the game's LEFT hand while the right arm is motion-controlled in gameplay first person (KeepInRightHand)
//    it stays in the right VR hand with its grip (the rig file's right holster until the game's hold is learned:
//    GripDefault), also in the ~0.3 s after the attack while the game still has it there; its fist is the right one
//    (CarryHand). gowrvr.ini boo_handoff_stays_right 0 = carried by the left holster as before.
#include <cctype>
#include <cstdint>
#include <cstring>

#include "../core/blend.h"
#include "../core/vec3.h"
#include "speargrip.h"

namespace gowvr::fp::boo {

constexpr uint64_t kRootHash = 0x88285cc3f22e45c8ull;  // olympusBlade00 (the rig file's root joint name hash)
constexpr int kJoints = 16;
constexpr int kTipJoint = 6;          // hitSurfaceJoint: z -2.401 (the blade's tip; the game's own hit surface point)
constexpr float kTipZ = -2.401f;
constexpr float kHandleZ = 0.335f;    // the model's handle end behind the grip (MESH_olympusblade00_0's bounds)
constexpr int kWeapon = 4;            // combat_gowr CurrentWeapon(): 0 bare, 1 axe, 2 Blades, 3 spear, 4 the Blade of Olympus

inline bool EqI(const char* a, const char* b) {
    if (!a || !b) return false;
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return *a == 0 && *b == 0;
}
inline bool StartsI(const char* a, const char* p) {
    if (!a || !p) return false;
    for (; *p; ++a, ++p)
        if (!*a || tolower((unsigned char)*a) != tolower((unsigned char)*p)) return false;
    return true;
}
// the game's current weapon name (GetCurrentWeapon) -> the mod's weapon 4; exactly "BOO" (main.lua's compare)
inline bool IsBooWeaponName(const char* n) { return EqI(n, "BOO"); }

// 0 = the general rules (an att* move is a held attack, as the axe's), 2 = ANIMATE (the whole animation, arms included):
// the entry attBOORageEnter (the Rage entries play in full, 2018 D-062 - its own name does not start with attRageEnter) and
// the story's taking of the sword BOOAcquire / BOOAquireRageIntro
inline int MoveKind(const char* a) {
    if (!a || !a[0]) return 0;
    if (StartsI(a, "attBOORageEnter") || StartsI(a, "BOOAcquire") || StartsI(a, "BOOAquireRageIntro")) return 2;
    return 0;
}
// a move of the sword's own set (logs)
inline bool IsBooMove(const char* a) {
    if (!a) return false;
    const char* h = strchr(a, '#');
    for (const char* p = a; *p && (!h || p < h); ++p)
        if (p[0] == 'B' && p[1] == 'O' && p[2] == 'O') return true;
    return false;
}

// the sword's skeleton by its pose copy: kJoints joints, its root joint hashed kRootHash
inline bool IsBooSkeleton(int joints, uint64_t rootHash) { return joints == kJoints && rootHash == kRootHash; }
// the hit segment's head: the sword's own tip (hitSurfaceJoint) - not GoW 2018's farthest joint within 1.5 m
inline int HitTipJoint(int joints, uint64_t rootHash) { return IsBooSkeleton(joints, rootHash) ? kTipJoint : -1; }

// ---- GoWR owner 2026-12-10: the hand-off to the left holster, the sword's own size (see the top) ----------------------------
// Kratos' holsters (the rig file r_heroa00.wad HeroA00, tools/re/boohandoff_gowr.py): the sword's idle joint and the light
// attacks' one
constexpr int kHolsterRight = 1210;  // JOMeleeHolster1_JORightWrist1_0 (hash 6578aec10be0fb6e), under JORightWrist1 (1103)
constexpr int kHolsterLeft = 1163;   // JOMeleeHolster1_JOLeftWrist1_0 (hash 5eb3656931def3a3), under JOLeftWrist1 (1064)
// the grip until the game's own hold is learned: JOMeleeHolster1_JORightWrist1_0 on JORightWrist1 in the rig file's bind pose
// (rows X, Y, Z, the position in m; the axe's and the Blades' grips learned from the game in the owner's gowrvr.ini are
// within 2.4 cm / 17 deg of it - their items hang on that holster with no offset of their own)
constexpr float kGripDefault[12] = {-1.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f, 0.f, 1.f, 0.0274f, 0.0960f, 0.0020f};
inline Mat4 GripDefault() {
    Mat4 m = Identity();
    for (int r = 0; r < 4; ++r) SetRow(m, r, V3{kGripDefault[r * 3], kGripDefault[r * 3 + 1], kGripDefault[r * 3 + 2]});
    return m;
}
// the measured size the game draws it at (the owner's 12-10 log: 1.68 m of the rig's 2.401 m) - the tests' input; the mod
// reads the size of every frame (SizeOf), this is no constant it uses
constexpr float kGameSizeMeasured = 1.68f / 2.401f;

// the size steady: kSteadyFrames frames each within kSizeTol (relative) of the last frame's, kSizeMin .. kSizeMax
constexpr float kSizeMin = 0.3f, kSizeMax = 2.0f, kSizeTol = 0.004f;
constexpr int kSteadyFrames = 6;
struct SizeSt { uint32_t epoch = 0; float last = 0.f; int steady = 0; };
inline bool SizeSteady(SizeSt& s, uint32_t epoch, float size) {
    if (epoch != s.epoch) {
        const bool same = s.epoch && epoch - s.epoch <= 2 && std::isfinite(size) && size > 0.f &&
                          fabsf(size - s.last) <= kSizeTol * size;
        s.steady = same ? (s.steady < 100000 ? s.steady + 1 : s.steady) : 0;
        s.epoch = epoch;
        s.last = size;
    }
    return size >= kSizeMin && size <= kSizeMax && s.steady >= kSteadyFrames;
}
// the sword's size in a frame `O` (its root in a unit-scale frame): its first row's length
inline float SizeOf(const Mat4& O) { return Len(Row(O, 0)); }
// `m` with its rows scaled to `size` (m's rows unit)
inline Mat4 WithSize(Mat4 m, float size) {
    for (int r = 0; r < 3; ++r) SetRow(m, r, Row(m, r) * size);
    return m;
}

// where it hangs (drawbody HandOfJoint: 0 a joint of the left hand, 1 the right hand, 2 the left forearm, -1 none / body)
// kept in the right VR hand: on the game's left hand while the right arm is on its controller in gameplay first person
inline bool KeepInRightHand(int handOfJoint, bool rightArmControlled, bool fpGameplay) {
    return handOfJoint == 0 && rightArmControlled && fpGameplay;
}
// its idle hold may be learned: under the right wrist, or on no joint with its root at the right game hand
inline bool Learnable(int handOfJoint, bool onRoot, bool nearRightWrist) { return handOfJoint == 1 || (onRoot && nearRightWrist); }
// the hand whose fist holds it (drawbody ItemCopy's carry mark)
inline int CarryHand(int handOfJoint, bool kept) { return kept ? 1 : handOfJoint; }

inline float TurnDeg(const Mat4& a, const Mat4& b) {  // (drawbody RotDeg)
    const Mat4 ua = Unscaled(a), ub = Unscaled(b);
    float tr = 0.f;
    for (int i = 0; i < 3; ++i) tr += Dot(Row(ua, i), Row(ub, i));
    return acosf(fminf(fmaxf((tr - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f;
}

// the grip (drawbody_gowr g_booGrip, under g_pubLock): fp/speargrip.h's rules with no aim hold - the sword is never thrown
struct Grip {
    Mat4 offset = Identity();  // the sword's root in the game's right wrist frame, rows unit (its size apart)
    bool have = false, calibrated = false, iniHad = false, savedOnce = false, dirty = false;
    Mat4 prevJg = Identity();
    uint32_t prevEpoch = 0;
    SizeSt size;
    speargrip::St hold;
};
struct GripIn {
    Mat4 G = Identity(), Jgw = Identity(), Jdw = Identity();  // the game's sword root, the game's / the drawn right wrist (world)
    uint32_t epoch = 0;
    double ms = 0.0;
    bool controlled = false;  // the right arm on its controller
    float armW = 0.f;         // ... its motion-control weight
    bool special = false;     // an attack / ANIMATE / not gameplay first person / a scene / the right hand authored
    bool aimIn = false;       // (keeps the aim pose's hold out of the idle one)
    bool learnable = false;   // Learnable(...)
    bool handoff = false;     // KeepInRightHand(...)
    bool fixedOn = true;      // gowrvr.ini boo_fixed_grip
};
struct GripOut {
    float w = 0.f;             // the grip's share of the placement (0: the game's way)
    Mat4 fixed = Identity();   // the drawn sword's root by the grip: the game's size x grip x the drawn right wrist
    Mat4 right = Identity();   // in a hand-off, the game's way: its hold on the game's RIGHT wrist put on the drawn one
    Mat4 O = Identity();       // the game's hold this frame (with its size)
    float size = 1.f;          // the game's size of the sword this frame
    bool handoff = false, usedDefault = false, whole = false, still = false, aimHold = false;
    float aimW = 0.f;
    int learned = 0;           // 1 calibrated (the arm authored), 2 provisional (the first), 3 another idle hold eased in
};
inline GripOut GripStep(Grip& g, const GripIn& in) {
    GripOut o;
    const Mat4 O = Mul(in.G, AffineInverse(in.Jgw));
    o.O = O;
    o.size = SizeOf(O);
    const float rd = Dot(Norm(Row(in.Jgw, 0)), Norm(Row(g.prevJg, 0))) + Dot(Norm(Row(in.Jgw, 1)), Norm(Row(g.prevJg, 1)));
    o.still = g.prevEpoch && in.epoch - g.prevEpoch == 1 && Len(Pos(in.Jgw) - Pos(g.prevJg)) < 0.003f && rd > 2.f * 0.9998f;
    g.prevJg = in.Jgw;
    g.prevEpoch = in.epoch;
    o.whole = SizeSteady(g.size, in.epoch, o.size) && Len(Pos(O)) < 0.35f && Finite(O);
    const Mat4 Ou = Unscaled(O);
    speargrip::In si;
    si.ms = in.ms;
    si.aimIn = in.aimIn;
    si.full = o.whole;
    si.still = o.still;
    si.controlled = in.controlled;
    si.special = in.special || !in.learnable;
    si.aimSpecial = true;  // (never the aim hold)
    si.haveBase = g.have;
    si.baseCalibrated = g.calibrated;
    si.haveAim = false;
    si.dBase = g.have ? TurnDeg(Ou, g.offset) : 999.f;
    si.dAim = 999.f;
    si.flipOn = false;
    speargrip::Out so;
    speargrip::Step(g.hold, si, &so);
    if (so.learnBaseCalibrated) {
        g.offset = Ou;
        g.have = g.calibrated = true;
        g.dirty = true;
        o.learned = 1;
    } else if (so.learnBaseProvisional) {
        // (another idle clip's hold a few degrees off would snap a 1.7 m blade - its tip moves 3 cm per degree: eased in, 15 % a
        // frame, ~0.2 s - tools/bootest C)
        g.offset = g.have ? BlendPose(g.offset, Ou, 0.15f) : Ou;
        o.learned = g.have ? 3 : 2;
        g.have = true;
        if (o.still && !g.iniHad && !g.savedOnce) {
            g.savedOnce = true;
            g.dirty = true;
        }
    }
    o.aimHold = so.aimHold;
    o.aimW = so.w;
    o.handoff = in.handoff;
    o.usedDefault = in.handoff && !g.have;
    o.fixed = WithSize(Mul(g.have ? g.offset : GripDefault(), in.Jdw), o.size);
    o.right = Mul(O, in.Jdw);
    const bool use = in.controlled && in.fixedOn && (g.have || in.handoff) && Finite(o.fixed);
    o.w = use ? fminf(fmaxf(in.armW, 0.f), 1.f) : 0.f;
    if (!use) o.usedDefault = false;
    return o;
}
// the placement (drawbody BooGripPlace): `carried` = the game's way, carried by the joint it hangs on; in a hand-off the
// game's way is its hold on the game's right wrist put on the drawn right one - never the left holster's place
inline Mat4 GripPlace(const GripOut& o, const Mat4& carried) {
    const Mat4& base = o.handoff ? o.right : carried;
    if (!(o.w > 0.f)) return base;
    if (o.w >= 0.999f) return o.fixed;
    return BlendPose(base, o.fixed, o.w);  // (core/blend.h: rotation slerped, no shrink)
}

}  // namespace gowvr::fp::boo
