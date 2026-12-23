#pragma once
// GoWR owner 2026-11-28 late ("make the same thing for the bow of atreus, i want visualisations of how the bow is in hand,
// arrow in hand, the starting poisition of bow with arrow innit and when pulled and then when shot"; "the arrow isnt even
// inside the bow while aiming or the string doesnt get pulled at all"; "make sure the string of the bow feels very good,
// Read online the documentation of valve longbows"). Atreus' bow as the mod draws it in first person, pure math shared by
// fp/drawbody_gowr.cpp (the bow object's root / string / limbs, the arrow object) and tools/bowtest (the same code run on
// scripted controller paths; pictures with the game's models: tools/re/bowmodels_gowr.py).
//
// STATIC (r_atreus00.wad, 2026-11-28: the Bow00 rig, 77 joints; its meshes MESH_bow00_0, data in root.lodpack -
// tools/re/atreusmesh_gowr.py): bow space = the bow root's (identity bind, unit scale) - its length along Z (the top limb
// +Z), the string on +Y (brace 0.175 m from the grip), an arrow flies along -Y. The bow's body mesh is skinned to 47 and
// the limb chains 53 -> 57 -> 61 (top) / 54 -> 58 -> 62 (bottom, local Y along the limb); the string's mesh to its middle
// 48, the chains 55 59 63 65 .. 75 (from the middle up to the top end, local Y up the string) / 56 60 64 66 .. 76 (down to
// the bottom end, local Y down the string) and the limb tips 61 / 62; the string ends 49 / 50 at z 0.46 / -0.426. The
// arrow rest 51 / 52: a short bar 0.106 m up the grip, x -0.002 .. 0.024. Arrow00 (15 joints): its root at the nock, the
// shaft along -Z (the head joint 11 at -0.386, the tip 12 at -0.651).
// The bind pose is the rig file's (kBindTab below, printed by the rig reader): the mod and tools/bowtest use the same
// numbers. (The game's own inverse binds of Atreus' holster joints are not the rig's: the 21:30 build drew the bow AT the
// right wrist joint - its log "0.000 m from the wrist" - so the holster places are the rig file's too, kBowHolsterR /
// kArrowHolsterL.)
//
// Valve's Longbow (SteamVR Unity plugin InteractionSystem/Longbow - Longbow.cs, ArrowHand.cs - read again 2026-11-28):
//  - the draw drives the bow's draw (here: the string kinks at the nock, the limbs bend, both from the draw), 0 .. maxPull
//    (Longbow 0.5 m; here the arrow's own length decides: its tip stays in front of the grip);
//  - the arrow in hand eases onto the nock (position and rotation - a haptic tick once it is on the string);
//  - on release the draw snaps to rest in 0.02 s. Here the string also twangs forward past the rest and settles (1 .. 3.5 cm
//    with the draw, 22 Hz, 60 ms decay) - the slap of a real string, and what makes the shot feel like one;
//  - haptics and the shot itself (the game's): input/archery.h.
//
// GoWR owner 2026-11-30 ("the bow starts shaking and there is an offset once i start pulling the string, like just touching
// the string not even pulling"). Longbow turns the bow to look at the string hand as soon as the string is taken, about a
// point 11 cm above the grip - in The Lab no hand is drawn and the hand is at the nock by then (0.1 m). Here the owner's
// 30 Nov log has the hand 0.13 .. 0.39 m from the nock when the string was taken: tools/bowtest's hands (bowpath.h) give the
// old rule 26 .. 52 deg of turn and the grip 4.7 .. 8.6 cm out of the fist while the string is only touched, and the hand
// being 0.15 m from that point made every mm of it half a degree of the whole bow (the limb tips shook 2.3 .. 4.7 mm with
// 0.4 mm of tracking noise). Now:
//  - touched, the bow does not move at all: it is where the hand that holds it has it. The STRING goes to the fingers
//    (VisStep: in three dimensions, over the first followPull of draw), the arrow with it;
//  - with the draw the bow turns into line with the string hand (TurnStep: none up to turnFrom, all of it from turnFull),
//    about its GRIP, slowly (turnTauMs against the hand's tremor) - and the hand that holds it turns with it
//    (drawbody BowArmTargets), so the grip never leaves the fist. Let go, both turn back over turnBackMs;
//  - past a full draw the drawn string hand stops with the string (StopShift) instead of leaving it.
// ("when i shoot from the bow, the arrow should not go where the bow is oriented, just leave the arrow trajectory when i shoot
// to game logic": the shot's own flight was drawn along the bow for 70 ms - off, flyMs 0; the aim: stereo/rvseam.cpp.)
#include "../core/blend.h"
#include "../core/vec3.h"
#include <cmath>

