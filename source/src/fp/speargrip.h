#pragma once
// GoWR owner 2026-11-29 ("when im aiming the whole spear flips 180 you know? but sometimes it seems like the mod forgets to
// flip it back when i stop aiming so find a good way to fix it"): which of the spear's two learned grips the drawn spear
// takes, and when each may be learned - pure logic shared by fp/drawbody_gowr.cpp (SpearGripFrame) and tools/speartest.
//
// The cause (owner's gowrvr.ini grip_spear_valid 2, the 20:22 log): in first person the right arm is always
// motion-controlled, so the spear grip stayed "provisional" - and a provisional grip was re-learned from the game's hold on
// EVERY frame the game's wrist was still. The game's aim pose holds the spear turned over (the overhand throw): a still
// moment while aiming learned that hold (the flip), and only a later still idle frame learned the normal one back - if one
// came (the "forgets"). Now:
//  - the normal hold is learned only away from the aim (not while the aim is held, nor 400 ms after it);
//  - the aim hold only from the game's still aim pose (the aim held > 250 ms) that is > 60 deg from the normal hold;
//  - the drawn spear takes the aim hold only while the aim is held AND the game's own hold is the nearer one (10 deg
//    hysteresis), blended in / out over 120 ms - letting go of the aim always brings the normal hold back.
#include <cmath>

namespace gowvr::fp::speargrip {

struct In {
    double ms = 0;              // a steady clock
    bool aimIn = false;         // the aim held (left trigger / the pad's L2)
    bool full = false, still = false;   // the game's spear full size on the hand / the game's wrist still this frame
    bool controlled = false;    // the right arm motion-controlled
    bool special = false;       // an attack / animation-authored arm / not gameplay first person / a scene / a carry
    bool aimSpecial = false;    // the arm from the animation / not gameplay first person / a scene
    bool haveBase = false, baseCalibrated = false, haveAim = false;
    float dBase = 999.f, dAim = 999.f;  // the game's hold now vs the normal / the aim hold (deg; 999 = not learned)
    bool flipOn = true;         // gowrvr.ini spear_aim_flip
};
struct Out {
    bool learnBaseCalibrated = false;   // take the game's hold as the normal hold (calibrated)
    bool learnBaseProvisional = false;  // ... as a provisional normal hold
    bool learnAim = false;              // take the game's hold as the aim hold
    bool aimHold = false;               // the drawn spear wants the aim hold
    float w = 0.f;                      // the aim hold's share now (smoothed 0 .. 1)
    int event = 0;                      // 1 turned to the aim hold, 2 back to the normal hold
};
struct St {
    bool aimWas = false, aimHold = false;
    double aimSince = 0.0, aimEnd = -1e9, t = -1.0;
    float w = 0.f;
};

inline void Step(St& s, const In& in, Out* o) {
    *o = Out{};
    if (in.aimIn && !s.aimWas) s.aimSince = in.ms;
    if (!in.aimIn && s.aimWas) s.aimEnd = in.ms;
    s.aimWas = in.aimIn;
    const bool aimRecent = in.aimIn || in.ms - s.aimEnd < 400.0;
    const bool aimSettled = in.aimIn && in.ms - s.aimSince > 250.0;
    if (in.full && in.still && !in.controlled && !in.special && !aimRecent)
        o->learnBaseCalibrated = !in.baseCalibrated;
    else if (in.full && in.controlled && !in.baseCalibrated && !in.special && ((in.still && !aimRecent) || !in.haveBase))
        o->learnBaseProvisional = true;
    o->learnAim = in.full && in.still && aimSettled && in.haveBase && in.dBase > 60.f && !in.aimSpecial;
    const bool haveAim = in.haveAim || o->learnAim;
    const float dAim = o->learnAim ? 0.f : in.dAim;
    const bool was = s.aimHold;
    if (!in.flipOn || !in.aimIn || !haveAim) s.aimHold = false;
    else if (!s.aimHold && dAim + 10.f < in.dBase) s.aimHold = true;
    else if (s.aimHold && in.dBase + 10.f < dAim) s.aimHold = false;
    if (s.aimHold != was) o->event = s.aimHold ? 1 : 2;
    const double dt = s.t >= 0.0 ? fmin(fmax(in.ms - s.t, 0.0), 100.0) : 0.0;
    s.t = in.ms;
    const float step = (float)(dt / 120.0);
    s.w = s.aimHold ? fminf(1.f, s.w + step) : fmaxf(0.f, s.w - step);
    o->aimHold = s.aimHold;
    o->w = s.w * s.w * (3.f - 2.f * s.w);
}

}  // namespace gowvr::fp::speargrip
