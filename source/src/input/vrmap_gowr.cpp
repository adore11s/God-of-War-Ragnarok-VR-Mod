// GoWR port of GoW 2018's input/vrmap.cpp, 1:1 (owner: "copy the combat logic that is in GoW 2018 VR mod 1:1 in
// Ragnarok"). Every rule, threshold, log line and decision note below is 2018's. What GoWR changes: its fp:: calls come
// from fp/combat_gowr (the game's current weapon, Kratos' animation by 2018's rules, the axe object), the game's action
// -> button table is GoWR's (ActionButton below), turning / locomotion / the camera steer come from vpad_gowr, the 2D
// screen is r1gowr's, and the pad goes out through vpad_gowr (XInput user 0 or the game's PlayStation pad).
// Motion controllers -> the game's own gamepad funnel (XInput, merged by vpad.cpp). Playbook ch.03: physical transport
// (vr/xr.cpp) and game semantics (here) stay separate; neutral on any ownership loss; radial deadzones; trigger
// thresholds above a resting controller's reading; hysteresis on grips.
#include "vrmap_gowr.h"
#include "vpad_gowr.h"
#include "archery.h"
#include "swingrules.h"
#include "../stereo/rvseam.h"
#include "../core/addr.h"
#include "../vr/xr.h"
#include "../core/log.h"
#include "../core/config.h"
#include "../fp/fp_gowr.h"
#include "../fp/combat_gowr.h"
#include "../fp/chargeexit.h"
#include "../fp/manual_gowr.h"
#include "../fp/prompts_gowr.h"
#include "../stereo/r1gowr.h"
#include "../vr/panel_gowr.h"
#include <windows.h>
#include <xinput.h>
#include <atomic>
#include <cmath>