namespace gowvr::fp::bowrules {

constexpr int kJoints = 77;
constexpr int kBodyScale = 47;  // the bow body's skin joint (the string / limb joints hang under it)
constexpr int kMid = 48, kTopEnd = 49, kBotEnd = 50;
constexpr int kTopChain[9] = {55, 59, 63, 65, 67, 69, 71, 73, 75};
constexpr int kBotChain[9] = {56, 60, 64, 66, 68, 70, 72, 74, 76};
constexpr int kTopLimb[3] = {53, 57, 61}, kBotLimb[3] = {54, 58, 62};
constexpr int kArrowRest = 51;
constexpr float kArrowLength = 0.651f;  // Arrow00: nock (root) -> tip (joint 12)

// the joints the string draw moves that are NOT the bow's body (the hit segment, drawbody WeaponSegNote, skips them)
inline bool IsStringJoint(int j) {
    if (j == kMid) return true;
    for (int k = 0; k < 9; ++k)
        if (j == kTopChain[k] || j == kBotChain[k]) return true;
    return false;
}

// GoWR owner 2026-11-30 12:41 ("the arrow position is a bit awkard, you could even see it on visualisation, you know the
// arrow is suppose to be just laying on the pointer finger right like real bow, rn its like bit too much down"). MEASURED
// (tools/re/handpose_gowr.py: Atreus' hand mesh, record 25, posed by drawbody's finger rule as a fist round the grip; the
// bowtest hands): on the rig file's right-hand bow holster (BowHolsterR) the bow's +Z - the limb above the arrow rest (51 /
// 52 at z +0.106) - runs from his index knuckle (z -0.043) to his little finger (+0.019), so with the fist held thumb-up (a
// PS VR2 Sense in the hand) the bow's top limb pointed DOWN (bowtest: +Z (0.02 -0.97 0.25)) and the arrow crossed ~10 cm
// under the fist - the 30 Nov pictures show it under the bow hand. Now the bow sits in the hand turned 180 deg about its draw
// axis (flipDeg, BowHoldR: its top limb up, the string still toward the archer).
// GoWR owner 2026-11-30 14:00 ("the whole bow now had like few centimeters offset to the left of my hand, the whole time"):
// MEASURED (tools/re/atreus30c_gowr.py; MESH_bow00_0): the bow's ROOT is not the middle of its handle - the grip section
// (|z| < 0.05) spans x -0.009 .. 0.036, its middle x +0.014 - so the 13:44 turn about the root carried the handle 2.8 cm
// sideways, out of the fist: his hand touched the handle on two of its four sides (none on +X / +Y; the rig's own holster:
// all four, 0.3 .. 0.7 mm). The turn is now about the handle's own axis (kHandleX, AboutHandle): the handle sits in the fist
// exactly where the game's holster has it (all four sides, 0.1 .. 0.4 mm). With the fist round the handle, beside its -X
// face (x -0.006 at the arrow's height) the top of the hand is his INDEX finger (z +0.0505; the thumb +0.050 .. 0.057 over
// the handle): the arrow's shaft (radius 3.3 mm, record 4) lies on it - nockZ 0.054 - passing the handle's face - restX
// -0.010 (the 13:44 build: nockZ 0.066 / restX -0.011 on the thumb of the misplaced fist)
struct Params {
    float maxPull = 0.44f;      // a full draw behind the brace: the arrow's tip 3.6 cm in front of the grip (Longbow 0.5 m)
    float flexDeg = 12.f;       // each limb turns this much at a full draw (the tips ~5 cm toward the archer)
    float nockZ = 0.054f;       // the nocking point on the string, this far up from its middle: the arrow on the index finger
    float restX = -0.010f;      // ... and passes the handle on its -X face
    float flipDeg = 180.f;      // the bow in the hand turned this far about its handle's draw-wise axis (BowHoldR; 0 = the
                                // rig's holster)
    bool grabMiddle = true;     // the string is taken at its middle and drawn straight back (GrabStep; false = in 3D)
    float turnFrom = 0.06f, turnFull = 0.26f;  // the draw (m) from which the bow turns into line with the string hand / fully
    float turnMaxDeg = 60.f;    // ... at most this far off the hand that holds it (then the string stays off the bow's middle)
    float turnTauMs = 160.f;    // ... following the string hand this slowly (its tremor does not reach the bow)
    float turnInMs = 200.f, turnBackMs = 180.f;  // the turn comes / goes no faster than this
    float takeMs = 120.f;       // taken: the string goes to the fingers over this long ...
    float followPull = 0.06f;   // ... and over this much draw from where it was taken (only touched, it stays at rest)
    float sideMax = 0.20f;      // ... up to this far (m) beside / above / below the nocking point
    float snapMs = 15.f;        // the release: the string back at the brace this fast (Longbow 20 ms)
    float twangAmp = 0.035f;    // ... then it overshoots forward this far at a full draw, and settles
    float twangHz = 22.f;
    float twangDecayMs = 60.f;
    float nockLerpFar = 0.22f, nockLerpNear = 0.09f;  // the arrow in the hand eases onto the nock (m)
    float nockSnapMs = 120.f;   // nocked by the controllers before the arrow reached the string: it slides on this fast
    float flyMs = 0.f;          // the shot: the mod's arrow seen leaving along the bow this long (0: only the game's arrow)
};

// the bow's bind pose, bow space (row vectors): Mat4 per joint
struct Bind {
    Mat4 W[kJoints];
    bool ok = false;
};

// the rig file's bind (r_atreus00.wad Bow00) of the joints used here: {joint, X row, Y row, Z row, position}
struct BindRow { int j; float x[3], y[3], z[3], p[3]; };
constexpr BindRow kBindTab[] = {
    {47, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, 0.f, 0.f}},
    {48, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, 0.175f, 0.f}},
    {49, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, 0.175f, 0.46f}},
    {50, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, 0.175f, -0.426f}},
    {51, {0.999434f, -0.029675f, -0.015862f}, {0.029283f, 0.999273f, -0.024420f}, {0.016575f, 0.023942f, 0.999576f}, {0.024034f, 0.006079f, 0.106210f}},
    {52, {0.999434f, -0.029675f, -0.015862f}, {0.029283f, 0.999273f, -0.024420f}, {0.016575f, 0.023942f, 0.999576f}, {-0.002318f, 0.006559f, 0.105793f}},
    {53, {1.f, 0.f, 0.f}, {0.f, 0.265792f, 0.964030f}, {0.f, -0.964030f, 0.265792f}, {0.f, 0.006873f, 0.071684f}},
    {54, {1.f, 0.f, 0.f}, {0.f, 0.265792f, -0.964031f}, {0.f, 0.964031f, 0.265792f}, {0.f, 0.006873f, -0.072000f}},
    {55, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.f}},
    {56, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, 0.f}},
    {57, {1.f, 0.f, 0.f}, {0.f, 0.401305f, 0.915944f}, {0.f, -0.915944f, 0.401305f}, {0.f, 0.035727f, 0.209981f}},
    {58, {1.f, 0.f, 0.f}, {0.f, 0.401308f, -0.915943f}, {0.f, 0.915943f, 0.401308f}, {0.f, 0.035673f, -0.210320f}},
    {59, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.0575f}},
    {60, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.053252f}},
    {61, {1.f, 0.f, 0.f}, {0.f, 0.527704f, 0.849428f}, {0.f, -0.849428f, 0.527704f}, {0.f, 0.092311f, 0.339129f}},
    {62, {1.f, 0.f, 0.f}, {0.f, 0.527712f, -0.849423f}, {0.f, 0.849423f, 0.527712f}, {0.f, 0.092258f, -0.339468f}},
    {63, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.115f}},
    {64, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.106505f}},
    {65, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.1725f}},
    {66, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.159757f}},
    {67, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.23f}},
    {68, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.213009f}},
    {69, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.2875f}},
    {70, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.266262f}},
    {71, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.345f}},
    {72, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.319514f}},
    {73, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.4025f}},
    {74, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.372766f}},
    {75, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {-1.f, 0.f, 0.f}, {0.f, 0.175f, 0.46f}},
    {76, {1.f, 0.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {0.f, 0.175f, -0.426019f}},
};

