#pragma once
// GoWR owner 2026-11-29 ("make the cloth on spear actually work for motion controls like it will work even when i roll it
// and such cuz rn it works only one axis i think"). The Draupnir Spear's pennant as the mod draws it in first person: a
// small cloth simulation of its own on the DRAWN spear, pure math shared by fp/drawbody_gowr.cpp (Correct: the spear's
// copy) and tools/speartest (the same code on scripted spear motions + pictures).
//
// STATIC (2026-11-29): the held spear KratosSpear00 (r_heroa00.wad, 130 joints) carries its pennant as 30 cloth joints
// 70 .. 99 under joint 54 - a grid of 3 rows along the shaft (bind z -0.70 / -0.62 / -0.53: 0.6 m from the grip toward the
// head) x 10 columns outward (x -0.015 .. -1.149, 0.126 m apart; y 0.014), every one with the same bind frame (X along
// the shaft = +Z spear, Y toward the shaft = +X spear, Z the cloth's face = +Y spear). The game simulates it itself
// (ClothSimulationJob FUN_140665530; ClothUpdateSkeletonJob FUN_140421130 writes each particle as a joint matrix into the
// skeleton with FUN_140655940 over the cloth's joint range) - on the GAME's spear, the one the animation holds: in the VR
// hand that cloth only rode along rigidly, so rolling the controller turned it with the shaft instead of letting it hang,
// and only the game's own motion (one axis of what the hand does) ever swung it.
// Here: the column at the shaft (70, 80, 90) is pinned to the drawn spear; the other 27 are particles (Verlet, gravity,
// air damping) held together by the grid's own bind distances - structural, shear, and softer bend links two apart - and
// kept outside the shaft (a cylinder round its axis). It starts from the game's own cloth shape carried onto the drawn
// spear (no jump), restarts the same way after a gap or a jump. Each joint's frame is rebuilt from its neighbours (the
// bind frame exactly when the cloth lies as bound).
#include "../core/vec3.h"
#include <cmath>

