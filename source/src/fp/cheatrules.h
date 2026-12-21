#pragma once
// GoWR owner 2026-12-09 ("Add a window on the left, when a vr panel shows up also this shows up on left. It will be called
// ENABLE CHEATS ... Damage multiplier (Invincible will be the last option that makes it possible to deal maximum damage, +%
// UNIT), Helth multiplier (Invincible will be the last option that makes it possible to not die, +% UNIT), Add an option to
// restore to default (game default)"; "it should be the same desing as the vr menu panel"): the cheats' steps and maths.
// STATIC (GoWR.exe decompile, as the owner's dev tool gowrvr_dev godmode.cpp found it): every meter change of every
// creature ends in the meter setter FUN_140b1e360(node, value) - it clamps the value between the meter's own minimum
// (definition +0x30) and maximum (+0x08) and a cap (+0x94), writes node +0x28 and fires the meter's events (the same path a
// real hit takes). node +0x10 = the creature, +0x20 = the meter's name hash ("Health"), +0x28 = the value now. The cheats
// change the value a DROP of a "Health" meter asks for:
//  - the player's health (Kratos / Atreus): a hit takes 1 / (health %) of what it would - 200 % = half the damage, twice
//    as many hits to go down; Invincible = no drop at all (the bar never empties: no death by a hit), and no death at all
//    but a fall (below: StopDeath)
//  - an enemy's health (a creature the game's own hostility test FUN_140b5c100 puts against the player): a hit takes
//    (damage %) times as much; Invincible = down to the meter's minimum (the setter's clamp - an enemy with a floor, a boss
//    between phases, stays on its floor)
// Rises (healing, a respawn, the armour) are never touched. Pure, shared with tools/cheatstest.
#include <cmath>

namespace gowvr::fp::cheats {

constexpr int kInvincible = -1;  // the steps' last option (gowrvr.ini cheat_damage / cheat_health = -1)
// the steps (percent): the game's 100 first, then "+%" up to 200, then Invincible (GoWR owner 2026-12-09 evening: "dont do
// absurd numbers like +1000% make it +200% max"; a stored 250 .. 1000 from before reads as 200)
constexpr int kSteps[] = {100, 125, 150, 175, 200, kInvincible};
constexpr int kStepCount = (int)(sizeof(kSteps) / sizeof(kSteps[0]));

// a stored value (any float from gowrvr.ini) -> the step it is: Invincible for any negative value, else the nearest
// step at or below it (under 100 = 100: the cheats only help)
inline int StepIndex(float v) {
    if (!(v == v)) return 0;
    if (v < 0.f) return kStepCount - 1;
    int best = 0;
    for (int i = 0; i < kStepCount - 1; ++i)
        if ((float)kSteps[i] <= v + 0.5f) best = i;
    return best;
}
inline int StepValue(int index) {
    if (index < 0) index = 0;
    if (index >= kStepCount) index = kStepCount - 1;
    return kSteps[index];
}
inline bool IsDefault(float v) { return StepIndex(v) == 0; }

// the value the player's health meter is set to instead of `value` (cur = its value now); pct = the health step
inline float PlayerHealthValue(float cur, float value, int pct) {
    if (!(value < cur) || !(cur == cur)) return value;  // not a drop (or not a number): the game's
    if (pct == kInvincible) return cur;                 // no drop at all
    if (pct <= 100) return value;
    return cur - (cur - value) * (100.f / (float)pct);
}
// the value an enemy's health meter is set to instead of `value`; pct = the damage step. Invincible = far below any
// minimum: the game's setter clamps it to the meter's own minimum (0, or the floor a boss has)
constexpr float kBelowAnyMinimum = -1.0e9f;
inline float EnemyHealthValue(float cur, float value, int pct) {
    if (!(value < cur) || !(cur == cur)) return value;
    if (pct == kInvincible) return kBelowAnyMinimum;
    if (pct <= 100) return value;
    return cur - (cur - value) * ((float)pct / 100.f);
}

// ---- GoWR owner 2026-12-09 evening ("i just put myself during fight like invicible and i still died? check my log"). The
// owner's 15:28 log: Invincible from 494.4 s, the player's health stayed 124 / 235 (no drop got through - the dev tool's own
// reading after the death was still 124), yet DeathF01 played at 524.8 s while he ran (no hit reaction, no fall). STATIC (the
// decompile): a death is not the health bar reaching 0 - it is the creature's life state machine (the record found from the
// creature through FUN_1409c4f20 / DAT_145b45218: +0xa0 the state 0 alive, 1 dying, 2 dead, 3 finished; +0xd8 a kill request
// type 1 .. 5, cleared after each frame's look FUN_14099fe60): every death starts in FUN_140d3ca40 ("die now": it zeroes the
// health itself - FUN_1409cd210(creature, 0), the "would have emptied the bar" hit of the owner's log -, state 1 -> 2, the death
// event 0x272b, the death move) and ends in FUN_140d3cf40 (state 3). The kills that ask first go through FUN_14099fcb0 ("may
// this creature die?" - the per-creature callback at +0x98 and the scripts' "DeathDisallowedByLua"): the Lua KillPlayer
// (FUN_140d9f0b0 -> FUN_14099ecc0), the kill groups' gentle kills, the kill requests 1 .. 3; forced ones do not (FUN_14099ed80,
// requests 4 / 5). So with Invincible on, for the player: "may die?" answers no, and the die-now / death-finish are skipped -
// unless the player is falling (down more than kFallValveM in the last kFallWindowMs: a pit / a kill zone below, where the game
// must kill him to put him back - stopping that would leave him falling)
constexpr float kFallValveM = 3.0f;
constexpr double kFallWindowMs = 1500.0;
inline bool StopDeath(int healthPct, bool isPlayer, float fallM) {
    return healthPct == kInvincible && isPlayer && !(fallM > kFallValveM);
}
// the player's height samples (the creature's matrix row 3: +0x54 = y, up): how far he went down within the window - the
// highest sample in it minus the latest (0 when standing, walking or going up)
struct FallHistory {
    static constexpr int kN = 64;
    double ms[kN] = {};
    float y[kN] = {};
    int n = 0, head = 0;
    void Add(double t, float v) {
        if (!(v == v)) return;
        ms[head] = t;
        y[head] = v;
        head = (head + 1) % kN;
        if (n < kN) ++n;
    }
    float Drop(double now) const {
        if (n == 0) return 0.f;
        const int last = (head + kN - 1) % kN;
        float top = y[last];
        for (int i = 0; i < n; ++i) {
            const int k = (head + kN - 1 - i) % kN;
            if (now - ms[k] > kFallWindowMs) break;
            if (y[k] > top) top = y[k];
        }
        return top - y[last];
    }
};

// the game's clamp after it (FUN_140b1e360: max(value, min(lo, hi)), then min(value, hi), then the cap when > 0) - for the
// test's model of what the meter ends up holding
inline float SetterClamp(float value, float lo, float hi, float cap) {
    const float lower = lo <= hi ? lo : hi;
    float v = value <= lower ? lower : value;
    if (hi <= v) v = hi;
    if (cap > 0.f && cap < v) v = cap;
    return v;
}

}  // namespace gowvr::fp::cheats