inline Mat4 RowsMat(const float x[3], const float y[3], const float z[3], const float p[3]) {
    Mat4 m = Identity();
    SetRow(m, 0, V3{x[0], x[1], x[2]});
    SetRow(m, 1, V3{y[0], y[1], y[2]});
    SetRow(m, 2, V3{z[0], z[1], z[2]});
    SetPos(m, V3{p[0], p[1], p[2]});
    return m;
}
inline const Bind& RigBind() {
    static const Bind b = [] {
        Bind r;
        for (int j = 0; j < kJoints; ++j) r.W[j] = Identity();
        for (const BindRow& t : kBindTab) r.W[t.j] = RowsMat(t.x, t.y, t.z, t.p);
        r.ok = true;
        return r;
    }();
    return b;
}

// Atreus00's holsters on his wrists, the rig file's bind (frame relative to the wrist joint, row vectors):
//  JOBowHolster1_JORightWrist1_0 (1107) on JORightWrist1 - the bow in the RIGHT hand (bow_hand 1): its grip in the fist,
//  8.8 cm from the wrist joint, the string toward the forearm, the limbs through the fist;
//  JOArrowHolster1_JOLeftWrist1_0 (1091) on JOLeftWrist1 - an arrow held in the LEFT hand: its nock 11.4 cm from the
//  wrist joint, the shaft out along the hand.
inline Mat4 Rows4(const float r[4][4]) {
    Mat4 m;
    for (int i = 0; i < 4; ++i)
        for (int c = 0; c < 4; ++c) m.m[i][c] = r[i][c];
    return m;
}
inline const Mat4& BowHolsterR() {
    static const float r[4][4] = {{-0.994725f, -0.029392f, 0.098282f, 0.f}, {0.022585f, -0.997314f, -0.069671f, 0.f},
                                  {0.100065f, -0.067084f, 0.992717f, 0.f}, {0.051101f, 0.071847f, 0.004837f, 1.f}};
    static const Mat4 m = Rows4(r);
    return m;
}
inline const Mat4& ArrowHolsterL() {
    static const float r[4][4] = {{-0.996069f, -0.011121f, -0.087881f, 0.f}, {0.087931f, -0.004102f, -0.996118f, 0.f},
                                  {0.010718f, -0.999930f, 0.005064f, 0.f}, {-0.033163f, 0.106841f, -0.020721f, 1.f}};
    static const Mat4 m = Rows4(r);
    return m;
}
// the middle of the bow's handle (bow space: MESH_bow00_0's grip section, |z| < 0.05, x -0.009 .. 0.036 / y -0.017 .. 0.022)
constexpr float kHandleX = 0.014f;
// a turn of the bow (bow space) about its handle's middle instead of its root (the axis through (kHandleX, 0, 0))
inline Mat4 AboutHandle(const Mat4& rot) {
    Mat4 a = Identity(), b = Identity();
    SetPos(a, V3{-kHandleX, 0.f, 0.f});
    SetPos(b, V3{kHandleX, 0.f, 0.f});
    return Mul(Mul(a, rot), b);
}
inline V3 HandleMid() { return V3{kHandleX, 0.f, 0.f}; }
// the bow's place on the right wrist as the mod holds it: the rig's right-hand holster turned flipDeg about the handle's own
// draw-wise axis (along +Y, toward the string - it stays toward the archer; the handle stays where the holster has it)
inline Mat4 BowHoldR(float flipDeg) { return Mul(AboutHandle(AxisAngle({0, 1, 0}, flipDeg * 0.0174533f)), BowHolsterR()); }
// a left-wrist place on the right wrist (or back): Atreus' wrists are mirror images with their X turned round
// (rig: X_R = -mirror(X_L), Y_R = mirror(Y_L), Z_R = mirror(Z_L)), so a local point (x, y, z) -> (-x, y, z); the frame
// keeps a right-handed X (its X row negated after the mirror)
inline Mat4 MirrorWrist(const Mat4& rel) {
    Mat4 m = rel;
    for (int r = 0; r < 4; ++r) m.m[r][0] = -m.m[r][0];
    m.m[0][0] = -m.m[0][0]; m.m[0][1] = -m.m[0][1]; m.m[0][2] = -m.m[0][2];
    return m;
}