namespace gowvr::fp::spearcloth {

constexpr int kJoints = 130;  // the held spear's rig
constexpr int kRows = 3, kCols = 10, kN = kRows * kCols;
constexpr int kFirst = 70;    // joint of particle 0; particle (r, c) = joint kFirst + r * kCols + c
inline int Idx(int r, int c) { return r * kCols + c; }
inline bool IsClothJoint(int j) { return j >= kFirst && j < kFirst + kN; }

// the rig file's bind positions (spear space) of 70 .. 99
constexpr float kBind[kN][3] = {
    {-0.014779f, 0.014213f, -0.695698f}, {-0.140823f, 0.014213f, -0.696854f}, {-0.266867f, 0.014213f, -0.698010f},
    {-0.392911f, 0.014213f, -0.699166f}, {-0.518955f, 0.014213f, -0.700322f}, {-0.644999f, 0.014213f, -0.701478f},
    {-0.771042f, 0.014213f, -0.702634f}, {-0.897086f, 0.014213f, -0.703790f}, {-1.023130f, 0.014213f, -0.704946f},
    {-1.149174f, 0.014213f, -0.706102f},
    {-0.014779f, 0.014213f, -0.618909f}, {-0.140823f, 0.014213f, -0.618909f}, {-0.266867f, 0.014213f, -0.618909f},
    {-0.392911f, 0.014213f, -0.618909f}, {-0.518955f, 0.014213f, -0.618909f}, {-0.644998f, 0.014213f, -0.618909f},
    {-0.771042f, 0.014213f, -0.618909f}, {-0.897086f, 0.014213f, -0.618909f}, {-1.023130f, 0.014213f, -0.618909f},
    {-1.149174f, 0.014213f, -0.618909f},
    {-0.014779f, 0.014213f, -0.534767f}, {-0.140823f, 0.014213f, -0.534233f}, {-0.266867f, 0.014213f, -0.533700f},
    {-0.392911f, 0.014213f, -0.533166f}, {-0.518955f, 0.014213f, -0.532633f}, {-0.644998f, 0.014213f, -0.532099f},
    {-0.771042f, 0.014213f, -0.531566f}, {-0.897086f, 0.014213f, -0.531032f}, {-1.023130f, 0.014213f, -0.530499f},
    {-1.149174f, 0.014213f, -0.529965f},
};
inline V3 BindPos(int i) { return V3{kBind[i][0], kBind[i][1], kBind[i][2]}; }
// the cloth joints' bind frame (all the same): X along the shaft, Y toward it, Z the face
inline Mat4 BindFrame(int i) {
    Mat4 m = Identity();
    SetRow(m, 0, V3{0.f, 0.f, 1.f});
    SetRow(m, 1, V3{1.f, 0.f, 0.f});
    SetRow(m, 2, V3{0.f, 1.f, 0.f});
    SetPos(m, BindPos(i));
    return m;
}

struct Params {
    float gravity = 9.81f;       // m/s^2, world -Y
    float damping = 1.6f;        // air: the share of the velocity lost per second
    int iterations = 10;         // distance passes per step
    float maxStepS = 1.f / 120.f;
    float shear = 0.01f, bend = 0.12f;  // link stiffness per pass (structural 1; fabric shears easily - speartest: 0.9 / 0.08 kept an
                                         // upright spear's pennant sticking out sideways like a board: 10 passes compound)
    float shaftRadius = 0.022f;  // the shaft's thickness the cloth stays outside of
    float shaftFrom = -1.72f, shaftTo = 1.16f;  // the shaft along the spear's Z (tip .. butt)
    float restartGapS = 0.15f;   // no step for this long: start again from the game's shape
    float restartJumpM = 0.8f;   // the spear moved this far in one frame (a teleport): start again
    // GoWR owner 2026-11-29 ("make it so that i can interact with my left motion control arm with the cloth of spear"):
    // the hand pushes the cloth (its colliders) and a closed grip takes hold of it
    // a grip closing takes the cloth its fingers touch: points this near the closing span (palm -> fingertips; speartest: a
    // reach from the grab point alone never caught it - the reaching fingers push the cloth ahead like a curtain)
    float grabReach = 0.08f;
    float grabGroup = 0.05f;     // ... with the points this much farther than the nearest one (a handful of cloth)
    int grabMax = 3;
    float gatherMs = 100.f;      // the caught cloth drawn into the fist this fast ...
    float gatherKeep = 0.3f;     // ... to this share of where it was caught (a bunched handful, not one point)
    float slipStretch = 0.45f;   // a held cloth pulled this far beyond its length (len / rest - 1) slips out of the hand
    float handSoft = 0.4f;       // the hand's push: this share of the overlap per pass
};

// the hand that touches the cloth: up to 4 capsules (a == b: a sphere), its grab frame (position = the grab point, in the
// fist), the closing span (palm -> fingertips), the grip held
struct Capsule { V3 a, b; float r; };
struct Hand {
    bool valid = false;
    Capsule cols[4];
    int nCols = 0;
    Mat4 frame = Identity();
    V3 spanA{}, spanB{};
    bool grip = false;
};

struct Link { int a, b; float rest, k; };
constexpr int kMaxLinks = 160;
struct State {
    V3 p[kN], q[kN];             // positions now / last step (world)
    bool ok = false;
    double tMs = 0;
    Mat4 lastSpear = Identity();
    Link links[kMaxLinks];
    int nLinks = 0;
    int restarts = 0;
    unsigned long long steps = 0;
    // the hand's hold: which points it holds and where in its frame, its frame last step, the grip last step
    bool held[kN] = {};
    V3 heldLocal[kN], heldCaught[kN];
    int nHeld = 0;
    float gatherT = 0.f;
    Mat4 lastHand = Identity();
    bool lastHandValid = false, gripWas = false;
    int event = 0;               // this step: 1 took hold (n points), 2 let go, 3 slipped out
    unsigned long long grabs = 0, slips = 0;
};

inline void BuildLinks(State& s, const Params& prm) {
    s.nLinks = 0;
    auto add = [&](int a, int b, float k) {
        if (s.nLinks < kMaxLinks) s.links[s.nLinks++] = Link{a, b, Len(BindPos(b) - BindPos(a)), k};
    };
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c) {
            if (c + 1 < kCols) add(Idx(r, c), Idx(r, c + 1), 1.f);
            if (r + 1 < kRows) add(Idx(r, c), Idx(r + 1, c), 1.f);
            if (r + 1 < kRows && c + 1 < kCols) {
                add(Idx(r, c), Idx(r + 1, c + 1), prm.shear);
                add(Idx(r + 1, c), Idx(r, c + 1), prm.shear);
            }
            if (c + 2 < kCols) add(Idx(r, c), Idx(r, c + 2), prm.bend);
            if (r + 2 < kRows) add(Idx(r, c), Idx(r + 2, c), prm.bend);
        }
}

