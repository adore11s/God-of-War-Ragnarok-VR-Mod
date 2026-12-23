#pragma once
// GoWR owner 2026-11-28 ("fix blades combat": the throw's fists stay closed, the Blades come back a few cm off the hand or
// shrunk, the chains follow the game's character and stretch in attacks, Y's spin stays in the hand, no heavies). The
// first-person Blades rules as pure math, shared by fp/drawbody_gowr.cpp (AttachApply, the game's pose copy) and the
// offline test tools/bladetest (the same code run on synthetic / recorded poses, pictures by tools/re/bladeviz_gowr.py).
//
// STATIC (r_heroa00.wad rig, tools/re/rigcheck_gowr.py load_rig, 2026-11-28): Kratos' Blade points JORightBladeWeapon1 /
// JOLeftBladeWeapon1 (joints 110 / 111, leaf children of zeroJoint, animated freely - the attacks fling them out on the
// chain) have EXACTLY the bind frame (rotation, position, unit scale) of the hand-attach joints 1212 / 1166 (children of
// the wrists, 10.9 cm from them). The Blade objects (74 joints, hash ef450b59487cb7af) hang on either (owner log, the
// items line: 110 / 111 in attacks, 1212 / 1166 otherwise). The chain on Kratos is 10 joints per hand (88 .. 97 right,
// 98 .. 107 left, leaf children of zeroJoint, the last one at the handle), bunched within 5 cm of the hand attach in the
// bind pose; the attacks fling them out with the Blade.
//
// Rules (Blades mode, gameplay first person):
//  - held: a Blade point = its hand-attach joint as drawn (the game's own in-hand frame on the motion-controlled hand -
//    no learned grip, so no drift, no re-settle, no shrink: the 2018 learned grip D-045 / D-050 / D-071 / D-078 re-settled
//    13 .. 33 cm / up to 55 deg off after throws in the owner's log and kept whatever scale the game had at that moment);
//    a chain joint = its current place relative to its game wrist, put on the drawn wrist - while the game flings it out
//    (farther than holdR from its wrist) it keeps its last place in the hand: it never stretches toward the game's swing
//    (the 2018 grips blended joints 0.12 .. 0.30 m from the wrist with the game's placement - dragged out in attacks);
//  - follow (the throw / the L2 moves / the spins): every Blade point and chain joint takes the game's own world place
//    moved by the drawn wrist's offset from the game's wrist - full up to followFull from that wrist, fading to the game's
//    own place at followZero (a throw lands where the game aims; a spin whirls round the player's hand); the hand stays the
//    chain's start, and the return ends exactly in the hand. Held <-> follow blends over blendMs;
//  - out / back: follow starts with the input / move (raw) and ends once the move is over and the game's Blade points are
//    back at its wrists (< backDist for backMs after > outDist for outMs), neverLeftMs after a move that never took them
//    out, or timeoutMs.
//
// v3 (GoWR owner 2026-11-28 evening: "when i throw the blades ... when it comes back it has offset and sometimes shrinks down
// really small", "Someitmes during attacks the blade dissapear", "mashing Y goes all over the place", "fix the blades chains,
// theyre not connected to where my vr controllers are", "MAKE SURE THE CHAINS DONT TRIGGER THE ATTACK ANIMATIONS"). The
// owner's 20:19 trace (gowrvr_logs bladetrace.bin, 8760 frames; tools/bladetest, tools/re/bladeviz_gowr.py):
//  - the SHRINK was the held <-> follow blend: entries blended linearly between frames up to 130 deg apart shortened the
//    rows to 0.45 .. 0.89 (the game's own scale was 1.000 in every frame). Now BlendRT: the rotation slerped, the
//    position and the scale lerped - never smaller than the two ends;
//  - the OFFSET and the VANISHING: the held Blade sat on the hand attach as the GAME animates it relative to the wrist
//    (the drawing's own local) - the game keeps it on its bind place (0 cm / 0 deg, median) but flings it with the Blade
//    in attacks / throws (3072 right-hand frames off it, up to 10.8 m), and during a held attack the drawing's pose is the
//    frozen one: the in-hand Blade sat 0.74 .. 0.90 m off the hand for whole spins, or out of sight. Now the held Blade AND
//    the hand attach (the Blade object hangs on either: items line 1212 / 110) are the attach's BIND place on the drawn
//    wrist - nothing of the game's in-hand animation;
//  - the SPIN (attBladesGroundSlashSpinning, mashed Y): following, the Blade was the game's 2 .. 3 m whirl round the game
//    wrist moved onto the drawn wrist, while the hand attach stayed frozen 0.8 m out - the object, the point and the chain
//    pins went three ways. Now in a spin (a follow that is not a throw / L2 move) the Blade, the attach and the chain are
//    the game's whirl round its wrist put on the drawn wrist and scaled down together to spinReach: it still whirls,
//    round the player's hand, the chain from the hand to the Blade in one piece. A throw keeps the game's flight;
//  - the CHAIN joints learn their in-hand place only outside a held attack and outside a follow (learnChain): an attack
//    never swings them out of the hand.
//
// GoWR owner 2026-12-23 ("i want the throwing blade mechanic (holding L2 and doing throw gesture in first person) make it so
// that the left blade stays in hand and right hand still goes out of my hand like it should"). GoW 2018's rule (D-055 /
// D-063 / D-077: both Blades free in a throw) let both hands follow the game. MEASURED: in every recorded throw (four
// owner traces, 28 Nov .. 15 Dec) the game's own LEFT Blade never left its hand (attBladeToss*: 0.11 .. 0.31 m from its
// wrist, its in-hand place), only the RIGHT one flew (2 .. 12 m); the same in the clips (r_heroa00.wad: attBladeTossEnter,
// attBladesElementalToss: left 0.11 m, right up to 6.2 m). Following the game's left hand all the same, the drawn left Blade
// sat 12.8 cm / 57 deg (median) off its grip in the VR hand for the whole throw, its chain up to 1.25 m, the fist open. Now
// a throw / L2 move takes out only the RIGHT Blade (leftStays, State::both, Out): the left one is held as always - Blade,
// chain, rope, fist and weight. A rule 2 spin still whirls both.
#include "../core/blend.h"
#include "../core/vec3.h"
#include <cstdint>