inline Mat4 RowRotX(float rad) {  // p' = p x M: a turn about the bow's X axis taking +Z toward +Y
    const float c = cosf(rad), s = sinf(rad);
    Mat4 m = Identity();
    m.m[1][1] = c;  m.m[1][2] = -s;
    m.m[2][1] = s;  m.m[2][2] = c;
    return m;
}
inline Mat4 RotOnly(const Mat4& a) {
    Mat4 r = a;
    r.m[3][0] = r.m[3][1] = r.m[3][2] = 0.f;
    return r;
}
inline V3 ByRot(V3 v, const Mat4& m) { return XformDir(v, m); }
inline Mat4 WithPos(Mat4 m, V3 p) {
    SetPos(m, p);
    return m;
}
inline float Smooth01(float t) {
    t = fminf(fmaxf(t, 0.f), 1.f);
    return t * t * (3.f - 2.f * t);
}

// the release: the draw (m behind the brace) t ms after letting go of a draw of pull0. < 0 = past the brace (the twang)
inline float ReleasePull(const Params& p, float pull0, float tMs) {
    if (tMs < 0.f) return pull0;
    if (tMs < p.snapMs) return pull0 * (1.f - tMs / p.snapMs);
    const float t = tMs - p.snapMs;
    if (t > 6.f * p.twangDecayMs) return 0.f;
    const float k = fminf(fmaxf(pull0 / p.maxPull, 0.2f), 1.f);
    return -p.twangAmp * k * expf(-t / p.twangDecayMs) * sinf(6.2831853f * p.twangHz * t * 0.001f);
}
inline float ReleaseOverMs(const Params& p) { return p.snapMs + 6.f * p.twangDecayMs; }

// the string's nocking point at rest / drawn straight back (bow space)
inline V3 NockAt(const Bind& b, const Params& p, float pull) {
    return V3{0.f, (b.ok ? Pos(b.W[kMid]).y : 0.175f) + pull, p.nockZ};
}
// the string and the limbs with the string's nock at N (bow space; the fingers, in three dimensions) and the limbs bent by a
// draw `pull` (m behind the brace; < 0 in the twang): bow-space matrices of the joints it moves (set[j]); everything else
// stays the game's
inline void SolveString(const Bind& b, const Params& p, V3 N, float pull, Mat4 out[kJoints], bool set[kJoints]) {
    for (int j = 0; j < kJoints; ++j) set[j] = false;
    if (!b.ok) return;
    const float a = p.flexDeg * 0.0174533f * (pull / p.maxPull);
    // the limbs: each chain bends a/3, 2a/3, a about the bow's X, from its first joint (both tips toward +Y)
    V3 tip[2];
    for (int side = 0; side < 2; ++side) {
        const int* L = side == 0 ? kTopLimb : kBotLimb;
        const float sgn = side == 0 ? 1.f : -1.f;  // (the bottom limb: the mirror turn)
        V3 prevBind = Pos(b.W[L[0]]), prevNew = prevBind;
        for (int k = 0; k < 3; ++k) {
            const Mat4 R = RowRotX(sgn * a * (float)(k + 1) / 3.f);
            const Mat4 Rprev = RowRotX(sgn * a * (float)k / 3.f);
            const V3 pb = Pos(b.W[L[k]]);
            const V3 pn = k == 0 ? pb : prevNew + ByRot(pb - prevBind, Rprev);
            out[L[k]] = WithPos(Mul(RotOnly(b.W[L[k]]), R), pn);
            set[L[k]] = true;
            prevBind = pb;
            prevNew = pn;
        }
        // the string end at the limb tip: carried by the last limb joint's turn
        const int e = side == 0 ? kTopEnd : kBotEnd;
        const Mat4 R = RowRotX(sgn * a);
        tip[side] = prevNew + ByRot(Pos(b.W[e]) - prevBind, R);
        out[e] = WithPos(Mul(RotOnly(b.W[e]), R), tip[side]);
        set[e] = true;
    }
    // the string: straight from each tip to the nock N; each string joint keeps its place along the string by its bind
    // height, its frame turned with its half of the string
    const float topZ = Pos(b.W[kTopEnd]).z, botZ = Pos(b.W[kBotEnd]).z;
    const V3 upTop = Norm(tip[0] - N, V3{0, 0, 1}), upBot = Norm(N - tip[1], V3{0, 0, 1});
    const Mat4 Rtop = RotBetween(V3{0, 0, 1}, upTop), Rbot = RotBetween(V3{0, 0, 1}, upBot);
    auto place = [&](int j) {
        const float zb = Pos(b.W[j]).z;
        if (zb >= p.nockZ) {
            const float t = (zb - p.nockZ) / fmaxf(topZ - p.nockZ, 1e-3f);
            out[j] = WithPos(Mul(RotOnly(b.W[j]), Rtop), N + (tip[0] - N) * t);
        } else {
            const float t = (p.nockZ - zb) / fmaxf(p.nockZ - botZ, 1e-3f);
            out[j] = WithPos(Mul(RotOnly(b.W[j]), Rbot), N + (tip[1] - N) * t);
        }
        set[j] = true;
    };
    place(kMid);
    for (int k = 0; k < 9; ++k) {
        place(kTopChain[k]);
        place(kBotChain[k]);
    }
}