// (re)start from given world positions (the game's cloth carried onto the drawn spear), no velocity
inline void Start(State& s, const Params& prm, const V3 world[kN], const Mat4& spear, double tMs) {
    if (!s.nLinks) BuildLinks(s, prm);
    for (int i = 0; i < kN; ++i) s.p[i] = s.q[i] = world[i];
    s.ok = true;
    s.tMs = tMs;
    s.lastSpear = spear;
    ++s.restarts;
}

inline bool Pinned(int i) { return i % kCols == 0; }

inline Mat4 LerpFrame(const Mat4& a, const Mat4& b, float u) {  // rows and place lerped (small steps)
    Mat4 m = a;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) m.m[r][c] = a.m[r][c] + (b.m[r][c] - a.m[r][c]) * u;
    return m;
}
// the point of segment a..b nearest to p
inline V3 NearestOnSeg(V3 p, V3 a, V3 b) {
    const V3 d = b - a;
    const float L2 = Dot(d, d);
    const float t = L2 > 1e-10f ? fminf(fmaxf(Dot(p - a, d) / L2, 0.f), 1.f) : 0.f;
    return a + d * t;
}
// the nearest points of segments p1..q1 and p2..q2: their parameters s (on the first) and t (on the second)
inline void SegSeg(V3 p1, V3 q1, V3 p2, V3 q2, float* s, float* t) {
    const V3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const float a = Dot(d1, d1), e = Dot(d2, d2), f = Dot(d2, r);
    if (a <= 1e-10f && e <= 1e-10f) { *s = *t = 0.f; return; }
    if (a <= 1e-10f) { *s = 0.f; *t = fminf(fmaxf(f / e, 0.f), 1.f); return; }
    const float c = Dot(d1, r);
    if (e <= 1e-10f) { *t = 0.f; *s = fminf(fmaxf(-c / a, 0.f), 1.f); return; }
    const float b = Dot(d1, d2), den = a * e - b * b;
    float ss = den > 1e-10f ? fminf(fmaxf((b * f - c * e) / den, 0.f), 1.f) : 0.f;
    float tt = (b * ss + f) / e;
    if (tt < 0.f) { tt = 0.f; ss = fminf(fmaxf(-c / a, 0.f), 1.f); }
    else if (tt > 1.f) { tt = 1.f; ss = fminf(fmaxf((b - c) / a, 0.f), 1.f); }
    *s = ss;
    *t = tt;
}
inline void ReleaseHold(State& s) {
    for (int i = 0; i < kN; ++i) s.held[i] = false;
    s.nHeld = 0;
}

