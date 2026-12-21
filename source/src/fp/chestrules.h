#pragma once
// GoWR owner 2026-11-29 ("the right chest keeps getting moved by right arm thats motion controlled"; 2026-10-26 "make the
// left chest stable no matter what"). The chest pin as pure math, shared by fp/drawbody_gowr.cpp (the game's pose copy)
// and the offline test tools/chesttest (run on the owner's armour, decoded by tools/re/bodyskin_gowr.py).
//
// STATIC (the full-body decode 2026-11-29: the 225 MESH_heroa00_0 records the game set up for the owner's armour, 298,258
// vertices skinned to HeroA00's 1458 joints): 68 % of the right chest's skin weight rides joints under JORightClavicle1 -
// the chest strap / buckle RightFrontBuckle3 alone 61 % (33,053 vertices), hung RightPadOne1 -> 2 -> 3 (the shoulder pad)
// -> RightFrontBuckle1 -> 2 -> 3. A motion-controlled arm's clavicle is the mod's (pinned on the chest and mixed with the
// game's animated one by the arm weight - an attack the controller starts plays the game's arm; 2018's 0.25 m slide is
// 0 since 2026-11-28, which did not cure it) and the game moves the pad with its own shoulder (2 .. 5 cm between two of
// its poses): the strap rode both. The left chest: 0.8 % (no strap on the left in this armour). Also under the right
// clavicle: AxeRing1 (-> the axe's holster on the back, JOAxeHolster1 1323) and BladesHolsterOffset1 (-> BladesHolster1 ->
// JOBladeStatic1 / 2, the Blades at rest): the weapons on the back rode the right shoulder too.
//
// Rule: per rig, under each clavicle (not under its upper arm) the topmost joint of a branch that lies more than kOffBone
// off the shoulder bone (clavicle -> upper arm, the game's pose) - or is a named strap / buckle / holster root (kRoots) -
// is an ANCHOR, drawn at a steady place on the chest: its local to the chest (the clavicle's parent, JOBack3) averaged
// from the game's (at once the first time, then in plain idle, 0.005 a frame - the shoulder pin's rule), whatever the
// arm or the game's shoulder do; its children keep the game's local on it. Mixed with the game's local on the drawn
// chest by the arm's weight (an authored arm: the game's own place). The selection is the same in the bind pose and in
// two of the game's poses (tools/re/bodyskin_gowr.py dry run): right 328 AxeRing1, 330 .. 334, 335 BladesHolsterOffset1,
// 336 RightUnderArmStrap1, 342, 964, 967, 968, 1249 .. 1252 (back / front buckle, rear / front chest strap); left 325,
// 326, 943, 946, 947, 1196 .. 1199. The pads (4 .. 10 cm off) stay on the shoulders.
#include "../core/blend.h"
#include <cstdint>