inline void SolveString(const Bind& b, const Params& p, float pull, Mat4 out[kJoints], bool set[kJoints]) {
    SolveString(b, p, NockAt(b, p, pull), pull, out, set);
}

inline float Brace(const Bind& b) { return b.ok ? Pos(b.W[kMid]).y : 0.175f; }
// the nock point (world) on a bow placed at bowWorld (bow space -> world), for a draw `pull`
inline V3 NockWorld(const Bind& b, const Params& p, const Mat4& bowWorld, float pull) {
    return XformPoint(V3{0.f, Brace(b) + pull, p.nockZ}, bowWorld);
}
// the arrow rest (world): where the shaft crosses the bow (the rest bar's middle, the arrow on top of it)
inline V3 RestWorld(const Bind& b, const Params& p, const Mat4& bowWorld) {
    const V3 r = b.ok ? Pos(b.W[kArrowRest]) : V3{0.024f, 0.006f, 0.106f};
    return XformPoint(V3{p.restX, r.y, p.nockZ}, bowWorld);
}

// the draw (m behind the brace) of a string hand at `hand` (bow space): its distance from the bow's axis at the arrow's
// height minus the brace - the same whatever way the bow points, so the turn below never changes the draw
inline float PullRaw(const Bind& b, const Params& p, V3 hand) { return Len(hand - V3{0.f, 0.f, p.nockZ}) - Brace(b); }
inline float PullOf(const Bind& b, const Params& p, V3 hand) { return fminf(fmaxf(PullRaw(b, p, hand), 0.f), p.maxPull); }

// ---- the turn (above): the held bow turned about its grip, with the draw, until the string hand lies straight behind the
// arrow rest (bow space (0, y, nockZ)) - the arrow then points from the hand through the rest along the bow's own -Y
struct TurnSt {
    double lastMs = -1;
    float w = 0.f;
    V3 handF{};       // the string hand in the held bow's frame, smoothed
    float slack = 0.f;  // the least draw since the string was taken (Slack below)
    bool have = false;
};
// the string is usually taken before the hand is quite at it (or past it): from there on only what the hand pulls BACK
// counts - the least draw since it was taken is no draw
inline float Slack(float slack, float pull, bool first) { return first ? pull : fminf(slack, pull); }
inline Mat4 TurnStep(TurnSt& s, const Bind& b, const Params& p, const Mat4& held, V3 hand, bool stringInHand, double ms,
                     float* deg = nullptr) {
    const double dt = s.lastMs < 0 ? 0.0 : fmin(fmax(ms - s.lastMs, 0.0), 100.0);
    s.lastMs = ms;
    if (deg) *deg = 0.f;
    float want = 0.f;
    if (stringInHand) {
        const V3 hl = XformPoint(hand, AffineInverse(held));
        if (!s.have) s.handF = hl;
        else s.handF = s.handF + (hl - s.handF) * (1.f - expf(-(float)dt / fmaxf(p.turnTauMs, 1.f)));
        const float raw = fmaxf(PullRaw(b, p, hl), 0.f);
        s.slack = Slack(s.slack, raw, !s.have);
        s.have = true;
        // (the smoothed hand lags the raw one: while the hand still comes onto the string the smoothed one is further back
        // than the least raw draw (the slack) - the lesser of the two counts, so arriving is never a draw)
        const float drawn = fminf(raw, fmaxf(PullRaw(b, p, s.handF), 0.f)) - s.slack;
        want = Smooth01((drawn - p.turnFrom) / fmaxf(p.turnFull - p.turnFrom, 1e-3f));
    }
    s.w = want > s.w ? fminf(want, s.w + (float)dt / fmaxf(p.turnInMs, 1.f)) : fmaxf(want, s.w - (float)dt / fmaxf(p.turnBackMs, 1.f));
    if (s.w <= 0.f || !s.have) {
        if (!stringInHand) s.have = false;
        return held;
    }
    const float r = Len(s.handF);
    if (!(r > p.nockZ + 0.05f)) return held;  // (the hand at the grip itself: no direction)
    const V3 u = Norm(V3{0.f, sqrtf(r * r - p.nockZ * p.nockZ), p.nockZ}), h = s.handF * (1.f / r);
    const V3 ax = Cross(u, h);
    const float sn = Len(ax);
    if (sn < 1e-5f) return held;
    const float a = fminf(atan2f(sn, Dot(u, h)), p.turnMaxDeg * 0.0174533f) * s.w;
    if (deg) *deg = a * 57.29578f;
    // (the rotation first, in the bow's frame, about the handle's middle: the handle stays in the fist - GoWR 2026-11-30 14:00)
    const Mat4 t = Mul(AboutHandle(AxisAngle(ax * (1.f / sn), a)), held);
    return Finite(t) ? t : held;
}
// past a full draw the string (and the arrow) stops: how far (world) the drawn string hand is held back to stay on it
inline V3 StopShift(const Bind& b, const Params& p, const Mat4& bow, V3 hand) {
    const V3 c = XformPoint(V3{0.f, 0.f, p.nockZ}, bow), v = hand - c;
    const float over = Len(v) - (Brace(b) + p.maxPull);
    return over > 0.f ? Norm(v) * -fminf(over, 0.4f) : V3{0, 0, 0};
}
// GoWR owner 2026-11-30 12:41 ("make it so that you can only grab the middle part of the string like when you try to grab
// lower part it will just teleport to middle part and allow you to only move on the x axis you know, not the y axis"): while
// the string is in the hand, where the drawn string hand's hold goes - always the string's MIDDLE (its nocking point, on the
// bow's centre line) and only as far back along the draw axis (bow +Y) as the controller's hand has been pulled back since
// the string was taken (the least since then is no draw: a hand that took the string behind it does not jerk it back), up to
// a full draw; the hand slides there over takeMs ("teleport", without a one-frame jump). The controller's height / side off
// the string move nothing. *pull: the string's draw (m behind the brace) - VisIn.grabPull
struct GrabSt {
    double takenAt = -1;
    float slack = 0.f;
    bool have = false;
};
inline V3 GrabStep(GrabSt& s, const Bind& b, const Params& p, const Mat4& bow, V3 hold, bool inHand, double ms, float* pull) {
    if (pull) *pull = -1.f;
    if (!inHand) {
        s.have = false;
        return hold;
    }
    const V3 hl = XformPoint(hold, AffineInverse(bow));
    const float axial = fmaxf(hl.y - Brace(b), 0.f);
    if (!s.have) {
        s.have = true;
        s.takenAt = ms;
        s.slack = axial;
    }
    s.slack = fminf(s.slack, axial);
    const float d = fminf(fmaxf(axial - s.slack, 0.f), p.maxPull);
    if (pull) *pull = d;
    const V3 target = XformPoint(V3{0.f, Brace(b) + d, p.nockZ}, bow);
    const float e = Smooth01((float)(ms - s.takenAt) / fmaxf(p.takeMs, 1.f));
    return hold + (target - hold) * e;
}
// the string hand (wrist .. fingertips, bow space) -> the string at rest: its distance (m)
inline float StringDist(const Bind& b, V3 wrist, V3 tip) {
    const float y = Brace(b), top = 0.40f, bot = -0.34f;
    float best = 1e9f;
    for (int i = 0; i <= 8; ++i) {
        const V3 q = wrist + (tip - wrist) * ((float)i / 8.f);
        best = fminf(best, Len(q - V3{0.f, y, fminf(fmaxf(q.z, bot), top)}));
    }
    return best;
}