// one frame: the drawn spear's world (spear space -> world) now, the pinned column's spear-space places (the game keeps
// them on the shaft), the time, the hand that touches the cloth (nullptr: none); false = not stepped (call Start first)
inline bool Step(State& s, const Params& prm, const Mat4& spear, const V3 pinsLocal[kRows], double tMs,
                 const Hand* hand = nullptr) {
    s.event = 0;
    if (!s.ok) return false;
    double dt = (tMs - s.tMs) * 0.001;
    s.tMs = tMs;
    if (dt <= 0.0) return true;
    if (dt > 0.05) dt = 0.05;
    const bool handOk = hand && hand->valid;
    // the grip: closing near the cloth takes the nearest points (a handful); opening lets them go with the hand's speed
    if (!handOk || !hand->grip) {
        if (s.nHeld) { ReleaseHold(s); s.event = 2; }
    } else if (!s.gripWas) {
        // (the distance to the closing span: palm -> fingertips - what the closing fingers touch)
        auto spanDist = [&](int i) { return Len(s.p[i] - NearestOnSeg(s.p[i], hand->spanA, hand->spanB)); };
        int best = -1;
        float bd = prm.grabReach;
        for (int i = 0; i < kN; ++i) {
            if (Pinned(i)) continue;
            const float d = spanDist(i);
            if (d < bd) { bd = d; best = i; }
        }
        if (best >= 0) {
            const Mat4 inv = AffineInverse(hand->frame);
            // the nearest point and the ones within grabGroup of it, nearest first, at most grabMax
            for (int n = 0; n < prm.grabMax; ++n) {
                int pick = -1;
                float pd = bd + prm.grabGroup;
                for (int i = 0; i < kN; ++i) {
                    if (Pinned(i) || s.held[i]) continue;
                    const float d = spanDist(i);
                    if (d < pd) { pd = d; pick = i; }
                }
                if (pick < 0) break;
                s.held[pick] = true;
                s.heldLocal[pick] = s.heldCaught[pick] = XformPoint(s.p[pick], inv);
                ++s.nHeld;
            }
            s.gatherT = 0.f;
            s.event = 1;
            ++s.grabs;
        }
    }
    s.gripWas = handOk && hand->grip;
    if (s.nHeld) {  // the caught cloth drawn into the fist (a bunched handful): from where it was caught to gatherKeep of it
        s.gatherT = fminf(1.f, s.gatherT + (float)(dt * 1000.0 / prm.gatherMs));
        const float sc = 1.f - (1.f - prm.gatherKeep) * s.gatherT;
        for (int i = 0; i < kN; ++i)
            if (s.held[i]) s.heldLocal[i] = s.heldCaught[i] * sc;
    }
    const Mat4 handFrom = s.lastHandValid && handOk ? s.lastHand : (handOk ? hand->frame : Identity());
    auto isFree = [&](int i) { return !Pinned(i) && !s.held[i]; };
    const int sub = (int)ceil(dt / prm.maxStepS);
    const float h = (float)(dt / sub);
    const Mat4 from = s.lastSpear;
    for (int k = 1; k <= sub; ++k) {
        const float u = (float)k / (float)sub;
        // the spear part-way through this frame's motion
        const Mat4 S = LerpFrame(from, spear, u);
        // the particles: Verlet with air damping and gravity
        const float keep = fmaxf(0.f, 1.f - prm.damping * h);
        for (int i = 0; i < kN; ++i) {
            if (!isFree(i)) continue;
            const V3 v = (s.p[i] - s.q[i]) * keep;
            s.q[i] = s.p[i];
            s.p[i] = s.p[i] + v + V3{0.f, -prm.gravity * h * h, 0.f};
        }
        for (int r = 0; r < kRows; ++r) {
            const int i = Idx(r, 0);
            s.q[i] = s.p[i];
            s.p[i] = XformPoint(pinsLocal[r], S);
        }
        if (s.nHeld && handOk) {  // the held points ride the hand (their last motion is the hand's: let go, they fly on)
            const Mat4 H = LerpFrame(handFrom, hand->frame, u);
            for (int i = 0; i < kN; ++i)
                if (s.held[i]) {
                    s.q[i] = s.p[i];
                    s.p[i] = XformPoint(s.heldLocal[i], H);
                }
        }
        // the links, then the shaft and the hand
        const V3 axO = Pos(S), axD = Norm(Row(S, 2), V3{0, 0, 1});
        const float sc = Len(Row(S, 2));
        for (int it = 0; it < prm.iterations; ++it) {
            for (int l = 0; l < s.nLinks; ++l) {
                const Link& L = s.links[l];
                const V3 d = s.p[L.b] - s.p[L.a];
                const float len = Len(d);
                if (len < 1e-6f) continue;
                const float rest = L.rest * sc;
                const float wa = isFree(L.a) ? 1.f : 0.f, wb = isFree(L.b) ? 1.f : 0.f;
                if (wa + wb <= 0.f) continue;
                const V3 corr = d * (L.k * (len - rest) / (len * (wa + wb)));
                s.p[L.a] = s.p[L.a] + corr * wa;
                s.p[L.b] = s.p[L.b] - corr * wb;
            }
            for (int i = 0; i < kN; ++i) {
                if (!isFree(i)) continue;
                const V3 rel = s.p[i] - axO;
                const float along = Dot(rel, axD);
                if (along >= prm.shaftFrom * sc && along <= prm.shaftTo * sc) {
                    const V3 radial = rel - axD * along;
                    const float rd = Len(radial);
                    const float minR = prm.shaftRadius * sc;
                    if (rd < minR) s.p[i] = axO + axD * along + Norm(radial, Norm(Row(S, 0), V3{1, 0, 0})) * minR;
                }
            }
            // the hand / forearm push the cloth: its points AND its edges (a palm slips between the points otherwise -
            // speartest), softly (handSoft of the overlap per pass: the cloth drapes over the arm instead of being
            // stretched between it and the shaft - speartest: a hard push stretched a link 61 % while lifting a hold)
            if (handOk)
                for (int c = 0; c < hand->nCols && c < 4; ++c) {
                    const Capsule& C = hand->cols[c];
                    for (int i = 0; i < kN; ++i) {
                        if (!isFree(i)) continue;
                        const V3 n = NearestOnSeg(s.p[i], C.a, C.b);
                        const V3 dn = s.p[i] - n;
                        const float dl = Len(dn);
                        if (dl < C.r)
                            s.p[i] = s.p[i] + Norm(dn, Norm(s.p[i] - Pos(hand->frame), V3{0, 1, 0})) * ((C.r - dl) * prm.handSoft);
                    }
                    for (int l = 0; l < s.nLinks; ++l) {
                        const Link& L = s.links[l];
                        if (L.k < 0.99f) continue;  // (the cloth's own edges: the structural links)
                        const float wa = isFree(L.a) ? 1.f : 0.f, wb = isFree(L.b) ? 1.f : 0.f;
                        if (wa + wb <= 0.f) continue;
                        float u = 0.f, v = 0.f;
                        SegSeg(s.p[L.a], s.p[L.b], C.a, C.b, &u, &v);
                        if (u < 0.05f || u > 0.95f) continue;  // (at an end: the point rule above has it)
                        const V3 pc = s.p[L.a] + (s.p[L.b] - s.p[L.a]) * u, cc = C.a + (C.b - C.a) * v;
                        const V3 dn = pc - cc;
                        const float dl = Len(dn);
                        if (dl >= C.r) continue;
                        const V3 push = Norm(dn, Norm(pc - Pos(hand->frame), V3{0, 1, 0})) * ((C.r - dl) * prm.handSoft);
                        // (the edge's two ends moved so its nearest point moves by `push`)
                        const float ka = wa * (1.f - u), kb = wb * u, kk = ka * ka + kb * kb;
                        if (kk < 1e-6f) continue;
                        s.p[L.a] = s.p[L.a] + push * (ka / kk);
                        s.p[L.b] = s.p[L.b] + push * (kb / kk);
                    }
                }
        }
    }
    // a hold pulled far beyond the cloth's length slips out of the hand - any of the cloth's edges overstretched while it
    // is held (speartest: a 2 m pull stretched a link in the middle of the cloth further than the one at the hand)
    if (s.nHeld) {
        float worst = 0.f;
        for (int l = 0; l < s.nLinks; ++l) {
            const Link& L = s.links[l];
            if (L.k < 0.99f) continue;
            worst = fmaxf(worst, Len(s.p[L.b] - s.p[L.a]) / fmaxf(L.rest * Len(Row(spear, 2)), 1e-6f) - 1.f);
        }
        if (worst > prm.slipStretch) {
            ReleaseHold(s);
            s.event = 3;
            ++s.slips;
        }
    }
    s.lastHand = handOk ? hand->frame : Identity();
    s.lastHandValid = handOk;
    s.lastSpear = spear;
    ++s.steps;
    return true;
}