namespace gowvr::fp::chest {

constexpr float kOffBone = 0.12f;  // (the pad's joints lie 4 .. 10 cm off the shoulder bone; the strap roots 12.6 .. 38)
// named roots kept on the chest whatever the pose (Right/LeftFrontBuckle1, BackBuckle1, RearChestStrap1, ChestStrap1,
// RightUnderArmStrap1, AxeRing1, BladesHolsterOffset1 - joints_player_named.txt hashes)
constexpr uint64_t kRoots[] = {
    0x4be2aca69eb2d58dull, 0xd0853a2bb6614ca8ull, 0xc1a53c806d8574a5ull, 0x9207e0599f0419f7ull, 0x057cf44718f0c03aull,
    0x7113e952872a456cull, 0xa6ceff3ba20f4dffull, 0x0088be9b22cac8e3ull, 0x40f652c777383d80ull, 0xecb86cd5d3b54c84ull,
    0x180a9fbd441f6032ull};

inline bool IsRoot(uint64_t h) {
    for (uint64_t r : kRoots)
        if (r == h) return true;
    return false;
}

inline float SegDist(V3 p, V3 a, V3 b) {
    const V3 ab = b - a;
    const float l2 = Dot(ab, ab);
    float t = l2 > 1e-8f ? Dot(p - a, ab) / l2 : 0.f;
    t = fminf(fmaxf(t, 0.f), 1.f);
    return Len(p - (a + ab * t));
}

// `a` is `j` or one of its ancestors
inline bool Under(const int16_t* parent, int j, int a) {
    for (int k = j, d = 0; k > 0 && d < 64; k = parent[k], ++d)
        if (k == a) return true;
    return false;
}

// the anchors under clavicle `clav` (not under `upper`); pos: the joints' places in the game's pose (any common space),
// hash: the joints' name hashes (may be null). Up to maxOut joints to out; returns how many
inline int SelectAnchors(int n, const int16_t* parent, const V3* pos, const uint64_t* hash, int clav, int upper, int* out,
                         int maxOut) {
    if (clav <= 0 || upper <= 0 || clav >= n || upper >= n) return 0;
    const V3 A = pos[clav], B = pos[upper];
    auto off = [&](int j) { return SegDist(pos[j], A, B) > kOffBone || (hash && IsRoot(hash[j])); };
    int k = 0;
    for (int j = 1; j < n && k < maxOut; ++j) {
        if (j == clav || !Under(parent, j, clav) || Under(parent, j, upper) || !off(j)) continue;
        bool top = true;  // (no ancestor below the clavicle is an anchor already: then j follows it)
        for (int a = parent[j], d = 0; a > 0 && a != clav && d < 64; a = parent[a], ++d)
            if (off(a)) { top = false; break; }
        if (top) out[k++] = j;
    }
    return k;
}

// ---- the arm part (drawbody: "chest / shoulder joints hung on the arms kept on the body", GoWR 2026-10-26 / 10-28): a joint
// under the upper arm `up` (not under the wrist `wr`) more than kOffBone off both arm bones (up -> lo, lo -> wr: the game's
// pose) is a chest joint the rig hangs on the arm - it is kept on the chest `ch`; one under the forearm that lies on the upper
// arm follows the upper arm. GoWR owner 2026-11-30 ("there is some cloth piece on left forearm or like arm that gets
// stretched in first person"): Atreus00 1132 (under LeftLowerArm1Twist0 1097) is a cloth ROOT at the character's origin -
// 1.14 m off the arm, so it was "kept on the chest" - while its children 1157 .. 1166, the two ends of a strap 5 .. 11 cm
// from the forearm (his sleeves' skin: atreus00 meshes 179 / 181 / 182 / 183), rode it: the strap stretched from the
// forearm to the chest. Now (armCloth) such a joint is no chest joint when it lies more than kFarChest from the chest (a
// helper at the origin, not on the chest at all) AND a joint of its own subtree lies within kOffBone of an arm bone (it
// carries the arm's cloth): it keeps the game's local on its arm parent like the rest of the sleeve. (Both: Kratos' muscle
// chains - Left / RightLatissimusDorsiA / B, PectoralisMajorA / B, TerasMajor _muscleOrigin and their next joints, 10 a
// side - also reach the arm with their insertions, but their origins lie on the chest, 0.07 .. 0.23 m from it: they stay
// kept on the chest, all 32 a side - tools/atreustest on HeroA00's rig.) anchor[j]: -1 no rule, ch (on the chest), up (with
// the upper arm); returns how many joints got a rule, *released how many the armCloth test left on the arm. pos: the game's
// pose (any common space); the rig ordered (parents first) - else the 10-28 rule alone
constexpr float kFarChest = 0.6f;
inline int ArmAnchors(int n, const int16_t* parent, const V3* pos, int up, int lo, int wr, int ch, bool ordered, bool armCloth,
                      int16_t* anchor, int* released = nullptr) {
    if (released) *released = 0;
    if (up <= 0 || lo <= 0 || wr <= 0 || ch <= 0 || up >= n || lo >= n || wr >= n || ch >= n) return 0;
    const V3 U = pos[up], E = pos[lo], W = pos[wr], C = pos[ch];
    // per joint: under the upper arm / the forearm / the wrist, and its distance to the nearer arm bone
    static thread_local float dmin[8192];
    static thread_local uint8_t flags[8192];  // 1 under up, 2 under lo, 4 under wr, 8 a joint of its subtree near the arm
    if (n > 8192) return 0;
    for (int j = 0; j < n; ++j) {
        flags[j] = 0;
        dmin[j] = 1e9f;
        if (j == up || j == lo || j == wr) continue;
        for (int a = parent[j], d = 0; a > 0 && d < 40; a = parent[a], ++d) {
            if (a == wr) flags[j] |= 4;
            if (a == lo) flags[j] |= 2;
            if (a == up) { flags[j] |= 1; break; }
        }
        if (flags[j] & 1) dmin[j] = fminf(SegDist(pos[j], U, E), SegDist(pos[j], E, W));
    }
    if (armCloth && ordered)
        for (int j = n - 1; j > 0; --j) {  // (children after their parents: the subtree's nearness flows up)
            const int p = parent[j];
            if (p > 0 && p < j && (flags[j] & 1) && ((flags[j] & 8) || dmin[j] <= kOffBone)) flags[p] |= 8;
        }
    int k = 0;
    for (int j = 1; j < n; ++j) {
        if (!(flags[j] & 1) || (flags[j] & 4)) continue;  // (only this arm's joints are written: both sides share `anchor`)
        anchor[j] = -1;
        const float dU = SegDist(pos[j], U, E), dL = SegDist(pos[j], E, W);
        if (fminf(dU, dL) > kOffBone) {
            if (armCloth && ordered && (flags[j] & 8) && Len(pos[j] - C) > kFarChest) {
                if (released) ++*released;
                continue;
            }
            anchor[j] = (int16_t)ch;
        } else if ((flags[j] & 2) && dU + 0.05f < dL) {
            anchor[j] = (int16_t)up;
        }
        if (anchor[j] >= 0) ++k;
    }
    return k;
}

struct Pin {
    Mat4 L{};
    bool have = false;
    unsigned long long samples = 0;
};
// the anchor's local on the chest: the game's at once the first time, then averaged while `learn` (slerped, no shrink)
inline void PinStep(Pin& p, const Mat4& gameLocal, bool learn, float k = 0.005f) {
    if (!Finite(gameLocal) || Len(Pos(gameLocal)) > 1.f) return;  // (an anchor sits well within a metre of the chest)
    if (!p.have) {
        p.L = gameLocal;
        p.have = true;
        p.samples = 1;
        return;
    }
    if (learn) {
        p.L = BlendPose(p.L, gameLocal, k);
        ++p.samples;
    }
}
// the anchor as drawn: the pin on the drawn chest, mixed with the game's local on the drawn chest by the arm weight w
inline Mat4 Place(const Pin& p, const Mat4& gameLocal, const Mat4& drawnChest, float w) {
    const Mat4 pinned = Mul(p.L, drawnChest);
    if (!p.have) return Mul(gameLocal, drawnChest);
    if (w >= 0.999f) return pinned;
    return BlendPose(Mul(gameLocal, drawnChest), pinned, fmaxf(w, 0.f));
}

}  // namespace gowvr::fp::chest