// the arrow object's root: its nock at `nock`, flying along `dir` (its shaft on -Z), `side` for its roll; unit scale
inline Mat4 ArrowFrame(V3 nock, V3 dir, V3 side) {
    const V3 z = Norm(dir * -1.f, V3{0, 0, 1});
    V3 x = Norm(side - z * Dot(side, z), V3{1, 0, 0});
    if (fabsf(Dot(x, z)) > 0.99f) x = Norm(Cross(V3{0, 1, 0}, z), V3{1, 0, 0});
    const V3 y = Cross(z, x);
    Mat4 m = Identity();
    SetRow(m, 0, x);
    SetRow(m, 1, y);
    SetRow(m, 2, z);
    SetPos(m, nock);
    return m;
}

// Longbow ArrowHand: how far the arrow in hand has eased onto the nock (0 .. 1), from the hand's distance to it
inline float NockLerp(const Params& p, float dist) {
    if (dist >= p.nockLerpFar) return 0.f;
    if (dist <= p.nockLerpNear) return 1.f;
    return Smooth01((p.nockLerpFar - dist) / (p.nockLerpFar - p.nockLerpNear));
}

// ---- one drawn frame: the archery state (input/archery.h) -> the bow's root, the string's draw, the arrow ----------------
enum ArrowMode : int { kArrowGame = 0, kArrowSet = 1, kArrowQuiver = 2 };
struct VisIn {
    double ms = 0;            // a steady clock (ms)
    int state = 0;            // input/archery.h State: 0 idle, 1 arrow in hand, 2 nocked, 3 drawing, 4 released, 5 aiming,
                              // 6 the string held without an arrow, 7 the string let go without an arrow
    Mat4 bow;                 // the drawn bow (world): in the VR hand, turned with the draw (TurnStep - the hand turns too)
    Mat4 hold;                // the arrow hand's hold (world): the held arrow's nock, its shaft on -Z (kArrowHolsterL)
    V3 wrist{};               // ... its wrist (world)
    bool holdValid = false;
    float grabPull = -1.f;    // >= 0: the hand was put on the string's middle (GrabStep) - the string's draw; < 0: in 3D
};
struct VisOut {
    Mat4 aimed;               // the bow's root (world; = in.bow)
    float pull = 0.f;         // the draw (m behind the brace; < 0 in the twang)
    V3 nock{0.f, 0.175f, 0.11f};  // the string's nock (bow space)
    float handDist = 1.f;     // the held arrow's nock -> the string's nock at rest (m)
    float stringDist = 1.f;   // the drawn arrow hand -> the string at rest (m)
    float fingersOff = 0.f;   // the string in the hand: the string's nock -> the fingers (m)
    int arrowMode = kArrowGame;
    Mat4 arrow;               // kArrowSet: the arrow object's root (world, unit scale)
    int event = 0;            // 1 the arrow on the string (eased in), 2 the shot left the bow (pull, speed in the log),
                              // 3 the string let go without an arrow (its snap and twang, nothing shot)
};
struct VisSt {
    int prevState = 0;
    double lastMs = -1, nockedAt = -1, takenAt = -1, releasedAt = -1;
    float lastPull = 0.f, releasePull = 0.f, releaseSpeed = 0.f;
    float slack = 0.f;                  // (Slack)
    V3 lastN{0.f, 0.175f, 0.11f};
    Mat4 lastArrow = Identity();
    V3 lastDir{0, 0, 1};
    bool onString = false;
};