namespace gowvr::input {
namespace {

std::atomic<bool> g_on{true};  // GoWR: on with the VR pad (vpad_gowr calls VrGamepad only while it drives the pad)
std::atomic<bool> g_aimOut{false};  // GoWR: the aim latch for fp (walking line)
// 2018 helpers that live elsewhere in GoWR
inline void PostKeyEdge(int, bool) {}  // (the D-237 Esc screen is gone; nothing posts it)
inline void VpadHold(unsigned buttons, float lx, float ly, float rx, float ry, float lt, float rt, int ms) {
    PadInject(buttons, ms, lx, ly, rx, ry, lt, rt);
}

// ---- physical swings (playbook ch.02 #motion-gestures): room-space velocity on our own clock, speed + direction gate,
// hysteresis re-arm and a cooldown sized to the game's attack animation. Gameplay F1 only (owner rule: outside F1 the
// controllers are a plain gamepad). One detector per hand; F1 combat gestures (docs/F1_COMBAT_PLAN.md step 3):
//   right swing -> R1; right swing with the right trigger held -> R2; big downward chop -> R2
//   D-148: a HARD swing / punch (peak hand speed >= heavy_speed / heavy_speed_fist) -> R2 instead of R1 (either hand)
//   right trigger held with the hand above the head (charge_ms) -> R2 held until the trigger is released or the hand
//     swings down (charged heavies: Executioner's Cleave, Guardian's Justice)
//   fast back-and-forth waving (grind_reversals, default 4, in 0.8 s) -> R1 held while it lasts (Grinding Storm / Guardian Sweep)
//   left swing / punch while the axe is not in the hand (bare-handed, Blades, Rage) -> R1
//   both hands above the head, then both down fast together -> R2 (Raging Smash, Chaos Slam)
//   both grips held, both hands above the head for 0.8 s -> L3+R3 (Spartan Rage)
//   aiming (left trigger): right throw gesture -> R1 + fp::ThrowStart (D-028); the right trigger stays a direct R2
struct Swing {
    bool armed = true;
    float prev[3] = {0, 0, 0};
    ULONGLONG prevT = 0, cooldownUntil = 0, pressUntil = 0, slowSince = 0;
    WORD button = 0;
    // D-148: a swing that passed the gate waits (at most heavy_decide_ms) for its peak speed: light (R1) or heavy (R2)
    bool pend = false;
    ULONGLONG pendAt = 0;
    float pendPeak = 0.f, pendThr = 0.f;
    const char* pendLight = "";
    const char* pendHeavy = "";
    // recent controller samples (fresh ones only): speed over ~60 ms and path length over ~200 ms
    struct S { float p[3]; ULONGLONG t; } hist[48];
    int head = 0, count = 0;
    // kinematics of the last fresh sample
    float v[3] = {0, 0, 0}, speed = 0.f, path = 0.f, along = 0.f;
    // grind: direction reversals at speed
    float peakDir[3] = {0, 0, 0};
    ULONGLONG rev[8] = {};
    int revN = 0;
    ULONGLONG grindUntil = 0, aboveSince = 0, lastAbove = 0;
    float fireDir[3] = {0, 0, 0};  // D-075: direction of the last swing that fired (reversal re-arms)
    ULONGLONG firedAt = 0;
    void Fired(ULONGLONG now) {
        firedAt = now;
        for (int i = 0; i < 3; ++i) fireDir[i] = speed > 1e-3f ? v[i] / speed : 0.f;
    }
    // D-084 (owner: "the way I bring back my weapon from the swing triggers another attack"): a motion against the
    // direction of the swing that fired, within swing_return_ms of it, is the arm coming back - never an attack. (The
    // D-075 reversal re-arm made exactly that motion count as a new swing once it was fast enough.)
    bool Returning(ULONGLONG now, ULONGLONG ms) const {
        if (!firedAt || now - firedAt > ms || speed < 1e-3f) return false;
        return (v[0] * fireDir[0] + v[1] * fireDir[1] + v[2] * fireDir[2]) / speed < -0.2f;
    }
};
Swing g_swing, g_swingL;
std::atomic<uint64_t> g_swings{0}, g_heavy{0};

float HeadY() {
    vr::EyeViews ev = vr::XrLatestViews();
    return ev.valid ? 0.5f * (ev.pose[0].p[1] + ev.pose[1].p[1]) : 1e9f;
}

// Updates the hand's velocity window; returns true on a fresh sample.
bool Kinematics(Swing& s, const vr::HandState& H, ULONGLONG now, bool fresh) {
    if (!H.active || !H.gripValid) { s.prevT = 0; s.speed = 0.f; return false; }
    const float* p = H.grip.p;
    bool upd = false;
    if (fresh && s.prevT && now > s.prevT) {
        Swing::S& cur = s.hist[s.head];
        memcpy(cur.p, p, sizeof(cur.p));
        cur.t = now;
        s.head = (s.head + 1) % 48;
        if (s.count < 48) ++s.count;
        auto at = [&](int back) -> const Swing::S& { return s.hist[(s.head - 1 - back + 96) % 48]; };
        int k60 = 0;
        while (k60 + 1 < s.count && now - at(k60 + 1).t <= 60) ++k60;
        float path = 0.f;
        for (int k = 0; k + 1 < s.count && now - at(k + 1).t <= 200; ++k) {
            const float* a = at(k).p; const float* b = at(k + 1).p;
            path += sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
        }
        const float dt = k60 > 0 ? (float)(now - at(k60).t) / 1000.f : 1.f;
        const float* o = at(k60).p;
        for (int i = 0; i < 3; ++i) s.v[i] = k60 > 0 ? (p[i] - o[i]) / dt : 0.f;
        s.speed = sqrtf(s.v[0] * s.v[0] + s.v[1] * s.v[1] + s.v[2] * s.v[2]);
        s.path = path;
        // the controller's pointing direction (-Z of the grip frame) must lead the motion: a swing, not a retraction
        const float* q = H.grip.q;  // x,y,z,w
        const float fx = -(2 * (q[0] * q[2] + q[1] * q[3])), fy = -(2 * (q[1] * q[2] - q[0] * q[3])),
                    fz = -(1 - 2 * (q[0] * q[0] + q[1] * q[1]));
        s.along = s.speed > 1e-3f ? (s.v[0] * fx + s.v[1] * fy + s.v[2] * fz) / s.speed : 0.f;
        // grind reversals: at > 1.5 m/s the motion turned against the last fast direction
        if (s.speed > 1.5f) {
            const float d = (s.v[0] * s.peakDir[0] + s.v[1] * s.peakDir[1] + s.v[2] * s.peakDir[2]) / s.speed;
            if (d < -0.5f) {
                s.rev[s.revN++ % 8] = now;
            }
            for (int i = 0; i < 3; ++i) s.peakDir[i] = s.v[i] / s.speed;
        }
        // D-075 (owner: hits "very inconsistent", can't spam): re-armed by a short slow moment (80 ms under 1.2 m/s, was
        // 150 ms under 1.0 - continuous back-and-forth swinging never got it) OR by reversing against the last swing
        if (s.speed < 1.2f) { if (!s.slowSince) s.slowSince = now; }
        else s.slowSince = 0;
        if (!s.armed && s.slowSince && now - s.slowSince >= 80) s.armed = true;
        if (!s.armed && s.speed > 0.6f && now - s.firedAt > 70 &&
            (s.v[0] * s.fireDir[0] + s.v[1] * s.fireDir[1] + s.v[2] * s.fireDir[2]) / s.speed < -0.2f)
            s.armed = true;
        upd = true;
    }
    if (fresh) {  // only a new controller sample moves the velocity window (the game polls faster than 90 Hz)
        memcpy(s.prev, p, sizeof(s.prev));
        s.prevT = now;
    }
    // above the head (for charge / slam / roar)
    const float hy = HeadY();
    if (p[1] > hy) { if (!s.aboveSince) s.aboveSince = now; s.lastAbove = now; }
    else s.aboveSince = 0;
    return upd;
}

int Reversals(const Swing& s, ULONGLONG now, ULONGLONG windowMs) {
    int n = 0;
    for (ULONGLONG t : s.rev) if (t && now - t <= windowMs) ++n;
    return n;
}

bool OverShoulder(const vr::HandState& H, float* behindOut = nullptr, float* upOut = nullptr, float* rightOut = nullptr);
}  // namespace (reopened below: HeadRel lives in gowvr::input itself)
bool HeadRel(const vr::HandState& H, float* behind, float* up, float* right);
namespace {
// GoWR owner 2026-12-07 ("make a new holset for atreus for mask of guidance, make it the left hip of vr body in first person
// motion controls"): a hand at the player's LEFT HIP, relative to the headset (yaw only): mask_hip_up_lo .. _up_hi below the
// eyes (-1.05 .. -0.45 m: standing and seated), mask_hip_right_lo .. _right_hi to the head's right (-0.50 .. -0.08 m = the
// left side), mask_hip_behind_lo .. _behind_hi behind the face plane (-0.30 .. 0.35 m: from the front of the hip round to
// the back - the game hangs the Mask on the quiver at his back-left hip, JOMaskHolster1_JOQuiverWeapon1_0 (Atreus00 joint
// 95: 0.125 m left of the pelvis, 0.211 m behind it, at hip height - the rig file))
bool AtLeftHip(const vr::HandState& H, float* behindOut = nullptr, float* upOut = nullptr, float* rightOut = nullptr) {
    static const float upLo = config::GetFloat("mask_hip_up_lo", -1.05f), upHi = config::GetFloat("mask_hip_up_hi", -0.45f),
                       rLo = config::GetFloat("mask_hip_right_lo", -0.50f), rHi = config::GetFloat("mask_hip_right_hi", -0.08f),
                       bLo = config::GetFloat("mask_hip_behind_lo", -0.30f), bHi = config::GetFloat("mask_hip_behind_hi", 0.35f);
    float b = 0.f, u = 0.f, r = 0.f;
    if (!H.active || !HeadRel(H, &b, &u, &r)) return false;
    if (behindOut) *behindOut = b;
    if (upOut) *upOut = u;
    if (rightOut) *rightOut = r;
    return u >= upLo && u <= upHi && r >= rLo && r <= rHi && b >= bLo && b <= bHi;
}
bool MaskHipOn() {
    static const bool on = config::GetFloat("mask_hip", 1.f) > 0.5f;
    return on && !fp::PlayerIsKratos();
}

// ---- D-062 combat rework (owner attack review 2026-09-30, docs/F1_ATTACK_REVIEW.md) ----
// Attack gate: every attack press waits until the previous attack / evade has ended (plus combo_gap_ms) so the game
// always starts the FIRST attack of its combo (no combos, no dodge attacks); while the game's sprint plays the left
// stick is released first (no sprint attacks: the sprint stops, then the normal attack). Latest press wins; a press not
// sendable within 1.5 s is dropped. Throws (aimed) and the charge are not gated here.
// GoWR owner 2026-11-28 ("lets implement now the spear: it should work pretty much as like the axe"): the Draupnir Spear
// (the game's weapon 3, combat_gowr CurrentWeapon) - a weapon in the right hand like the axe: swings are its light
// attacks, no heavies, the aimed throw, no left-hand attacks
// GoWR owner 2026-12-09 ("Blade of Olympus ... make it work for first person motion controls just like the axe? No combos
// ... no heavy attacks"; "the heavy attacks are R2 attacks"): the sword of the Rage of Olympus (the game's weapon "BOO",
// combat_gowr weapon 4, fp/boorules.h) - a weapon in the right hand like the spear, checked before Spartan Rage (it IS a
// Rage mode: L3 + R3 / the roar still leave it): swings are R1, no R2 from any gesture (input/swingrules.h), no throw, no
// left-hand attacks. (The modes and their R2 rules: input/swingrules.h, shared with tools/bootest)
using Mode = swingrules::Mode;
Mode CurMode() {
    if (fp::CurrentWeapon() == 4) return Mode::Boo;
    if (fp::CombatInRage()) return Mode::Rage;
    if (fp::CurrentWeapon() == 2) return Mode::Blades;
    if (fp::CurrentWeapon() == 3) return Mode::Spear;
    if (fp::AxeInHand()) return Mode::Axe;
    return Mode::Bare;  // also with the axe thrown
}
// gowrvr.ini f1_<weapon>_heavy (UpdateSwing reads the same keys) - for the trigger's pass-through in VrGamepad
swingrules::HeavyKeys HeavyKeysCfg() {
    static const swingrules::HeavyKeys k = [] {
        swingrules::HeavyKeys h;
        h.axe = config::GetFloat("f1_axe_heavy", 0.f) > 0.5f;
        h.blades = config::GetFloat("f1_blades_heavy", 0.f) > 0.5f;
        h.spear = config::GetFloat("f1_spear_heavy", 0.f) > 0.5f;
        h.boo = config::GetFloat("f1_boo_heavy", 0.f) > 0.5f;
        return h;
    }();
    return k;
}
struct Pending { WORD button = 0; bool rt = false, animate = false; ULONGLONG at = 0; const char* what = ""; };
// GoWR owner 2026-10-28 ("the throw of the axe after walking / running still hits or moves me forward"; owner log: a
// sprint, then walking, the left trigger pulled - the game never went into its aim (no AimWalk animation for 585 ms,
// still 'Movement#navAxeWalkLFAnim_1') and the throw's R1 became an axe light attack, the axe never left the hand).
// STATIC: the game decides aiming per move - its move flags FNoAiming / kCmbtNoAiming (a sprint forbids it) and
// FIsAimMode; aiming while moving plays AimWalk*. Here: Kratos walks / runs without aiming = his primary animation is a
// locomotion one (Movement#*, *Walk*, *Run*) without "Aim" (attacks and the standing idle do not count either way)
bool GameWalksWithoutAim() {
    const char* a = fp::FpAnimName();
    if (!a || !a[0]) return false;
    char lo[96];
    size_t n = 0;
    for (; a[n] && n < sizeof(lo) - 1; ++n) lo[n] = (char)tolower((unsigned char)a[n]);
    lo[n] = 0;
    if (strstr(lo, "aim") || strncmp(lo, "att", 3) == 0) return false;
    return strncmp(lo, "movement#", 9) == 0 || strstr(lo, "walk") || strstr(lo, "run");
}
Pending g_pend;
ULONGLONG g_throwWaitAt = 0, g_throwPressUntil = 0;  // an aimed throw waiting for the game's aim; its R1 press
Pending g_lastSent;           // the attack last sent and when (the resend below)
ULONGLONG g_lastSentAt = 0;
bool g_resent = false;
ULONGLONG g_sendUntil = 0, g_sendStart = 0;
WORD g_sendBtn = 0;
bool g_sendRt = false;
std::atomic<uint64_t> g_gateSent{0}, g_gateDropped{0};
void QueueAttack(WORD button, bool rt, bool animate, const char* what, ULONGLONG now) {
    g_pend = Pending{button, rt, animate, now, what};
    fp::CombatFinisherCancel();  // D-154: a swing after R3 - it was a lock-on
}

// stance_cancel: 1 = a short block (L1) tap, 2 = a short left-stick nudge back, 0 = wait the stance out
std::atomic<int> g_stanceMode{-1};
// D-076 (owner: "after doing the same attack twice the shield activates for a few seconds"): the block tap (mode 1)
// raised the shield bare-handed. Default now mode 3: the stance is fast-forwarded (creature time scale, combat.cpp)
int StanceCancelMode() {
    if (g_stanceMode.load() < 0) g_stanceMode = (int)config::GetFloat("stance_cancel", 3.f);
    return g_stanceMode.load();
}
void StanceCancel(XINPUT_GAMEPAD* g, ULONGLONG now) {
    static ULONGLONG since = 0, lastNow = 0;
    if (StanceCancelMode() == 3) { fp::CombatStanceFastForward(); return; }
    if (now - lastNow > 200) since = now;  // a new stance episode
    lastNow = now;
    if (now - since > 120) return;          // pressed for the first 120 ms only
    if (StanceCancelMode() == 1) g->wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    else if (StanceCancelMode() == 2) g->sThumbLY = -12000;
}
// GoWR owner 2026-10-28 ("while sprinting, axe attacks are broken - it makes my character halt"; owner log: the stick
// let go -> BrutalRunStop#navSprintStop45L -> the attack ~50 ms later): 2018 D-062 stopped the sprint before every
// attack (no sprint attacks) - the halt is that stop. Now the attack is sent during the sprint (the game's own sprint
// attack). gowrvr.ini sprint_stop_first 1 = 2018's stop first
bool SprintStopFirst() {
    static const bool on = config::GetFloat("sprint_stop_first", 0.f) > 0.5f;
    return on;
}
void GateTick(XINPUT_GAMEPAD* g, ULONGLONG now) {
    static const ULONGLONG gap = (ULONGLONG)config::GetFloat("combo_gap_ms", 60.f);
    if (g_pend.at) {
        if (now - g_pend.at > 2500) {
            ++g_gateDropped;
            Log("vrmap: %s dropped (still busy after 2.5 s)", g_pend.what);
            g_pend = Pending{};
        } else if (fp::CombatSprinting() && fp::FpMode() == 1 && fp::CombatMotionControls() &&
                   config::GetFloat("sprint_attacks_f1", 1.f) < 0.5f &&
                   !(CurMode() == Mode::Spear && config::GetFloat("sprint_attacks_spear", 1.f) > 0.5f)) {
            // GoWR owner 2026-11-03 ("remove the sprint + R1 / R2 attacks of the axe and the Blades, only in first person with
            // motion controls, but keep the attack when you sprint and swing off a ledge"): a swing while sprinting (BrutalRun*,
            // not its stop) is dropped. Off a ledge Kratos is in the fall (navSprintFall*), no longer sprinting: that attack
            // goes through. gowrvr.ini sprint_attacks_f1 1 = the game's sprint attacks again.
            // GoWR owner 2026-11-29 ("make it so that i can attack while sprinting with spear? rn only while walking i can
            // attack but not while running"; owner logs: "light swing dropped - no sprint attacks" with the spear): the spear
            // keeps its sprint attack - the swing goes to the game during the sprint (its own spear sprint attack, light
            // only as every spear swing). gowrvr.ini sprint_attacks_spear 0 = dropped as the axe / Blades.
            // GoWR owner 2026-11-30 ("also make it so that i can do attacks while sprinting ... the spear works that way rn, but
            // i dont think axe, spear and bow doesnt work that way"; the 30 Nov log: light swings dropped here, 29 Nov: Atreus'
            // bow swings): every weapon as the spear - sprint_attacks_f1 is 1 by default now (0 = the 3 Nov rule)
            static int logs = 0;
            if (logs++ < 10) Log("vrmap: %s dropped - no sprint attacks in first person with motion controls", g_pend.what);
            ++g_gateDropped;
            g_pend = Pending{};
        } else if (fp::CombatSprinting() && SprintStopFirst()) {
            g->sThumbLX = g->sThumbLY = 0;  // stop the sprint first
            g->wButtons &= ~XINPUT_GAMEPAD_LEFT_THUMB;
        } else if (fp::CombatInStance()) {
            // the post-attack "delay stance" (pause-combo window, ~4 s standing still): end it first, or the press
            // becomes the game's pause combo
            StanceCancel(g, now);
        } else if (fp::CombatBusy()) {
            fp::CombatFastForward();  // D-067 spam: a held attack's rest plays fast, then this one starts
        } else if (fp::CombatIdleMs() >= gap && now - g_sendUntil >= 150) {
            // (the 200 ms after a press: the attack takes a few frames to show as busy)
            // GoWR owner 2026-10-28 ("fix fist attack: maybe they are called shield something, but in my VR mod they should
            // just be regular fist attacks"): bare-handed, a light punch (not the shield bash with the left grip held)
            // starts the game's own fist move (attBareDelayComboLight01) instead of R1, whose combo is attShieldComboLight*.
            // GoWR owner 2026-12-10 ("make sure that fist attacks are spamable like in gow 2018 vr mod"): OFF by default now,
            // R1 as GoW 2018 sends it (2018's own fists play attShieldComboLightL01 - the owner's 2018 log of 13:56 today). In
            // EVERY GoWR owner session since 2026-11-28 (22 logs) the forced move failed - "could not be started (not in
            // Kratos' move set)": the move-name table names 4 of his 3954 moves, so the move is never found - and the first
            // punch of each session waited for it: 380 - 390 ms from the gesture to the attack ("not taken by the game within
            // 350 ms - sent once more"), where 2018's punch starts 2 - 3 ms after its gesture. The shield stays folded in the
            // R1 combo (drawbody's fold, as every later punch already went). gowrvr.ini fist_light_force 1 = the forced move
            static const bool fistForce = config::GetFloat("fist_light_force", 0.f) > 0.5f;
            const bool punch = CurMode() == Mode::Bare && g_pend.button == XINPUT_GAMEPAD_RIGHT_SHOULDER && !g_pend.rt &&
                               strncmp(g_pend.what, "shield", 6) != 0;
            const bool forced = punch && fistForce && fp::CombatForceMove("attBareDelayComboLight01");
            g_sendBtn = forced ? 0 : g_pend.button;
            g_sendRt = g_pend.rt;
            // D-076: a short press (max 50 ms, released as soon as the attack shows): the attack runs at 2-2.5x, so a
            // 90 ms press lasted 200+ ms of game time = "R1 held" -> Guardian Sweep (attShieldLegCutter, the shield sweep
            // the owner saw "activate out of nowhere"), and for weapons the hold-R1 specials
            g_sendUntil = now + 50;
            g_sendStart = now;
            if (fp::CombatSprinting()) {
                static int logs = 0;
                if (logs++ < 40) Log("vrmap: %s while sprinting -> the game's sprint attack", g_pend.what);
            }
            if (g_pend.animate) fp::CombatRequestAnimate();
            if (++g_gateSent <= 40)
                Log("vrmap: %s -> %s%s (waited %llu ms)", g_pend.what,
                    forced ? "the game's fist move attBareDelayComboLight01 (not R1's shield combo)" : g_pend.rt ? "R2" : "R1",
                    g_pend.animate ? " [full animation]" : "", (unsigned long long)(now - g_pend.at));
            g_lastSent = g_pend;
            g_lastSentAt = now;
            g_pend = Pending{};
        }
    }
    // GoWR owner 2026-10-26 (sprint attacks): the attack is now sent as the sprint's stop begins - a press the game does
    // not take there (no attack within 350 ms) is sent once more, so it is never lost
    if (g_lastSentAt && !g_pend.at) {
        if (fp::CombatBusy()) {
            g_lastSentAt = 0;
            g_resent = false;
        } else if (now - g_lastSentAt > 350) {
            if (!g_resent) {
                g_resent = true;
                g_pend = g_lastSent;
                g_pend.at = now;
                Log("vrmap: %s not taken by the game within 350 ms (anim '%s') - sent once more", g_lastSent.what,
                    fp::FpAnimName());
            } else {
                g_resent = false;
            }
            g_lastSentAt = 0;
        }
    }
    if (now < g_sendUntil && now - g_sendStart >= 20 && fp::CombatBusy()) g_sendUntil = 0;  // the attack started: let go
    if (now < g_sendUntil) {
        g->wButtons |= g_sendBtn;
        if (g_sendRt) g->bRightTrigger = 255;
    }
}

// ---- D-068 (owner: bare-handed and in Rage, punches only while the grips are fully held - fists; no attack otherwise)
// A punch counts only while that hand's grip is squeezed past fist_squeeze (0.85). The left grip is also the block (L1):
// bare-handed / in Rage the shield comes up only after the left fist has been held shield_delay_ms (150) and not within
// 400 ms of a left punch, so closing the fist to punch does not raise the shield (or the Rage stomp) first.
extern bool g_gripHeld[2];
ULONGLONG g_gripLSince = 0, g_lastLeftPunch = 0;
// GoW 2018 D-293 (set in VrGamepad): no finger sensing (Meta Quest), the left grip's shield press, the fists switched on with Y
std::atomic<bool> g_noFingers{false}, g_fistsOn{false}, g_fistsClosed{false};
bool g_shieldGrip = false, g_fistsBeforeY = false;
float FistSqueeze() { static const float f = config::GetFloat("fist_squeeze", 0.85f); return f; }
// D-076 (owner: fists "when I have both fingers on the grip buttons - not pressing, 90 % of the finger detection on L1 +
// R1"): a hand is a fist when its middle finger (on the PSVR2 grip / L1 / R1) is curled >= fist_curl (0.9, the runtime's
// finger sensing) or its grip is pressed; punching needs BOTH hands to be fists
bool FistHand(const vr::HandState& H) {
    // D-077: LIVE owner session - fingers resting on the grips gave a middle-finger curl of 0.65-0.73 (never 0.9): 0.6
    // D-079 (owner: "make the finger detection lower"): LIVE 143 samples - fingers resting on the grip (not pressed):
    // middle / ring / little 0.45-0.58 (pressed 0.64-0.73, off the grip <= 0.24; the index pulling the trigger alone
    // drags the middle to ~0.35 but ring / little stay ~0.1-0.2). The mean of the three >= fist_curl 0.42.
    // D-080: LIVE owner session (252 punch motions missed, ~220 of them "fingers not on the grip"): resting values hover
    // 0.40-0.52 (often just under 0.42), off the grip 0.00-0.02 -> 0.25 (the trigger-only coupling stays ~0.21)
    static const float curl = config::GetFloat("fist_curl", 0.25f);
    if (!H.active) return false;
    // A Quest 3 tester (Virtual Desktop): "the fist hits don't register" - Meta's controllers have no finger sensing on
    // the grip (the log: "no finger data", curls 0), so fingers resting there were never seen and a fist needed the grip
    // pressed past fist_squeeze (0.85) - nearly the left shield's squeeze. Without finger data a light squeeze
    // (fist_squeeze_nofingers, 0.25) is the fist; the left shield still needs the firm grip (g_gripHeld, past 0.55, held)
    static const float lightSqueeze = config::GetFloat("fist_squeeze_nofingers", 0.25f);
    if (!H.fingersValid) return H.squeeze >= lightSqueeze;
    const float three = (H.fingerCurl[2] + H.fingerCurl[3] + H.fingerCurl[4]) / 3.f;
    return H.squeeze >= FistSqueeze() || three >= curl;
}
bool ArcheryBusy();
bool LeftShieldActive(const vr::HandState& L, ULONGLONG now, Mode mode) {
    if (!g_shieldGrip || OverShoulder(L)) return false;
    // GoWR owner 2026-12-07: Atreus' left hand at the left hip takes the Mask (MaskToggle) - its grip is no block there
    if (MaskHipOn() && AtLeftHip(L)) return false;
    // GoWR owner 2026-11-29 (Atreus' bow): with an arrow / the string in the hand a closing grip is the hand round the
    // string, not his L1 (it would end the draw)
    if (!fp::PlayerIsKratos() && ArcheryBusy()) return false;
    // GoWR owner 2026-11-29 (the left hand takes the spear's cloth): at the cloth / holding it the grip is the cloth's
    if (mode == Mode::Spear && fp::SpearClothHandBusy()) return false;
    if (mode != Mode::Bare && mode != Mode::Rage) return true;
    static const ULONGLONG delay = (ULONGLONG)config::GetFloat("shield_delay_ms", 150.f);
    return g_gripLSince && now - g_gripLSince >= delay && now - g_lastLeftPunch >= 400;
}

// D-144 (owner: "in hand combat, if I swing too much on the Y axis it must not attack - I do upward hooks with the shield
// and they come out as fist attacks"): bare-handed / in Rage a hand moving mostly up or down (|vertical speed| above
// punch_vertical_max of its speed; default 0.7 = steeper than ~44 deg) is no punch - either hand. Weapons keep their
// chops / overhead swings
static bool TooVertical(const Swing& w, bool fists) {
    static const float k = config::GetFloat("punch_vertical_max", 0.7f);
    return fists && k > 0.f && k < 1.f && w.speed > 1e-3f && fabsf(w.v[1]) > k * w.speed;
}

// D-148 (owner: "depending on how hard you swing or hit with the axe, fists, Blades it decides light (R1) or heavy (R2)"):
// the gate still fires early in the motion (D-064), but the button is chosen at the swing's PEAK speed: as soon as the
// hand passes heavy_speed (weapons, default 6.0 m/s) / heavy_speed_fist (bare-handed and Rage, 5.5) -> R2 at once;
// otherwise R1 the moment the hand slows below 90 % of its peak, at the latest heavy_decide_ms (80) after the gate - a
// light swing waits a few samples at most. (Owner logs D-142..D-144: swings pass the gate at 2.5-6 m/s and peak 3-10 m/s.)
// gowvr.ini heavy_by_strength 0 = the old rules (trigger-held swing / chop heavies). The axe takes part too, although
// D-086 removed its trigger heavies (those stay off): the hard swing is the owner's new heavy.
// The whole rule hangs on ONE switch (owner: "make it easy to reverse"): gowvr.ini heavy_by_strength (1 on, 0 = exactly
// the pre-D-148 behaviour - that code path is kept untouched), live command "heavystrength on|off" (saved to the ini).
std::atomic<int> g_heavyByStrength{-1};  // -1 = not read from the ini yet
struct StrengthCfg { bool on; float weapon, fist; ULONGLONG decideMs; };
static StrengthCfg Strength() {
    static const float weapon = config::GetFloat("heavy_speed", 6.0f), fist = config::GetFloat("heavy_speed_fist", 5.5f);
    static const ULONGLONG decideMs = (ULONGLONG)config::GetFloat("heavy_decide_ms", 80.f);
    // D-152 (owner: "revert whatever I wanted with heavy attacks, I don't want them anymore"): off by default
    if (g_heavyByStrength.load() < 0) g_heavyByStrength = config::GetFloat("heavy_by_strength", 0.f) > 0.5f ? 1 : 0;
    return StrengthCfg{g_heavyByStrength.load() == 1, weapon, fist, decideMs};
}
static void ResolveStrength(Swing& w, int hand, ULONGLONG now, ULONGLONG lightCool) {
    if (!w.pend) return;
    if (w.speed > w.pendPeak) w.pendPeak = w.speed;
    const bool heavy = w.pendPeak >= w.pendThr;
    if (!heavy && w.speed >= 0.9f * w.pendPeak && now - w.pendAt < Strength().decideMs) return;  // still speeding up
    w.pend = false;
    QueueAttack(heavy ? 0 : XINPUT_GAMEPAD_RIGHT_SHOULDER, heavy, false, heavy ? w.pendHeavy : w.pendLight, now);
    w.cooldownUntil = heavy ? (w.cooldownUntil > now + 300 ? w.cooldownUntil : now + 300) : now + lightCool;
    ++(heavy ? g_heavy : g_swings);
    vr::XrHaptic(hand, heavy ? 0.9f : 0.6f, heavy ? 0.09f : 0.05f);
    static int logs = 0;
    if (logs++ < 120)
        Log("vrmap: %s hand peak %.2f m/s (heavy from %.2f) %llu ms after the gate -> %s", hand ? "right" : "left",
            w.pendPeak, w.pendThr, (unsigned long long)(now - w.pendAt), heavy ? "HEAVY (R2)" : "light (R1)");
}

// Atreus' archery (input/archery.h, ArcheryTick below): an arrow is in the hand / nocked / drawn / just shot, or the
// string is held without one
archery::St g_arch;
bool ArcheryBusy() { return g_arch.s != archery::Idle; }
// GoWR 2026-11-30: the left trigger is the archery's (VrGamepad: Atreus in gameplay F1 with motion controls) - LeftTriggerIsAim
std::atomic<bool> g_leftTrigArch{false};
std::atomic<ULONGLONG> g_leftTrigArchAt{0};
std::atomic<bool> g_archAimOut{false};  // the archery's own L2 / a shot being pressed (ArcheryTick)
bool ArcheryOn() {
    static const bool on = config::GetFloat("archery", 1.f) > 0.5f;
    return on && fp::CombatMotionControls();
}
// the hand that holds Atreus' bow in VR: 1 the right (owner 2026-11-28: "bow resting on right hand ... the arrow on left
// hand"; default), 0 the left (the game's Atreus). The other hand takes / nocks / draws the arrows
int BowHand() {
    static const int h = config::GetFloat("bow_hand", 1.f) > 0.5f ? 1 : 0;
    return h;
}
float g_aimTrigger = 0.f;  // D-204: the left trigger's value (logged with the swings)
bool g_aimPulling = false;  // the left trigger on its way to the aim latch (rising, or past aim_off but not latched)
// GoWR owner 2026-11-29 15:04 ("when mashing Y you turned my right arm into non motion controlled but please also add the
// ability to do the swing motion so that it attacks (i think its R2 button) but dont do heavy attacks other than this one
// yk"): during the Blades' Y twirl (drawbody BladesTwirlNow: the game's right Blade circling the hand - the right arm is the
// game's animation and every other swing is off, combat_gowr ContextTick) a swing of the right controller presses the
// twirl's own finisher - the game's Triangle + R2 (r_heroa00.wad: CollisionEvent_Blades_TriangleR2 / _Charged; R1 is the
// other one, CollisionEvent_Blades_TriangleR1 = attBladesGroundSlashSpinning, which a light swing gave in the owner's
// 02:08 log before swings were turned off in the twirl). The gate is the light swing's (swing_speed / swing_travel,
// leading with the controller or downward, not the arm coming back); one press per blades_twirl_swing_cooldown_ms (900).
// No other heavy: the Blades' D-086 rule stays (no trigger-held / chop / hard-swing heavies). gowrvr.ini
// blades_twirl_swing_button 2 = R2 (default), 1 = R1, 0 = no attack in the twirl (as before). True = the twirl's rule ran
// (the right hand's swing state is kept)
bool TwirlSwingTick(const vr::HandState& R, XINPUT_GAMEPAD* g, ULONGLONG now, bool fresh, bool aiming) {
    static const int btn = (int)config::GetFloat("blades_twirl_swing_button", 2.f);
    static ULONGLONG pressUntil = 0;
    if (btn <= 0 || fp::FpMode() != 1 || CurMode() != Mode::Blades || !fp::BladesTwirlNow() || !fp::CombatMotionControls() ||
        aiming || !R.active) {
        pressUntil = 0;
        return false;
    }
    static const float swingSpeed = config::GetFloat("swing_speed", 2.8f), swingTravel = config::GetFloat("swing_travel", 0.32f);
    static const ULONGLONG returnMs = (ULONGLONG)config::GetFloat("swing_return_ms", 700.f);
    static const ULONGLONG coolMs = (ULONGLONG)fmaxf(config::GetFloat("blades_twirl_swing_cooldown_ms", 900.f), 200.f);
    Swing& s = g_swing;
    if (Kinematics(s, R, now, fresh)) {
        const bool downward = s.v[1] < -0.6f * s.speed;
        const bool gate = s.armed && now >= s.cooldownUntil && s.speed > swingSpeed && s.path > swingTravel &&
                          (s.along > 0.3f || downward) && !s.Returning(now, returnMs);
        if (gate) {
            s.armed = false;
            s.cooldownUntil = now + coolMs;
            s.Fired(now);
            pressUntil = now + 120;
            vr::XrHaptic(1, 0.9f, 0.09f);
            static int logs = 0;
            if (logs++ < 60)
                Log("vrmap: swing during the Blades' twirl (speed %.2f path %.2f along %.2f) -> %s, the twirl's own finisher "
                    "(blades_twirl_swing_button)", s.speed, s.path, s.along, btn == 1 ? "R1" : "R2");
        }
    }
    if (now < pressUntil) {
        if (btn == 1) g->wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        else g->bRightTrigger = 255;
    }
    return true;
}

void UpdateSwing(const vr::HandState& R, const vr::HandState& L, XINPUT_GAMEPAD* g, ULONGLONG now, bool fresh,
                 bool aiming, bool gripR, bool gripL) {
    // D-064 (owner: "a bit of delay between the motion and the attack - predict it like the axe throw"): swings fire
    // early in the motion like the aimed throw (was 3.0 m/s over 0.40 m, i.e. near the end of the swing)
    // D-085 (owner: "all the attacks are still too easy to trigger, but don't make it too hard"): 2.8 m/s over 0.32 m
    // (was 2.4 / 0.26; D-064's late-firing values were 3.0 / 0.40) - roughly halfway back. Punches / the left hand keep
    // their relative factors
    static float swingSpeed = config::GetFloat("swing_speed", 2.8f), swingTravel = config::GetFloat("swing_travel", 0.32f);
    // D-028/D-029: an aimed throw fires early in the arm's forward motion; must go forward along the view
    static float throwSpeed = config::GetFloat("throw_speed", 2.5f), throwTravel = config::GetFloat("throw_travel", 0.25f);
    static float chargeMs = config::GetFloat("charge_ms", 350.f);
    static const ULONGLONG returnMs = (ULONGLONG)config::GetFloat("swing_return_ms", 700.f);  // D-084
    static const ULONGLONG lightCool = (ULONGLONG)config::GetFloat("swing_cooldown_ms", 300.f);
    // D-086 (owner: "remove the heavy attack with the axe - when you press R2 - I don't want it"): with the axe in F1 no
    // swing / chop is heavy (always a light attack), no overhead charge and no two-handed slam (both R2). Aimed L2 + R2
    // and the runic L1 + R2 stay. gowvr.ini f1_axe_heavy=1 brings the axe heavies back
    static const bool axeHeavy = config::GetFloat("f1_axe_heavy", 0.f) > 0.5f;
    // GoWR owner 2026-11-28 ("with blades i should not be able to do heavy attacks just like axe"; owner log: Blades chops
    // and two-handed slams played attBladesHeavyComboNew01): D-086 for the Blades too - a chop / trigger-held swing is a
    // light attack, no overhead charge, no two-handed slam, no hard-swing heavy. Aimed L2 + R2 and the runic L1 + R2 stay.
    // gowrvr.ini f1_blades_heavy 1 = the Blades heavies back
    static const bool bladesHeavy = config::GetFloat("f1_blades_heavy", 0.f) > 0.5f;
    static const bool spearHeavy = config::GetFloat("f1_spear_heavy", 0.f) > 0.5f;  // (the spear: D-086 too)
    // GoWR owner 2026-12-09: the Blade of Olympus - no R2 from any gesture (swingrules NoR2); f1_boo_heavy 1 = D-086's rules
    static const bool booHeavy = config::GetFloat("f1_boo_heavy", 0.f) > 0.5f;
    swingrules::HeavyKeys hk;
    hk.axe = axeHeavy;
    hk.blades = bladesHeavy;
    hk.spear = spearHeavy;
    hk.boo = booHeavy;
    const bool axeInHand = fp::AxeInHand();
    const bool trigR = R.active && R.trigger > 0.5f;
    const Mode mode = CurMode();
    // (17:44, "spear and olympus light attacks should be spammable": the right hand's light cooldown - 150 ms with the spear /
    // the Blade of Olympus, swingrules LightCooldownMs; the left hand keeps swing_cooldown_ms)
    static const ULONGLONG longCool = (ULONGLONG)config::GetFloat("swing_cooldown_long_ms", 150.f);
    const ULONGLONG rightCool = swingrules::LightCooldownMs(mode, lightCool, longCool);
    const bool noAxeHeavy = swingrules::NoHeavy(mode, hk);  // D-086 (+ the Blade of Olympus)
    const bool weapon = swingrules::IsWeapon(mode);
    const bool spearInHand = mode == Mode::Spear;  // (the right-hand weapon rules of the axe: throw, no left attacks)
    const bool rightOnly = swingrules::RightHandWeapon(mode);  // the spear / the Blade of Olympus: no left-hand attacks
    const bool shield = gripL && LeftShieldActive(L, now, mode);  // the left grip = L1 (block), see VrGamepad
    // D-068: punches need a fist (D-097: not with a throwable in the hand - the swing throws it)
    const bool fists = (mode == Mode::Bare || mode == Mode::Rage) && !fp::ContextThrowable();
    // D-079 (owner: "it's supposed to be if one hand is that finger holding, not both at the same time"): each hand
    // punches when ITS fingers rest on its grip
    // D-080: the finger sensing drops out mid-punch (LIVE: R 0.51 -> 0.02 within 18 ms while punching): a hand stays a
    // fist for fist_hold_ms (700) after its fingers last read as on the grip
    static ULONGLONG fistSeen[2] = {0, 0};
    static const ULONGLONG fistHold = (ULONGLONG)config::GetFloat("fist_hold_ms", 700.f);
    // Owner 2026-10-18 (Meta Quest, no finger sensing): squeezing the left grip lightly for a fist raised the shield by
    // accident - without finger data the RIGHT grip alone (a light squeeze) makes both hands fists, and the left grip is
    // only the shield
    // D-240 (owner: "for Meta Quest and controllers without finger sensing: instead of the right grip being squeezed,
    // HOLD the Y button and it closes both fists - but it must not close the left shield"): no finger data on either
    // hand -> both fists while the left upper button (Y) is held; the grips no longer make fists there (the left grip
    // is only the shield). gowvr.ini fist_on_y 0 = the right-grip squeeze as before
    // D-293 (owner: "for Meta Quest: you have to press Y to activate fists instead of holding Y"): the press switches
    // them on until the next press (VrGamepad). The press that opens the hands counts at once: fist_hold_ms only bridges
    // finger sensing dropouts
    static const bool fistOnY = config::GetFloat("fist_on_y", 1.f) > 0.5f;
    const bool noFingers = fistOnY && g_noFingers.load();
    const bool fistR0 = noFingers ? g_fistsOn.load() : FistHand(R);
    if (L.fingersValid ? FistHand(L) : fistR0) fistSeen[0] = now;
    if (fistR0) fistSeen[1] = now;
    if (noFingers && !fistR0) fistSeen[0] = fistSeen[1] = 0;
    const bool fistL = fistSeen[0] && now - fistSeen[0] <= fistHold, fistR = fistSeen[1] && now - fistSeen[1] <= fistHold;
    const bool fistsReady = fistR || fistL;
    {
        static int lastReady = 0;
        static int logs = 0;
        const int ready = (fistL ? 1 : 0) | (fistR ? 2 : 0);
        if (fists && ready != lastReady && logs < 120) {
            ++logs;
            Log("vrmap: fists L %s R %s (L squeeze %.2f fingers %.2f %.2f %.2f%s | R squeeze %.2f fingers %.2f %.2f %.2f%s)",
                fistL ? "READY" : "open", fistR ? "READY" : "open", L.squeeze, L.fingerCurl[2], L.fingerCurl[3], L.fingerCurl[4],
                L.fingersValid ? "" : " no finger data", R.squeeze, R.fingerCurl[2], R.fingerCurl[3], R.fingerCurl[4],
                R.fingersValid ? "" : " no finger data");
        }
        if (fists) lastReady = ready;
        // D-077: the finger values every 2 s while fists matter (to tune fist_curl from the owner's sessions)
        static ULONGLONG lastFingerLog = 0;
        static int fingerLogs = 0;
        if (fists && now - lastFingerLog >= 2000 && fingerLogs < 400) {
            lastFingerLog = now;
            ++fingerLogs;
            Log("vrmap: fingers L squeeze %.2f curl %.2f %.2f %.2f %.2f %.2f | R squeeze %.2f curl %.2f %.2f %.2f %.2f %.2f | fists %s",
                L.squeeze, L.fingerCurl[0], L.fingerCurl[1], L.fingerCurl[2], L.fingerCurl[3], L.fingerCurl[4], R.squeeze,
                R.fingerCurl[0], R.fingerCurl[1], R.fingerCurl[2], R.fingerCurl[3], R.fingerCurl[4], fistsReady ? "READY" : "open");
        }
    }
    // D-077: L2 + R2 held with the Blades = the game's L2+R2 spin (no move change): the Blades are free while it plays
    if (aiming && trigR && mode == Mode::Blades) fp::BladeAimHeld();
    Swing& s = g_swing;
    const bool upd = Kinematics(s, R, now, fresh);
    Kinematics(g_swingL, L, now, fresh);
    // GoWR owner 2026-11-28 (Atreus' bow, Longbow-like: "when atreus doesnt have bow equipped it will just be his hands that
    // will do no combat ... when he equips bow he can punch with it you know no heavy attacks ... disable combos"): as
    // Atreus none of Kratos' gestures - no punches, kick, slam, charge, roar. With his bow in his LEFT hand (drawbody
    // AtreusBowInHand) a swing of that hand is a light attack (R1 - his bow melee attBowMeleeCombo3Hit01; the gate sends
    // only the first hit of the combo, as every weapon); never heavy; the right hand is the arrow hand (ArcheryTick) - no
    // attacks, and none while an arrow is in it or while aiming
    if (!fp::PlayerIsKratos()) {
        // (owner, same day: "bow resting on right hand yk, and the arrow on left hand" - the bow hand is the RIGHT one,
        // gowrvr.ini bow_hand 1; 0 = the left, as the game's Atreus holds it)
        const int bh = BowHand();
        Swing& l = bh ? g_swing : g_swingL;
        const vr::HandState& B = bh ? R : L;
        if (!fp::AtreusBowInHand() || aiming || ArcheryBusy()) return;
        const bool gate = B.active && l.armed && now >= l.cooldownUntil && l.speed > swingSpeed && l.path > swingTravel &&
                          (l.along > 0.3f || l.v[1] < -0.6f * l.speed) && !l.Returning(now, returnMs);
        if (gate) {
            l.armed = false;
            l.cooldownUntil = now + lightCool;
            l.Fired(now);
            QueueAttack(XINPUT_GAMEPAD_RIGHT_SHOULDER, false, false, "bow swing (Atreus, the bow hand)", now);
            vr::XrHaptic(bh, 0.6f, 0.05f);
            static int logs = 0;
            if (logs++ < 40) Log("vrmap: Atreus' bow swing (%s hand) speed=%.2f path=%.2f -> R1 (light only)", bh ? "right" : "left",
                                 l.speed, l.path);
        }
        return;
    }
    // GoWR owner 2026-10-23 ("when I walk and then throw the axe it triggers an axe attack and throws the axe at the same
    // time - it should only throw the axe"): a swing queued for the game (the gate waits while Kratos is busy / in a
    // stance, up to 2.5 s) or one taken from the start of the throwing motion before the aim latched reached the game as
    // R1 next to the throw. The throw is the only attack: the aim latching drops a queued attack, the throw drops a queued
    // or still-pressed one, and no swing / left swing attacks within throw_quiet_ms (400) after the aim ends or 600 ms
    // after a throw (the follow-through)
    static bool aimWas = false;
    static ULONGLONG aimEndAt = 0, throwFiredAt = 0;
    static const ULONGLONG throwQuietMs = (ULONGLONG)config::GetFloat("throw_quiet_ms", 400.f);
    if (aiming && !aimWas && g_pend.at) {
        Log("vrmap: %s dropped - aiming started (a throw, not an attack)", g_pend.what);
        g_pend = Pending{};
    }
    if (aiming) g_lastSentAt = 0;  // (no resend of an attack once aiming)
    if (!aiming && aimWas) aimEndAt = now;
    aimWas = aiming;
    const bool throwQuiet = !aiming && ((aimEndAt && now - aimEndAt < throwQuietMs) || (throwFiredAt && now - throwFiredAt < 600));
    // GoWR owner 2026-10-26 (the same bug, log: "light swing -> R1" 278 ms before the aim latched, then the throw): the
    // throwing motion started before the left trigger reached aim_on. A light axe swing while the trigger is on its way
    // there (g_aimPulling) waits up to 220 ms: the aim latching makes it the throw (R1 120 ms after the latch, so the
    // game is aiming), otherwise it goes out as the light swing
    static bool swingWait = false;
    static ULONGLONG swingWaitAt = 0, swingLatchAt = 0;
    if (swingWait) {
        if (aiming && (axeInHand || spearInHand)) {
            if (!swingLatchAt) swingLatchAt = now;
            if (now - swingLatchAt >= 120) {
                swingWait = false;
                throwFiredAt = now;
                if (g_pend.at) g_pend = Pending{};
                g_sendUntil = 0;
                g_lastSentAt = 0;
                if (axeInHand) fp::ThrowStart();  // (the axe's release boost - the spear is simply thrown)
                s.button = XINPUT_GAMEPAD_RIGHT_SHOULDER;
                s.pressUntil = now + 90;
                Log("vrmap: the swing before the aim latched became the throw (%llu ms later)",
                    (unsigned long long)(now - swingWaitAt));
            }
        } else if (!aiming && now - swingWaitAt > 220) {
            swingWait = false;
            QueueAttack(XINPUT_GAMEPAD_RIGHT_SHOULDER, false, false, "light swing", now);
            Log("vrmap: no aim followed the swing - the light swing (%llu ms later)", (unsigned long long)(now - swingWaitAt));
        } else if (aiming && !axeInHand && !spearInHand) {
            swingWait = false;
        }
    }

    // ---- D-062 button moves (full animation): right trigger / right grip presses
    static bool trigPrev = false, gripPrev = false;
    const bool trigEdge = trigR && !trigPrev, gripEdge = gripR && !gripPrev;
    trigPrev = trigR;
    gripPrev = gripR;
    if (aiming && trigEdge && mode == Mode::Blades) fp::BladeThrowStart();  // D-063: L2 + R2 Blades throw
    if (!aiming && trigEdge) {
        const int press = swingrules::TriggerPress(mode, hk, shield);  // (the Blade of Olympus: none - no R2)
        if (press == 1) QueueAttack(0, true, true, "kick (right trigger)", now);
        else if (press == 2)
            QueueAttack(0, true, true, mode == Mode::Bare ? "shield + R2 (left grip + trigger)"
                                     : mode == Mode::Rage ? "Rage L1 + R2 (left grip + trigger)"
                                                          : "runic heavy (left grip + trigger)", now);
        else if (mode == Mode::Boo && swingrules::NoR2(mode, hk)) {
            static int logs = 0;
            if (logs++ < 10) Log("vrmap: right trigger with the Blade of Olympus - no R2 (no heavy attacks with the sword)");
        }
    }
    if (!aiming && gripEdge && shield && mode != Mode::Bare && !fp::AxeThrown() && !OverShoulder(R))
        QueueAttack(XINPUT_GAMEPAD_RIGHT_SHOULDER, false, true,
                    mode == Mode::Rage ? "Rage L1 + R1 (both grips)" : "runic light (both grips)", now);

    // ---- right hand: swings / throws
    if (upd) {
        // D-055: the aimed throw also with the Blades drawn (owner: "make the throw of the blade possible like before":
        // L2 + throwing motion); L2 + R1 is the game's Blades ranged attack. The axe-only release boost is skipped.
        // D-062: not while the right trigger is held (L2 + R2 = the heavy throw only)
        const bool bladesDrawn = fp::CurrentWeapon() == 2;
        // GoWR owner 2026-11-28 ("throwing the spear works (hold l2 and do throw motion)"): the spear as the axe - L2 + the
        // throwing motion = R1, the game's spear throw (a new spear each throw, no recall)
        const bool aimThrow = aiming && (axeInHand || bladesDrawn || spearInHand) && !trigR;
        const float minSpeed = aimThrow ? throwSpeed : swingSpeed, minTravel = aimThrow ? throwTravel : swingTravel;
        const bool downward = s.v[1] < -0.6f * s.speed;
        float viewFwd = 0.f;
        if (aimThrow && s.speed > 1e-3f) {
            vr::EyeViews ev = vr::XrLatestViews();
            if (ev.valid) {
                const float* hq = ev.pose[0].q;
                float hx = -2.f * (hq[0] * hq[2] + hq[3] * hq[1]), hz = -(1.f - 2.f * (hq[0] * hq[0] + hq[1] * hq[1]));
                const float hn = sqrtf(hx * hx + hz * hz);
                if (hn > 1e-3f) viewFwd = (s.v[0] * hx + s.v[2] * hz) / (hn * s.speed);
            }
        }
        // D-079 (owner: "fist motions aren't triggering that good"): a punch only had to lead with the controller's pointing
        // direction like a weapon swing (along > 0.3) - hooks (sideways) and uppercuts (up) failed it. Bare / Rage: any
        // direction but back toward the body (the retraction, along < punch_along -0.3)
        static const float punchAlong = config::GetFloat("punch_along", -0.3f);
        const float alongMin = fists && !aiming ? punchAlong : 0.3f;
        // (D-093 rule reverted - owner: "revert the swings as they were")
        const bool swingGate = s.armed && now >= s.cooldownUntil && s.speed > minSpeed && s.path > minTravel &&
                               (aimThrow ? viewFwd > 0.6f : (s.along > alongMin || downward)) && (!fists || fistR || aiming);
        if (swingGate && !aiming && throwQuiet) {
            s.armed = false;  // (the motion is used up: it does not fire once the quiet time is over)
            s.cooldownUntil = now + rightCool;
            static int quietLogs = 0;
            if (quietLogs++ < 40) Log("vrmap: right swing right after aiming / a throw - not an attack (throw_quiet_ms)");
        } else if (swingGate && !aimThrow && TooVertical(s, fists && !aiming)) {
            static int vertLogs = 0;
            if (vertLogs++ < 40)
                Log("vrmap: right hand moving mostly up / down (vy %.2f of %.2f m/s) - no punch", s.v[1], s.speed);
        } else if (swingGate && !aimThrow && s.Returning(now, returnMs)) {
            static int retLogs = 0;
            if (retLogs++ < 40)
                Log("vrmap: right hand coming back %llu ms after its swing (speed %.2f) - not an attack",
                    (unsigned long long)(now - s.firedAt), s.speed);
        } else if (swingGate) {
            // D-148: by strength (not aimed): the chop rule is replaced; a trigger-held swing stays heavy (not the axe, D-086)
            const bool byStrength = Strength().on && !aimThrow && !aiming;
            const bool chop = !byStrength && !aimThrow && s.speed > minSpeed * 1.35f && downward && s.path > minTravel * 1.25f;
            // D-062 heavy: axe / Blades = trigger held + swing (or a chop), Rage = trigger held + punch, bare = never
            // (the bare-hand heavy is the kick on the trigger itself)
            // (swingrules SwingHeavy: that rule, and never with the Blade of Olympus - not even aimed)
            const bool heavy = swingrules::SwingHeavy(mode, hk, aimThrow, aiming, chop, trigR);
            // D-067 / D-075 spam: short cooldowns (was 900 / 450 ms); the gate fast-forwards a playing held attack
            // D-084: light 300 ms (was 150; swing_cooldown_ms)
            s.cooldownUntil = now + (aimThrow ? 250 : heavy ? 300 : rightCool);
            s.armed = false;
            s.Fired(now);
            bool pended = false;
            if (!aiming && weapon && shield) {
                // D-062: with a weapon and the shield up, runic attacks come from the buttons only
            } else if (aiming) {  // throws and aimed attacks: pressed at once (D-028 timing), not gated
                if (aimThrow) {
                    throwFiredAt = now;
                    if (g_pend.at) { Log("vrmap: %s dropped - the throw", g_pend.what); g_pend = Pending{}; }
                    g_sendUntil = 0;  // (an attack press still held goes too)
                    g_lastSentAt = 0;
                }
                static const bool throwNeedsAim = config::GetFloat("throw_needs_game_aim", 1.f) > 0.5f;
                if (aimThrow && (axeInHand || spearInHand) && throwNeedsAim && GameWalksWithoutAim()) {
                    // the game is not aiming: its R1 would be a light attack - the throw waits for the game's aim
                    g_throwWaitAt = now;
                    s.button = 0;
                    s.pressUntil = 0;
                    Log("vrmap: aimed throw held back - the game is not aiming ('%s'); L2 pressed again, the throw follows "
                        "its aim", fp::FpAnimName());
                } else {
                    if (aimThrow && axeInHand) fp::ThrowStart();
                    else if (aimThrow && bladesDrawn) fp::BladeThrowStart();  // D-063
                    s.button = heavy ? 0 : XINPUT_GAMEPAD_RIGHT_SHOULDER;
                    s.pressUntil = now + 90;
                }
            } else if (byStrength && !heavy) {
                s.pend = true;
                s.pendAt = now;
                s.pendPeak = s.speed;
                s.pendThr = noAxeHeavy ? 1e9f : fists ? Strength().fist : Strength().weapon;  // (D-086: never heavy)
                const bool bash = mode == Mode::Bare && shield;
                s.pendLight = bash ? "shield bash (left grip + swing)" : fists ? "light punch" : "light swing";
                s.pendHeavy = bash ? "shield + heavy (left grip + hard swing)" : fists ? "heavy punch (hard)" : "heavy swing (hard)";
                pended = true;
                ResolveStrength(s, 1, now, rightCool);  // already past the heavy speed: at once
            } else if (!heavy && (axeInHand || spearInHand) && g_aimPulling && !swingWait) {
                swingWait = true;  // (above: the throw or the light swing)
                swingWaitAt = now;
                swingLatchAt = 0;
            } else {
                QueueAttack(heavy ? 0 : XINPUT_GAMEPAD_RIGHT_SHOULDER, heavy, false,
                            heavy ? (chop ? "heavy swing (chop)" : "heavy swing (trigger)")
                                  : mode == Mode::Bare && shield ? "shield bash (left grip + swing)" : "light swing", now);
            }
            if (!pended) {
                ++(heavy ? g_heavy : g_swings);
                vr::XrHaptic(1, heavy ? 0.9f : 0.6f, heavy ? 0.09f : 0.05f);
            }
            if (g_swings + g_heavy <= 20 || aimThrow)
                Log("vrmap: swing speed=%.2f path=%.2f along=%.2f vy=%.2f fwd=%.2f trig=%d aimTrig=%.2f mode=%d shield=%d -> %s",
                    s.speed, s.path, s.along, s.v[1], viewFwd, (int)trigR, g_aimTrigger, (int)mode, (int)shield,
                    aimThrow ? (axeInHand ? "F1 aimed throw" : spearInHand ? "F1 aimed spear throw" : "F1 aimed Blades throw")
                    : pended ? "light or heavy by its peak"
                    : chop && heavy ? "heavy (chop)" : heavy ? "heavy (trigger)" : "light");
        }
    }
    ResolveStrength(s, 1, now, rightCool);  // D-148: decided at the swing's peak
    if (now < s.pressUntil) {
        if (s.button) g->wButtons |= s.button;
        else g->bRightTrigger = 255;
    }

    // ---- charge: trigger held with the hand above the head -> R2 held (released with the trigger or a down swing)
    // D-062: axe / Blades only (the bare-hand charge is not in F1), and only as a fresh attack (gate rule)
    static bool charging = false;
    if (!aiming && swingrules::ChargeAllowed(mode, hk) && !shield && trigR && s.aboveSince && now - s.aboveSince >= (ULONGLONG)chargeMs && !charging &&
        !fp::CombatBusy()) {
        charging = true;
        vr::XrHaptic(1, 0.4f, 0.12f);
        Log("vrmap: charge (trigger held overhead) -> R2 held");
    }
    if (charging && (!trigR || aiming || (s.speed > 2.0f && s.v[1] < -0.6f * s.speed))) {
        charging = false;
        Log("vrmap: charge released");
    }
    if (charging) g->bRightTrigger = 255;

    // ---- grind: fast back-and-forth waving -> R1 held while it lasts
    // D-062: off by default (holding R1 starts the game's special follow-ups; the owner wants single attacks only)
    static const int grindRev = (int)config::GetFloat("grind_reversals", 4.f);  // 3 = two quick normal swings
    static const bool grindOn = config::GetFloat("grind_f1", 0.f) > 0.5f;
    if (grindOn && !aiming && Reversals(s, now, 800) >= grindRev && s.speed > 1.2f) {
        if (now >= s.grindUntil) Log("vrmap: grind (waving) -> R1 held");
        s.grindUntil = now + 200;
    }
    if (now < s.grindUntil) g->wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;

    // ---- left hand: punches / swings while the axe is not in the hand (bare-handed, Blades, Rage)
    Swing& l = g_swingL;
    // D-068: bare-handed / in Rage a left punch needs the left fist and overrides the (delayed) shield; with a weapon the
    // left hand swings as before while the shield is down
    static const float punchAlongL = config::GetFloat("punch_along", -0.3f);
    // (the spear in the right hand, as the axe: the left hand does not attack; GoWR 2026-12-09: the Blade of Olympus too)
    const bool leftGate = !axeInHand && !rightOnly && !aiming && !throwQuiet && (fists ? fistL : !shield) && L.active && l.armed &&
                          now >= l.cooldownUntil &&
                          l.speed > swingSpeed * 0.85f && l.path > swingTravel * 0.6f &&
                          (l.along > (fists ? punchAlongL : 0.3f) || l.v[1] < -0.6f * l.speed) && !l.Returning(now, returnMs);
    if (leftGate && TooVertical(l, fists)) {
        static int vertLogsL = 0;
        if (vertLogsL++ < 40)
            Log("vrmap: left hand moving mostly up / down (vy %.2f of %.2f m/s) - no punch", l.v[1], l.speed);
    } else if (leftGate) {
        l.armed = false;
        l.cooldownUntil = now + lightCool;
        l.Fired(now);
        if (fists) g_lastLeftPunch = now;  // the shield stays down for this punch
        if (Strength().on) {  // D-148: light or heavy by the punch's peak speed
            l.pend = true;
            l.pendAt = now;
            l.pendPeak = l.speed;
            l.pendThr = noAxeHeavy ? 1e9f : fists ? Strength().fist : Strength().weapon;  // (D-086: never heavy)
            l.pendLight = "left punch / swing";
            l.pendHeavy = "left heavy punch / swing (hard)";
            ResolveStrength(l, 0, now, lightCool);
        } else {
            QueueAttack(XINPUT_GAMEPAD_RIGHT_SHOULDER, false, false, "left punch / swing", now);
            vr::XrHaptic(0, 0.6f, 0.05f);
            Log("vrmap: left punch/swing speed=%.2f path=%.2f -> R1", l.speed, l.path);
        }
    }
    ResolveStrength(l, 0, now, lightCool);  // D-148

    // ---- two-handed slam: both hands were above the head, now both going down fast together -> R2
    // D-062: with a weapon or in Rage (bare-handed the R2 is the kick, a button move)
    static ULONGLONG slamCool = 0;
    if (swingrules::SlamAllowed(mode, hk) && !aiming && now >= slamCool && R.active && L.active && s.lastAbove &&
        l.lastAbove && now - s.lastAbove < 600 && now - l.lastAbove < 600 && s.v[1] < -2.0f && l.v[1] < -2.0f) {
        slamCool = now + 1200;
        QueueAttack(0, true, false, "two-handed slam", now);
        s.cooldownUntil = now + 900;
        vr::XrHaptic(0, 0.9f, 0.1f);
        vr::XrHaptic(1, 0.9f, 0.1f);
        Log("vrmap: two-handed slam -> R2");
    }

    // ---- Spartan Rage "roar": both grips, both hands above the head for 0.8 s -> L3+R3
    static ULONGLONG roarUntil = 0, roarCool = 0;
    if (now >= roarCool && gripR && gripL && s.aboveSince && l.aboveSince && now - s.aboveSince >= 800 &&
        now - l.aboveSince >= 800) {
        roarCool = now + 3000;
        roarUntil = now + 150;
        vr::XrHaptic(0, 1.f, 0.2f);
        vr::XrHaptic(1, 1.f, 0.2f);
        Log("vrmap: rage roar (both fists overhead) -> L3+R3");
    }
    if (now < roarUntil) g->wButtons |= XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;

    // D-079 diagnostic: bare / Rage, a fast hand motion (peak > 1.8 m/s) that ended without a punch is logged with what
    // stopped it - to tune the punch motion from the owner's sessions
    if (fists && !aiming) {
        struct Miss { bool in = false, fired = false, fist = false, armed = false, cool = false, vert = false; float sp = 0, path = 0, along = 0; };
        static Miss miss[2];
        static int missLogs = 0;
        const Swing* sw[2] = {&l, &s};
        const bool fist[2] = {fistL, fistR};
        const float need = swingSpeed;
        for (int h = 0; h < 2; ++h) {
            Miss& m = miss[h];
            const Swing& w = *sw[h];
            if (w.speed > 1.8f) {
                if (!m.in) m = Miss{true};
                if (w.firedAt == now) m.fired = true;
                if (w.speed > m.sp) {
                    m.sp = w.speed; m.path = w.path; m.along = w.along;
                    m.fist = fist[h]; m.armed = w.armed || w.firedAt == now; m.cool = now < w.cooldownUntil;
                    m.vert = TooVertical(w, true);
                }
            } else if (m.in && w.speed < 1.0f) {
                if (!m.fired && missLogs < 20) {
                    ++missLogs;
                    const float speedNeed = h ? need : need * 0.85f, pathNeed = h ? swingTravel : swingTravel * 0.6f;
                    Log("vrmap: %s punch MISSED - peak %.2f m/s (need %.2f) path %.2f (need %.2f) along %.2f (need > %.2f)%s%s%s%s",
                        h ? "right" : "left", m.sp, speedNeed, m.path, pathNeed, m.along, punchAlongL,
                        m.fist ? "" : " | fingers not on the grip", m.armed ? "" : " | not re-armed", m.cool ? " | cooldown" : "",
                        m.vert ? " | mostly up / down (no punch)" : "");
                }
                m = Miss{};
            }
        }
    }
}
bool g_gripHeld[2] = {false, false};  // (declared extern above UpdateSwing)

// ---- over-the-shoulder grab = draw / put away the Leviathan axe (owner request): the right grip closing while the
// right hand is behind the head's face plane and above the chest (where the axe hangs). Draw = a short L2 tap (aiming
// raises the axe into the hand without attacking); put away = the sheathe button (gowvr.ini sheathe_button, XInput
// mask, default D-pad down). The drawn state is tracked here: a grab toggles it, an attack means drawn.
struct Draw { bool prevGrip = false, drawn = false; ULONGLONG pressUntil = 0, cooldownUntil = 0; WORD button = 0; BYTE trig = 0; };

// The game's action -> pad button table (STATIC, decompile input_002.c sub_14073fa40 / sub_1407519c0): action names at
// 0x140e0fd10 (0 Aim, 1 HeavyAttack, 2 Block, 3 LightAttack, 4 AxeRecall, 5 Interact, 6 Evade, 7 SonAction, 8 Map,
// 9 Sprint, 10 LockOn, 11 Pause, 12 ArrowType, 13 Sheathe, 14 QuickTurn, 15 Blades), the player's mapping as bytes at
// 0x142506658 + action (runtime, from the button settings), physical order L2 R2 L1 R1 Triangle Circle Cross Square
// Select L3 R3 Start Up Right Down Left. Returned as an XInput button mask, or a trigger (lt/rt) for L2/R2.
// GoWR (STATIC, decompile 2026-10-20): the controls (kC_* order: 0 UseWorld, 1 AltUseWorld, 2 Evade, 3 AxeRecall,
// 4 CompanionInteract, 5 Defend, 6 Aim, 7 LightAttack, 8 HeavyAttack, 9 Sprint, 10 PrimaryWeaponToggle, 11 Secondary-
// WeaponToggle, 12 TertiaryWeaponToggle, 13 QuickTurnDefault, 14 ToggleLockOn ...) -> the player's button per control:
// byte [0x145fd19b0] + 0x1189 + control (GetCurrentButtonForControl FUN_140afa6e0 -> FUN_140b06b00; 0x27 = none; with
// the "swap" flag ([+8] + 0x345) L3 <-> R3), buttons in the 2018 physical order (kPad*: L2 R2 L1 R1 Triangle Circle
// Cross Square Select L3 R3 Start Up Right Down Left). GoWR has no Sheathe action: 2018's actions map onto GoWR's
// controls - 13 Sheathe -> 10 PrimaryWeaponToggle (the axe), 4 AxeRecall -> 3, 15 Blades -> 11 SecondaryWeaponToggle.
int GowrControl(int action2018) {
    switch (action2018) {
    case 0: return 6;    // Aim
    case 1: return 8;    // HeavyAttack
    case 2: return 5;    // Block -> Defend
    case 3: return 7;    // LightAttack
    case 4: return 3;    // AxeRecall
    case 5: return 0;    // Interact -> UseWorld
    case 6: return 2;    // Evade
    case 7: return 4;    // SonAction -> CompanionInteract
    case 9: return 9;    // Sprint
    case 10: return 14;  // LockOn -> ToggleLockOn
    case 13: return 10;  // Sheathe -> PrimaryWeaponToggle
    case 14: return 13;  // QuickTurn -> QuickTurnDefault
    case 15: return 11;  // Blades -> SecondaryWeaponToggle
    case 16: return 12;  // GoWR: put away (unarmed) -> TertiaryWeaponToggle (LIVE flat 2026-10-20: D-pad Down / key 3 put
                         // the axe from the hand, joint 1210, back on the back, joint 1323; D-pad Right again kept it)
    default: return -1;
    }
}
int GowrButtonSeh(int control) {
    __try {
        uint8_t* in = *(uint8_t**)GameVa(0x145fd19b0ull);
        if (!in || control < 0 || control >= 63) return -1;
        int b = in[0x1189 + control];
        if (b == 0x27) return -1;
        uint8_t* o = *(uint8_t**)(in + 8);
        if (o && o[0x345]) b = b == 9 ? 10 : b == 10 ? 9 : b;
        return b;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int TableByte(int action2018) { return GowrButtonSeh(GowrControl(action2018)); }
const char* const kControlNames[15] = {"UseWorld", "AltUseWorld", "Evade", "AxeRecall", "CompanionInteract", "Defend",
                                       "Aim", "LightAttack", "HeavyAttack", "Sprint", "PrimaryWeaponToggle",
                                       "SecondaryWeaponToggle", "TertiaryWeaponToggle", "QuickTurnDefault", "ToggleLockOn"};
const char* const kPadNames[16] = {"L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square", "Select", "L3", "R3",
                                   "Start", "Up", "Right", "Down", "Left"};
WORD ActionButton(int action, BYTE* lt, BYTE* rt) {
    *lt = *rt = 0;
    int phys = TableByte(action);
    if (phys < 0) {  // GoWR: an unmapped control - the default layout's button
        static const int kDefault[17] = {-1, -1, -1, -1, 4, -1, -1, -1, -1, -1, -1, -1, -1, 13, 14, 15, 14};
        phys = action >= 0 && action < 17 ? kDefault[action] : -1;
        if (phys < 0) return 0;
    }
    static const WORD kMask[16] = {0, 0, XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_Y,
        XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_LEFT_THUMB,
        XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_RIGHT,
        XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_LEFT};
    if (phys == 0) { *lt = 255; return 0; }
    if (phys == 1) { *rt = 255; return 0; }
    return phys < 16 ? kMask[phys] : 0;
}
Draw g_draw;
std::atomic<uint64_t> g_draws{0};

// Owner 2026-10-18: either hand draws either weapon - the SHOULDER decides: over the RIGHT shoulder = equip / put away
// the axe, over the LEFT shoulder = the Blades of Chaos. A draw needs the hand behind the head (OverShoulder); the side is
// which side of the head's middle the hand is on. The right grip still recalls the thrown axe - not while it reaches
// over the left shoulder for the Blades.
// D-043 / D-044: the Blades are the game's Blades action (default D-pad left), a toggle - pressed with the Blades in
// hand it puts them away (LIVE: Blades -> D-pad left -> Bare). The current weapon comes from the game
// (fp::CurrentWeapon, the hash GetCurrentWeapon compares), so nothing is guessed.
struct BladesDraw { ULONGLONG pressUntil = 0, cooldownUntil = 0; WORD button = 0; BYTE trig = 0; };
BladesDraw g_blades;
// GoWR owner 2026-11-28 ("to equip the spear press X on PSVR2 and idk what it is on xbox/meta quest"): the spear's control
// is TertiaryWeaponToggle (default D-pad down; STATIC r_lang_en.wad 22123 "Sheath or Unsheathe the weapon in the tertiary
// weapon slot, i.e. the Spear, to equip it or attack Bare-Handed", 21795 "Press [TertiaryWeaponButton] to equip the
// Draupnir Spear.") - a toggle spear <-> bare hands; before the spear is unlocked the same control sheathes (62816), which
// the axe / Blades put-away above uses (action 16). Pressed by ✕ (PS VR2) / A (Quest, Index, ...) held spear_hold_ms -
// VrGamepad below. Once the spear is unlocked that put-away equips the spear instead: g_putAwayAt watches it and presses
// once more (spear -> bare hands)
BladesDraw g_spear;
ULONGLONG g_putAwayAt = 0;
int g_putAwayFrom = 0;
// (the button: only when the game's own switch below is not possible)
void SpearTogglePad(ULONGLONG now, const char* why) {
    BYTE lt = 0, rt = 0;
    g_spear.button = ActionButton(16, &lt, &rt);  // action 16 = control 12 TertiaryWeaponToggle (GowrControl)
    g_spear.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
    g_spear.pressUntil = now + 200;
    Log("vrmap: %s -> the spear's button (TertiaryWeaponToggle: pad buttons 0x%04x, triggers %d; weapon was %d)", why,
        g_spear.button, g_spear.trig, fp::CurrentWeapon());
}
// GoWR owner 2026-11-29 ("read and decompile how the equip and disequip function works for spear yk i dont want touchpad
// sends"): the spear / bare hands by the game's OWN weapon-mode switch (fp/drawbody_gowr KratosWeaponMode -
// SCR_SetWeaponMode's FUN_1409c5d60 with the mode "Spear" / "Bare": it puts the axe / Blades away and draws the spear, or
// puts everything away, animated, as the game's own modes list it). The button only when the game answers "not possible"
// (or not within 1.9 s): fallback 1 the spear's button, 2 the axe's put-away button, 3 the Blades' put-away button
struct ModeReq { ULONGLONG checkAt = 0, giveUpAt = 0; int fallback = 0; char mode[16] = {}; };
ModeReq g_modeReq;
void ModeRequest(const char* mode, int fallback, ULONGLONG now, const char* why) {
    fp::KratosWeaponMode(mode);
    strncpy_s(g_modeReq.mode, mode, _TRUNCATE);
    g_modeReq.fallback = fallback;
    g_modeReq.checkAt = now + 120;
    g_modeReq.giveUpAt = now + 1900;
    Log("vrmap: %s -> the game's weapon mode '%s' (its own switch, no button; weapon was %d)", why, mode, fp::CurrentWeapon());
}
void SpearToggle(ULONGLONG now, const char* why) {
    static const bool fn = config::GetFloat("weapon_mode_function", 1.f) > 0.5f;
    if (fn) ModeRequest(fp::CurrentWeapon() == 3 ? "Bare" : "Spear", 1, now, why);
    else SpearTogglePad(now, why);
    g_spear.cooldownUntil = now + 900;
    if (g_swing.cooldownUntil < now + 700) g_swing.cooldownUntil = now + 700;  // (bringing the hand back is no attack)
    vr::XrHaptic(1, 0.6f, 0.08f);
}
bool g_prevGripL = false;
enum class Shoulder { None, Right, Left };
Shoulder ShoulderOf(const vr::HandState& H, float* behind, float* up) {
    float right = 0.f;
    if (!OverShoulder(H, behind, up, &right)) return Shoulder::None;
    return right >= 0.f ? Shoulder::Right : Shoulder::Left;
}
const char* HandName(int hand) { return hand == 1 ? "right" : "left"; }

void NoSwingAfterDraw(ULONGLONG now) {
    // bringing the hands forward from the back is not an attack / punch
    if (g_swing.cooldownUntil < now + 700) g_swing.cooldownUntil = now + 700;
    if (g_swingL.cooldownUntil < now + 900) g_swingL.cooldownUntil = now + 900;
}

void AxeToggle(int hand, float behind, float up, ULONGLONG now) {
    // the real state: is the axe on the hand (attachment check in fp/body.cpp)?
    g_draw.drawn = !fp::AxeInHand();
    BYTE lt = 0, rt = 0;
    // D-102 (owner: "when I reach over my back it needs to EQUIP the axe, not call it - the Blades equip very well"): with
    // the axe on the back the game's own Sheathe / draw binding (action 13, D-pad right) - LIVE harness 2026-10-04:
    // sheathed -> one press -> the axe drawn in the hand ~0.25 s later, the game's equip; the recall (action 4) only while
    // the Blades are out (it swaps them for the axe)
    // GoWR: the axe's weapon toggle draws it (from the back or instead of the Blades); a toggle again keeps it - put
    // away is the unarmed control (TertiaryWeaponToggle, GoWR action 16 here)
    const int action = g_draw.drawn ? 13 : 16;
    fp::AxeRequest(g_draw.drawn);
    // GoWR owner 2026-11-29 ("i dont want touchpad sends"): the put-away = the game's "Bare" weapon mode (its own switch);
    // the button (the spear's control - it equips the spear once that is unlocked, then pressed again) only as the fallback
    static const bool modeFn = config::GetFloat("weapon_mode_function", 1.f) > 0.5f;
    if (action == 16 && modeFn) {
        ModeRequest("Bare", 2, now, "the axe put away over the right shoulder");
    } else {
        if (action == 16) { g_putAwayAt = now; g_putAwayFrom = fp::CurrentWeapon(); }  // (spear unlocked: watched above)
        g_draw.button = ActionButton(action, &lt, &rt);
        g_draw.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
        Log("vrmap: %s -> game action %d = pad buttons 0x%04x triggers %d (table byte %d)",
            g_draw.drawn ? "draw" : "put away", action, g_draw.button, g_draw.trig, TableByte(action));
        g_draw.pressUntil = now + (g_draw.drawn ? 200 : 400);
    }
    g_draw.cooldownUntil = now + 900;
    NoSwingAfterDraw(now);
    ++g_draws;
    vr::XrHaptic(hand, 0.6f, 0.08f);
    Log("vrmap: %s hand over the right shoulder -> %s axe (behind %.2f m, up %.2f m)", HandName(hand),
        g_draw.drawn ? "draw" : "put away", behind, up);
}

void BladesToggle(int hand, float behind, float up, ULONGLONG now) {
    const int w = fp::CurrentWeapon();
    BYTE lt = 0, rt = 0;
    // GoWR owner 2026-11-29: the put-away = the game's "Bare" weapon mode, the button only as the fallback (AxeToggle)
    static const bool modeFn = config::GetFloat("weapon_mode_function", 1.f) > 0.5f;
    if (w == 2 && modeFn) {
        ModeRequest("Bare", 3, now, "the Blades put away over the left shoulder");
    } else {
        g_blades.button = ActionButton(w == 2 ? 16 : 15, &lt, &rt);  // GoWR: put away = the unarmed control
        if (w == 2) { g_putAwayAt = now; g_putAwayFrom = w; }       // (spear unlocked: watched in UpdateDraw)
        g_blades.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
        g_blades.pressUntil = now + 200;
    }
    g_blades.cooldownUntil = now + 900;
    NoSwingAfterDraw(now);
    vr::XrHaptic(hand, 0.6f, 0.08f);
    Log("vrmap: %s hand over the left shoulder -> %s the Blades (weapon was %d, pad buttons 0x%04x, behind %.2f m, up %.2f m)",
        HandName(hand), w == 2 ? "put away" : "draw", w, g_blades.button, behind, up);
}

// GoWR owner 2026-11-28 ("just like axe, with atreus you can equip and disequip bow with reach over the right shoulder"):
// Atreus' bow. The first try pressed his primary weapon control (action 13) / the sheathe control (16) and, 900 ms later
// not changed, the other one - the owner's 21:13 log: the draw never showed in time, so the second press SHEATHED it again
// ("unchanged (neither control did it)"). GoWR owner 2026-11-28 late ("you need to decompile how to equip and unequip the
// bow liek find the function not touchpad. you know the same way the axe equping works"): now the game's OWN functions -
// the visual-script nodes SCR_UseWeapon / SCR_StowWeapon (STATIC FUN_140a74f60 -> FUN_1409883e0 / FUN_140988970 on the
// creature's weapons, the bow found by name; fp/drawbody_gowr AtreusBowWeaponTick, run on the main thread). Only if that
// is not possible (no bow weapon found) the pad: one press of action 13 (no "other control"). Checked 2.5 s later, logged
struct BowToggleSt { BladesDraw press; ULONGLONG checkAt = 0, padAt = 0, giveUpAt = 0; bool want = false; int tries = 0; };
BowToggleSt g_bowT;
void BowPress(int action, ULONGLONG now, const char* why) {
    BYTE lt = 0, rt = 0;
    g_bowT.press.button = ActionButton(action, &lt, &rt);
    g_bowT.press.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
    g_bowT.press.pressUntil = now + 200;
    g_bowT.press.cooldownUntil = now + 900;
    Log("vrmap: Atreus' bow - %s: game action %d (pad buttons 0x%04x, triggers %d)", why, action, g_bowT.press.button,
        g_bowT.press.trig);
}
void BowRequest(bool draw, ULONGLONG now, const char* why) {
    g_bowT.want = draw;
    g_bowT.tries = 0;
    g_bowT.checkAt = now + 2500;
    g_bowT.padAt = now + 400;  // (the main thread's answer is in by then - unless he is busy, GoWR 2026-12-23: it waits)
    g_bowT.giveUpAt = now + (draw ? 2000 : 10400);
    fp::AtreusBowRequest(draw);
    Log("vrmap: Atreus' bow - %s (%s): the game's own weapon mode '%s' asked", draw ? "draw" : "put away", why, draw ? "Bow" : "Bare");
}
// in his hand: the game's own weapons when they could be read (drawbody AtreusBowGameDrawn), else where the bow hangs
bool BowDrawnNow() {
    const int gd = fp::AtreusBowGameDrawn();
    return gd >= 0 ? gd == 1 : fp::AtreusBowInHand();
}
void BowToggle(int hand, ULONGLONG now) {
    // GoWR owner 2026-11-29 ("make it so that the mod allows it to draw the bow and arrow even if they arent on the game
    // logic yet"): the VR bow is out / put away at once (drawn in the VR hand by drawbody from his back too); the game's
    // own draw / put-away follows
    // GoWR owner 2026-11-29 15:04 ("the right shoulder bow equip still doesnt work, but disequip works"; the log: after a
    // put-away "Atreus' bow - as the game has it (on his back)", yet every reach over the right shoulder put it away again -
    // 163.1 / 164.4 / 165.7 s - and "unchanged 2.5 s later (the game's weapons 1, on his hand 0)"; later "is DRAWN (the
    // game's weapons)" with the bow "as the game has it (on his back)"): the game's weapons list keeps the bow DRAWN while it
    // hangs on his back (its selected weapon, not the one in his hand), and the toggle believed it. Out = where the bow IS:
    // the VR bow out, or the bow in his hand (drawbody AtreusBowInHand: on a left-hand joint / at his left hand, or drawn in
    // the VR hand). gowrvr.ini bow_toggle_by_weapons 1 = the old rule (the game's weapons list first)
    static const bool byWeapons = config::GetFloat("bow_toggle_by_weapons", 0.f) > 0.5f;
    const bool out = fp::AtreusVrBowOut() || (byWeapons ? BowDrawnNow() : fp::AtreusBowInHand());
    {
        static int logs = 0;
        if (logs++ < 60)
            Log("vrmap: Atreus' bow over the right shoulder - it is %s (VR bow out %d, in his hand %d, the game's weapons %d) -> %s",
                out ? "OUT" : "on his back", fp::AtreusVrBowOut() ? 1 : 0, fp::AtreusBowInHand() ? 1 : 0, fp::AtreusBowGameDrawn(),
                out ? "put away" : "draw");
    }
    fp::AtreusVrBow(!out, "over the right shoulder");
    BowRequest(!out, now, "over the right shoulder");
    g_bowT.press.cooldownUntil = now + 1200;
    NoSwingAfterDraw(now);
    vr::XrHaptic(hand, 0.6f, 0.08f);
}
void BowToggleTick(XINPUT_GAMEPAD* g, ULONGLONG now) {
    if (g_bowT.padAt && now >= g_bowT.padAt) {
        const int res = fp::AtreusBowRequestResult();
        const bool waiting = res == 0 && now < g_bowT.giveUpAt;  // (an attack / a hit / a block first: no button into it)
        g_bowT.padAt = waiting ? now + 60 : 0;
        // the function was not possible (or the game thread never answered): the pad, once
        if (!waiting && res <= 0 && g_bowT.tries < 1) {
            ++g_bowT.tries;
            if (g_bowT.want) {
                // GoWR 2026-11-29: the draw - a short L2 (the game brings his bow out to aim). The primary weapon control
                // (action 13, D-pad right) did nothing for him: the owner's 00:50 log, "unchanged 2.5 s later" every time
                g_bowT.press.button = 0;
                g_bowT.press.trig = 1;
                g_bowT.press.pressUntil = now + 220;
                g_bowT.press.cooldownUntil = now + 900;
                Log("vrmap: Atreus' bow - the game's weapon function was not possible - a short L2 instead (the game draws "
                    "his bow to aim)");
            } else {
                BowPress(16, now, "the game's weapon function was not possible - the pad instead");
            }
        }
    }
    if (g_bowT.checkAt && now >= g_bowT.checkAt) {
        Log("vrmap: Atreus' bow %s 2.5 s later (the game's weapons %d, on his hand %d)",
            BowDrawnNow() == g_bowT.want ? (g_bowT.want ? "in his hand" : "put away") : "unchanged", fp::AtreusBowGameDrawn(),
            fp::AtreusBowInHand() ? 1 : 0);
        g_bowT.checkAt = 0;
    }
    if (now < g_bowT.press.pressUntil) {
        g->wButtons |= g_bowT.press.button;
        if (g_bowT.press.trig & 1) g->bLeftTrigger = 255;
        if (g_bowT.press.trig & 2) g->bRightTrigger = 255;
    }
}

// GoWR owner 2026-12-07 ("make a new holset for atreus for mask of guidance, make it the left hip of vr body in first person
// motion controls, make it say in language pack 'Reach over left hip and equip Mask of guidance'"): a grip at the left hip
// (AtLeftHip) as Atreus = the game's own Mask button - SecondaryWeaponToggle (control 11, default D-pad left), the button
// the game's hint names (STATIC r_lang_en 28295 "Press [SecondaryWeaponButton] to Equip the Mask"; wad_r_atreus00.dcb:
// envAtreusMaskEquip / _Fast -> envAtreusMaskEquipLoop -> envAtreusMaskUnequip / _Fast, SCR_UseWeapon on the weapon kind
// kWeaponAtreusMask, the hold by SCR_EnablePaperBoatIK; any attack drops it - envAtreusMaskUnequip_Fast on R1 / R2 / L1).
// A press while it is out puts it away (the game's toggle). Where the game has no Mask to give, the press does nothing.
// In the hand the Mask's weapon point JOMaskWeapon1 is carried by the drawn hand that holds it (drawbody step 4)
BladesDraw g_mask;
ULONGLONG g_maskCheckAt = 0;
void MaskToggle(int hand, float behind, float up, float right, ULONGLONG now) {
    BYTE lt = 0, rt = 0;
    g_mask.button = ActionButton(15, &lt, &rt);  // (2018 action 15 "Blades" = GoWR control 11 SecondaryWeaponToggle)
    g_mask.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
    g_mask.pressUntil = now + 200;
    g_mask.cooldownUntil = now + 900;
    g_maskCheckAt = now + 1500;
    NoSwingAfterDraw(now);
    vr::XrHaptic(hand, 0.6f, 0.08f);
    Log("vrmap: %s hand at the left hip -> Atreus' Mask: the game's SecondaryWeaponToggle (pad buttons 0x%04x, triggers %d; "
        "behind %.2f m, below the eyes %.2f m, right %.2f m)", HandName(hand), g_mask.button, g_mask.trig, behind, -up, right);
}

// a grip press behind the head: the shoulder it is over picks the weapon
void ShoulderGrab(const vr::HandState& H, int hand, ULONGLONG now) {
    // GoWR owner 2026-11-28 (Atreus playable): the over-the-shoulder draws are Kratos' axe and Blades; as Atreus the
    // RIGHT shoulder is his bow (BowToggle); the left shoulder is the quiver (an arrow - ArcheryTick)
    if (!fp::PlayerIsKratos()) {
        float hb = 0.f, hu = 0.f, hr = 0.f;  // GoWR owner 2026-12-07: the left hip is his Mask
        if (MaskHipOn() && AtLeftHip(H, &hb, &hu, &hr)) {
            if (now >= g_mask.cooldownUntil && !ArcheryBusy()) MaskToggle(hand, hb, hu, hr, now);
            return;
        }
        float behind = 0.f, up = 0.f;
        if (ShoulderOf(H, &behind, &up) == Shoulder::Right && now >= g_bowT.press.cooldownUntil && !ArcheryBusy())
            BowToggle(hand, now);
        return;
    }
    float behind = 0.f, up = 0.f;  // metres behind the face plane (horizontal) / above the eyes
    switch (ShoulderOf(H, &behind, &up)) {
    case Shoulder::Right:
        if (now >= g_draw.cooldownUntil) AxeToggle(hand, behind, up, now);
        break;
    case Shoulder::Left:
        if (now >= g_blades.cooldownUntil) BladesToggle(hand, behind, up, now);
        break;
    default: break;
    }
}

// GoWR owner 2026-11-29 ("also add haptics to holsters you know the left and right shoulder like a quick vibration to
// know"): a hand that reaches over a shoulder - into the zone where its grip draws / puts away (OverShoulder: behind the
// face plane, not below the chest; Kratos' axe right / Blades left, Atreus' bow right / quiver left) - gets one quick tick
// on that hand as it arrives, and again when it moves over to the other shoulder. Re-armed only once the hand is 4 cm
// back out of the zone (no buzz while it hovers at the edge), at most one tick per 250 ms. gowrvr.ini holster_haptic =
// the tick's strength (0.4; 0 = off). (GoW 2018 had none - new for GoWR)
struct HolsterFeel { int zone = 0; bool armed = true; ULONGLONG at = 0; };
HolsterFeel g_holsterFeel[2];
std::atomic<int> g_holsterTicks{0};
void HolsterHaptics(const vr::HandState& H, int hand, ULONGLONG now) {
    static const float amp = config::GetFloat("holster_haptic", 0.4f);
    HolsterFeel& f = g_holsterFeel[hand];
    if (amp <= 0.f || !H.active) {
        f.zone = 0;
        return;
    }
    float behind = 0.f, up = 0.f, right = 0.f;
    // GoWR owner 2026-12-07: Atreus' left hip (the Mask) is a holster too - the same tick as it arrives (zone 3)
    const bool hip = MaskHipOn() && AtLeftHip(H, &behind, &up, &right);
    if (!hip && !OverShoulder(H, &behind, &up, &right)) {
        if ((behind < -0.02f || up < -0.39f) && f.zone != 3) f.armed = true;  // (4 cm back out of the zone)
        if (f.zone == 3) f.armed = true;  // (out of the hip zone)
        f.zone = 0;
        return;
    }
    const int zone = hip ? 3 : right >= 0.f ? 1 : 2;  // 1 the right shoulder, 2 the left, 3 the left hip
    if ((f.armed || (f.zone && zone != f.zone)) && now - f.at > 250) {
        vr::XrHaptic(hand, fminf(amp, 1.f), 0.035f);
        f.at = now;
        if (g_holsterTicks.fetch_add(1) < 8)
            Log("vrmap: the %s hand reached %s - a holster tick (holster_haptic %.2f; behind %.2f m, up %.2f m)",
                HandName(hand), zone == 3 ? "the left hip (Atreus' Mask)" : zone == 1 ? "over the right shoulder" : "over the left shoulder",
                amp, behind, up);
    }
    f.zone = zone;
    f.armed = false;
}

void UpdateDraw(const vr::HandState& R, const vr::HandState& L, bool gripHeld, bool gripHeldL, XINPUT_GAMEPAD* g,
                ULONGLONG now) {
    HolsterHaptics(R, 1, now);
    HolsterHaptics(L, 0, now);
    const bool edge = gripHeld && !g_draw.prevGrip;
    g_draw.prevGrip = gripHeld;
    const bool edgeL = gripHeldL && !g_prevGripL;
    g_prevGripL = gripHeldL;
    if (edge) {
        float rb = 0.f, ru = 0.f;
        if (fp::AxeThrown() && ShoulderOf(R, &rb, &ru) != Shoulder::Left) {
            if (now >= g_draw.cooldownUntil) {
                // owner: with the axe thrown, the right grip calls it back (same as the left controller's recall button)
                BYTE lt = 0, rt = 0;
                fp::AxeRequest(true);
                g_draw.button = ActionButton(4, &lt, &rt);
                g_draw.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
                g_draw.pressUntil = now + 200;
                g_draw.cooldownUntil = now + 600;
                vr::XrHaptic(1, 0.5f, 0.06f);
                Log("vrmap: right grip with the axe thrown -> recall (pad buttons 0x%04x)", g_draw.button);
            }
        } else {
            ShoulderGrab(R, 1, now);
        }
    }
    if (edgeL) ShoulderGrab(L, 0, now);
    if (now < g_draw.pressUntil) {
        g->wButtons |= g_draw.button;
        if (g_draw.trig & 1) g->bLeftTrigger = 255;
        if (g_draw.trig & 2) g->bRightTrigger = 255;
    }
    if (now < g_blades.pressUntil) {
        g->wButtons |= g_blades.button;
        if (g_blades.trig & 1) g->bLeftTrigger = 255;
        if (g_blades.trig & 2) g->bRightTrigger = 255;
    }
    if (now < g_mask.pressUntil) {  // GoWR owner 2026-12-07: Atreus' Mask (MaskToggle)
        g->wButtons |= g_mask.button;
        if (g_mask.trig & 1) g->bLeftTrigger = 255;
        if (g_mask.trig & 2) g->bRightTrigger = 255;
    }
    if (g_maskCheckAt && now >= g_maskCheckAt) {
        g_maskCheckAt = 0;
        const char* a = fp::FpAnimName();
        Log("vrmap: Atreus' Mask 1.5 s after the left-hip press - his move '%s'%s", a ? a : "",
            a && strstr(a, "MaskEquip") ? " (the Mask is in his hand)" : a && strstr(a, "MaskUnequip") ? " (put away)"
                                                                     : " (no Mask move: none to take here, or put away)");
    }
    // GoWR owner 2026-11-29: the game's weapon-mode switch asked (ModeRequest) - its answer; the button only on "not possible"
    if (g_modeReq.checkAt && now >= g_modeReq.checkAt) {
        const int r = fp::KratosWeaponModeResult();
        if (r > 0) {
            g_modeReq.checkAt = 0;
        } else if (r == 0 && now < g_modeReq.giveUpAt) {
            g_modeReq.checkAt = now + 60;  // (waiting: an attack / a hit first)
        } else {
            g_modeReq.checkAt = 0;
            BYTE lt = 0, rt = 0;
            if (g_modeReq.fallback == 1) {
                SpearTogglePad(now, "the game's weapon-mode switch was not possible");
            } else if (g_modeReq.fallback == 2) {
                g_putAwayAt = now;
                g_putAwayFrom = fp::CurrentWeapon();
                g_draw.button = ActionButton(16, &lt, &rt);
                g_draw.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
                g_draw.pressUntil = now + 400;
                Log("vrmap: the game's weapon-mode switch was not possible -> the axe's put-away button (pad buttons 0x%04x)", g_draw.button);
            } else if (g_modeReq.fallback == 3) {
                g_putAwayAt = now;
                g_putAwayFrom = 2;
                g_blades.button = ActionButton(16, &lt, &rt);
                g_blades.trig = (BYTE)((lt ? 1 : 0) | (rt ? 2 : 0));
                g_blades.pressUntil = now + 200;
                Log("vrmap: the game's weapon-mode switch was not possible -> the Blades' put-away button (pad buttons 0x%04x)", g_blades.button);
            }
        }
    }
    // a put-away that gave the spear (it is unlocked: the tertiary button equips it): pressed again - bare hands
    if (g_putAwayAt) {
        if (now - g_putAwayAt > 1500) {
            g_putAwayAt = 0;
        } else if (now - g_putAwayAt > 250 && fp::CurrentWeapon() == 3 && g_putAwayFrom != 3 && now >= g_spear.cooldownUntil) {
            g_putAwayAt = 0;
            SpearToggle(now, "the put-away equipped the spear (unlocked: the tertiary button is the spear's) - pressed again "
                             "for bare hands");
        }
    }
    if (now < g_spear.pressUntil) {
        g->wButtons |= g_spear.button;
        if (g_spear.trig & 1) g->bLeftTrigger = 255;
        if (g_spear.trig & 2) g->bRightTrigger = 255;
    }
    BowToggleTick(g, now);  // Atreus' bow (draw / put away and its check)
}
// D-043: hand behind the head's face plane and not below the chest - the over-shoulder grab zone, for either hand
bool OverShoulder(const vr::HandState& H, float* behindOut, float* upOut, float* rightOut) {
    if (!H.gripValid) return false;
    vr::EyeViews v = vr::XrLatestViews();
    if (!v.valid) return false;
    float head[3], d[3];
    for (int i = 0; i < 3; ++i) head[i] = 0.5f * (v.pose[0].p[i] + v.pose[1].p[i]);
    for (int i = 0; i < 3; ++i) d[i] = H.grip.p[i] - head[i];
    const float* q = v.pose[0].q;
    float fx = -2.f * (q[0] * q[2] + q[3] * q[1]), fz = -(1.f - 2.f * (q[0] * q[0] + q[1] * q[1]));
    const float n = sqrtf(fx * fx + fz * fz);
    if (n < 1e-3f) return false;
    fx /= n; fz /= n;
    const float behind = -(d[0] * fx + d[2] * fz), up = d[1];
    if (behindOut) *behindOut = behind;
    if (upOut) *upOut = up;
    if (rightOut) *rightOut = d[0] * -fz + d[2] * fx;  // to the head's right (its forward turned 90 deg)
    return behind > 0.02f && up > -0.35f;
}

uint64_t g_lastSerial = 0;
ULONGLONG g_lastSerialTick = 0;

SHORT Axis(float v) { return (SHORT)lrintf((v > 1.f ? 1.f : v < -1.f ? -1.f : v) * 32767.f); }

// radial deadzone, rescaled, angle preserved, magnitude clamped to 1
void Stick(const float* in, float dz, SHORT* x, SHORT* y) {
    float r = sqrtf(in[0] * in[0] + in[1] * in[1]);
    if (r <= dz) { *x = *y = 0; return; }
    float s = fminf((r - dz) / (1.f - dz), 1.f) / r;
    *x = Axis(in[0] * s);
    *y = Axis(in[1] * s);
}

BYTE Trigger(float v, float threshold) {
    if (v <= threshold) return 0;
    return (BYTE)lrintf(fminf((v - threshold) / (1.f - threshold), 1.f) * 255.f);
}

// GoW 2018 D-311: the left hand held at the left side of the head (the compass shown in Compass "Head" mode); written by
// VrGamepad, read by the compass tick (stereo/rvseam.cpp CompassTick)
std::atomic<bool> g_hudPeek{false};
bool g_headSwitchB = false;  // D-252: the right B press that switched first person (kept from the game until released)
std::atomic<ULONGLONG> g_hudPeekAt{0};

}  // namespace

// GoW 2018 D-307 / D-308 (fp/manual_gowr): a grip held on that controller (the same hysteresis as the gestures, 0.55 / 0.40)
bool GripHeld(int h) { return h >= 0 && h < 2 && g_gripHeld[h]; }

// only while the controller mapping keeps running (a paused headset / VR off never leaves the compass forced on)
bool LeftHandAtHead() { return g_hudPeek.load() && GetTickCount64() - g_hudPeekAt.load() < 300; }

// GoWR owner 2026-11-28 (Atreus' bow, Longbow-like; input/archery.h has the rules and Valve's numbers): gameplay first
// person with motion controls, as Atreus - the arrow hand (the left; bow_hand 0: the right) takes an arrow over the LEFT
// shoulder with its TRIGGER (owner 2026-11-29), nocks it near the bow hand (the string at rest, no aim), draws back (the
// string follows; the game's aim only from 90 % of the drawn string, its aim on the arrow's line - stereo BowAimOverride)
// and lets go of the trigger to shoot (R1); without an arrow the trigger at the string pulls the string itself (no aim,
// no shot). Longbow's haptics on both hands. Logged on every change ("vrmap: archery ...")
// the hand relative to the head: metres behind the face plane, above the eyes, to the head's right (false: no head / grip)
bool HeadRel(const vr::HandState& H, float* behind, float* up, float* right) {
    *behind = *up = *right = 0.f;
    if (!H.gripValid) return false;
    vr::EyeViews v = vr::XrLatestViews();
    if (!v.valid) return false;
    float head[3], d[3];
    for (int i = 0; i < 3; ++i) head[i] = 0.5f * (v.pose[0].p[i] + v.pose[1].p[i]);
    for (int i = 0; i < 3; ++i) d[i] = H.grip.p[i] - head[i];
    const float* q = v.pose[0].q;
    float fx = -2.f * (q[0] * q[2] + q[3] * q[1]), fz = -(1.f - 2.f * (q[0] * q[0] + q[1] * q[1]));
    const float n = sqrtf(fx * fx + fz * fz);
    if (n < 1e-3f) return false;
    fx /= n; fz /= n;
    *behind = -(d[0] * fx + d[2] * fz);
    *up = d[1];
    *right = d[0] * -fz + d[2] * fx;
    return true;
}
// the archery state for the drawn bow / arrow (fp/drawbody_gowr: the string, the arrow object), any thread
std::atomic<int> g_archVisState{0};
std::atomic<long long> g_archVisRelAt{0};
std::atomic<float> g_archVisRelPull{0.f};
bool ArcheryVisual(int* state, double* msSinceRelease, float* releasePull) {
    *state = g_archVisState.load();
    const long long at = g_archVisRelAt.load();
    *msSinceRelease = at ? (double)((long long)GetTickCount64() - at) : -1.0;
    *releasePull = g_archVisRelPull.load();
    return true;
}
void ArcheryTick(const vr::HandState& R, const vr::HandState& L, XINPUT_GAMEPAD* g, ULONGLONG now) {
    static const archery::Params P = [] {
        archery::Params p;
        p.nockDist = config::GetFloat("archery_nock_dist", p.nockDist);
        p.nockHeight = config::GetFloat("archery_nock_height", p.nockHeight);
        p.minPull = config::GetFloat("archery_min_pull", p.minPull);
        p.maxPull = config::GetFloat("archery_max_pull", p.maxPull);
        p.aimAt = config::GetFloat("archery_aim_at", p.aimAt);       // (owner 2026-11-29: "once im like 90 pulled")
        p.aimOff = fminf(config::GetFloat("archery_aim_off", p.aimOff), p.aimAt - 0.02f);
        p.charge = config::GetFloat("archery_charge", 1.f) > 0.5f;   // (owner 2026-11-30 14:00: the charge by holding the draw)
        p.runicByGrip = config::GetFloat("archery_runic_grip", 1.f) > 0.5f &&
                        config::GetFloat("archery_runic_button", 1.f) > 0.5f;  // (16:30: the right trigger = R2; 0 = R1 only)
        return p;
    }();
    static const float holdOn = config::GetFloat("arrow_trigger_on", 0.55f), holdOff = config::GetFloat("arrow_trigger_off", 0.35f);
    const int bh = BowHand();
    const vr::HandState& B = bh ? R : L;
    const vr::HandState& A = bh ? L : R;
    archery::In in;
    in.ms = (double)now;
    // (GoWR owner 2026-11-28 late: "the left and right shoulder for bow and arrows dont work" - the owner's 21:13 log has
    // no archery line at all: this needed the bow already in his hand, and the right-shoulder draw never worked. Now an
    // arrow can be taken whenever Atreus is played, and a taken arrow asks for the bow too - the game's SCR_UseWeapon)
    in.enabled = ArcheryOn() && fp::FpMode() == 1 && !fp::PlayerIsKratos() && !fp::CombatHeroCaught();
    in.bowActive = B.active && B.gripValid;
    in.arrowActive = A.active && A.gripValid;
    in.bowPos = V3{B.grip.p[0], B.grip.p[1], B.grip.p[2]};
    in.arrowPos = V3{A.grip.p[0], A.grip.p[1], A.grip.p[2]};
    // GoWR owner 2026-11-29 ("you grab with trigger from left shoulder (not grip cuz thats the shield button) the arrow";
    // "once i release trigger it will shoot from bow"): the arrow hand's TRIGGER holds the arrow (or the string), with a
    // hysteresis (arrow_trigger_on 0.55 / _off 0.35: a finger resting on the PS VR2 trigger reads ~0.25)
    static bool hold = false;
    const float tv = A.active ? A.trigger : 0.f;
    hold = hold ? tv > holdOff : tv > holdOn;
    in.arrowHold = hold;
    // GoWR owner 2026-11-30 14:45 / 15:00: the runic arrow (R2) chosen by a button pressed at any moment from the arrow taken
    // until the draw reaches the aim point (first "the grip on left hand", then "make it right grip button"). 2026-11-30
    // 16:30 (owner: "can you switch 'right grip button' to 'right trigger button'? for the charge arrows"): the RIGHT
    // TRIGGER - the bow hand's (bow_hand 1; the arrow / string hand's trigger draws), free while an arrow is in the hand
    // (swings are off while archery is busy). Hysteresis as the arrow's trigger (arrow_trigger_on / _off: a finger resting
    // on the PS VR2 trigger reads ~0.25). gowrvr.ini archery_runic_button 1 = the bow hand's trigger (default), 2 = the right
    // grip button (the 15:00 rule: PS VR2 R1; Quest the grip squeezed fully; Index its force), 3 = the left grip button,
    // 0 = always R1 (archery_runic_grip 0, the 15:00 key, still turns it off)
    static const int runicBtn = [] {
        if (config::GetFloat("archery_runic_grip", 1.f) < 0.5f) return 0;
        const int v = (int)lrintf(config::GetFloat("archery_runic_button", 1.f));
        return v >= 0 && v <= 3 ? v : 1;
    }();
    const int runicHand = runicBtn == 1 ? bh : runicBtn == 2 ? 1 : runicBtn == 3 ? 0 : -1;  // (-1: off)
    const vr::HandState& G = runicHand == 0 ? L : R;
    bool runicDown = false;
    float gv = 0.f;
    if (runicBtn == 1) {
        static bool trig = false;
        gv = G.active ? G.trigger : 0.f;
        trig = G.active && (trig ? gv > holdOff : gv > holdOn);
        runicDown = trig;
    } else if (runicHand >= 0) {
        static bool fullSqueeze = false;
        static const float fullSq = config::GetFloat("shield_squeeze_nofingers", 0.9f);
        gv = G.active ? G.squeeze : 0.f;
        fullSqueeze = gv > (fullSqueeze ? fullSq - 0.15f : fullSq);
        runicDown = G.active && (g_noFingers.load() ? fullSqueeze : g_gripHeld[runicHand]);
    }
    const bool gripButton = runicDown;
    const char* runicName = runicBtn == 1 ? (bh ? "right trigger" : "left trigger") : runicBtn == 2 ? "right grip button"
                            : runicBtn == 3 ? "left grip button" : "(off)";
    in.runicHold = gripButton;
    // (GoWR 2026-12-23: the string can only be taken on the bow he SEES in his hand. The game's weapons counted too - by the
    // wrong weapon (his bare hands), so "drawn" nearly always: a trigger pull near the other hand took the string of the bow
    // on his back, and the bow came out again after a put-away)
    in.bowInHand = fp::AtreusBowInHand() || fp::AtreusVrBowOut();
    in.gameBowReady = fp::AtreusBowGameInHand() || fp::AtreusBowGameDrawn() == 1;
    // (the drawn string's own pull of the last copy - the 90 % aim point is the string's 90 % the player sees)
    in.visualPull = fp::AtreusBowVisualPull();
    // GoWR owner 2026-11-30 ("the bow starts shaking ... just touching the string"): nocked / the string taken by the DRAWN
    // hand and the drawn string (the last copy), not the controllers' 0.28 m - his log had the drawn arrow 0.17 .. 0.39 m
    // from the string when the controllers said "nocked"
    in.visualNock = fp::AtreusBowVisualNock();
    in.visualString = fp::AtreusBowVisualString();
    // ("make it so that i can spam the bow shooting"): R1 as soon as the game is SEEN aiming - his primary animation BowAim*
    // (BowAimIdle / BowAimTurnOnSpot* / BowAimShot ...; his 30 Nov log: 11 ms after L2 every time), not 160 ms after L2
    // (GoWR 2026-11-30 14:00: with R1 held the game charges - BowChargeShotEnter[Runic], then BowAimIdleCharged[Runic]: still
    // its aim, and the charged one)
    {
        const char* an = fp::FpAnimName();
        in.gameAimKnown = true;
        in.gameAiming = an && (_strnicmp(an, "BowAim", 6) == 0 || _strnicmp(an, "BowChargeShot", 13) == 0);
        in.gameCharged = an && _strnicmp(an, "BowAimIdleCharged", 17) == 0;
    }
    // GoWR owner 2026-11-30 23:00 ("when i get under 80 percent it will shoot"): the charge by the move of the game's action
    // (the animation name above is the walking layer's - no log ever had "CHARGED"), and whether the way out is in his data
    in.arrowTrigger = A.active ? tv : -1.f;
    {
        bool charge = false, charged = false, exit = false;
        in.gameActionKnown = fp::AtreusCharge(&charge, &charged, &exit);
        in.gameCharge = charge;
        in.chargeExit = exit;
        if (in.gameActionKnown) in.gameCharged = charged;
    }
    // the quiver: the arrow hand behind the head on its LEFT side - a little more forgiving than the weapon draws (behind
    // the face plane by -4 cm or more, not lower than 30 cm under the eyes, left of the head's middle)
    float behind = 0.f, up = 0.f, right = 0.f;
    const bool headOk = A.active && HeadRel(A, &behind, &up, &right);
    static const float qBehind = config::GetFloat("quiver_behind", -0.04f), qUp = config::GetFloat("quiver_up", -0.30f);
    in.arrowOverLeftShoulder = headOk && behind > qBehind && up > qUp && right < 0.f;
    {   // every press of the arrow hand's trigger as Atreus, with its numbers (the next log shows why an arrow / the string was
        // or was not taken)
        static bool prev = false;
        static int logs = 0;
        if (in.arrowHold && !prev && !fp::PlayerIsKratos() && g_arch.s == archery::Idle && logs++ < 60)
            Log("vrmap: archery - %s trigger pressed: behind the head %.2f m, up %.2f m, right %.2f m, %.2f m from the bow hand -> "
                "%s (enabled %d: F1 %d, motion controls %d, caught %d; bow in his hand %d)", bh ? "left" : "right", behind, up,
                right, Len(in.arrowPos - in.bowPos),
                in.arrowOverLeftShoulder ? "AT THE QUIVER (an arrow)"
                : in.bowInHand && archery::AtString(P, in, Len(in.arrowPos - in.bowPos), false)
                ? "AT THE STRING (no arrow: the string itself)"
                : headOk ? "neither at the quiver nor at the string" : "no head / grip pose",
                in.enabled ? 1 : 0, fp::FpMode() == 1 ? 1 : 0, fp::CombatMotionControls() ? 1 : 0, fp::CombatHeroCaught() ? 1 : 0,
                in.bowInHand ? 1 : 0);
        prev = in.arrowHold;
    }
    archery::Out o;
    const int before = g_arch.s;
    archery::Step(g_arch, in, P, &o);
    g_archVisState = g_arch.s;
    {   // the evidence for the next log: what the game did after a charge given up - its aim ended without a shot, or not
        static ULONGLONG upAt = 0;
        static int logs = 0;
        unsigned long long mv = 0;
        const bool known = fp::CombatActionMove(&mv);
        if (o.event == 15) upAt = now;
        if (upAt && o.event != 15) {
            const bool shot = fp::fastshots::IsShot(mv);
            if (known && (shot || !fp::chargeexit::IsCharge(mv))) {
                if (logs++ < 60)
                    Log("vrmap: archery - %llu ms after the charge was given up the game's action is %016llx: %s", now - upAt, mv,
                        shot ? "A SHOT LEFT - the way out was not taken" : mv == 0 ? "none, its aim ended - no shot" : "another - no shot");
                upAt = 0;
            } else if (now - upAt > 1000) {
                if (logs++ < 60)
                    Log("vrmap: archery - 1 s after the charge was given up the game is still in it (%016llx, known %d)", mv, known ? 1 : 0);
                upAt = 0;
            }
        }
    }
    {   // the runic choice (15:00): the grip button pressed while an arrow is in the hand, before the aim point - once per arrow
        static bool seenPrev = false;
        static int logs = 0;
        if (g_arch.runicSeen && !seenPrev && g_arch.s != archery::Idle && logs++ < 100)
            Log("vrmap: archery - the %s pressed before the aim point (%s, draw %.0f%%) -> this arrow is RUNIC (R2 "
                "for its charge and shot)", runicName, archery::StateName(g_arch.s), o.draw * 100.f);
        seenPrev = g_arch.runicSeen;
    }
    if (o.event == 5 || o.event == 12) { g_archVisRelAt = (long long)now; g_archVisRelPull = g_arch.releasePull; }
    // an arrow / the string taken: the VR bow out at once (GoWR owner 2026-11-29: "when getting the arrow from left
    // shoulder it just wouldnt show up in my hand" - it is drawn in the VR hand from his back too), and with the game's bow
    // on his back the game's SCR_UseWeapon (as the right shoulder)
    if (o.event == 1 || o.event == 11) fp::AtreusVrBow(true, o.event == 1 ? "an arrow taken" : "the string taken");
    if ((o.event == 1 || o.event == 3) && fp::AtreusBowGameDrawn() != 1 && (!g_bowT.checkAt || !g_bowT.want))
        BowRequest(true, now, o.event == 1 ? "an arrow taken" : "an arrow nocked");
    if (o.aim) g->bLeftTrigger = 255;
    if (o.fire) {
        if (o.runic) g->bRightTrigger = 255;   // (14:45: the runic charge / shot - R2)
        else g->wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    }
    g_archAimOut = o.aim || o.fire;  // (LeftTriggerIsAim)
    // GoWR owner 2026-11-30 ("when i shoot from the bow, the arrow should not go where the bow is oriented, just leave the
    // arrow trajectory when i shoot to game logic yk"): the game's reticle ray is no longer turned onto the drawn arrow's line
    // (stereo/rvseam.cpp BowAimOverride) - the shot flies where the game aims. gowrvr.ini bow_aim_override 1 = the 28 Nov rule
    static const bool aimOverride = config::GetFloat("bow_aim_override", 0.f) > 0.5f;
    const float dir[3] = {o.aimDir.x, o.aimDir.y, o.aimDir.z};
    stereo::BowAimOverride(aimOverride && o.aimDirValid, dir);
    if (o.hapticBow > 0.f) vr::XrHaptic(bh, o.hapticBow, 0.025f);
    if (o.hapticArrow > 0.f) vr::XrHaptic(bh ? 0 : 1, o.hapticArrow, 0.025f);
    if (o.event || before != g_arch.s) {
        static int logs = 0;
        static const char* kEv[17] = {"", "an arrow taken over the left shoulder", "the arrow let go (not nocked)",
                                      "nocked on the bow - the string at rest, no aim", "drawing - the string follows (no aim yet)",
                                      "let go while aiming - SHOT (R1)", "let go before the aim point - no shot, the arrow back",
                                      "relaxed to the rest", "cancelled", "drawn past the aim point - the game aims (L2)",
                                      "eased below the aim point - the game's aim off",
                                      "the string taken WITHOUT an arrow (no aim, no shot)",
                                      "the string let go without an arrow - it snaps back, nothing shot",
                                      "CHARGING - R1 held while the string is held drawn", "CHARGED - the game's charged aim",
                                      "eased below the aim point - the charge given up: L2 and the shot button let go together (no shot)",
                                      "eased below the aim point - the way out is not in the game's data: both buttons stay held (no shot)"};
        if (logs++ < 400)
            Log("vrmap: archery %s -> %s (draw %.0f%%, string %.3f m, hands %.2f m apart, the drawn arrow %.2f m from the string's "
                "nock, the drawn hand %.2f m from the string, trigger %.2f, runic: %s %.2f (%s%s), shots waiting %d, %s %s, "
                "the game %s - '%s')",
                o.event > 0 && o.event < 17 ? kEv[o.event] : "", archery::StateName(g_arch.s), o.draw * 100.f, o.pull,
                Len(in.arrowPos - in.bowPos), in.visualNock, in.visualString, tv, runicName, gv,
                gripButton ? "HELD" : "up", g_arch.runicSeen ? ", pressed since the arrow was taken" : "", o.pending,
                o.fire || o.charging ? (o.runic ? "R2 (runic)" : "R1") : (g_arch.runicNext ? "R2 (runic, next)" : "R1 / R2"),
                o.charging ? "HELD (charging)" : o.fire ? "down" : "up", in.gameCharged ? "aims CHARGED" : in.gameAiming ? "aims" : "does not aim",
                fp::FpAnimName() ? fp::FpAnimName() : "");
    }
}

bool VrGamepad(XINPUT_GAMEPAD* g) {
    fp::PromptTextTick();  // GoW 2018 D-312: the equip prompts' wording (first person + motion controls), also while VR is off
    if (!g_on.load()) return false;
    // GoW 2018 D-318 (v0.3.0; owner 2018: "make it mandatory they get through these windows"): while a welcome window is up
    // the controllers only point at it (vr/panel_gowr.cpp) - the game gets nothing from them, and no grip is left held
    // (GoWR 2026-12-23: the windows now close over the game's menus too - the trigger pull that closed the last one is not the
    // game's until it is let go, as Enter / A / Cross already were)
    static bool welcomeTrigger[2] = {false, false};
    if (vr::WelcomeActive()) {
        g_gripHeld[0] = g_gripHeld[1] = g_shieldGrip = false;
        welcomeTrigger[0] = welcomeTrigger[1] = true;
        return false;
    }
    vr::InputSnapshot s = vr::XrInput();
    for (int h = 0; h < 2; ++h) {
        if (s.hand[h].trigger < 0.2f) welcomeTrigger[h] = false;
        else if (welcomeTrigger[h]) s.hand[h].trigger = 0.f;
    }
    ULONGLONG now = GetTickCount64();
    const bool fresh = s.serial != g_lastSerial;
    if (fresh) { g_lastSerial = s.serial; g_lastSerialTick = now; }
    if (!s.focused || now - g_lastSerialTick > 250) {  // stale or not focused: neutral, and forget held grips
        g_gripHeld[0] = g_gripHeld[1] = g_shieldGrip = false;
        return false;
    }
    *g = XINPUT_GAMEPAD{};
    const vr::HandState& L = s.hand[0];
    const vr::HandState& R = s.hand[1];
    // D-079 (owner: "press both thumbsticks -> F1 mode, hold them -> F3 mode, as on/off switches"): both stick clicks
    // together - released before stick_combo_hold_ms (700) toggles gameplay first person (F1), held that long toggles
    // cutscene first person (F3). While the combo is down neither click reaches the game (no sprint, no lock-on / D-pad,
    // no L3+R3 Spartan Rage); it ends when both are up. A lone left click (sprint) waits 60 ms for the right one, and a
    // shorter click is sent afterwards as a 100 ms pulse, so the combo never taps sprint.
    // D-094 (owner: "when Spartan Rage is ready (L3+R3), pressing both thumbsticks must not turn me into F1"): with the
    // Rage meter full (hero meter "Blood", fp::CombatRageReady) or in Rage (L3+R3 = leave it) the combo is the game's
    // L3+R3 for as long as both are down - no F1 / F3 toggle
    // D-097 (owner: "make the two thumbsticks not activate F1 and F3 anymore"): both stick clicks are the game's L3+R3
    // (Spartan Rage in / out) for as long as both are down; the combo still keeps either click from being a sprint,
    // a lock-on, a D-pad chord or a Blade flip. F1 / F3 moved to the right trigger near the head (below)
    static bool combo = false, comboRage = false;
    static ULONGLONG lClickSince = 0, l3PulseUntil = 0;
    static bool lClickSent = false;
    const bool lc = L.active && L.stickClick, rc = R.active && R.stickClick;
    {
        if (lc && rc) {
            if (!combo) {
                combo = true;
                comboRage = true;
                float rv = -1.f, rm = -1.f;
                const bool meter = fp::CombatRageMeter(&rv, &rm);
                Log("vrmap: both sticks down -> L3+R3 to the game (Rage meter %s %.1f / %.1f, in Rage %d)", meter ? "read" : "NOT read",
                    rv, rm, (int)fp::CombatInRage());
            }
        } else if (combo && !lc && !rc) {
            combo = false;
            comboRage = false;
        }
        // D-087 (owner: "press a thumbstick: Kratos flips that Blade and holds it upside down - left stick only the left
        // Blade"): F1 with the Blades - a lone left click (not the combo) with the stick resting flips the left Blade on
        // release; the click still reaches the game as before (a sprint needs the stick pushed anyway)
        static bool lClickCombo = false, lClickMoved = false;
        if (lc) {
            if (!lClickSince) { lClickSince = now; lClickSent = false; lClickCombo = false; lClickMoved = false; }
            if (fmaxf(fabsf(L.stick[0]), fabsf(L.stick[1])) > 0.3f) lClickMoved = true;
        } else {
            if (lClickSince && !lClickSent && !combo) l3PulseUntil = now + 100;  // a quick sprint click
            if (lClickSince && !lClickCombo && !lClickMoved && fp::FpMode() == 1 && fp::CombatMotionControls() && CurMode() == Mode::Blades) {
                fp::ArmsBladeFlip(0);
                vr::XrHaptic(0, 0.4f, 0.04f);
            }
            lClickSince = 0;
        }
        if (combo) { lClickSent = true; lClickCombo = true; }  // this click belongs to the combo: never a sprint / flip
    }
    // D-252 (owner: "make switching between first and third person one click of the top-right button near your head - the
    // O button on PSVR2 - walking: press once and it switches; in a cutscene: press once and it switches"; replaces D-097's
    // right trigger at the head - release F1 / hold F3): the right controller's upper face button (PS VR2 O, Meta / Index
    // B) pressed while the right hand is at the head (within head_zone_m 0.25 m of the eyes, not more than 0.10 m behind
    // the face plane - the over-shoulder grab zone is further back - between 0.25 m below and 0.10 m above the eyes)
    // toggles first person for what is playing: in a cutscene / scripted scene F3 (cutscene first person), otherwise F1
    // (gameplay first person). That press never reaches the game (no dodge) until the button is released
    {
        static bool bDown = false;
        static const float zone = config::GetFloat("head_zone_m", 0.25f);
        const bool bNow = R.active && R.b;
        if (bNow && !bDown && R.gripValid) {
            vr::EyeViews v = vr::XrLatestViews();
            if (v.valid) {
                float d[3];
                for (int i = 0; i < 3; ++i) d[i] = R.grip.p[i] - 0.5f * (v.pose[0].p[i] + v.pose[1].p[i]);
                const float* q = v.pose[0].q;
                float fx = -2.f * (q[0] * q[2] + q[3] * q[1]), fz = -(1.f - 2.f * (q[0] * q[0] + q[1] * q[1]));
                const float fn = sqrtf(fx * fx + fz * fz);
                if (fn > 1e-3f) {
                    fx /= fn; fz /= fn;
                    const float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    const float behind = -(d[0] * fx + d[2] * fz), up = d[1];
                    // GoWR owner log 2026-11-03 (Thor fight, csThorTransitionPhase2_MjolnirResist - a scene where the game
                    // asks for Circle again and again): the presses with the hand near the head flipped cutscene first
                    // person six times in 4 s. A press within head_switch_gap_ms (1200) of the last one at the head is
                    // mashing for the game: it goes to the game, and the switch the first press made is undone once
                    static const ULONGLONG gap = (ULONGLONG)fmaxf(config::GetFloat("head_switch_gap_ms", 1200.f), 0.f);
                    static ULONGLONG lastPress = 0;
                    static int lastKind = 0;  // 1 cutscene, 2 walking: the switch the last press made (0 none / undone)
                    const bool inZone = dist < zone && behind < 0.10f && up > -0.25f && up < 0.10f;
                    const bool mash = inZone && gap && lastPress && now - lastPress < gap;
                    if (inZone) lastPress = now;
                    if (mash) {
                        if (lastKind == 1) fp::SetCutsceneFP(!fp::CutsceneFP());
                        if (lastKind == 2) fp::SetGameplayFP(!fp::GameplayFP());
                        if (lastKind)
                            Log("vrmap: B pressed again at the head within %llu ms - button presses for the game, the first person "
                                "switch undone (first person %s %s; anim '%s')", (unsigned long long)gap,
                                lastKind == 1 ? "in cutscenes" : "(walking)",
                                (lastKind == 1 ? fp::CutsceneFP() : fp::GameplayFP()) ? "ON" : "off", fp::FpAnimName());
                        lastKind = 0;
                    } else if (inZone) {
                        g_headSwitchB = true;
                        lastKind = fp::SceneAnimating() ? 1 : 2;
                    }
                    if (inZone && !mash) {
                        if (fp::SceneAnimating()) {
                            fp::SetCutsceneFP(!fp::CutsceneFP());
                            Log("vrmap: B at the head (cutscene) -> first person in cutscenes %s (D-252)", fp::CutsceneFP() ? "ON" : "off");
                        } else {
                            fp::SetGameplayFP(!fp::GameplayFP());
                            Log("vrmap: B at the head -> first person (walking) %s (D-252)", fp::GameplayFP() ? "ON" : "off");
                        }
                        vr::XrHaptic(1, 0.6f, 0.06f);
                    }
                }
            }
        }
        if (!bNow) g_headSwitchB = false;
        bDown = bNow;
    }
    // D-218 (owner: "when I move my left hand to my head and hold it there, show my health, Spartan Rage and runic
    // bars"): the left hand within head_peek_m (0.22 m) of the eyes - in front of / beside the head (not more than 0.10 m
    // behind the face plane: the over-shoulder Blades grab is further back), between 0.30 m below and 0.15 m above
    // the eyes - for head_peek_ms (250) shows the combat HUD until it leaves (0.05 m hysteresis). No button involved;
    // the hand's buttons still reach the game. A light buzz on the left controller when the bars come up
    // D-262 (owner: "the health HUD rule shouldn't apply outside first person - it's supposed to be just for the first
    // person modes"; "not visible during combat"): only in first person (gameplay F1 / cutscene F3); not while the left
    // grip is squeezed (the shield - a block raises the hand in front of the face) and not more than head_peek_front_m
    // (0.15) in front of the eyes; the zone reaches higher (0.30 m above the eyes, head_peek_m 0.25) for a hand hovering
    // over the head
    // GoW 2018 D-311 (v0.2.9; owner 2018: "a VR settings option Compass (first person) Always / Head: with Head the compass
    // only shows as long as you hold the left hand near the left side of your head; remove the head based UI code but keep
    // the left side of the head for this"): the combat HUD peek is gone; the zone is now only the LEFT side - the hand at
    // least head_peek_side_m (0.02) left of the eyes' middle - and only in gameplay first person with Compass = Head
    // (gowrvr.ini compass_fp 1)
    {
        static const float zone = config::GetFloat("head_peek_m", 0.25f);
        static const float front = config::GetFloat("head_peek_front_m", 0.15f);
        static const float side = config::GetFloat("head_peek_side_m", 0.02f);
        static const ULONGLONG dwell = (ULONGLONG)config::GetFloat("head_peek_ms", 250.f);
        static ULONGLONG since = 0;
        bool in = false;
        float dist = 0.f;
        const int fpm = fp::FpMode();
        const bool compassHead = config::GetFloat("compass_fp", 0.f) > 0.5f;
        if (L.gripValid && fpm == 1 && compassHead && !g_gripHeld[0]) {
            vr::EyeViews v = vr::XrLatestViews();
            if (v.valid) {
                float d[3];
                for (int i = 0; i < 3; ++i) d[i] = L.grip.p[i] - 0.5f * (v.pose[0].p[i] + v.pose[1].p[i]);
                const float* q = v.pose[0].q;
                float fx = -2.f * (q[0] * q[2] + q[3] * q[1]), fz = -(1.f - 2.f * (q[0] * q[0] + q[1] * q[1]));
                const float fn = sqrtf(fx * fx + fz * fz);
                if (fn > 1e-3f) {
                    fx /= fn; fz /= fn;
                    dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    const float behind = -(d[0] * fx + d[2] * fz), up = d[1];
                    const float lateral = -d[0] * fz + d[2] * fx;  // + to the head's right (forward x up)
                    const float lim = g_hudPeek.load() ? zone + 0.05f : zone;
                    in = dist < lim && behind < 0.10f && behind > -front && up > -0.30f && up < 0.30f && lateral < -side;
                }
            }
        }
        if (!in) since = 0;
        else if (!since) since = now;
        const bool peek = in && now - since >= dwell;
        g_hudPeekAt = now;
        if (peek != g_hudPeek.load()) {
            g_hudPeek = peek;
            if (peek) vr::XrHaptic(0, 0.25f, 0.03f);
            Log("vrmap: left hand %s the left side of the head (%.2f m) - compass %s (D-311)", peek ? "held at" : "away from",
                dist, peek ? "shown" : "hidden");
        }
    }
    // D-097: scenes that ask for plain button presses (the ogre ride, doors / chests, cranks, combat-sync scenes ...)
    // D-164 (owner: "on the flat cinema screen - loading / options - I can't press R1"): in F1 the grip / trigger are
    // swing gestures, not R1 / R2; the 2D screen (pause, options, loading) takes plain buttons like the plain-button scenes
    // (grip = R1 / L1, trigger = R2, no gestures)
    const bool plainScene = fp::FpMode() == 1 && (fp::ContextPlainButtons() || stereo::R1Flat2DNow());
    // D-244 (owner: VR settings "Motion controls" On / Off): off, gameplay F1 takes the plain mapping too - grip = R1 /
    // L1 (block), trigger = R2, no swing / throw / grab gestures, no fists on Y, no Blade flips. Turning, walking toward
    // the view and the head / chord gestures are not motion controls and stay (they use plainScene)
    const bool motion = fp::CombatMotionControls();
    const bool plain = plainScene || (fp::FpMode() == 1 && !motion);
    // GoWR owner 2026-11-28 (a swing during the log vault clipped Kratos through the ground): no swing gestures, attack
    // presses or queued attacks while a traversal jump / vault plays (combat_gowr ContextNoAttack) - as outside F1 below
    const bool travNoAttack = fp::FpMode() == 1 && !plain && fp::ContextNoAttack();
    {
        static bool travWas = false;
        static int travLogs = 0;
        if (travNoAttack && !travWas && travLogs++ < 100)
            Log("vrmap: traversal move ('%s') - no swings / attacks until it ends%s", fp::FpAnimName(),
                g_pend.at ? " (a queued attack dropped)" : "");
        travWas = travNoAttack;
    }
    // GoW 2018 D-305 (v0.2.9; a Valve Index player: "the grips are too sensitive - the whole handle is the grip; the Meta
    // Quest / PS VR2 have a grip button"): the Index's grip is now its squeeze FORCE (vr/xr.cpp) - resting fingers read 0
    // like a PS VR2 grip button that is touched but not pressed, so the Index takes the PS VR2 setup (finger sensing for
    // the fists, a press for grip actions). A force press counts past index_grip_on (0.35), lets go below index_grip_off
    // (0.20)
    static const float idxOn = config::GetFloat("index_grip_on", 0.35f), idxOff = config::GetFloat("index_grip_off", 0.20f);
    for (int h = 0; h < 2; ++h) {  // grip hysteresis: press above 0.55, release below 0.40
        float q = s.hand[h].squeeze;
        const float on = s.hand[h].squeezeForce ? idxOn : 0.55f, off = s.hand[h].squeezeForce ? idxOff : 0.40f;
        g_gripHeld[h] = s.hand[h].active && (g_gripHeld[h] ? q > off : q > on);
    }
    if (!g_gripHeld[0]) g_gripLSince = 0;
    else if (!g_gripLSince) g_gripLSince = now;
    // D-293: "no finger sensing" (Meta Quest, D-240) = neither hand's fingers read for finger_lost_ms (5 s). The interaction
    // profile can't tell (PS VR2 on SteamVR reports oculus/touch_controller too) and one frame without data must not count:
    // PS VR2 / Index drop single frames (D-038), which would flip the Y latch or drop a held shield there
    static const ULONGLONG fingerLost = (ULONGLONG)config::GetFloat("finger_lost_ms", 5000.f);
    static ULONGLONG fingersAt = 0;
    if (L.fingersValid || R.fingersValid) fingersAt = now;
    g_noFingers = !fingersAt || now - fingersAt > fingerLost;
    // D-293 (owner: "for Meta Quest: you have to fully squeeze the left grip for the shield to open"): without finger
    // sensing the shield needs shield_squeeze_nofingers (0.9) and drops 0.15 below it. Other controllers: as g_gripHeld.
    // Only the shield - the over-shoulder weapon grab keeps the normal grip
    {
        static const float full = config::GetFloat("shield_squeeze_nofingers", 0.9f);
        const float q = s.hand[0].squeeze;
        g_shieldGrip = !g_noFingers.load() ? g_gripHeld[0] : s.hand[0].active && q > (g_shieldGrip ? full - 0.15f : full);
    }
    g_fistsClosed = g_fistsOn.load() && g_noFingers.load() && fp::FpMode() == 1 && (CurMode() == Mode::Bare || CurMode() == Mode::Rage);
    // D-204 (owner: "after throwing the axe a lot, the attack motion doesn't trigger attacks - I wait, unequip and equip
    // and then it usually works"; owner log: the axe caught and thrown again about every second from 861 s on, no aiming
    // in the game, the swings "-> F1 aimed throw" with the right trigger free): aiming was any left-trigger pull past
    // 0.25 - a finger resting on the (resisting) PSVR2 trigger reads that - so every swing was an aimed throw. Now one aim
    // state with hysteresis: on past aim_on 0.45, off below aim_off 0.30 - the game's L2, the aimed-trigger R2 rule and the
    // swing classifier all use it
    static const float aimOn = config::GetFloat("aim_on", 0.45f), aimOff = config::GetFloat("aim_off", 0.30f);
    static bool aimHeld = false;
    const bool aimWasHeld = aimHeld;
    {
        const float lt = L.active ? L.trigger : 0.f;
        if (!aimHeld && lt > aimOn) aimHeld = true;
        else if (aimHeld && lt < aimOff) aimHeld = false;
    }
    // D-286 (owner: "an option Aiming mode: Hold, Press - one press of L2 keeps aiming on, another press turns it off"):
    // VR settings "Aiming mode (left trigger)" (gowrvr.ini aim_toggle). Press: each pull of the left trigger (the same
    // hysteresis) turns aiming on / off and the game gets a full L2 meanwhile. Not on a 2D screen (menus, loading,
    // videos - the trigger is passed as held there) and not a pull that clicks the VR settings panel; a 2D screen or
    // a cutscene's start ends the aim
    static bool aimToggled = false, cinePrev = false;
    // GoWR owner 2026-12-26 (the cable ferry: L2 + R2 together haul it): there L2 is a button, not an aim - always as held (the
    // game's own ferry script switches its aim toggle off too: LuaHook_SetAimToggleOff)
    const bool aimPress = config::GetFloat("aim_toggle", 0.f) > 0.5f && !fp::OnCableFerry(), screen2D = stereo::R1Flat2DNow();
    {
        const bool cine = fp::InCinematic();
        if (!aimPress || screen2D || (cine && !cinePrev)) {
            if (aimToggled) Log("vrmap: aiming (press) off - %s (D-286)", !aimPress ? "Hold chosen / the cable ferry" : screen2D ? "a 2D screen" : "a cutscene");
            aimToggled = false;
        } else if (aimHeld && !aimWasHeld && L.active && !vr::PanelCapturesTrigger(0)) {
            aimToggled = !aimToggled;
            static int logs = 0;
            if (logs++ < 20) Log("vrmap: aiming (press) %s (D-286)", aimToggled ? "on" : "off");
        }
        cinePrev = cine;
    }
    const bool aimByPress = aimPress && !screen2D;
    // GoWR owner 2026-11-29 (Atreus' bow: "you grab with trigger from left shoulder ... the arrow"; "only actiavtes the
    // aiming mode once im like 90 pulled"): as Atreus in gameplay first person with motion controls the arrow hand's
    // trigger holds the arrow / the string (ArcheryTick) - it is no aim itself; the game's L2 comes from the archery alone
    // (drawn past the aim point, input/archery.h)
    const bool atreusArchery = ArcheryOn() && fp::FpMode() == 1 && !plain && !screen2D && !fp::PlayerIsKratos();
    g_leftTrigArch = atreusArchery;  // (LeftTriggerIsAim)
    g_leftTrigArchAt = now;
    const bool aimLatch = atreusArchery ? false : aimByPress ? aimToggled : aimHeld;
    g_aimTrigger = L.active ? L.trigger : 0.f;
    g_aimOut = aimLatch;
    {   // the trigger being pulled toward the aim: up 0.10 within 200 ms, or past aim_off without the latch
        static float hist[32] = {};
        static ULONGLONG histT[32] = {};
        static int hi = 0;
        hist[hi] = g_aimTrigger;
        histT[hi] = now;
        hi = (hi + 1) & 31;
        float lo = g_aimTrigger;
        for (int k = 0; k < 32; ++k)
            if (histT[k] && now - histT[k] <= 200) lo = fminf(lo, hist[k]);
        g_aimPulling = !aimLatch && L.active && (g_aimTrigger - lo >= 0.10f || g_aimTrigger >= aimOff);
    }
    if (L.active) {
        float ls[2] = {L.stick[0], L.stick[1]};
        // D-235 (owner: "in the settings flat screen the left stick's input is reversed - horizontal is vertical and
        // vertical is horizontal - PSVR2, and Quest 3 users too"): the rotation is set only while the first-person view is
        // built (mutate.cpp), so on a 2D screen (menus, settings) the LAST gameplay F1 value stayed - about 90 deg with
        // the head turned that way swapped the axes. Only in gameplay F1 and not on a 2D screen now
        const bool locoOn = fp::FpMode() == 1 && !stereo::R1Flat2DNow();
        if (float a = LocomotionYaw(); a != 0.f && locoOn) {  // forward = the view direction (first person)
            static const float sgn = 1.f;  // GoWR: fp_gowr applies loco_sign already
            float ca = cosf(a * sgn), sa = sinf(a * sgn);
            ls[0] = L.stick[0] * ca - L.stick[1] * sa;
            ls[1] = L.stick[0] * sa + L.stick[1] * ca;
        }
        Stick(ls, 0.15f, &g->sThumbLX, &g->sThumbLY);
        g->bLeftTrigger = !aimLatch ? 0 : aimByPress ? 255 : Trigger(L.trigger, 0.25f);  // aim (D-204: only while aiming; D-286)
        // (owner 2026-10-28, above GameWalksWithoutAim): the left trigger held while Kratos walks / runs without aiming
        // for 300 ms - the aim was taken while a move forbade it (a sprint) and the game wants a new press: L2 let go for
        // 60 ms, then pressed again (at most every 400 ms; the first 10 logged). gowrvr.ini aim_repress 0 = off
        {
            static const bool repressOn = config::GetFloat("aim_repress", 1.f) > 0.5f;
            static ULONGLONG aimSince = 0, offSince = 0, releaseUntil = 0, lastRepress = 0;
            static int repressLogs = 0;
            if (!aimLatch) { aimSince = offSince = 0; }
            else if (!aimSince) aimSince = now;
            const bool off = aimLatch && fp::FpMode() == 1 && GameWalksWithoutAim();
            if (!off) offSince = 0;
            else if (!offSince) offSince = now;
            if (repressOn && off && aimSince && now - aimSince >= 300 && now - offSince >= 300 && now - lastRepress >= 400) {
                lastRepress = now;
                releaseUntil = now + 60;
                if (repressLogs++ < 10)
                    Log("vrmap: left trigger held but the game walks without aiming ('%s') - L2 pressed again", fp::FpAnimName());
            }
            if (g_throwWaitAt && now - g_throwWaitAt < 80 && now - lastRepress >= 400) {  // (a held-back throw: at once)
                lastRepress = now;
                releaseUntil = now + 60;
            }
            if (now < releaseUntil) g->bLeftTrigger = 0;
            // the held-back throw: out as soon as the game aims (no locomotion without aim), dropped after 350 ms or when
            // the trigger is let go
            if (g_throwWaitAt) {
                if (!aimLatch) {
                    Log("vrmap: held-back throw dropped - the left trigger was let go");
                    g_throwWaitAt = 0;
                } else if (now >= releaseUntil && now - g_throwWaitAt >= 80 && !GameWalksWithoutAim()) {
                    Log("vrmap: held-back throw out after %llu ms - the game aims ('%s')", (unsigned long long)(now - g_throwWaitAt),
                        fp::FpAnimName());
                    g_throwWaitAt = 0;
                    if (fp::AxeInHand()) fp::ThrowStart();
                    g_throwPressUntil = now + 90;
                } else if (now - g_throwWaitAt > 350) {
                    Log("vrmap: held-back throw dropped - the game did not aim within 350 ms ('%s')", fp::FpAnimName());
                    g_throwWaitAt = 0;
                }
            }
            if (now < g_throwPressUntil) g->wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        }
        // shield; in F1 not while the left hand reaches over the shoulder for the Blades (D-043)
        // D-068: bare-handed / in Rage (F1) the shield waits a moment after the fist closes (see LeftShieldActive)
        // D-293: the full squeeze (g_shieldGrip) in third person too; on a 2D screen L1 is a menu button, not the shield
        if (fp::FpMode() == 1 && !plain ? LeftShieldActive(L, now, CurMode()) : screen2D ? g_gripHeld[0] : g_shieldGrip)
            g->wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
        if (L.a) g->wButtons |= XINPUT_GAMEPAD_X;                          // Atreus
        // D-240: bare-handed / in Rage without finger sensing, Y is the fists - not the game's Y (unless the axe is out
        // of the hand, thrown: then it recalls as always)
        // D-293: a press switches them on / off (was: held). Not in the plain-button scenes and on 2D screens (!plain): Y
        // is the game's Y there, and a press in a menu must not flip the fists unseen
        const bool yIsFists = !plain && config::GetFloat("fist_on_y", 1.f) > 0.5f && g_noFingers.load() &&
                              fp::FpMode() == 1 && (CurMode() == Mode::Bare || CurMode() == Mode::Rage) && !fp::AxeThrown();
        if (L.b && !yIsFists) g->wButtons |= XINPUT_GAMEPAD_Y;             // recall axe / triangle
        static bool lbPrev = false;
        if (L.b && !lbPrev) {
            fp::AxeRequest(true);                                          // a recall: the axe may land in the IK hand
            g_fistsBeforeY = g_fistsOn.load();                             // the all-four chord takes this press back
            if (yIsFists) {
                g_fistsOn = !g_fistsBeforeY;
                static int logs = 0;
                if (logs++ < 60) Log("vrmap: Y -> fists %s (D-293)", g_fistsOn.load() ? "on" : "off");
            }
        }
        lbPrev = L.b;
        // sprint (D-079: not while the both-sticks combo is down; a lone click after 60 ms or as a pulse, see above)
        if (lc && !combo && !lClickSent && now - lClickSince >= 60) lClickSent = true;
        if ((lc && !combo && lClickSent) || now < l3PulseUntil) g->wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
        if (L.trackpadForce > 0.6f) g->wButtons |= XINPUT_GAMEPAD_START;   // options
        if (L.menu) g->wButtons |= XINPUT_GAMEPAD_START;  // D-236: the controller's own menu button (Quest left) = Start / Options
    }
    if (R.active) {
        // F1 gameplay: smooth turning at turn_speed, or snap turning (turning.cpp; the VR settings panel)
        const bool f1Turn = fp::FpMode() == 1 && !plainScene;  // D-244: turning is not a motion control
        float rs[2] = {R.stick[0], R.stick[1]};
        if (f1Turn) rs[0] = TurnStickX(R.stick[0]);
        Stick(rs, 0.15f, &g->sThumbRX, &g->sThumbRY);
        if (fabsf(R.stick[0]) < 0.15f && fabsf(R.stick[1]) < 0.15f) {  // camera steering only while the player is off it
            g->sThumbRX = Axis(f1Turn ? CameraSteerX() : 0.f);  // the camera steer (fp_gowr ViewYawStep, 2018 CamSync)
            g->sThumbRY = Axis(f1Turn ? CameraSteerY() : 0.f);
        }
        // heavy attack: outside F1 the plain trigger; in F1 the trigger modifies swings (heavy) and charges overhead,
        // except while aiming (Freezing Throw / Burst = L2 + R2 directly)
        // D-097: in the plain-button scenes and with a throwable in the hand the trigger is R2 as well
        // GoWR owner 2026-12-09: never with the Blade of Olympus in first person with motion controls (no R2 - also not
        // L2 + R2 while aiming; swingrules TriggerAsR2)
        if (swingrules::TriggerAsR2(fp::FpMode() == 1, plain, fp::ContextThrowable(), aimLatch, travNoAttack,
                                    fp::CombatMotionControls(), CurMode(), HeavyKeysCfg()))
            g->bRightTrigger = Trigger(R.trigger, 0.25f);
        // F1: right grip = holding the axe, attacks come from physical swings (UpdateSwing). Outside F1 the mod is the
        // plain third-person game (owner, 2026-09-29): no gestures, the right grip is simply R1 (light attack).
        // D-097: the plain-button scenes too (the ogre ride's R1, mashing at doors / chests)
        if ((fp::FpMode() != 1 || plain) && g_gripHeld[1]) g->wButtons |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
        // GoWR owner 2026-11-28 ("to equip the spear press X on PSVR2 and idk what it is on xbox/meta quest button"): ✕ (PS
        // VR2) / A (Quest, Index, ...) - the right controller's lower face button - HELD spear_hold_ms (350) = the spear's
        // button (SpearToggle: equip the spear, or put it away when it is out); a shorter press stays the game's ✕ / A
        // (interact / jump), sent when it is let go (at least 100 ms). ✕ / A is also the game's interact and has held uses
        // (STATIC r_lang_en: "Hold [InteractButton] to grab STUNNED enemies" - the hold stun-grab option -, "... to
        // escape"), so only in gameplay first person with motion controls, as Kratos, not in the plain-button scenes, on
        // 2D screens or while he is hit / caught / in a sync move. gowrvr.ini spear_button 1 = held (default), 2 = a press
        // is the spear (✕ / A then never reaches the game in first person), 0 = off (✕ / A as before); spear_hold_ms
        {
            static const int spearBtn = (int)config::GetFloat("spear_button", 1.f);
            static const ULONGLONG spearHoldMs = (ULONGLONG)fmaxf(config::GetFloat("spear_hold_ms", 350.f), 150.f);
            static ULONGLONG aDown = 0, aPulseUntil = 0;
            static bool aUsed = false;
            // (GoWR 2026-12-09: not with the Blade of Olympus out - its Rage holds the weapon; ✕ / A stays the game's there)
            const bool spearCtx = spearBtn > 0 && fp::FpMode() == 1 && !plain && !screen2D && fp::CombatMotionControls() &&
                                  fp::PlayerIsKratos() && !fp::CombatHeroCaught() && CurMode() != Mode::Boo;
            if (!spearCtx) {
                if (R.a && !aUsed) g->wButtons |= XINPUT_GAMEPAD_A;  // interact / jump
                if (!R.a) aUsed = false;
                aDown = 0;
                if (now < aPulseUntil) g->wButtons |= XINPUT_GAMEPAD_A;
            } else if (spearBtn == 2) {
                if (R.a && !aDown) {
                    aDown = now;
                    if (now >= g_spear.cooldownUntil) SpearToggle(now, "cross / A pressed");
                }
                if (!R.a) aDown = 0;
            } else {
                if (R.a) {
                    if (!aDown) { aDown = now; aUsed = false; }
                    if (!aUsed && now - aDown >= spearHoldMs) {
                        aUsed = true;
                        if (now >= g_spear.cooldownUntil) SpearToggle(now, "cross / A held");
                    }
                } else {
                    if (aDown && !aUsed) aPulseUntil = now + 100;  // a tap: the game's ✕ / A (interact / jump)
                    aDown = 0;
                }
                if (now < aPulseUntil) g->wButtons |= XINPUT_GAMEPAD_A;
            }
        }
        if (R.b && !g_headSwitchB) g->wButtons |= XINPUT_GAMEPAD_B;       // dodge (D-252: not the head switch's press)
        if (R.trackpadForce > 0.6f) g->wButtons |= XINPUT_GAMEPAD_BACK;    // map
        // D-035 D-pad (every mode; motion controllers have none - owner: "how do I equip the blades?"): hold the right
        // stick click and push the right stick = D-pad in that direction. Game defaults (action table 0x142506658,
        // LIVE): Up = arrow type, Right = sheathe, Down = quick turn, Left = Blades. A click released without pushing
        // = R3 (lock on), sent on release.
        static bool chord = false, used = false;
        static ULONGLONG r3Until = 0;
        // GoW 2018 D-313 (v0.3.0; owner 2018: "some prompts ask for the touchpad and I can't press it - press the right stick
        // once and then move it in the touchpad's direction; it must not stop the turning"): a plain right stick click
        // (released without a D-pad push, i.e. the R3 tap) arms touch_window_ms (800); pushing the stick UP (> 0.7, mostly
        // vertical) within it = the touchpad (XInput View / Back - GoWR's touchpad prompts take View on a pad, as the
        // trackpad press above), held for as long as the stick stays up (at least 150 ms). Only the stick's up / down is
        // kept from the game meanwhile - sideways still turns.
        static ULONGLONG touchArmUntil = 0, touchSince = 0;
        static bool touchHeld = false;
        static const ULONGLONG touchWindowMs = (ULONGLONG)fmaxf(config::GetFloat("touch_window_ms", 800.f), 100.f);
        // D-205 (owner: "I couldn't do any attacks with my axe for ~10 s - I was swinging but nothing happened"; owner log:
        // "right stick click + push -> D-pad right (sheathe)" at 382.3 s, then 16 s of swings judged as open-hand punches,
        // 6 such chords in the session - 2 sheathes, 4 quick turns - all while turning): the chord took a click and a
        // push in either order, so pressing the stick down a little while turning with it fired the D-pad. Now the chord
        // needs the stick CENTRED when the click starts (then push while holding); a click that starts while the stick
        // is pushed is neither D-pad nor R3
        static bool fromCentre = false;
        if (combo) used = true;  // D-079: a click of the both-sticks combo is never R3 / D-pad
        if (R.stickClick) {
            if (!chord) {
                chord = true;
                used = combo;
                fromCentre = fmaxf(fabsf(R.stick[0]), fabsf(R.stick[1])) < 0.35f;
                if (!fromCentre) {
                    used = true;  // (no R3 on release either)
                    static int accLogs = 0;
                    if (accLogs++ < 20) Log("vrmap: right stick clicked while pushed (turning) - ignored, no D-pad / R3 (D-205)");
                }
            }
            const float x = R.stick[0], y = R.stick[1];
            if (!combo && fromCentre && fmaxf(fabsf(x), fabsf(y)) > 0.6f) {
                const WORD dp = fabsf(x) > fabsf(y) ? (x > 0.f ? XINPUT_GAMEPAD_DPAD_RIGHT : XINPUT_GAMEPAD_DPAD_LEFT)
                                                    : (y > 0.f ? XINPUT_GAMEPAD_DPAD_UP : XINPUT_GAMEPAD_DPAD_DOWN);
                if (!used) Log("vrmap: right stick click + push -> D-pad %s", dp == XINPUT_GAMEPAD_DPAD_LEFT ? "left (Blades)"
                    : dp == XINPUT_GAMEPAD_DPAD_RIGHT ? "right (sheathe)" : dp == XINPUT_GAMEPAD_DPAD_UP ? "up" : "down");
                used = true;
                g->wButtons |= dp;
            }
            if (fromCentre) g->sThumbRX = g->sThumbRY = 0;  // no turning while picking a direction (D-205: a deliberate chord only)
        } else if (chord) {
            chord = false;
            if (!used) {
                r3Until = now + 150;
                touchArmUntil = now + touchWindowMs;  // D-313: a push up right after this click = the touchpad
                fp::CombatFinisherPressed();  // D-080: a stun finisher must not meet an attack hold
                // D-087: F1 with the Blades - the plain right click (not the D-pad chord, not the combo) also flips the
                // right Blade; R3 still goes to the game (lock-on / finisher)
                if (fp::FpMode() == 1 && motion && CurMode() == Mode::Blades) {
                    fp::ArmsBladeFlip(1);
                    vr::XrHaptic(1, 0.4f, 0.04f);
                }
            }
        }
        if (now < r3Until) g->wButtons |= XINPUT_GAMEPAD_RIGHT_THUMB;     // lock on
        // D-313: click, then up = the touchpad
        {
            const float x = R.stick[0], y = R.stick[1];
            const bool upPush = y > 0.7f && y > 1.5f * fabsf(x);
            if (!touchHeld && !R.stickClick && now < touchArmUntil && upPush) {
                touchHeld = true;
                touchSince = now;
                touchArmUntil = 0;
                vr::XrHaptic(1, 0.4f, 0.04f);
                Log("vrmap: right stick click then up -> touchpad (View / Back) (D-313)");
            }
            if (touchHeld && y < 0.35f && now - touchSince >= 150) touchHeld = false;
            if (touchHeld) {
                g->wButtons |= XINPUT_GAMEPAD_BACK;
                g->sThumbRY = 0;  // the push is the touchpad, not the camera; sideways turning stays
            }
        }
    }
    if (combo && comboRage && lc && rc) g->wButtons |= XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;  // D-094
    // D-087: a flipped Blade goes back to the normal grip when the Blades are put away / switched (or F1 ends)
    if (fp::FpMode() != 1 || fp::CurrentWeapon() != 2) fp::ArmsBladeFlipReset();
    // motion gestures (swings, aimed throws, over-shoulder grab, grip recall) exist only in gameplay F1 (D-097: not in the
    // plain-button scenes, where the grip / trigger are R1 / R2)
    if (fp::FpMode() == 1 && !plain && !travNoAttack) {
        static bool bindingsLogged = false;
        if (!bindingsLogged) { bindingsLogged = true; LogBindings(); }
        UpdateSwing(R, L, g, now, fresh, aimLatch, g_gripHeld[1], g_gripHeld[0]);
        GateTick(g, now);
        ArcheryTick(R, L, g, now);  // GoWR owner 2026-11-28: Atreus' bow (Longbow-like)
        // the aimed throw plants Kratos (combat_gowr CombatThrowStill: the throw's time boost ran his walk 4x as far)
        if (fp::CombatThrowStill()) {
            static ULONGLONG told = 0;
            if ((g->sThumbLX || g->sThumbLY) && now - told > 5000) {
                told = now;
                Log("vrmap: aimed throw - the left stick let go until the throw is out (the boost no longer runs him forward)");
            }
            g->sThumbLX = g->sThumbLY = 0;
            g->wButtons &= ~XINPUT_GAMEPAD_LEFT_THUMB;
        }
        if (R.active || L.active) UpdateDraw(R, L, R.active && g_gripHeld[1], L.active && g_gripHeld[0], g, now);
    } else {
        // GoWR owner 2026-11-29: the Blades' Y twirl keeps one swing - its own finisher (TwirlSwingTick)
        const bool twirlSwing = fp::FpMode() == 1 && !plain && travNoAttack && TwirlSwingTick(R, g, now, fresh, aimLatch);
        g_prevGripL = g_gripHeld[0];
        g_blades.pressUntil = 0;
        g_pend = Pending{};  // D-062: no queued F1 attack survives leaving F1
        g_lastSentAt = 0;
        g_sendUntil = 0;
        if (!twirlSwing) g_swing.prevT = 0;  // no stale velocity when F1 comes back
        g_swingL.prevT = 0;
        g_draw.prevGrip = g_gripHeld[1];
        g_draw.pressUntil = 0;
    }
    // GoW 2018 D-307 / D-308: climbing / rowing by hand - the stick from the pulls / paddle strokes, the climb button for a
    // grip at an offered climb (the game's Evade button, as its climb prompt shows it), Y flips the paddle in the boat; the
    // grips are no R1 / L1 then
    if (fp::FpMode() == 1) {
        BYTE lt = 0, rt = 0;
        fp::ManualPad(s, g, ActionButton(6, &lt, &rt));
    }
    // D-162 (owner: "for the PlayStation and Xbox schemes: pressing all 4 buttons - A X Y B / cross square triangle circle -
    // triggers the Options button; the PSVR2 Sense controllers don't have it"): all four face buttons held = Options
    // (Start) for as long as they are; the face buttons themselves go nowhere from then until all four are released (no
    // jump / dodge / Atreus / recall from the chord). (The Index trackpad press stays Options too.)
    // Owner 2026-10-17: a TAP of the four opens the game menu (map, skills, inventory: View / touchpad), HOLDING them
    // (chord_hold_ms, 600) the screen the keyboard's Esc opens (owner: "when you hold it it goes to the screen when you
    // press Esc" - not Options' screen): Esc is posted to the game window, released 0.1 s later. The tap is sent when the
    // four are released, as a short press of View.
    {
        static bool chordOn = false, holdSent = false;
        static ULONGLONG chordSince = 0, pulseUntil = 0, escUpAt = 0;
        if (escUpAt && now >= escUpAt) {
            escUpAt = 0;
            PostKeyEdge(VK_ESCAPE, false);
        }
        static WORD pulse = 0;
        static const ULONGLONG holdMs = (ULONGLONG)fmaxf(config::GetFloat("chord_hold_ms", 600.f), 100.f);
        const bool all4 = L.active && R.active && L.a && L.b && R.a && R.b;
        // GoWR owner 2026-11-08 ("during the Thor fight there is a flat loading screen that was in the 3D environment").
        // Owner log: in csThorTransitionPhase1_AxeRecall (a scripted scene with button prompts) "all four face buttons
        // tapped -> Start", the game paused 145 ms later and the 2D screen showed the frozen 3D scene flat for 2 s. The
        // chord took four buttons that happened to be down together at any point, so pressing face buttons one after
        // another in a prompt scene could open the pause. Now the four must go DOWN within chord_window_ms (350) of
        // each other (a deliberate tap); otherwise they stay the game's buttons. chord_window_ms 0 = the old rule
        static const ULONGLONG chordWindow = (ULONGLONG)fmaxf(config::GetFloat("chord_window_ms", 350.f), 0.f);
        static ULONGLONG downAt[4] = {0, 0, 0, 0};
        static bool wasDown[4] = {false, false, false, false};
        static bool spreadTold = false;
        const bool down[4] = {L.active && L.a, L.active && L.b, R.active && R.a, R.active && R.b};
        for (int k = 0; k < 4; ++k) {
            if (down[k] && !wasDown[k]) downAt[k] = now;
            wasDown[k] = down[k];
        }
        bool deliberate = true;
        if (all4 && !chordOn && chordWindow) {
            ULONGLONG lo = downAt[0], hi = downAt[0];
            for (int k = 1; k < 4; ++k) {
                lo = downAt[k] < lo ? downAt[k] : lo;
                hi = downAt[k] > hi ? downAt[k] : hi;
            }
            deliberate = hi - lo <= chordWindow;
            static ULONGLONG lastRefused = 0;
            if (!deliberate && (!spreadTold || now - lastRefused > 5000)) {
                spreadTold = true;
                Log("vrmap: all four face buttons down, but pressed over %llu ms (more than chord_window_ms %llu) - not the "
                    "Options chord, the game's buttons (anim '%s')", (unsigned long long)(hi - lo), (unsigned long long)chordWindow,
                    fp::FpAnimName());
            }
            if (!deliberate) lastRefused = now;
        }
        static bool refusedHeld = false;  // (refused once: not again until one of the four is let go)
        if (!all4) refusedHeld = false;
        if (all4 && !chordOn && !deliberate) refusedHeld = true;
        if (all4 && !chordOn && !refusedHeld) {
            chordOn = true;
            g_fistsOn = g_fistsBeforeY;  // D-293: Y was part of the chord, not a press for the fists
            holdSent = false;
            chordSince = now;
        }
        if (chordOn) {
            if (!L.a && !L.b && !R.a && !R.b) {
                chordOn = false;
                if (!holdSent) {
                    // D-237 (owner: "tapping all four face buttons = the three-lines button (Start / Options), holding
                    // them = the game menu (map, skills, inventory)"): the tap is Start now (was View, 2026-10-17)
                    pulse = XINPUT_GAMEPAD_START;
                    pulseUntil = now + 120;
                    Log("vrmap: all four face buttons tapped -> Start / Options (the three-lines button)");
                }
            } else {
                g->wButtons &= (WORD)~(XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y);
                if (!holdSent && all4 && now - chordSince >= holdMs) {
                    holdSent = true;
                    // D-237: holding them is the game menu (View / touchpad) - the Esc screen it opened is gone
                    pulse = XINPUT_GAMEPAD_BACK;
                    pulseUntil = now + 150;
                    Log("vrmap: all four face buttons held -> the game menu (View / touchpad)");
                }
            }
        }
        if (now < pulseUntil) g->wButtons |= pulse;
    }
    // D-259 (owner, in the pause menu: "it's showing me to press arrows left and right but on VR controllers there is no
    // mapping for those - make sure it's fixed for all VR controllers, a quick fix of joysticks working as arrows"): on a
    // 2D screen (pause menu, settings, loading) a stick pushed past 0.6 is also that D-pad direction until it falls back
    // below 0.35 - the right stick all four ways, the left stick left / right (its up / down already moves the
    // selection). The sticks still go to the game as well
    {
        static WORD arrow[2] = {0, 0};
        const bool menu = stereo::R1Flat2DNow();
        const vr::HandState* hs[2] = {&L, &R};
        for (int h = 0; h < 2; ++h) {
            const vr::HandState& H = *hs[h];
            const float x = H.stick[0], y = H.stick[1];
            WORD dp = arrow[h];
            if (!menu || !H.active) dp = 0;
            else if (dp) {
                const float along = dp == XINPUT_GAMEPAD_DPAD_RIGHT ? x : dp == XINPUT_GAMEPAD_DPAD_LEFT ? -x
                                  : dp == XINPUT_GAMEPAD_DPAD_UP ? y : -y;
                if (along < 0.35f) dp = 0;
            }
            if (menu && H.active && !dp && fmaxf(fabsf(x), fabsf(y)) > 0.6f) {
                if (fabsf(x) > fabsf(y)) dp = x > 0.f ? XINPUT_GAMEPAD_DPAD_RIGHT : XINPUT_GAMEPAD_DPAD_LEFT;
                else if (h == 1) dp = y > 0.f ? XINPUT_GAMEPAD_DPAD_UP : XINPUT_GAMEPAD_DPAD_DOWN;
            }
            if (dp && dp != arrow[h]) {
                static int arrowLogs = 0;
                if (arrowLogs++ < 20)
                    Log("vrmap: menu - %s stick pushed -> D-pad %s (D-259)", h ? "right" : "left",
                        dp == XINPUT_GAMEPAD_DPAD_LEFT ? "left" : dp == XINPUT_GAMEPAD_DPAD_RIGHT ? "right"
                        : dp == XINPUT_GAMEPAD_DPAD_UP ? "up" : "down");
            }
            arrow[h] = dp;
            g->wButtons |= dp;
        }
    }
    // the VR settings panel: a hand pointing at it clicks with its trigger - not the game's L2 / R2 then
    if (vr::PanelCapturesTrigger(0)) g->bLeftTrigger = 0;
    if (vr::PanelCapturesTrigger(1)) g->bRightTrigger = 0;
    return true;
}

bool VrAiming() { return g_aimOut.load(); }
bool LeftTriggerIsAim() {
    const bool fresh = GetTickCount64() - g_leftTrigArchAt.load(std::memory_order_relaxed) < 300;
    if (!fresh || !g_leftTrigArch.load(std::memory_order_relaxed)) return true;
    return g_archAimOut.load(std::memory_order_relaxed);
}
bool FistsClosed() { return g_fistsClosed.load(); }

// the game's live button per control (`bindings`, and once at the first F1 frame): confirms GoWR's control order
void LogBindings() {
    char line[900];
    int len = sprintf_s(line, "vrmap: the game's buttons per control:");
    for (int c = 0; c < 15 && len < 820; ++c) {
        const int b = GowrButtonSeh(c);
        len += sprintf_s(line + len, sizeof(line) - len, " %s=%s", kControlNames[c], b >= 0 && b < 16 ? kPadNames[b] : b < 0 ? "-" : "?");
    }
    Log("%s", line);
}

void SetHeavyByStrength(bool on) {  // D-148 switch ("heavystrength on|off")
    g_heavyByStrength = on ? 1 : 0;
    config::SetFloat("heavy_by_strength", on ? 1.f : 0.f);
    Log("vrmap: light / heavy by swing strength %s", on ? "ON (D-148)" : "OFF (the old rules: trigger-held swing / chop heavies)");
}

void VrControllersEnable(bool on) {
    g_on = on;
    Log("vrmap: motion controller input %s", on ? "on" : "off");
}

// diagnostic "gate r1|r2 [anim]" (command thread): the D-062 gate rules through the virtual pad - waits (up to 1.5 s)
// until no attack / evade plays and combo_gap_ms have passed, then presses R1 / R2 (anim: full-animation request)
// diagnostic "gatespam <n> <ms>" (command thread): n light swings, one every <ms>, through the same rules as GateTick
// (queued while busy -> fast-forward request; stance -> block tap; sent when free). Logs each send.
void GateSpam(int n, int intervalMs) {
    static const ULONGLONG gap = (ULONGLONG)config::GetFloat("combo_gap_ms", 60.f);
    const ULONGLONG t0 = GetTickCount64();
    ULONGLONG lastSend = 0, nextSwing = t0;
    int swings = 0, sent = 0;
    bool pending = false, cancelled = false;
    while (sent < n && GetTickCount64() - t0 < (ULONGLONG)(n * intervalMs + 4000)) {
        const ULONGLONG now = GetTickCount64();
        if (swings < n && now >= nextSwing) { pending = true; ++swings; nextSwing += intervalMs; }
        if (pending) {
            if (fp::CombatInStance()) {
                if (StanceCancelMode() == 3) fp::CombatStanceFastForward();
                else if (!cancelled) { VpadHold(XINPUT_GAMEPAD_LEFT_SHOULDER, 0, 0, 0, 0, 0, 0, 100); cancelled = true; }
            } else if (fp::CombatBusy()) {
                fp::CombatFastForward();
            } else if (fp::CombatIdleMs() >= gap && now - lastSend >= 150) {
                VpadHold(XINPUT_GAMEPAD_RIGHT_SHOULDER, 0, 0, 0, 0, 0, 0, 40);  // short, like GateTick (D-076)
                lastSend = now;
                pending = false;
                cancelled = false;
                ++sent;
                Log("gatespam: R1 #%d at %llu ms", sent, (unsigned long long)(now - t0));
            }
        }
        Sleep(5);
    }
}
void SetStanceCancel(int mode) { g_stanceMode = mode; Log("vrmap: delay stance cancel mode %d (1 block tap, 2 stick nudge, 0 wait)", mode); }
void GateTest(bool rt, bool animate, int holdMs) {
    const ULONGLONG t0 = GetTickCount64();
    static const ULONGLONG gap = (ULONGLONG)config::GetFloat("combo_gap_ms", 60.f);
    static ULONGLONG lastSend = 0;
    while (GetTickCount64() - t0 < 1500 && GetTickCount64() - lastSend < 200) Sleep(5);  // same rule as GateTick
    bool cancelled = false;
    while (GetTickCount64() - t0 < 2500 && (fp::CombatBusy() || fp::CombatIdleMs() < gap || fp::CombatSprinting())) {
        if (fp::CombatBusy() && !fp::CombatInStance()) fp::CombatFastForward();  // D-067 spam
        if (fp::CombatInStance() && StanceCancelMode() == 3) {
            if (!cancelled) Log("gate: delay stance -> fast-forward");
            cancelled = true;
            fp::CombatStanceFastForward();
        } else if (fp::CombatInStance() && !cancelled && StanceCancelMode()) {
            cancelled = true;
            Log("gate: delay stance -> cancel by %s", StanceCancelMode() == 1 ? "block tap" : "stick nudge");
            if (StanceCancelMode() == 1) VpadHold(XINPUT_GAMEPAD_LEFT_SHOULDER, 0, 0, 0, 0, 0, 0, 120);
            else VpadHold(0, 0, -0.37f, 0, 0, 0, 0, 120);
        }
        Sleep(5);
    }
    lastSend = GetTickCount64();
    if (fp::CombatBusy() || fp::CombatSprinting()) { Log("gate: dropped (busy after 2.5 s)"); return; }
    if (animate) fp::CombatRequestAnimate();
    VpadHold(rt ? 0 : XINPUT_GAMEPAD_RIGHT_SHOULDER, 0, 0, 0, 0, 0, rt ? 1.f : 0.f, holdMs);
    Log("gate: %s%s after %llu ms", rt ? "R2" : "R1", animate ? " [full animation]" : "", (unsigned long long)(GetTickCount64() - t0));
}

}  // namespace gowvr::input