// every cloth joint's world frame from its neighbours: Y toward the shaft along the cloth, X along the shaft, Z = X x Y
// (the bind frame when the cloth lies as bound); unit scale
inline Mat4 JointWorld(const State& s, int i) {
    const int r = i / kCols, c = i % kCols;
    const V3 toShaft = s.p[Idx(r, c > 0 ? c - 1 : c)] - s.p[Idx(r, c < kCols - 1 ? c + 1 : c)];
    const V3 alongShaft = s.p[Idx(r < kRows - 1 ? r + 1 : r, c)] - s.p[Idx(r > 0 ? r - 1 : r, c)];
    const V3 y = Norm(toShaft, V3{1, 0, 0});
    V3 x = alongShaft - y * Dot(alongShaft, y);
    x = Norm(x, Norm(Cross(y, V3{0, 1, 0}), V3{0, 0, 1}));
    const V3 z = Cross(x, y);
    Mat4 m = Identity();
    SetRow(m, 0, x);
    SetRow(m, 1, y);
    SetRow(m, 2, z);
    SetPos(m, s.p[i]);
    return m;
}

// the worst link stretch (len / rest - 1) and whether every particle is finite - tools/speartest's checks, and the
// drawing's guard (a broken state restarts)
inline bool Healthy(const State& s, const Params& prm, float sc, float* worstStretch) {
    float w = 0.f;
    for (int i = 0; i < kN; ++i)
        if (!std::isfinite(s.p[i].x) || !std::isfinite(s.p[i].y) || !std::isfinite(s.p[i].z)) return false;
    for (int l = 0; l < s.nLinks; ++l) {
        const Link& L = s.links[l];
        if (L.k < 0.99f) continue;  // (structural links only)
        w = fmaxf(w, Len(s.p[L.b] - s.p[L.a]) / fmaxf(L.rest * sc, 1e-6f) - 1.f);
    }
    if (worstStretch) *worstStretch = w;
    (void)prm;
    return w < 0.6f;
}

}  // namespace gowvr::fp::spearcloth