inline void VisStep(VisSt& s, const Bind& b, const Params& p, const VisIn& in, VisOut* o) {
    *o = VisOut{};
    s.lastMs = in.ms;
    const int st = in.state;
    // (GoWR 2026-11-29: 5 = aiming - drawn past the aim point, the game aims; drawn as 3: the string at the hand)
    const bool nocked = st == 2 || st == 3 || st == 5;
    const bool wasNocked = s.prevState == 2 || s.prevState == 3 || s.prevState == 5;
    // (GoWR owner 2026-11-29: "pull the string you know without the arrow" - 6: the string follows the hand as a drawn
    // arrow's does; no arrow on it)
    const bool stringHand = nocked || st == 6;
    if (nocked && !wasNocked) s.nockedAt = in.ms;
    if (stringHand && !(wasNocked || s.prevState == 6)) s.takenAt = in.ms;
    if ((st == 4 && s.prevState != 4) || (st == 7 && s.prevState != 7)) {  // let go: the shot / the string let go dry
        s.releasedAt = in.ms;
        s.releasePull = s.lastPull;
        s.releaseSpeed = 3.f + 27.f * fminf(fmaxf(s.lastPull / p.maxPull, 0.f), 1.f);  // Longbow 3 .. 30 m/s
        o->event = st == 4 ? 2 : 3;
    }
    s.prevState = st;
    o->aimed = in.bow;
    const Mat4 inv = AffineInverse(in.bow);
    const V3 hand = in.holdValid ? XformPoint(Pos(in.hold), inv) : V3{0.f, 1.f, 0.f};
    const V3 N0 = NockAt(b, p, 0.f);
    // the draw: the string's nock at the fingers (behind the brace only), else the release's snap and twang
    float pull = 0.f;
    V3 N = N0;
    if (stringHand && in.holdValid && in.grabPull >= 0.f) {
        // (GoWR 2026-11-30 12:41: the hand on the string's middle - GrabStep did the draw; the string straight back to it)
        pull = fminf(in.grabPull, p.maxPull);
        N = NockAt(b, p, pull);
        o->fingersOff = Len(hand - N);
        s.lastPull = pull;
        s.lastN = N;
    } else if (stringHand && in.holdValid) {
        const float raw = PullOf(b, p, hand);
        s.slack = Slack(s.slack, raw, s.takenAt == in.ms);
        const float in01 = Smooth01((raw - s.slack) / fmaxf(p.followPull, 1e-3f));  // (how far the string is in the fingers)
        pull = raw * in01;
        V3 T = hand;
        const V3 c{0.f, 0.f, p.nockZ};
        if (const float l = Len(T - c); l > Brace(b) + p.maxPull) T = c + (T - c) * ((Brace(b) + p.maxPull) / l);
        T.y = fmaxf(T.y, Brace(b));
        T.x = fminf(fmaxf(T.x, -p.sideMax), p.sideMax);
        T.z = fminf(fmaxf(T.z, p.nockZ - p.sideMax), p.nockZ + p.sideMax);
        const float take = s.takenAt >= 0 ? Smooth01((float)(in.ms - s.takenAt) / fmaxf(p.takeMs, 1.f)) : 1.f;
        N = N0 + (T - N0) * (take * in01);
        o->fingersOff = Len(hand - N);
        s.lastPull = pull;
        s.lastN = N;
    } else if (s.releasedAt >= 0 && in.ms - s.releasedAt < ReleaseOverMs(p)) {
        const float t = (float)(in.ms - s.releasedAt);
        pull = ReleasePull(p, s.releasePull, t);
        N = t < p.snapMs ? N0 + (s.lastN - N0) * (1.f - t / p.snapMs) : NockAt(b, p, pull);
    } else {
        s.lastPull = 0.f;
    }
    o->pull = pull;
    o->nock = N;
    // the arrow
    const V3 Nw = XformPoint(N, in.bow);
    const V3 R = RestWorld(b, p, in.bow);
    const V3 dir = Norm(R - Nw, Norm(Row(in.bow, 1)) * -1.f);
    const Mat4 onString = ArrowFrame(Nw, dir, Norm(Row(in.bow, 0)));
    o->handDist = in.holdValid ? Len(hand - N0) : 1.f;
    o->stringDist = in.holdValid ? StringDist(b, XformPoint(in.wrist, inv), hand) : 1.f;
    const bool wasOn = s.onString;
    s.onString = false;
    if (st == 1 && in.holdValid) {  // in the hand, easing onto the string as it comes near it (Longbow ArrowHand)
        const float e = NockLerp(p, o->handDist);
        o->arrow = e > 0.f ? BlendPose(in.hold, onString, e) : in.hold;
        o->arrowMode = kArrowSet;
        s.onString = e >= 1.f;
    } else if (nocked && in.holdValid) {  // on the string: nocked by the controllers - slid on if it was not there yet
        const float tN = s.nockedAt >= 0 ? (float)((in.ms - s.nockedAt) / p.nockSnapMs) : 1.f;
        const float e = fmaxf(NockLerp(p, o->handDist), Smooth01(tN));
        o->arrow = e < 1.f ? BlendPose(in.hold, onString, e) : onString;
        o->arrowMode = kArrowSet;
        s.onString = e >= 1.f;
        s.lastArrow = o->arrow;
        s.lastDir = dir;
    } else if (s.releasedAt >= 0 && in.ms - s.releasedAt < p.flyMs && st == 4) {  // the shot leaving the bow
        const float t = (float)(in.ms - s.releasedAt) * 0.001f;
        o->arrow = WithPos(s.lastArrow, Pos(s.lastArrow) + s.lastDir * (s.releaseSpeed * t));
        o->arrowMode = kArrowSet;
    } else {
        o->arrowMode = kArrowQuiver;  // no arrow in the VR hands: the game's arrow stays in the quiver
    }
    if (s.onString && !wasOn && o->event == 0) o->event = 1;
}

