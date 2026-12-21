#pragma once
// The weapon modes of the motion-controlled swings (input/vrmap_gowr.cpp UpdateSwing / VrGamepad) and which gestures may
// press R2 (the heavy attack) in each - the decisions vrmap made inline, kept here 1:1 so tools/bootest can run them:
//  - D-062: a swing with the right trigger held (or a chop) is heavy with a weapon, a punch with the trigger held in Rage;
//    aimed swings / throws keep L2 + R2; the trigger's own press = the bare R2 kick, or with the left grip (the shield /
//    L1) the runic / Rage L1 + R2; the overhead charge (R2 held) and the two-handed slam (R2) with a weapon (the slam in
//    Rage too); outside first person (and in the plain-button scenes, with a throwable, while aiming) the trigger is R2.
//  - D-086 (2018 owner: "remove the heavy attack with the axe"), GoWR owner 2026-11-28 (the Blades, the spear): no heavy
//    swing / chop / charge / slam with those weapons in first person (gowrvr.ini f1_axe_heavy / f1_blades_heavy /
//    f1_spear_heavy 1 = back); the aimed L2 + R2 and the runic L1 + R2 stay.
//  - GoWR owner 2026-12-09 (the Blade of Olympus: "no heavy attacks"; "the heavy attacks are R2 attacks"): with the sword in
//    first person with motion controls NO gesture presses R2 - no heavy swing / chop / hard swing, no overhead charge, no
//    slam, no left grip + trigger, no aimed trigger, and the trigger is not passed through as R2 while aiming; swings are
//    R1, the first attack of the combo (the gate). gowrvr.ini f1_boo_heavy 1 = the D-086 weapon rules instead.
// Pure, shared with tools/bootest.
namespace gowvr::input::swingrules {

// (the order is the log's "mode=%d": 0 bare, 1 axe, 2 Blades, 3 Rage, 4 spear, 5 the Blade of Olympus)
enum class Mode { Bare, Axe, Blades, Rage, Spear, Boo };
struct HeavyKeys { bool axe = false, blades = false, spear = false, boo = false; };  // gowrvr.ini f1_<weapon>_heavy

inline bool IsWeapon(Mode m) { return m == Mode::Axe || m == Mode::Blades || m == Mode::Spear || m == Mode::Boo; }
// D-086: no heavy swing / chop / charge / slam
inline bool NoHeavy(Mode m, const HeavyKeys& k) {
    return (m == Mode::Axe && !k.axe) || (m == Mode::Blades && !k.blades) || (m == Mode::Spear && !k.spear) ||
           (m == Mode::Boo && !k.boo);
}
// owner 2026-12-09: no R2 from any gesture at all
inline bool NoR2(Mode m, const HeavyKeys& k) { return m == Mode::Boo && !k.boo; }
// the weapons in the right hand only: the left hand does not attack (the axe: AxeInHand, asked by vrmap itself)
inline bool RightHandWeapon(Mode m) { return m == Mode::Spear || m == Mode::Boo; }
// GoWR owner 2026-12-09 17:44 ("spear and olympus light attacks should be spammable like blades and axe"): the owner's 17:43 log -
// spear swings fired exactly 311 ms apart (75.114 / 75.425 / 75.736 s: the 300 ms light cooldown, swing_cooldown_ms, plus a
// tick) - the cooldown was the cap; the Blades reach about twice that rate because each hand has its own cooldown. The spear
// and the Blade of Olympus (one hand, no left-hand attacks) take swing_cooldown_long_ms (150 ms - GoW 2018 D-075's light
// cooldown, "spammable"); the arm coming back is still never an attack (swing_return_ms, D-084), the gate still starts the
// combo's first attack each swing
inline unsigned long long LightCooldownMs(Mode m, unsigned long long baseMs, unsigned long long longMs) {
    return RightHandWeapon(m) ? longMs : baseMs;
}
// a right swing that passed the gate: heavy (R2) or light (R1)
inline bool SwingHeavy(Mode m, const HeavyKeys& k, bool aimThrow, bool aiming, bool chop, bool trigR) {
    if (NoR2(m, k)) return false;
    const bool noHeavy = NoHeavy(m, k);
    return !aimThrow && !(noHeavy && !aiming) && (IsWeapon(m) ? (chop || trigR) : m == Mode::Rage ? trigR : false);
}
// the right trigger's own press while not aiming: 0 nothing, 1 the bare R2 kick, 2 L1 + R2 (the shield's / runic / Rage's)
inline int TriggerPress(Mode m, const HeavyKeys& k, bool shield) {
    if (NoR2(m, k)) return 0;
    if (m == Mode::Bare && !shield) return 1;
    return shield ? 2 : 0;
}
// the overhead charge (R2 held) and the two-handed slam (R2) - the gesture's own conditions stay in vrmap
inline bool ChargeAllowed(Mode m, const HeavyKeys& k) { return IsWeapon(m) && !NoHeavy(m, k); }
inline bool SlamAllowed(Mode m, const HeavyKeys& k) { return (IsWeapon(m) && !NoHeavy(m, k)) || m == Mode::Rage; }
// the right trigger passed straight through as R2 (VrGamepad): outside first person, in the plain-button scenes, with a
// throwable, while aiming (L2 + R2) - never with the Blade of Olympus in first person with motion controls (a plain-button
// scene keeps its R2: the scene's own button)
inline bool TriggerAsR2(bool f1, bool plain, bool throwable, bool aimLatch, bool travNoAttack, bool motion, Mode m,
                        const HeavyKeys& k) {
    if (f1 && motion && !plain && NoR2(m, k)) return false;
    return (!f1 || plain || throwable || aimLatch) && !travNoAttack;
}

}  // namespace gowvr::input::swingrules