namespace gowvr::fp::blades {

constexpr int kChain = 10;  // per hand: 9 links + the end at the handle

struct Params {
    float spinReach = 1.4f;      // v3: a spin's whirl is scaled down to at most this far from the drawn wrist (m)
    float holdR = 0.35f;
    float followFull = 2.5f, followZero = 5.0f;
    float blendMs = 150.f;
    float backDist = 0.25f, backMs = 80.f;
    float outDist = 0.40f, outMs = 60.f;
    float neverLeftMs = 700.f, timeoutMs = 4000.f;
    bool leftStays = true;       // 2026-12-23: a throw / L2 move takes only the right Blade out of its hand
};

struct HandState {
    Mat4 chainRel[kChain];       // the last in-hand place of each chain joint relative to its wrist
    bool haveRel[kChain] = {};
    float followW = 0.f;         // 0 held .. 1 follow (blended)
};

struct State {
    HandState hand[2];
    bool follow = false;         // the Blades are out of the hands (or on their way back) - whose: Out()
    bool both = false;           // ... both hands' (a rule 2 spin, or leftStays off); a throw / L2 move: the right one's
    bool thrown = false;         // ... because of a throw / L2 move (the fists open)
    bool sawOut = false;
    double rawEnd = 0, backSince = 0, outSince = 0, lastMs = 0;
};

// this hand's Blade (0 left, 1 right) is out of it now (2026-12-23: the left one stays held in a throw)
inline bool Out(const State& s, int hand) { return s.follow && (hand == 1 || s.both); }

inline float Smooth01(float t) {
    t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
    return t * t * (3.f - 2.f * t);
}

// the uniform scale of a joint's frame (mean row length) - the trace / test checks that a Blade never shrinks
inline float ScaleOf(const Mat4& m) { return (Len(Row(m, 0)) + Len(Row(m, 1)) + Len(Row(m, 2))) / 3.f; }

// v3 BlendRT: a -> b blended - the rotation slerped (quaternions), the position and each row's length lerped (core/blend.h
// BlendPose, shared with the body's other blends). v2's entry-wise blend shrank a frame turned far from the other: rows of
// two frames 130 deg apart averaged to 0.45 of their length - the owner's "shrinks down really small"
inline Mat4 BlendRT(const Mat4& a, const Mat4& b, float w) { return BlendPose(a, b, w); }
inline Mat4 Blend(const Mat4& a, const Mat4& b, float w) { return BlendPose(a, b, w); }

// The out / back state machine, once per frame. raw: the move / input takes the Blades out (a throw, an L2 move, a spin);
// thrownRaw: it is a throw / L2 move; dOut: the farthest GAME Blade point from its game wrist (m), < 0 = unknown - of the
// hands whose Blade the move takes out; spinRaw: a rule 2 spin (both Blades go out).
// Returns an event for the log: 0 none, 1 out, 2 back (returned), 3 back (never left), 4 back (timeout).
inline int Step(State& s, bool raw, bool thrownRaw, float dOut, double nowMs, const Params& p, bool spinRaw = false) {
    int ev = 0;
    const double dt = s.lastMs > 0 && nowMs > s.lastMs ? nowMs - s.lastMs : 0.0;
    s.lastMs = nowMs;
    if (raw) {
        if (!s.follow) {
            s.follow = true;
            s.sawOut = false;
            s.outSince = 0;
            ev = 1;
        }
        s.thrown = s.thrown || thrownRaw;
        s.both = s.both || spinRaw || !p.leftStays;
        s.rawEnd = 0;
        s.backSince = 0;
    }
    if (s.follow && dOut >= 0.f) {
        if (dOut > p.outDist) {
            if (!s.outSince) s.outSince = nowMs;
            if (nowMs - s.outSince >= p.outMs) s.sawOut = true;
        } else {
            s.outSince = 0;
        }
        if (!raw) {
            if (!s.rawEnd) s.rawEnd = nowMs;
            if (dOut < p.backDist) {
                if (!s.backSince) s.backSince = nowMs;
            } else {
                s.backSince = 0;
            }
            const bool back = s.backSince && nowMs - s.backSince >= p.backMs;
            if (s.sawOut && back) ev = 2;
            else if (!s.sawOut && nowMs - s.rawEnd > p.neverLeftMs) ev = 3;
            else if (nowMs - s.rawEnd > p.timeoutMs) ev = 4;
            if (ev >= 2) {
                s.follow = false;
                s.thrown = false;
                s.both = false;
            }
        }
    }
    const float step = p.blendMs > 1.f ? (float)(dt / p.blendMs) : 1.f;
    for (int i = 0; i < 2; ++i) {
        HandState& h = s.hand[i];
        const float target = Out(s, i) ? 1.f : 0.f;
        h.followW += target > h.followW ? fminf(step, target - h.followW) : -fminf(step, h.followW - target);
    }
    return ev;
}

// held: a Blade point on its hand-attach joint as drawn (the same bind frame, so the identity offset)
inline Mat4 HeldBlade(const Mat4& drawnAttach) { return drawnAttach; }

// held: chain joint k of a hand. gameJ / gameWrist: the game's places (one space), drawnWrist: the drawn wrist (that
// space too); restRel: the joint's bind place relative to the wrist (used until the game ever showed it in the hand);
// learn: v3 - only outside a held attack / a follow (an attack never swings the chain out of the hand)
inline Mat4 HeldChain(HandState& h, int k, const Mat4& gameJ, const Mat4& gameWrist, const Mat4& drawnWrist,
                      const Mat4& restRel, const Params& p, bool learn = true) {
    const Mat4 rel = Mul(gameJ, AffineInverse(gameWrist));
    if (learn && Len(Pos(rel)) <= p.holdR && Finite(rel)) {
        h.chainRel[k] = rel;
        h.haveRel[k] = true;
    }
    return Mul(h.haveRel[k] ? h.chainRel[k] : restRel, drawnWrist);
}

// follow: a joint's game WORLD place moved by the hand offset (drawn wrist - game wrist, world), full near the game wrist,
// none far from it
inline float FollowWeight(float distFromGameWrist, const Params& p) {
    if (p.followZero <= p.followFull) return distFromGameWrist <= p.followFull ? 1.f : 0.f;
    return 1.f - Smooth01((distFromGameWrist - p.followFull) / (p.followZero - p.followFull));
}
inline Mat4 Follow(const Mat4& gameJW, V3 gameWristW, V3 offsetW, const Params& p) {
    const float w = FollowWeight(Len(Pos(gameJW) - gameWristW), p);
    Mat4 r = gameJW;
    SetPos(r, Pos(gameJW) + offsetW * w);
    return r;
}


// One hand, one frame - everything in WORLD frames (row vectors: world = local x parent). The mod (drawbody_gowr
// AttachBlades2) and the offline test (tools/bladetest) both call this.
struct HandIn {
    Mat4 gameWrist, drawnWrist;  // the game's wrist / the motion-controlled one
    Mat4 attachBind;             // v3: the hand attach's BIND place relative to its wrist (never the game's animated one)
    Mat4 gameAttach;             // v3: the game's hand attach (world) - followed like the Blade point
    Mat4 gameBlade;              // the game's Blade point
    bool learnChain = true;      // v3: the chain may learn its in-hand place this frame (no held attack, no follow)
    bool spin = false;           // v3: the follow is a spin (not a throw / L2 move): scaled down to spinReach
    Mat4 gameChain[kChain];      // the game's chain joints (hand side first, the end at the handle last)
    bool haveChain[kChain] = {};
    Mat4 chainRest[kChain];      // each chain joint's bind place relative to the wrist
    bool flipOn = false;
    Mat4 flipW;                  // the Blade flip (D-087) as a world transform about the drawn fist
};
struct HandOut {
    Mat4 blade, attach, chain[kChain];
    float followW = 0.f;  // the blend used (smoothed)
    int kept = 0;         // chain joints the game flung out, kept in the hand
};
// ---- rule 3 (GoWR owner 2026-11-29: "The blades are totally broken, can you please start over the whole code for blades?
// I want them to stay in my hands like learn a grip, i dont want heavy attacks, i want smashing y to work but make it like
// no motion controls during that on the right arm wich kratos spins the blade with, make the throwing blade work (holding
// L2 to aim and then doing a throw gesture to throw the blade), no combos, basically very similar to the spear"). As the
// spear: each Blade held on a grip LEARNED from the game's own still idle hold - its hand attach relative to its wrist -
// the bind place until then; out of the hands only for a throw / an L2 move (SolveHand's follow, back into the grip after);
// the Y spin is not followed at all: combat_gowr hands the RIGHT arm to the game's animation for it, so the right Blade is
// the game's own then (drawbody skips a hand that is not motion-controlled). No heavies / no combos: input/vrmap_gowr.
struct Grip {
    Mat4 rel = Identity();      // the hand attach relative to its wrist (row vectors: attach = rel x wrist)
    bool have = false;          // learned (or loaded from gowrvr.ini)
    Mat4 prevWrist = Identity();
    bool havePrev = false;
    int stillFrames = 0;
    unsigned long long learns = 0;
};
// One frame: rel = the GAME's hand attach relative to the game wrist, gameWrist = the game wrist (world), idle = a plain
// idle frame (no attack, no throw / L2 move / spin, not aiming, gameplay first person). Learned from the 4th still frame
// in a row (the game's wrist within 3 mm / ~1 deg of the last frame), the attach in the hand (<= 0.15 m), full size.
// Returns 1 the first time.
inline int LearnGrip(Grip& g, const Mat4& rel, const Mat4& gameWrist, bool idle) {
    bool still = false;
    if (g.havePrev)
        still = Len(Pos(gameWrist) - Pos(g.prevWrist)) < 0.003f &&
                Dot(Norm(Row(gameWrist, 0)), Norm(Row(g.prevWrist, 0))) > 0.9998f &&
                Dot(Norm(Row(gameWrist, 1)), Norm(Row(g.prevWrist, 1))) > 0.9998f;
    g.prevWrist = gameWrist;
    g.havePrev = true;
    g.stillFrames = still ? g.stillFrames + 1 : 0;
    if (!idle || g.stillFrames < 3 || Len(Pos(rel)) > 0.15f || fabsf(ScaleOf(rel) - 1.f) > 0.03f || !Finite(rel)) return 0;
    const bool first = !g.have;
    g.rel = rel;
    g.have = true;
    ++g.learns;
    return first ? 1 : 0;
}
// the grip a hand uses now: the learned one, else the bind place
inline const Mat4& GripRel(const Grip& g, const Mat4& bindRel) { return g.have ? g.rel : bindRel; }

inline void SolveHand(HandState& h, const HandIn& in, const Params& p, HandOut* out) {
    const float fw = Smooth01(h.followW);
    out->followW = fw;
    out->kept = 0;
    const V3 gw = Pos(in.gameWrist), dw = Pos(in.drawnWrist), off = dw - gw;
    // held: the Blade point and the hand attach are one frame - the attach's bind place on the drawn wrist (the flip turns
    // both: the Blade object hangs on either)
    const Mat4 attach = Mul(in.attachBind, in.drawnWrist);
    const bool flip = in.flipOn && fw < 0.999f;
    const Mat4 heldB = flip ? Mul(HeldBlade(attach), in.flipW) : HeldBlade(attach);
    // following: a throw keeps the game's flight (Follow: moved by the hand offset near the hand, fading out far away);
    // a spin is the game's whirl round its wrist on the drawn wrist, scaled down to spinReach (Blade, attach and chain
    // together: the chain stays one piece from the hand to the Blade)
    const float reach = Len(Pos(in.gameBlade) - gw);
    const float sReach = in.spin && reach > p.spinReach ? p.spinReach / reach : 1.f;
    auto follow = [&](const Mat4& g) {
        if (!in.spin) return Follow(g, gw, off, p);
        Mat4 r = g;
        SetPos(r, dw + (Pos(g) - gw) * sReach);
        return r;
    };
    out->blade = fw > 0.f ? BlendRT(heldB, follow(in.gameBlade), fw) : heldB;
    out->attach = fw > 0.f ? BlendRT(heldB, follow(in.gameAttach), fw) : heldB;
    const bool learn = in.learnChain && fw <= 0.f;
    for (int k = 0; k < kChain; ++k) {
        if (!in.haveChain[k]) { out->chain[k] = Identity(); continue; }
        if (Len(Pos(in.gameChain[k]) - gw) > p.holdR && fw < 0.5f) ++out->kept;
        const Mat4 held = HeldChain(h, k, in.gameChain[k], in.gameWrist, in.drawnWrist, in.chainRest[k], p, learn);
        out->chain[k] = fw > 0.f ? BlendRT(held, follow(in.gameChain[k]), fw) : held;
    }
}

// GoWR owner 2026-11-29 ("you didnt check resting blades and chains on it"): with the Blades put away (Axe / Spear / Bare)
// the game runs each hand's chain joints (JOchainJoint 1 .. 10) from the hand - its thumb pivot - to its Blade at rest on
// the back (JOBladeStatic2 right / JOBladeStatic1 left, under BladesHolster1 on the right clavicle), ~0.7 m (the flat run's
// joint dump 2026-11-29 01:30). GoW 2018's forearm-chain rule (a joint within 0.30 m of the animated wrist follows the
// drawn hand, fully within 0.12 m) tore that chain: its first joints on the VR hand, the rest along the game's arm to the
// back. Now the whole chain is carried between its two ends: joint k by the hand's change and its far end's change, mixed
// by t_k = its share of the game chain's length from the hand (slerped, no shrink) - it starts on the drawn hand and ends
// on the Blade at rest. (No mesh of Kratos is skinned to these joints - the full-body decode: 0 of 298,258 vertices; the
// chain seen at rest is the game's rope, tChainedWeapon, pinned on the drawn joints in every weapon mode now -
// drawbody_gowr hk_ChainUpdate; this keeps the joints the effects / sounds read along it on the same line.)
struct RestIn {
    Mat4 game[kChain];   // the chain joints as the game has them (hand end first)
    bool have[kChain] = {};
    Mat4 handD;          // the hand's change, game -> drawn (game x handD = drawn)
    Mat4 farD;           // its far end's change (the joint its Blade rests on; Identity = the game's place)
};
inline int RestChain(const RestIn& in, Mat4 out[kChain]) {
    float s[kChain] = {};
    float L = 0.f;
    bool any = false;
    V3 prev{0, 0, 0};
    for (int k = 0; k < kChain; ++k) {
        if (!in.have[k]) { s[k] = L; continue; }
        const V3 p = Pos(in.game[k]);
        if (any) L += Len(p - prev);
        s[k] = L;
        prev = p;
        any = true;
    }
    int nOut = 0;
    for (int k = 0; k < kChain; ++k) {
        if (!in.have[k]) continue;
        const float t = L > 1e-4f ? s[k] / L : 0.f;  // (a chain bunched at the hand: all on the hand)
        out[k] = BlendPose(Mul(in.game[k], in.handD), Mul(in.game[k], in.farD), t);
        ++nOut;
    }
    return nOut;
}

// ---- GoWR owner 2026-11-29 02:08 session ("the blades are pretty good but when doing light attacks the blade gets out of my
// head maybe because the attack makes it go too far maybe look how axe does it, also check how axe l2 throwing works";
// "the chains ... need to show on the bottom part its two end chain and both chain are wrongly positioned rn").
// The owner's trace (bladetrace_owner_20261129_0208.bin, 9252 frames): Kratos' Blade JOINTS sat on the grip in every held
// frame, but the Blade the player SEES is its own object (explosive00, 74 joints, root ef450b59487cb7af) - the chain sim's
// weapon, the 2018 mod's "Blades object". In light attacks the game takes it out on the chain (its parts read by the chain
// sim 0.6 .. 9 m from the drawn Blade point, median 1.6 m), in a throw it flies 8 .. 13 m and back while Kratos' Blade
// points stay at his hand (0.3 m: the toss is the chained weapon's flight, tChainedWeapon a tThrowable - all 30 throws of the
// session). GoW 2018 D-054 BladeObjectFix (the same objects, 2018's 48 joints): "each object's offset to its weapon point is
// learned from good passes only (within 0.15 m of a point, not in an attack), then every pass of the object is placed as
// offset x that point's final world (our hands / the game's throw)" - as the axe's fixed grip. GoWR: the point = the hand
// attach (JO*BladeHolster1_JO*Wrist1_0, the joint the in-hand Blade hangs on - its bind frame is the Blade point's), as the
// mod draws it (the grip on the drawn wrist, flipped by the stick clicks); following (a throw / an L2 move, the same out /
// back state as the Blade points): the object's own flight moved by the hand offset (Follow: from the drawn fist, landing
// where the game aims), blended by the follow weight. (2018 left a free object the game's; GoWR moves it from the fist.)
struct ObjGrip {
    Mat4 rel = Identity();      // the object's root relative to its GAME hand attach (row vectors: obj = rel x attach)
    bool have = false;
    unsigned long long learns = 0;
};
// one pass: obj / attach = the GAME's (world); good = a pass to learn from (2018: no combat hold, no throw, not flipped; the
// object at its point). Learned from the first good pass, then 5 % a pass (2018 D-054), only within 0.15 m and full size.
// Returns 1 the first time
inline int LearnObjGrip(ObjGrip& g, const Mat4& obj, const Mat4& attach, bool good) {
    if (!good) return 0;
    const Mat4 rel = Mul(obj, AffineInverse(attach));
    if (!Finite(rel) || Len(Pos(rel)) > 0.15f || fabsf(ScaleOf(rel) - 1.f) > 0.05f) return 0;
    const bool first = !g.have;
    g.rel = first ? rel : BlendPose(g.rel, rel, 0.05f);
    g.have = true;
    ++g.learns;
    return first ? 1 : 0;
}
// the object's drawn root: held = rel x the drawn attach (the identity before anything was learned - the in-hand object
// hangs on the attach itself, items line "on joint 1212 / 1166"); following = Follow of its own game root (world)
inline Mat4 PlaceObj(const ObjGrip& g, const Mat4& drawnAttach, const Mat4& gameObj, V3 gameWrist, V3 drawnWrist,
                     float followW, const Params& p) {
    const Mat4 held = Mul(g.rel, drawnAttach);
    const float fw = Smooth01(followW);
    if (fw <= 0.f) return held;
    const Mat4 fol = Follow(gameObj, gameWrist, drawnWrist - gameWrist, p);
    return fw >= 1.f ? fol : BlendRT(held, fol, fw);
}

// ---- the Y twirl (owner: "the y mashing is not motion controls off on right arm you know where the blade spins"). The
// owner's 02:08 trace: mashing Y plays the Blades' signature twirl (r_heroa00.wad: BladeTwirl, bladeTwirlCharge,
// BladesTriangleChargeStage, MaintainBladeTwirlStage) on a layer the mod cannot read - the primary animation stays
// navCombatIdle_right / navCombatRotateL / R / AimWalk - while the GAME's right Blade point circles the game's right wrist
// 0.84 m out (median) at ~1500 deg/s (p10 800): 9 stretches of 2 .. 9 s; the left Blade stays in its hand (<= 0.25 m). Each
// ends where the twirl's R1 finisher attBladesGroundSlashSpinning starts (the move rule 3 took for Y - it follows an R1
// swing 18 ms before in every case the log shows). The twirl is found from that motion: the right game Blade point
// 0.45 .. 1.3 m from the game's right wrist, turning round it (in the wrist's frame) faster than 500 deg/s, outside an
// attack move and a throw / L2 move - on after 60 ms of it, off after 250 ms without it
struct TwirlParams {
    float rMin = 0.45f, rMax = 1.3f, wMin = 500.f, onMs = 60.f, offMs = 250.f;
};
struct TwirlState {
    bool on = false;
    V3 lastDir{0, 0, 0};
    bool haveDir = false;
    double lastMs = 0, candSince = 0, offSince = 0;
    float r = 0.f, w = 0.f;     // this frame's reach (m) / turn rate (deg/s)
};
// gameWrist / gameBlade: the game's right wrist (world) and right Blade point's position; busy: an attack / throw / L2 move.
// Returns 1 when the twirl starts, 2 when it ends, 0 otherwise
inline int TwirlStep(TwirlState& t, const Mat4& gameWrist, V3 gameBlade, bool busy, double nowMs, const TwirlParams& p) {
    const Mat4 inv = AffineInverse(Unscaled(gameWrist));
    const V3 local = XformPoint(gameBlade, inv);
    t.r = Len(local);
    const V3 dir = t.r > 1e-4f ? local * (1.f / t.r) : V3{0, 0, 0};
    const double dt = t.lastMs > 0 && nowMs > t.lastMs ? nowMs - t.lastMs : 0.0;
    t.w = 0.f;
    if (t.haveDir && dt > 0.0 && dt < 150.0 && t.r > 1e-4f)
        t.w = acosf(fminf(fmaxf(Dot(dir, t.lastDir), -1.f), 1.f)) * 57.29578f / (float)(dt / 1000.0);
    t.lastDir = dir;
    t.haveDir = t.r > 1e-4f;
    t.lastMs = nowMs;
    const bool cand = !busy && t.r > p.rMin && t.r < p.rMax && t.w > p.wMin;
    int ev = 0;
    if (cand) {
        t.offSince = 0;
        if (!t.candSince) t.candSince = nowMs;
        if (!t.on && nowMs - t.candSince >= p.onMs) { t.on = true; ev = 1; }
    } else {
        t.candSince = 0;
        if (t.on) {
            if (!t.offSince) t.offSince = nowMs;
            // (a frame below the turn rate inside a stretch - p10 800 deg/s - does not end it; leaving the circle does)
            if (nowMs - t.offSince >= p.offMs || busy) { t.on = false; t.offSince = 0; ev = 2; }
        }
    }
    return ev;
}

// ---- the chain sim's reads of its Blade, answered on the DRAWN Blade (owner: the chains "need to show on the bottom part"
// - its two ends: the hand and the bottom of the handle). STATIC (FUN_140978... init, decomp_07 14305 .. 14322): the rope
// this+0x1780 pins its first particle on the holder's joint this+0xa200 (Kratos' Left / RightBladeThumbPivot1, the thumb)
// and its last on the chained weapon's joint this+0xa202 = explosive00 joint 44 - 0.098 m behind the grip along the Blade:
// the pommel ring; the hit test casts toward this+0x580 = joint 43 (the tip, 0.549 m out). 43 / 44 hang under joint 13
// "PhysicsObject", a physics helper (the Blade mesh is skinned to 12 / 15, the blade itself): in the trace the read tip was
// 0.6 .. 1.2 m from the drawn Blade even standing (GoW 2018 D-071 measured the same - "0.65-0.9 m even standing"). So:
//  - held: the pommel / the tip are the rig's (bladebinds Pommel / Tip) on the drawn Blade - the visible handle; any other
//    joint of the Blade its place relative to the game's Blade root now, put on the drawn Blade (no frame of the game's
//    whip leaks in);
//  - following (a throw): the game's read carried by the Blade's own correction (game root -> drawn root of its last pass):
//    the thrown Blade's flight stays the game's, from the drawn fist; blended by the follow weight.
// out: the game's answer (world); gameRootNow: the game's Blade root now (its joint 0); Wg / Wd: the Blade's root at its
// last pass, game / drawn; fw: the follow weight (smoothed); rigLocal: the rig place to use when held (nullptr = none)
// GoWR 2026-11-29 (owner: "make sure that both ends of the chain go trough the bottom of the blade"): visGame = the game's
// joint the visible Blade rides (bladebinds kBladeMeshJoint 12, read now; nullptr = none). Following (a throw), the rig
// place is put on THAT joint carried like the Blade (visGame x Wg^-1 x Wd) - the rope's end stays in the ring at the bottom
// of the handle you see and the hit cast's tip on its tip, whatever the game's own 43 / 44 (under the physics helper 13)
// read; before, a following read kept 43 / 44's own place
inline Mat4 AnswerBladeRead(const Mat4& out, const Mat4& gameRootNow, const Mat4& Wg, const Mat4& Wd, float fw,
                            const V3* rigLocal, const Mat4* visGame = nullptr) {
    Mat4 held;
    if (rigLocal) {
        held = Mul(Mul(out, AffineInverse(gameRootNow)), Wd);  // (its turn on the drawn Blade)
        SetPos(held, XformPoint(*rigLocal, Wd));
    } else {
        held = Mul(Mul(out, AffineInverse(gameRootNow)), Wd);
    }
    if (fw <= 0.f) return held;
    Mat4 fol = Mul(Mul(out, AffineInverse(Wg)), Wd);
    if (rigLocal && visGame) SetPos(fol, XformPoint(*rigLocal, Mul(Mul(*visGame, AffineInverse(Wg)), Wd)));
    return fw >= 1.f ? fol : BlendRT(held, fol, fw);
}

}  // namespace gowvr::fp::blades