// ---- GoWR owner 2026-12-23 ("uneqpping atreus bow isnt instant, unlike uneqpping kratos axe or blades. Can you make it
// better? Also sometimes when i unequip the bow idk why but then the bow still appears in my hand and jitters (appears and
// disappears switchingly very fast)"): WHERE the bow is drawn - drawbody_gowr's hero copy and tools/bowtest run WhereStep.
//
// The jitter (his 1 Dec logs: "in the VR hand (the game has it in his hand)" and "on his back" in turns every ~22 ms, 19
// times, his bow on his back all along): "in his hand" was a left-hand joint OR the bow within 0.30 m of his left wrist. On
// his back it hangs on joint 1254, and his walk / run swings that wrist to 0.295 .. 0.47 m from it (his own clips). Closer
// than 0.30 m the mod drew the bow in the VR hand - and read the distance from the bow skeleton's root cache, which the
// game's link reads refill with the bow AS THE MOD DRAWS IT (fp/bowroot.h): the next copy saw it far from the wrist -> on
// his back -> the cache true again -> in the hand ... a flip every frame. Now the JOINT decides: one of his left hand = in
// his hand, any other = not. Only his weapon point JOBowWeapon1 (a child of the root, placed by the animation) is judged by
// distance: that of the JOINT in the copy's own pose, which nothing of the mod's moves, with a margin to leave it.
// The put-away: the bow stayed in the VR hand for as long as the GAME kept it in his (0.3 .. 7 s after the gesture), and
// came back whenever the game took it out by itself (a block does: 1.6 .. 50 s in his logs). Now it is on his back from the
// next copy on (kBowPutAway) and stays there, whatever the game does with its own, until he takes it out again (the
// shoulder, an arrow) or an attack / an aim of his STARTS: then the game's truth again.
enum BowWhere {
    kBowOnBack = 0,      // as the game has it (on his back)
    kBowGameHand = 1,    // in the VR hand: the game has it in his hand
    kBowVrFromBack = 2,  // in the VR hand: taken out by the player, the game's own is still on his back
    kBowPutAway = 3,     // on his back: put away by the player, the game's own is still in a hand
};
constexpr float kWeaponPtNear = 0.30f, kWeaponPtLeave = 0.36f;  // m
struct WhereIn {
    int jointHand = -1;           // the joint the game's bow hangs on: 0 his left hand, 1 his right hand, else none
    bool weaponPoint = false;     // ... is his bow weapon point JOBowWeapon1
    float jointToWrist = 1.f;     // ... to the game's left wrist, both of this copy's own pose (m)
    bool vrOut = false;           // the player has the VR bow out
    uint32_t putAways = 0;        // how often he has put it away so far
    bool use = false;             // an attack or an aim of his plays
    bool authored = false;        // a carry / climb / scene has the bow hand: the bow as the game has it
};
struct WhereState {
    bool nearPt = false;     // (the weapon point's margin)
    bool gameHand = false;   // the game has the bow in his left hand
    bool putAway = false;    // put away by the player and not used since
    bool usePrev = false;
    uint32_t seen = 0;       // the put-aways handled
};
inline int WhereStep(WhereState& s, const WhereIn& in) {
    s.nearPt = in.weaponPoint && in.jointToWrist < (s.nearPt ? kWeaponPtLeave : kWeaponPtNear);
    s.gameHand = in.jointHand == 0 || s.nearPt;
    if (in.putAways != s.seen) {
        s.seen = in.putAways;
        s.putAway = true;
    } else if (in.vrOut || (in.use && !s.usePrev)) {  // (an attack still running at the put-away is not a new one)
        s.putAway = false;
    }
    s.usePrev = in.use;
    if (in.vrOut) return s.gameHand ? kBowGameHand : kBowVrFromBack;
    const bool stowed = in.jointHand != 0 && in.jointHand != 1 && !in.weaponPoint;  // (the game has it on his back)
    if (s.putAway && !stowed && !in.authored) return kBowPutAway;
    return s.gameHand ? kBowGameHand : kBowOnBack;
}
inline bool BowInVrHand(int where) { return where == kBowGameHand || where == kBowVrFromBack; }

}  // namespace gowvr::fp::bowrules
