// GoW 2018's combat (its fp/combat.cpp + the time-scale / throw parts of fp/body.cpp) on GoWR's own state
// (combat_gowr.h). GoWR owner: "copy the combat logic that is in GoW 2018 VR mod 1:1"; "the axe combat and the attacks
// with fists don't work like GoW 2018 VR combat - you're still doing the animations; read how gowvr does the fist
// attacks (hiding the shield, not playing the animation, speeding up) and the axe attacks (not playing the animation,
// speeding up)". 2018's rules, thresholds, defaults and log lines below; GoWR changes only the game-side reads and
// writes (marked GoWR).
#include "../diag/shot.h"
#include "combat_gowr.h"
#include "manual_gowr.h"
#include "drawplan.h"
#include "traverserules.h"
#include "finisherrules.h"
#include "fastshots.h"
#include "chargeexit.h"
#include "boorules.h"
#include "hitreach.h"
#include "fp_gowr.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/perf.h"
#include "../core/log.h"
#include "../core/detour.h"
#include "../core/vec3.h"
#include "../stereo/rvseam.h"
#include "walls.h"
#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <cstdio>
#include <cctype>

namespace gowvr::input {
void PlayerLeftStick(float* x, float* y);  // vpad_gowr: the stick the game got (before any nudge), -1 .. 1
}

namespace gowvr::fp {
namespace {

bool StartsWithI(const char* a, const char* p) { return a && _strnicmp(a, p, strlen(p)) == 0; }
bool ContainsI(const char* a, const char* p) {  // both lower-cased (2018 ContainsI)
    if (!a || !p) return false;
    char la[128], lp[64];
    size_t i = 0;
    for (; a[i] && i + 1 < sizeof(la); ++i) la[i] = (char)tolower((unsigned char)a[i]);
    la[i] = 0;
    for (i = 0; p[i] && i + 1 < sizeof(lp); ++i) lp[i] = (char)tolower((unsigned char)p[i]);
    lp[i] = 0;
    return strstr(la, lp) != nullptr;
}

enum class Policy { None, Hold, Animate };
const char* PolicyName(Policy p) { return p == Policy::Hold ? "HOLD" : p == Policy::Animate ? "ANIMATE" : "none"; }

std::atomic<bool> g_on{true};
std::atomic<bool> g_test{false};
std::atomic<bool> g_motionCtl{true};  // D-244 (Classify, below)  // diagnostic `combattest on`: the F1 combat rules in the flat game (no drawing there)
std::atomic<float> g_holdW{0.f};
std::atomic<bool> g_armsAnim{false};

std::atomic<int> g_weapon{0};
char g_weaponName[32] = "Bare";
SRWLOCK g_nameLock = SRWLOCK_INIT;
std::atomic<bool> g_inRage{false}, g_sprinting{false}, g_inStance{false}, g_busy{false};
std::atomic<ULONGLONG> g_idleSince{0};
std::atomic<ULONGLONG> g_axeSeenAt{0};
std::atomic<bool> g_axeOnKratos{true};
std::atomic<int> g_axeJoint{-1};

// 2018 D-080 / D-154 state
std::atomic<ULONGLONG> g_finisherUntil{0}, g_finisherAt{0};
std::atomic<bool> g_ownFollowUp{false};
std::atomic<ULONGLONG> g_lastAttackAt{0};
std::atomic<float> g_attackGameT{0.f};      // game time played of the current held attack (s)
std::atomic<ULONGLONG> g_attackStartMs{0};  // its start (0 = none)
std::atomic<ULONGLONG> g_lastHitMs{0};      // the last hit Kratos' attack landed on a target (volume test)
std::atomic<ULONGLONG> g_animateReq{0};
std::atomic<uint64_t> g_animateReqMove{0};
std::atomic<ULONGLONG> g_ffAt{0}, g_ffStanceAt{0};
std::atomic<bool> g_syncNow{false};  // the game's IsDoingSyncMove at the last tick
std::atomic<uint64_t> g_moveHash{0};  // the hash of Kratos' animation at the last tick (2018 ActiveMoveHash)
std::atomic<int> g_attackHits{0};     // hits during the current held attack (targets hit in hk_VolTest)
// 2018 combat.cpp state of the held attack (G1 / D-064 / D-066 / D-075 / D-077 / D-084)
std::atomic<bool> g_bladesFree{false};
std::atomic<float> g_camYaw{0.f}, g_nudge{0.f};
std::atomic<float> g_nudgeAmt{-1.f};
std::atomic<bool> g_heldValid{false};
std::atomic<float> g_heldX{0.f}, g_heldZ{0.f}, g_heldY{0.f};
std::atomic<bool> g_heldYValid{false};
std::atomic<float> g_heldYaw{0.f};
std::atomic<bool> g_heldYawValid{false}, g_attackAim{true};
std::atomic<float> g_relHeldX{0.f}, g_relHeldZ{0.f}, g_relDirX{0.f}, g_relDirZ{0.f};  // the release's held spot and heading
std::atomic<long long> g_relQpc{0};
std::atomic<float> g_reach{-1.f};  // D-075/076 attack reach (m), -1 = gowrvr.ini attack_reach
std::atomic<bool> g_attackHold{true};
std::atomic<bool> g_blockMove{false};  // D-200

bool F1Now() { return g_on.load() && (FpMode() == 1 || g_test.load()); }
uint64_t ActiveMoveHash() { return g_moveHash.load(); }
bool MotionControls() { return g_motionCtl.load(); }  // D-244
bool HeroInSyncMove() { return g_syncNow.load(); }
float ViewYaw() { return FpLookYaw(); }
void BodyPivot(float* right, float* back) { FpBodyPivot(right, back); }

// ---- GoWR: Kratos' character controller (2018 G1 ControllerPos: creature +0x3bf8 -> position +0x410, facing +0x430) --
// LIVE 2026-10-20 (the 2018 D-062 method - a hardware watchpoint on Kratos' position, `watchpos`): the creature's
// position (+0x50 of its matrix +0x20 .. +0x5c) has one writer, FUN_140c210c0 (the creature's transform set), from
// FUN_140d71ea0, from the per-creature mover update FUN_140d708d0(mover, .., .., creature, ..) that the job
// FUN_140d70430 runs for every mover. STATIC: that update first runs the movement solve FUN_140d70ed0(mover, ..) (root
// motion, collision - it writes mover +0x3e0 ..) and then builds the creature's transform from mover +0x3e0 (position x
// y z w) and +0x400 (the facing, radians, a rotation about up) - 2018's controller layout shifted by 0x30 (2018 +0x410 /
// +0x430, 0x20 apart as here). External / per-tick writes of every other copy of the position never held Kratos (the
// next solve rebuilds them). The hooks: the mover of Kratos' creature is noted at its update; right after its solve the
// game's values are kept for the tick (the 2018 code reads cp = what the animation made of this frame) and the values
// the tick wrote (the held spot / facing) are put back - so the creature's transform, the camera and the next solve
// start from them, as 2018's controller write did.
constexpr HookSite kMoverUpdate{"MoverUpdate", 0x140d708d0, 5,
    {0x4c, 0x8b, 0xdc, 0x55, 0x53, 0x48, 0x8d, 0x6c, 0x24, 0x88, 0x48, 0x81, 0xec, 0x78, 0x01, 0x00}};
constexpr HookSite kMoverSolve{"MoverSolve", 0x140d70ed0, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56}};
constexpr uint64_t kFrameEpochVa = 0x14377fe30;
constexpr int kCtlYaw = 8;  // the facing in the controller block (float index: +0x400 - +0x3e0, as 2018's +0x430 - +0x410)
using PFN_MoverUpdate = void(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
using PFN_MoverSolve = void(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
PFN_MoverUpdate o_moverUpdate = nullptr;
PFN_MoverSolve o_moverSolve = nullptr;
std::atomic<uint8_t*> g_heroMover{nullptr};
SRWLOCK g_ctlLock = SRWLOCK_INIT;
float g_ctlGame[12] = {};  // the game's mover values after its last solve ([0..3] position, [8] facing)
uint32_t g_ctlGameEp = 0;
bool g_ctlGameValid = false;
float g_ctlWant[12] = {};  // what the tick wrote
bool g_ctlWantPos = false, g_ctlWantYaw = false;
uint32_t g_ctlWantEp = 0;
uint64_t g_ctlWrites = 0;
uint32_t Epoch() { return *(volatile uint32_t*)((uint8_t*)GameVa(kFrameEpochVa)); }
uint8_t* HeroCreatureNow();
void __fastcall hk_MoverUpdate(int64_t mover, int64_t a2, int64_t a3, int64_t creature, int64_t a5, int64_t a6,
                               int64_t a7, int64_t a8, int64_t a9, int64_t a10) {
    if (mover && creature && (uint8_t*)creature == HeroCreatureNow() && g_heroMover.load() != (uint8_t*)mover) {
        g_heroMover = (uint8_t*)mover;
        static std::atomic<int> logs{0};
        if (logs++ < 10) Log("combat: Kratos' character controller = mover %p (creature %p)", (void*)mover, (void*)creature);
    }
    o_moverUpdate(mover, a2, a3, creature, a5, a6, a7, a8, a9, a10);
    // GoW 2018 NarrativeCarry, asked on the game's own update of Kratos (as his animation code asks it)
    if (mover && (uint8_t*)mover == g_heroMover.load()) NarrativeCarryPoll((uint8_t*)creature);
}
void CtlAfterSolveSeh(uint8_t* mover) {
    __try {
        float* p = (float*)(mover + 0x3e0);
        const uint32_t ep = Epoch();
        AcquireSRWLockExclusive(&g_ctlLock);
        memcpy(g_ctlGame, p, sizeof(g_ctlGame));
        g_ctlGameEp = ep;
        g_ctlGameValid = true;
        if ((g_ctlWantPos || g_ctlWantYaw) && ep - g_ctlWantEp <= 1) {
            if (g_ctlWantPos) { p[0] = g_ctlWant[0]; p[2] = g_ctlWant[2]; }
            if (g_ctlWantYaw) p[kCtlYaw] = g_ctlWant[kCtlYaw];
            ++g_ctlWrites;
        }
        ReleaseSRWLockExclusive(&g_ctlLock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void __fastcall hk_MoverSolve(int64_t mover, int64_t a2, int64_t a3, int64_t a4, int64_t a5, int64_t a6, int64_t a7,
                              int64_t a8, int64_t a9) {
    o_moverSolve(mover, a2, a3, a4, a5, a6, a7, a8, a9);
    if (mover && (uint8_t*)mover == g_heroMover.load()) CtlAfterSolveSeh((uint8_t*)mover);
}
// the tick's view of the controller (2018 ControllerPos: a float* to position x y z w, the facing at [kCtlYaw]):
// a mirror filled from the last solve at the start of the tick; what the tick writes into it goes back after the next
float g_cpMirror[12] = {}, g_cpRead[12] = {};
bool g_cpValid = false;
float* ControllerPos() { return g_cpValid ? g_cpMirror : nullptr; }
void CtlTickBegin() {
    AcquireSRWLockShared(&g_ctlLock);
    g_cpValid = g_ctlGameValid && Epoch() - g_ctlGameEp <= 3;
    if (g_cpValid) memcpy(g_cpMirror, g_ctlGame, sizeof(g_cpMirror));
    ReleaseSRWLockShared(&g_ctlLock);
    memcpy(g_cpRead, g_cpMirror, sizeof(g_cpRead));
}
void CtlTickEnd() {
    const bool pos = g_cpValid && (g_cpMirror[0] != g_cpRead[0] || g_cpMirror[2] != g_cpRead[2]);
    const bool yaw = g_cpValid && g_cpMirror[kCtlYaw] != g_cpRead[kCtlYaw];
    AcquireSRWLockExclusive(&g_ctlLock);
    g_ctlWantPos = pos;
    g_ctlWantYaw = yaw;
    if (pos || yaw) {
        memcpy(g_ctlWant, g_cpMirror, sizeof(g_ctlWant));
        g_ctlWantEp = Epoch();
    }
    ReleaseSRWLockExclusive(&g_ctlLock);
}
// 2018 GameRoot: the game's own root (position, yaw) - GoWR: Kratos' skeleton cache root (the drawing changes a copy)
bool GameRoot(float gp[3], float* gy) {
    __try {
        uint8_t* hero = FpHeroObject();
        uint8_t* sk = hero ? *(uint8_t**)(hero + 0x1b0) : nullptr;
        const uint8_t* cache = sk ? *(const uint8_t**)(sk + 0x90) : nullptr;
        if (!cache) return false;
        const float* r = (const float*)(cache + (size_t)*(short*)(sk + 0xba) * 0x40);
        gp[0] = r[12]; gp[1] = r[13]; gp[2] = r[14];
        *gy = atan2f(r[8], r[10]);  // YawOf: the back row
        return std::isfinite(gp[0]) && std::isfinite(gp[2]) && std::isfinite(*gy);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- the 2018 rules on Kratos' animation ------------------------------------------------------------------------------
// GoWR: the game has no separate "active move" (2018 ActiveMoveAnim / ActiveMoveHash): Kratos' primary animation name
// (state#clip, fp_gowr HeroAnimName) is both - its hash stands for the move.
uint64_t NameHash(const char* a) {
    uint64_t h = 1469598103934665603ull;
    for (const char* c = a; c && *c && *c != '#'; ++c) h = (h ^ (uint8_t)tolower((unsigned char)*c)) * 1099511628211ull;
    return h;
}

// D-233 (2018): Kratos' own hit reactions (hit*, not the traps' hitTrap*) and Baldur's quick hits on him
bool HitMoveName(const char* a) {
    if (!a || !a[0]) return false;
    static const bool on = config::GetFloat("hit_reaction_freeze", 1.f) > 0.5f;
    if (!on) return false;
    if (_strnicmp(a, "hit", 3) == 0) return _strnicmp(a, "hittrap", 7) != 0;
    static const char* kBaldurHits[] = {"csbaldurribshot", "csbaldurrunkick", "csbaldurdashelbow", "csbaldurheavyuc"};
    for (const char* k : kBaldurHits)
        if (_strnicmp(a, k, strlen(k)) == 0) return true;
    return false;
}
// D-193: a scripted object weapon (the tree-trunk bat) is the game's scene, not an attack
bool IsScriptedWeaponAnim(const char* a) { return a && StartsWithI(a, "atttreebat"); }
// GoWR owner 2026-11-28 (Atreus as Kratos, B2: "his special arrow and summon moves play their full animation, like Kratos'
// runic attacks"). STATIC (r_atreus00.as move names, 1315 read 2026-11-28: att 227, def 59, hit 23, cs 152): his dodges are
// defEvade* (RunStart / Spin / LeapAim / SideStep - HOLD, as Kratos' D-031), his hit reactions hit* (HOLD, D-232 / D-233),
// his bow melee attBowMelee* / parry counters / evade attacks att* / def* (HOLD, as Kratos' attacks). Beyond Kratos' rules:
//  1 = ANIMATE (full animation, as Kratos' Rage moves D-062): the summons and specials - attSummon*, attRunicSummon*,
//      attUltimate*, attSwarm*, attSpecial*, attBowShoulderRam*, attGroundslamPowershot / attRunicGroundslamPowershot,
//      attRuneThrow, attSonWulverBowJumpSwing, attBowSwingSlamDown*, attBowMeleeComboExtenderJumpSwing* / AirSpin;
//  2 = none (the arms on the controllers, the body the game's, no freeze / speed-up - as Kratos' aimed Blades D-073):
//      aiming and shooting - attBowAddAim*, attBowToAim*, attBowSharpShot*, attChargeShot*, attCriticalShot,
//      attRunBowShoot* / attRunStopBowAimShoot*, attEvadeShootB, attBowReloadFeather, attBowShotRunic*,
//      attBowMeleeComboExtenderAirShot; and the game's traversal (as D-193, the game places him) - attBowGrapple*,
//      attAirGrapple*, attBowPrefall*, attHopOffInAir, attSummonIbexRideEnter, attContextual*.
// gowrvr.ini move_policy_<name> (0 none, 1 HOLD, 2 ANIMATE) still overrides any one move (checked first)
int AtreusMoveKind(const char* a) {
    if (!a || _strnicmp(a, "att", 3) != 0) return 0;
    static const char* kTraverse[] = {"attBowGrapple", "attAirGrapple", "attBowPrefall", "attHopOffInAir",
                                      "attSummonIbexRide", "attContextual"};
    for (const char* k : kTraverse)
        if (StartsWithI(a, k)) return 2;
    static const char* kRanged[] = {"attBowAddAim", "attBowToAim", "attBowSharpShot", "attChargeShot", "attCriticalShot",
                                    "attRunBowShoot", "attRunStopBowAimShoot", "attEvadeShoot", "attBowReload",
                                    "attBowShotRunic", "attBowMeleeComboExtenderAirShot"};
    for (const char* k : kRanged)
        if (StartsWithI(a, k)) return 2;
    static const char* kSpecial[] = {"attSummon", "attRunicSummon", "attUltimate", "attSwarm", "attSpecial",
                                     "attBowShoulderRam", "attGroundslamPowershot", "attRunicGroundslamPowershot",
                                     "attRuneThrow", "attSonWulverBowJumpSwing", "attBowSwingSlamDown",
                                     "attBowMeleeComboExtenderJumpSwing", "attBowMeleeComboExtenderAirSpin", "attRunic"};
    for (const char* k : kSpecial)
        if (StartsWithI(a, k)) return 1;
    return 0;
}
// B2's log: as Atreus every move seen (its name before '#') once, with its policy - the names for the next rules
void AtreusMoveLog(const char* anim, const char* policy) {
    if (!anim || !anim[0]) return;
    static std::unordered_map<uint64_t, bool> seen;
    static int n = 0;
    if (n >= 400) return;
    const char* e = strchr(anim, '#');
    const size_t len = e ? (size_t)(e - anim) : strlen(anim);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < len; ++i) h = (h ^ (uint8_t)anim[i]) * 1099511628211ull;
    if (seen.emplace(h, true).second) {
        ++n;
        Log("combat: Atreus move #%d '%.*s' -> %s%s", n, (int)len, anim, policy, n == 400 ? " (the last one logged)" : "");
    }
}
bool IsAttackAnim(const char* a) {
    return a && !IsScriptedWeaponAnim(a) && (StartsWithI(a, "att") || StartsWithI(a, "def") || StartsWithI(a, "spartan"));
}
// D-073: the Blades' aimed moves - the body not frozen / held, the hands motion-controlled
bool IsBladesFreeAnim(const char* a) {
    return a && (StartsWithI(a, "attBladeToss") || StartsWithI(a, "attbladeselementaltoss") || StartsWithI(a, "attChaosElemental"));
}
// GoWR owner 2026-11-28 ("when mashing the Y button its suppose to spin the blade, but instead it just stay in my hand";
// owner log: every Y press played attBladesGroundSlashSpinning, HOLD - D-074 kept the Blades in the fists). STATIC
// (r_heroa00.wad ANM_heroa00 clip names): the Blades' whirling moves are named *Spin* / *Twirl* / *Whirl*
// (attBladesGroundSlashSpinning, attBladesHeavyUppercutSpin(02), attBladesHeavyComboNew01/02TransSpin,
// attBladesTwirlWhipCombo, attBladesTwirlSlamRecoil, attBladeConsumeMomentumTwirl, the runics BladeSpecialSpin /
// FlurrySpin / TwirlBarrage). A Blades / chain move (its name has "blade" or "chain") with "spin", "twirl" or "whirl" in
// it - the Blades follow it from the drawn hands. gowrvr.ini blades_follow_spins 0 = they stay in the fists (D-074)
std::atomic<bool> g_bladesSpin{false};
bool IsBladesSpinAnim(const char* a) {
    static const bool on = config::GetFloat("blades_follow_spins", 1.f) > 0.5f;
    if (!on || !a || !a[0] || !(ContainsI(a, "blade") || ContainsI(a, "chain"))) return false;
    if (_strnicmp(a, "nav", 3) == 0 || _strnicmp(a, "env", 3) == 0) return false;  // (sheathe / latch moves are no spins)
    return ContainsI(a, "spin") || ContainsI(a, "twirl") || ContainsI(a, "whirl");
}
// GoWR owner 2026-11-29 02:08 ("the y mashing is not motion controls off on right arm you know where the blade spins"): the
// owner's session showed Y's twirl is NOT attBladesGroundSlashSpinning - that move followed an R1 swing every time the log
// shows it ("vrmap: light swing -> R1" 18 ms before) and ends each twirl: it is the twirl's R1 finisher (r_heroa00.wad:
// CollisionEvent_Blades_TriangleR1 / _Charged). The twirl itself (BladeTwirl, bladeTwirlCharge, MaintainBladeTwirlStage)
// plays on a layer the mod cannot read - the primary move stays navCombatIdle / Rotate / AimWalk - and drawbody's
// BladesTwirlNow finds it from the game's right Blade circling the hand (9 stretches in the owner's trace). Rule 3: the twirl
// is the Y spin (the right arm from the game's animation); the finisher is a light attack again (the Blades in the hands,
// the arm on its controller, as the R1 light attacks). gowrvr.ini blades_twirl_finisher_anim 1 = the finisher's right arm
// from the animation too (the 01:10 rule)
bool IsBladesTwirlName(const char* a) { return a && a[0] && ContainsI(a, "bladetwirl"); }
bool IsBladesTwirlFinisher(const char* a) { return a && a[0] && StartsWithI(a, "attbladesgroundslashspinning"); }
bool IsRule3SpinAnim(const char* a) {
    static const bool finisherAnim = config::GetFloat("blades_twirl_finisher_anim", 0.f) > 0.5f;
    if (IsBladesTwirlName(a)) return true;
    if (!IsBladesSpinAnim(a)) return false;
    return !IsBladesTwirlFinisher(a) || finisherAnim;
}
// D-244 (owner 2018: "add a VR menu setting Motion Controls On / Off, On by default - nothing else should change: the
// body stays frozen when getting hit, but with motion controls off the speed-up is off and the attack animations play
// normally"): refreshed every tick from gowrvr.ini motion_controls (the panel writes it) - g_motionCtl (above)
Policy ClassifyMotion(const char* anim, bool sync);
// With motion controls off a HELD attack / evade / post-attack stance plays its animation (ANIMATE, as the runic attacks
// and the kick already do in F1); hit reactions stay held (frozen body)
// ---- GoWR owner 2026-11-28 ("during gameplay sometimes atreus gets on animal and rides it can you make sure the f1 is
// gonna work right with it like the height differences and like so that motion controls are on during these rides") ----
// No 2018 equivalent (2018's only ride is the boat: both hands authored). Atreus' rides, from the game files (STATIC
// 2026-11-28, r_atreus00.wad / add_atreusshared00.wad move names): Angrboda's yak AngrbodaYak00 (r_angrbodayak00.wad;
// navYakEnterL / R, navYakIdle, navYakStart / Move / Stop Walk / Trot / Run, navYak*To*, navYakStep*,
// navYakApproachStop*, navYakMantle5mUp / 8mUp / 8mDown, navYakFruitGatherIntro, navYakAtreusLootScoopL / R,
// navYakExitL / R; level-script names RidingYak / onYak / YakPosition), the wolf sled (navSledEnter_L_180 / _R_180,
// navSledTrot000F, navSledRun000F) and the summoned ibex he rides through enemies (attSummonIbexRideEnter / Loop / Exit,
// attUltimateIbexEnter). The navStrider* moves are climbing, not a mount. While he rides (a ride move now, held
// ride_hold_ms 2500 through other moves on the mount - attacks, hits -, ended at once by any other nav* move: he is on his
// feet): no attack HOLD (the mount carries him: a held attack kept the view and the drawn body on the spot it began while
// the mount moved on, the facing write turned him on the mount, and the ibex charge - an att* move - froze his standing
// pose and view height while he sat on the ibex); the view at his eyes on the mount; the body keeps the mount's facing (no
// turning about the eyes, which swings his legs off its back); the arms on the controllers (motion controls) - also when
// the game plays the ride as a sync move; swings as usual. Getting on / off, the loot scoops and fruit gathering: hands
// from the animation (he holds the fur / the loot), plain buttons. The mount's ledge jumps (Mantle): no swings / attacks,
// as the traversal jumps. gowrvr.ini ride_rule 0 = off
std::atomic<bool> g_riding{false};
std::atomic<int> g_rideMount{0};  // 1 yak, 2 sled, 3 ibex, 4 the Kelpie
// GoWR owner 2026-12-07 ("make kratos riding with the wolfs non motion controlled (maybe it is already)" - it was not:
// Kratos drives the sled with his own moves, STATIC r_heroa00.as / wad_r_heroa.dcb: kratos00_WolfSled_Enter / Idle /
// Start_Trot / Trot / Start_Run / Run / Stop / Exit / TurnEnterClos / EnterJog_* / EnterClose_*, navSledDrift060L / R,
// navSledRun000F, navSledExit, the wall bumps hitSledWallLeft / Right - none of them "navsled", so the sled was walking
// F1 with the arms on the controllers and the body turning with the head). GoWR owner 2026-12-09: Kratos' Kelpie ride (4)
// - the names: fp/traverserules.h RideMountOfName (shared with tools/finishertest)
int RideMountOf(const char* a) { return RideMountOfName(a); }
const char* RideMountName(int m) {
    return m == 1 ? "Angrboda's yak" : m == 2 ? "the wolf sled" : m == 3 ? "the summoned ibex" : m == 4 ? "the Kelpie" : "nothing";
}
void RideTick(const char* prim) {
    static ULONGLONG last = 0, readAt = 0, since = 0;
    static int mount = 0;
    static bool on = true;
    static float holdMs = 2500.f;
    const ULONGLONG now = GetTickCount64();
    if (!readAt || now - readAt > 1000) {
        readAt = now;
        on = config::GetFloat("ride_rule", 1.f) > 0.5f;
        holdMs = fminf(fmaxf(config::GetFloat("ride_hold_ms", 2500.f), 200.f), 20000.f);
    }
    const int m = RideMountOf(prim);
    const char* hp = strchr(prim, '#');
    const bool nav = StartsWithI(prim, "nav") || (hp && StartsWithI(hp + 1, "nav"));
    bool feet = false;
    if (m) {
        last = now;
        mount = m;
    } else if (nav && last) {
        last = 0;
        feet = true;
    }
    const bool r = on && last && (float)(now - last) < holdMs;
    if (r != g_riding.load()) {
        static int logs = 0;
        if (r) since = now;
        if (logs++ < 200) {
            if (r)
                Log("combat: riding %s (move '%s') - no attack holds, the view at his eyes on it, the body keeps its facing, "
                    "the arms on the controllers", RideMountName(mount), prim);
            else
                Log("combat: off %s after %.1f s (%s '%s')", RideMountName(mount), (float)(now - since) / 1000.f,
                    feet ? "on his feet:" : "no ride move for ride_hold_ms, last", prim);
        }
        g_riding = r;
    }
    g_rideMount = r ? mount : 0;
}

Policy Classify(const char* anim, bool sync) {
    if (g_riding.load()) return Policy::None;  // (above: the mount carries him - no HOLD / ANIMATE)
    const Policy p = ClassifyMotion(anim, sync);
    if (p == Policy::Hold && !g_motionCtl.load() && !HitMoveName(anim)) return Policy::Animate;
    return p;
}
// GoWR owner 2026-12-07: a move of the decoded R3 chain (fp/finisherrules.h: the run-up, the reach, the finisher, the
// rides / beatdowns) - its flags, else nullptr. gowrvr.ini finisher_r3_table 0 = none (2018's rules)
const r3::Move* R3MoveOf(const char* a) {
    static ULONGLONG readAt = 0;
    static bool on = true;
    if (const ULONGLONG t = GetTickCount64(); !readAt || t - readAt > 1000) {
        readAt = t;
        on = config::GetFloat("finisher_r3_table", 1.f) > 0.5f;
    }
    return on && a && a[0] ? r3::Find(r3::NameHash(a), PlayerIsKratos() ? 1 : 2) : nullptr;
}
// Owner-editable override: gowrvr.ini move_policy_<animation base name>=0 none / 1 hold / 2 animate.
Policy ClassifyMotion(const char* anim, bool sync) {
    if (HitMoveName(anim)) return Policy::Hold;  // D-232 / D-233 (sync moves too: Baldur's hits)
    if (sync) return Policy::Animate;
    // GoWR owner 2026-12-07 (R3 "next to a enemy"; the troll / ogre ride: "make sure that motion controls are off there"):
    // the whole R3 chain plays its animation - the run-up, the grab, the finisher, the rides / beatdowns (D-080's rule for
    // the sync moves, now also for the R3 moves the game does not play as sync moves: Atreus' attContextualMeleeShot02, the
    // bow grapple kick, the run-ups that were HELD as attacks)
    if (R3MoveOf(anim)) return Policy::Animate;
    if (!anim || !anim[0]) return Policy::None;
    std::string base(anim);
    base = base.substr(0, base.find('#'));
    const float o = config::GetFloat(("move_policy_" + base).c_str(), -1.f);
    if (o >= 0.f) return o > 1.5f ? Policy::Animate : o > 0.5f ? Policy::Hold : Policy::None;
    // D-062 (owner attack review): the bare-hand R2 kick and the Rage rock throw play in full as well
    if (IsBladesFreeAnim(anim)) return Policy::None;
    // GoWR owner 2026-11-29 (the Blades rule 3: "i want smashing y to work but make it like no motion controls during that
    // on the right arm wich kratos spins the blade with"): the Blades' spins (Y's attBladesGroundSlashSpinning and the other
    // whirls) are no HOLD - a held pose would freeze the very arm that spins; the right arm takes the game's animation
    // (ContextTick), the body is not held
    // (GoWR 2026-11-29: not the twirl's R1 finisher attBladesGroundSlashSpinning - a light attack, held as the others)
    if (BladesRuleNow() >= 3 && CurrentWeapon() == 2 && IsRule3SpinAnim(anim)) return Policy::None;
    if (IsScriptedWeaponAnim(anim)) return Policy::None;  // D-193: the game places Kratos (no hold, aim or speed-up)
    // GoWR owner 2026-11-30 14:45 ("make the l1 block not turn the animation of body, you know just dont play the animartion
    // of body, but ofc keep the animation of shield appearing and dissapering"). Atreus' block is a stance of its own
    // (r_atreus00 / the owner's 13:57 log: navCombatBlockEnter / Idle / Exit / TurnOnSpotL / R, CombatBlockMovement#
    // navCombatBlockWalk* - walking while blocking -, BlockWalk*, defBlockEnter02 / Exit02 / Parry* / Recoil / Break), all
    // "none" so far: the drawn body played it - its idle clip (decoded) turns his pelvis ~60 deg off his head, a side-on
    // stance. Now HOLD, as 2018's evades (D-031): the drawn body keeps the pose from just before the block, the arms stay on
    // the controllers, the view height is held, the game's movement is kept (no position hold for nav* / def* - D-062). The
    // shield (its disc, its effects) is no part of his pose: it still comes and goes. gowrvr.ini atreus_block_hold 0 = off
    if (!PlayerIsKratos() && (StartsWithI(anim, "navCombatBlock") || StartsWithI(anim, "CombatBlockMovement") ||
                              StartsWithI(anim, "BlockWalk") || StartsWithI(anim, "defBlock"))) {
        static const bool blockHold = config::GetFloat("atreus_block_hold", 1.f) > 0.5f;
        if (blockHold) return Policy::Hold;
    }
    if (!PlayerIsKratos()) {
        const int a = AtreusMoveKind(anim);
        if (a == 1) return Policy::Animate;
        if (a == 2) return Policy::None;
    }
    // GoWR: the bare-hand R2 kick is attSpartanKick (2018 spartankick*)
    static const char* kAnimate[] = {"attRageEnter", "attRageGrabEnter", "attRageProjectileEnter", "attRageProjectileToss",
                                     "spartankick", "attSpartanKick"};
    for (const char* a : kAnimate)
        if (StartsWithI(anim, a)) return Policy::Animate;
    // GoWR owner 2026-12-09 (the Blade of Olympus): its Rage entry attBOORageEnter plays in full as the other Rage entries
    // (D-062), and so does the story's taking of the sword (BOOAcquire / BOOAquireRageIntro) - fp/boorules.h MoveKind. Its
    // attacks attBOO* are held attacks as the axe's (below)
    if (boo::MoveKind(anim) == 2) return Policy::Animate;
    // GoWR owner 2026-11-03 ("don't make rolling change my height, make rolls work like in the GoW 2018 VR mod"; owner log:
    // a roll is defEvadeRunStart, then defDodgeRollSixWayNEW#hitKneelEvadeBL02 - only the first was HOLD, the roll itself went
    // "HOLD -> none" and its animation took the drawn body and the view down). 2018 D-031: evades are HOLD - the pose held,
    // the arms on the controllers, the view height held, the game's slide kept (D-062: no position hold for def*)
    if (StartsWithI(anim, "att") || StartsWithI(anim, "defevade") || StartsWithI(anim, "defdodge") ||
        StartsWithI(anim, "spartankick") || ContainsI(anim, "delaystance"))
        return Policy::Hold;
    return Policy::None;
}

// ---- D-097 interaction context (owner list: doors, chests, carrying the boar / Atreus / a crystal, the snow walk with
// the axe on the ground, riding the "giant" (ogre), Atreus behind the shield, the vine choke, dragging, chains,
// climbing ...): which hands follow the ANIMATION, whether the body keeps the game's facing (does not turn with the
// head) and whether the right grip / trigger are plain R1 / R2 (the button presses those scenes ask for). From the
// hero's animation names (r_heroa00.as families: env* environment interactions - chests envContainer*, chains
// envChainPulley*, cranks / wheels / levers, push blocks; nar* / poi* / scn* narrative scenes; cs* combat-sync scenes -
// the ogre ride csJotunnRageKill* (Light / Heavy = R1 / R2), Modi / Baldur shield and choke csMMA* / csChiselMMA* /
// csChokeMMA*; navCarryBoar* / navCarrySon* / navCarryCrystal* / navCarryTreeTrunk*; navSnowBlindShuffle*; navClimb*;
// hitTrapFreyaVines*; freyaDoor*; baldurDragon*; envThrowable* / navCombatThrowableAim* / attThrowable*) and the game's
// sync-move flag. Every new combination is logged ("context: ..."), so missed scenes show their names.
// explicitHands (D-098): a per-hand rule (carries, throwables) - the game plays these as sync moves, which must not make
// them ANIMATE (both arms from the animation)
struct InteractCtx { bool auth[2] = {false, false}; bool bodyLock = false, buttons = false, throwable = false, explicitHands = false, noAttack = false; const char* why = ""; };
std::atomic<bool> g_ctxAuth[2] = {false, false}, g_ctxBodyLock{false}, g_ctxButtons{false}, g_ctxThrowable{false}, g_ctxExplicit{false},
    g_ctxNoAttack{false};
InteractCtx ClassifyContext(const char* prim, const char* anim, bool sync) {
    InteractCtx c;
    char lp[128], la[128];  // lower-cased once (keys below are lower case)
    {
        size_t i = 0;
        for (; prim && prim[i] && i < sizeof(lp) - 1; ++i) lp[i] = (char)tolower((unsigned char)prim[i]);
        lp[i] = 0;
        for (i = 0; anim && anim[i] && i < sizeof(la) - 1; ++i) la[i] = (char)tolower((unsigned char)anim[i]);
        la[i] = 0;
    }
    auto has = [&](const char* k) { return strstr(lp, k) != nullptr || strstr(la, k) != nullptr; };
    auto starts = [&](const char* k) { const size_t n = strlen(k); return strncmp(lp, k, n) == 0 || strncmp(la, k, n) == 0; };
    auto both = [&](bool lock, bool buttons, const char* why) {
        c.auth[0] = c.auth[1] = true;
        c.bodyLock = lock;
        c.buttons = buttons;
        c.why = why;
    };
    const bool attackName = starts("att") || starts("def");
    // D-233: Kratos being hit is no scene - no context (the view stays at the eye point, arms on the controllers)
    if (HitMoveName(prim) || HitMoveName(anim)) return c;
    // GoWR owner 2026-12-07 ("during troll/orge ridding as kratos, please check if its possible to press R1 and R2 and please
    // make sure that motion controls are off there during that. Its one of the finishers"): the decoded R3 chain
    // (fp/finisherrules.h) - both hands from the animation, the body keeps the game's facing, the grip / trigger plain R1 / R2.
    // STATIC (wad_r_heroa.dcb, tools/re/finishers_gowr.py): the rides and beatdowns branch on R1 (0x1e) / R2 (0x1f) presses -
    // the ogre csJotunnRageKillIdle -> Light (R1) / Heavy (R2), the troll cSRageBeatdownTroll00Idle -> Light01 / Heavy01, the
    // Ancient csRageGrabGolem00Idle -> R1Loop / R2Alt_00 / 01, the Wulver csRageAttackWulverIdle -> Light / Heavy. Before
    // D-100's combat follow-up exception: the bare-hand R3 grab csBareRageGruntRunEnter is a finisher, not a follow-up
    {
        const r3::Move* m = R3MoveOf(prim);
        if (!m) m = R3MoveOf(anim);
        if (m) {
            both(true, true, (m->flags & r3::kButtons) ? "R3 ride / beatdown (grip = R1, trigger = R2 - the game's own R1 / R2 branches)"
                                                        : "R3 finisher (the run-up, the grab, the kill - from the animation)");
            return c;
        }
    }
    // D-100 (owner: "I hit an enemy, the axe stayed in place on the enemy where I hit it, and I couldn't hit again for
    // a few seconds"; owner log: a connecting light axe swing turns into the combat-sync follow-up move
    // csaxelightcombo01blendlight / anim csglobalmeleestickf01 - the axe sticking in the enemy - which the cs* scene
    // rule below made "both hands animated, plain buttons, no swings"): Kratos' own attack follow-ups are combat, not
    // scenes - no context (the Rage grabs / beatdowns csRage*, the ogre ride, the Modi / Baldur scenes keep theirs)
    if (starts("csaxe") || starts("csblade") || starts("csglobalmelee") || has("meleestick") || starts("csbare") ||
        starts("cskick") || starts("csspartan") || starts("cschain"))
        return c;
    // D-193: a scripted object weapon (the tree-trunk bat of the Baldur fight) - body locked to the game's facing.
    // D-194 (owner: "I misspoke - in the tree trunk scene I should NOT have motion controls"): both hands from the
    // animation, plain buttons (grip = R1, trigger = R2)
    if (starts("atttreebat")) {
        both(true, true, "scripted object weapon (tree-trunk bat)");
        return c;
    }
    // GoWR owner 2026-11-28 ("holding snow as atreus no motion controls (R1 THROW, O DROP)"; then "make the snow animation
    // F1 but no motion controls"): the snowball Atreus throws at Sindri (mid_cal330_chasmshop.wad, envAtreusSnowBallThrow*,
    // SyncAction_SnowballThrow) on any animation layer (fp_gowr SnowballNow) - F1, both hands from the animation, the body
    // keeps the game's facing, plain buttons: grip = R1 (throw), trigger = R2, O = O (drop)
    if (SnowballNow() || has("snowball")) {
        both(true, true, "holding the snowball (both hands from the animation, grip = R1 throw, O = drop)");
        c.explicitHands = true;
        return c;
    }
    // a throwable in the hand: it rides the animated right hand; swings throw it (no fist needed), trigger = R2
    if (has("throwable") || has("crystalsprintthrow")) {
        c.auth[1] = true;
        c.throwable = true;
        c.explicitHands = true;
        c.why = "throwable in hand";
        return c;
    }
    // GoWR owner 2026-11-28 ("these things should not be motion controlled (no motion controls on both hands): ...
    // atreus holding books F1"): Atreus' two-hand carries - the books navBookCarry (Asgard, Odin's house:
    // s440_GreatHallBookCarry*), the bucket navBucketCarry, the two-hand carry - on any animation layer (fp_gowr
    // BothHandsCarryNow): both hands from the animation, no swings / attack presses (a swing would make him drop / attack),
    // the body follows the head and turning stays (F1 walking)
    if (BothHandsCarryNow() || has("bookcarry") || has("bucketcarry") || has("twohandcarry") || has("carryunderneathtwohand")) {
        both(false, false, "carrying books / a bucket / a two-hand carry (both hands from the animation, no swings)");
        c.noAttack = true;
        c.explicitHands = true;
        return c;
    }
    // carries (per hand, owner)
    if (has("carryboar") || has("witchintro022")) { both(false, false, "carrying the boar"); c.explicitHands = true; return c; }
    if (has("carryson") || has("songapcarry")) { both(false, false, "carrying Atreus"); c.explicitHands = true; return c; }
    if (has("carrycrystal") || (has("crystal") && !attackName)) { c.auth[0] = true; c.why = "carrying a crystal (left)"; c.explicitHands = true; return c; }
    if (has("bifrost")) { c.auth[0] = true; c.why = "the Bifrost crystal (left)"; c.explicitHands = true; return c; }
    if (has("snowblind")) { c.auth[1] = true; c.why = "snow walk, axe on the ground (right)"; c.explicitHands = true; return c; }
    if (has("carrytreetrunk")) { c.auth[0] = true; c.why = "carrying a tree trunk (left)"; c.explicitHands = true; return c; }
    // riding an ogre ("the giant") / the dragon: no motion control, body still, R1 / R2 plain
    if (has("jotunn") || has("dragon")) { both(true, true, "riding (ogre / dragon)"); return c; }
    // GoWR owner 2026-12-09 ("kratos is hopping on spears that he threw himself ... no motion controls but keep f1"): the
    // spear swing family (traverserules.h SpearSwingMove) - before the climbing rule (its crack climb / pull-up names) and
    // the traversal rule (its swing / ledge names had the arms on the controllers). gowrvr.ini spear_swing_anim 0 = off
    static const bool spearSwingOn = config::GetFloat("spear_swing_anim", 1.f) > 0.5f;
    if (spearSwingOn && SpearSwingMove(lp, la)) {
        both(true, false, "hopping on the thrown spears (both hands from the animation, no swings / attacks)");
        c.noAttack = true;
        c.explicitHands = true;
        return c;
    }
    // climbing, chains, cranks, levers, pushing / dragging: hands on the object, body keeps the game's facing.
    // GoWR owner 2026-11-03 ("the last animation should not be motion controlled, but in F1"; owner log: navCrackSqueezeEnterR,
    // navCrackSqueezeR00, ...LStart / ...LStop / ...IdleL / ...RStart / ...RStop / ...IdleR - squeezing sideways through a crack):
    // the same (2018 has no such move). GoWR owner 2026-11-03 ("climbing a rope should play the animation normally - normal
    // body, no motion controls"; owner log: navRopeVerticalEnterDownSync was a sync move, but ...Up / ...SlideLoop / ...Idle /
    // ...DownStop went back to the controllers): ropes too
    if (!attackName && (has("climb") || has("chainpulley") || has("crank") || has("lever") || has("winch") ||
                        has("push") || has("pull") || has("drag") || has("debrislift") || has("cracksqueeze") || has("navrope"))) {
        both(true, true, "climbing / chain / crank / lever / push / drag / crack squeeze / rope");
        return c;
    }
    // GoWR owner 2026-11-30 ("make climbing with or like rippling with blades no motion controls, its the animation where
    // you just press O on psvr2 controller to travarse high"): the Blades' grapple up a ledge and the rappel (traverserules.h)
    // - the climbing rule above (D-097): both hands and the Blades from the animation, the body keeps the game's facing,
    // plain buttons (grip = R1: the game's own attack out of a grapple). gowrvr.ini blades_grapple_anim 0 = off
    static const bool grappleOn = config::GetFloat("blades_grapple_anim", 1.f) > 0.5f;
    if (grappleOn && BladesTraverseMove(lp, la)) {
        both(true, true, "the Blades' grapple / rappel (both hands from the animation)");
        return c;
    }
    // GoWR owner 2026-11-28 ("when jumping through logs - walking, then one button to jump over the log - a motion swing
    // with the axe or fists during that jump makes me clip through the ground and fall out of the map; disable the motion
    // swings during that"): a traversal jump - the log vault navVault1m / navrunvault (r_heroa00 move names; the game's
    // TraverseLink_Vault1m), gap jumps (navBrutalRunGapJump*), ledge drops / hops / leaps / slides - moves the game body
    // through the world by its own root motion; an attack started in it (and the mod's attack position hold, 2018 D-085 /
    // D-230 "fall out of the map") put the body into the ground. No swings, no attack presses, no queued attack while it
    // plays (+300 ms after, the landing); the arms stay on the controllers. After the climb / rope rule (their own jumps
    // keep that context). gowrvr.ini traversal_no_attacks 0 = off
    static const bool travOn = config::GetFloat("traversal_no_attacks", 1.f) > 0.5f;
    // GoWR owner 2026-12-07 (the ✕ jump across with the chains): the gap jumps and Atreus' ledge grapple - not motion
    // controlled: both hands from the animation, the body keeps the game's facing, no swings / attacks (traverserules.h
    // ChainJumpMove). gowrvr.ini chain_jump_anim 0 = the traversal rule below (arms on the controllers)
    static const bool chainJumpOn = config::GetFloat("chain_jump_anim", 1.f) > 0.5f;
    if (chainJumpOn && ChainJumpMove(lp, la)) {
        both(true, false, "the chain / gap jump across a ledge (both hands from the animation, no swings / attacks)");
        c.noAttack = true;
        c.explicitHands = true;
        return c;
    }
    if (travOn && !attackName &&
        (has("vault") || has("gapjump") || (has("nav") && (has("jump") || has("ledge") || has("leap") || has("dropdown") ||
                                                          has("navhop") || has("navfall") || has("navslide") ||
                                                          has("traverse"))))) {
        c.noAttack = true;
        c.why = "traversal jump / vault (no swings, no attacks)";
        return c;
    }
    // doors, chests, narrative / scene / combat-sync moves, the vine trap, sync moves
    if (starts("env") || starts("nar") || starts("cs") || starts("poi") || starts("scn") || starts("freya") ||
        has("door") || has("vines") || sync) {
        both(true, true, sync ? "sync move" : "interaction / scene");
        return c;
    }
    return c;
}
// riding (RideTick above): the hands / body / buttons on the mount - replaces ClassifyContext's decision (a ride the game
// plays as a sync move keeps the arms on the controllers)
InteractCtx RideContext(const char* prim) {
    InteractCtx c;
    c.bodyLock = true;
    c.why = "riding: arms on the controllers, the body keeps the mount's facing";
    // GoWR owner 2026-12-07 ("make kratos riding with the wolfs non motion controlled"): Kratos on the wolf sled - both hands
    // from the animation (the reins), the body keeps the sled's facing, the grip / trigger plain R1 / R2. Atreus' rides keep
    // the arms on the controllers (owner 2026-11-28: "so that motion controls are on during these rides")
    if (PlayerIsKratos() && g_rideMount.load() == 2) {
        c.auth[0] = c.auth[1] = true;
        c.buttons = true;
        c.why = "Kratos drives the wolf sled: both hands from the animation, no motion controls";
        return c;
    }
    // (GoWR owner 2026-12-09: the Kelpie's mount / dismount too - envKelpieRideKratosMountEnter, navKelpieMountLeft / Right,
    // envKelpieRideDismount; and the Kelpie's dive / surfacing envKelpieRideDescend / Ascend like the yak's ledge jumps)
    if (ContainsI(prim, "enter") || ContainsI(prim, "exit") || ContainsI(prim, "lootscoop") || ContainsI(prim, "fruitgather") ||
        ContainsI(prim, "mount")) {
        c.auth[0] = c.auth[1] = true;
        c.buttons = true;
        c.why = "riding: getting on / off, a loot scoop or fruit gathering (hands from the animation)";
    } else if (ContainsI(prim, "mantle") || ContainsI(prim, "kelpieridedescend") || ContainsI(prim, "kelpierideascend")) {
        c.noAttack = true;
        c.why = "riding: the mount's ledge jump / the Kelpie's dive (no swings / attacks)";
    }
    // the Kelpie: no attacks on it at all (its moves have no attack branch - wad_r_heroa.dcb / wad_r_kelpie00.dcb)
    if (g_rideMount.load() == 4) c.noAttack = true;
    return c;
}
void ContextTick(bool f1, const char* prim, const char* anim, bool sync) {
    InteractCtx c;
    if (f1) c = g_riding.load() ? RideContext(prim) : ClassifyContext(prim, anim, sync);
    // GoW 2018 D-307 / D-308: climbing / rowing by hand - both hands on the controllers, the body keeps the game's facing,
    // the grips are no R1 / L1 (manual_gowr takes them off the pad). Also for the frames between the game putting Kratos
    // on a climb and the climb by hand taking over (ManualClimbAnim), so the arms are not handed to the animation meanwhile
    if (f1 && (ManualClimbActive() || ManualRowActive() || ManualClimbAnim(prim))) {
        c = InteractCtx{};
        c.bodyLock = c.buttons = c.explicitHands = true;
        c.why = ManualRowActive() ? "rowing by hand (D-308)" : "climbing by hand (D-307)";
    }
    // GoWR owner 2026-11-29 (the Blades rule 3): the Y spin - the RIGHT arm from the game's animation (the arm Kratos spins
    // the Blade with; drawbody then leaves the right Blade the game's own), the left on its controller; no swings meanwhile.
    // (02:08 session: the Y twirl found from the game's right Blade circling the hand - BladesTwirlNow -, the twirl's R1
    // finisher no longer counted: IsRule3SpinAnim)
    if (f1 && CurrentWeapon() == 2 && BladesRuleNow() >= 3 &&
        (IsRule3SpinAnim(prim) || IsRule3SpinAnim(anim) || BladesTwirlNow())) {
        c.auth[1] = true;
        c.noAttack = true;
        c.explicitHands = true;
        c.why = BladesTwirlNow() ? "the Blades' twirl (Y, the right Blade circling the hand): the right arm from the game's "
                                   "animation, no swings"
                                 : "the Blades' spin (Y): the right arm from the game's animation, no swings";
    }
    // held 300 ms after a context ends: the animation changes between parts of one interaction (enter / idle / exit)
    static ULONGLONG lastOn[2] = {0, 0}, lastLock = 0, lastButtons = 0, lastThrow = 0, lastExplicit = 0, lastNoAttack = 0;
    const ULONGLONG now = GetTickCount64();
    auto hold = [&](bool on, ULONGLONG& last) { if (on) last = now; return on || (f1 && last && now - last < 300); };
    g_ctxAuth[0] = hold(c.auth[0], lastOn[0]);
    g_ctxAuth[1] = hold(c.auth[1], lastOn[1]);
    g_ctxBodyLock = hold(c.bodyLock, lastLock);
    g_ctxButtons = hold(c.buttons, lastButtons);
    g_ctxThrowable = hold(c.throwable, lastThrow);
    g_ctxExplicit = hold(c.explicitHands, lastExplicit);
    g_ctxNoAttack = hold(c.noAttack, lastNoAttack);
    if (!f1) return;
    {   // every new nav* move name once (capped): a traversal the rule above does not know shows its name in the log
        static std::string navSeen;
        static int navLogs = 0;
        const char* pn = prim ? prim : "";
        const char* hp = strchr(pn, '#');
        const bool nav = _strnicmp(pn, "nav", 3) == 0 || (hp && _strnicmp(hp + 1, "nav", 3) == 0);
        if (nav && navLogs < 150) {
            std::string k(pn);
            k = "|" + k.substr(0, k.find('#')) + "|";
            if (navSeen.find(k) == std::string::npos && navSeen.size() < 60000) {
                navSeen += k;
                ++navLogs;
                Log("context: move '%s'%s", pn, c.noAttack ? " - traversal: no swings / attacks" : "");
            }
        }
    }
    // log each new animation combination with its decision (capped)
    static std::string lastKey;
    static int logs = 0;
    std::string pb(prim ? prim : ""), ab(anim ? anim : "");
    pb = pb.substr(0, pb.find('#'));
    ab = ab.substr(0, ab.find('#'));
    const std::string key = pb + "|" + ab + (sync ? "|S" : "");
    if (key != lastKey) {
        lastKey = key;
        const bool any = c.auth[0] || c.auth[1] || c.bodyLock || c.buttons || c.throwable || c.noAttack;
        static std::string lastAnyKey;
        if ((any || !lastAnyKey.empty()) && logs < 400) {
            ++logs;
            Log("context: anim '%s' move '%s'%s -> hands %s%s, body %s, %s%s", pb.c_str(), ab.c_str(), sync ? " (sync move)" : "",
                c.auth[0] ? "L" : "", c.auth[1] ? "R" : "", c.bodyLock ? "keeps the game's facing" : "follows the head",
                c.buttons ? "grip/trigger = R1/R2" : c.throwable ? "swings throw" : c.noAttack ? "no swings / attacks" : "gestures", any ? (std::string(" (") + c.why + ")").c_str() : "");
        }
        lastAnyKey = any ? key : std::string();
    }
}
std::atomic<bool> g_heroIdle{false};  // 2018: an idle animation that is not the post-attack stance

// ---- Kratos' time scale (2018 body.cpp SetHeroTimeScale + the D-203 arbiter) -------------------------------------------
// GoWR (STATIC 2026-10-20): the Lua SetTimeScaleMultiplier queues a SetTimeScaleMultiplierRequest whose vfunc 1
// (0x140c50f80) runs FUN_1409ce9a0(creature, 4, scale, 1.0): the creature's time-scale slots at +0x2b0c (blends
// +0x2b24), then their product goes to its animation (FUN_1409d3e00 -> FUN_140b23200 on +0x6650). Slot 4 = 2018's slot 5
// (the same request); creature = game object +0x198 (type 2).
constexpr uint64_t kTsSetVa = 0x1409ce9a0;
constexpr int kTsSlot = 4;
uint8_t* HeroCreature(uint8_t* hero) {
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        return cr && *(int*)(cr + 0x14) == 2 ? cr : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
float SlotRead(uint8_t* cr, int slot) {
    __try { return cr ? *(float*)(cr + 0x2b0c + slot * 4) : -1.f; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1.f; }
}
bool SetHeroTimeScale(float scale, float* prev) {
    uint8_t* cr = HeroCreature(FpHeroObject());
    if (!cr) return false;
    __try {
        if (prev) *prev = *(float*)(cr + 0x2b0c + kTsSlot * 4);
        using PFN = void(__fastcall*)(uint8_t*, int, float, float);
        ((PFN)((uint8_t*)GameVa(kTsSetVa)))(cr, kTsSlot, scale, 1.f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// D-203 (owner: "all of a sudden all my movement is sped up - walking, throwing - like the tick speed is way too fast";
// it came after throwing the axe a lot): the slot had two owners - the combat boosts and the throw boost - and each saved
// the slot's value as "normal" when it began and restored that when it ended. One starting while the other ran saved the
// OTHER's boost as normal - Kratos stayed fast for good. Now one arbiter: each owner states what it wants (or releases),
// the fastest active wish is applied; with none the slot goes back to the value it had before the first wish - never a
// speed-up (a stuck > 1 base reads as 1).
SRWLOCK g_tsLock = SRWLOCK_INIT;
float g_tsWish[4] = {0.f, 0.f, 0.f, 0.f};
bool g_tsActive = false;
float g_tsBase = 1.f, g_tsApplied = 1.f;
bool HeroTimeScaleWish(int owner, float scale) {
    if (owner < 0 || owner > 3) return false;
    AcquireSRWLockExclusive(&g_tsLock);
    g_tsWish[owner] = scale > 1.001f || scale < 0.999f ? scale : 0.f;
    float m = 0.f;
    for (float w : g_tsWish)
        if (w > 0.f && (m == 0.f || w > m)) m = w;
    bool ok = true;
    if (m == 0.f) {
        if (g_tsActive) {
            ok = SetHeroTimeScale(g_tsBase, nullptr);
            g_tsActive = false;
            g_tsApplied = g_tsBase;
        }
    } else if (!g_tsActive) {
        float prev = 1.f;
        ok = SetHeroTimeScale(m, &prev);
        if (ok) {
            g_tsBase = prev > 0.05f && prev <= 1.001f ? prev : 1.f;  // a leftover speed-up is not "normal"
            if (prev > 1.001f) Log("fp: time scale slot %d found at %.2f with no boost of ours - treated as 1.0 (D-203)", kTsSlot, prev);
            g_tsActive = true;
            g_tsApplied = m;
        }
    } else if (m != g_tsApplied) {
        ok = SetHeroTimeScale(m, nullptr);
        if (ok) g_tsApplied = m;
    }
    ReleaseSRWLockExclusive(&g_tsLock);
    return ok;
}

// D-080 diagnostic "tsdump N": Kratos' creature time-scale slots (GoWR: 6 at +0x2b0c) for N frames
std::atomic<int> g_tsDump{0};
void TsDumpTick(uint8_t* hero, const char* prim) {
    if (g_tsDump.load() <= 0) return;
    g_tsDump.fetch_sub(1);
    uint8_t* cr = HeroCreature(hero);
    if (!cr) return;
    Log("tsdump: %.2f %.2f %.2f %.2f %.2f %.2f | %s", SlotRead(cr, 0), SlotRead(cr, 1), SlotRead(cr, 2), SlotRead(cr, 3),
        SlotRead(cr, 4), SlotRead(cr, 5), prim);
}

// ---- F1 throw (2018 D-028) ---------------------------------------------------------------------------------------------
std::atomic<ULONGLONG> g_throwAt{0}, g_throwReleasedAt{0};
// Weight of the pre-throw pose for the drawn body: 1 through the throw, fading out over throw_blend_ms once
// throw_hold_ms passed after the release (the game's follow-through), 0 otherwise. F1 only.
float ThrowFreezeWeight() {
    const ULONGLONG t0 = g_throwAt.load();
    if (!t0 || !F1Now()) return 0.f;
    static const float holdMs = config::GetFloat("throw_hold_ms", 600.f), blendMs = config::GetFloat("throw_blend_ms", 250.f);
    const ULONGLONG now = GetTickCount64(), rel = g_throwReleasedAt.load();
    float since;  // ms into the fade-out
    if (rel) since = (float)(now - rel) - holdMs;
    else since = (float)(now - t0) - 1200.f;  // never released (blocked / cancelled): give up after 1.2 s
    if (since <= 0.f) return 1.f;
    if (since >= blendMs) { g_throwAt = 0; return 0.f; }
    return 1.f - since / blendMs;
}
// Game thread, every frame: boost while a throw has not released yet (max 0.7 s).
void ThrowTimeTick(bool f1) {
    static bool boosted = false;
    static const float boost = config::GetFloat("throw_timescale", 4.f);
    const ULONGLONG t0 = g_throwAt.load(), now = GetTickCount64();
    const bool want = boost > 1.01f && f1 && t0 && !g_throwReleasedAt.load() && now - t0 < 700;
    if (want == boosted) return;
    if (want) {
        if (HeroTimeScaleWish(1, boost)) boosted = true;  // D-203: through the arbiter (owner 1 = the throw)
    } else {
        HeroTimeScaleWish(1, 0.f);
        boosted = false;
        Log("fp: throw time boost off after %llu ms (released %d)", (unsigned long long)(now - t0),
            g_throwReleasedAt.load() ? 1 : 0);
    }
}

// GetCurrentWeapon's lookup (combat_gowr.h); "" when unreadable
void WeaponNameSeh(uint8_t* hero, char* out, size_t n) {
    out[0] = 0;
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        if (!cr || *(int*)(cr + 0x14) != 2) return;
        uint8_t* wm = *(uint8_t**)(cr + 0x6660);
        if (!wm) return;
        const int count = *(int*)(wm + 0x310);
        const char* name = "Bare";
        for (int i = 0; i < count && i < 16; ++i) {
            uint8_t* e = *(uint8_t**)(wm + 0x210 + (size_t)i * 0x10);
            uint8_t* w = e ? *(uint8_t**)(e + 8) : nullptr;
            const char* nm = w ? *(const char**)(w + 0xa0) : nullptr;
            if (nm && nm[0]) { name = nm; break; }
        }
        size_t k = 0;
        for (; name[k] && k + 1 < n && k < 30; ++k) out[k] = (name[k] >= 0x20 && name[k] < 0x7f) ? name[k] : '?';
        out[k] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}

int WeaponOf(const char* n) {
    if (ContainsI(n, "axe")) return 1;
    if (ContainsI(n, "blade")) return 2;
    if (ContainsI(n, "spear")) return 3;
    // GoWR owner 2026-12-09: the Blade of Olympus - the game names it "BOO" (Kratos' main.lua: GetCurrentWeapon() == "BOO")
    if (boo::IsBooWeaponName(n)) return boo::kWeapon;
    return 0;
}
const char* WeaponText(int w) {
    return w == 1 ? "axe" : w == 2 ? "Blades" : w == 3 ? "spear" : w == boo::kWeapon ? "Blade of Olympus" : "bare-handed";
}

// Kratos' root (his skeleton's joint 0, world) - the game's position for the attack logs
bool RootPos(uint8_t* hero, float out[3]) {
    __try {
        uint8_t* sk = hero ? *(uint8_t**)(hero + 0x1b0) : nullptr;
        const uint8_t* cache = sk ? *(const uint8_t**)(sk + 0x90) : nullptr;
        if (!cache) return false;
        const float* r = (const float*)(cache + (size_t)*(short*)(sk + 0xba) * 0x40);
        out[0] = r[12]; out[1] = r[13]; out[2] = r[14];
        return std::isfinite(out[0]) && std::isfinite(out[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// diagnostic `poshold <base> <ptrOff> <off> <frames>` (the 2018 LIVE "poshold" for GoWR's character controller): base 0
// = Kratos' creature, 1 = his game object; ptrOff -1 = the base itself, else the struct it points to at +ptrOff; the x /
// z at +off are written back every game tick for `frames` ticks with the values from the first one - an attack played
// meanwhile shows whether that copy holds Kratos (the "attack over" line's game movement)
struct PosHold { std::atomic<int> frames{0}; int base = 0, ptrOff = -1, off = 0; bool have = false; float x = 0.f, z = 0.f; };
PosHold g_ph;
void PosHoldTick(uint8_t* hero) {
    if (g_ph.frames.load() <= 0) return;
    __try {
        uint8_t* b = g_ph.base == 0 ? (hero ? *(uint8_t**)(hero + 0x198) : nullptr) : hero;
        if (b && g_ph.ptrOff >= 0) b = *(uint8_t**)(b + g_ph.ptrOff);
        if (!b) return;
        float* p = (float*)(b + g_ph.off);
        if (!g_ph.have) { g_ph.x = p[0]; g_ph.z = p[2]; g_ph.have = true; }
        p[0] = g_ph.x;
        p[2] = g_ph.z;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_ph.frames = 0; Log("poshold: exception - stopped"); return; }
    if (g_ph.frames.fetch_sub(1) == 1) Log("poshold: done");
}

void Once(std::atomic<bool>& flag, const char* what) {
    if (!flag.exchange(true)) Log("combat: %s - not in the GoWR port yet (GoW 2018 engine feature), skipped", what);
}

uint8_t* HeroCreatureNow() { return HeroCreature(FpHeroObject()); }
// 2018 FistAttack (D-108 / D-231 / D-234): bare-handed - GoWR: the weapon slot Bare, or the axe slot with the axe not
// in the hand (thrown)
bool FistAttack() {
    const int w = CurrentWeapon();
    return w == 0 || (w == 1 && !AxeInHand());
}

// ---- GoW 2018 D-081 / D-108 / D-151 / D-153 / D-185 / D-231: the game's melee volume test -----------------------------
// STATIC (GoWR decompile): FUN_140d0fe90(volA, volB, A, B, ctx, p6, p7, p8, mask) is called by FUN_140d0ec60 for every
// volume pair of two combat participants (A's volumes x B's volumes) - 2018's sub_1408a76e0 -> sub_1408a54b0, the same
// 9 arguments (the last = the mask of the volume's spheres the attack's CombatCollision events switched on). It sweeps two
// spheres from the last frame to this one. GoWR layout: shape data *(vol + 0x90) (2018 +0x88; floats: this frame's matrix
// [0..15], the coarse bound centre + radius [0x10..0x13], last frame's matrix [0x1c..0x2b], its bound [0x2c..0x2f]); the
// definition *(vol + 0x30) with the sphere count in byte +0x20 (2018 +0x43); the spheres (x y z radius, local to the
// matrix) at the pointers shape +0x50 (this frame) / +0xc0 (last frame); the chained world-space sets at vol + 0x68 (2018
// +0x60; node +0x00 this frame / +0x08 last frame arrays, +0x20 next, +0x2c count).
// In F1, while Kratos attacks with motion controls (D-244): his spheres' radius is raised to hit_radius (1.0 m) /
// hit_radius_fist (0.1 m, D-108 / D-231) for the game's own test, then restored. GoWR: the drawing moves only his DRAWN
// arms - the game's spheres stay on its animated arms - so for punches every sphere near a game wrist is carried onto the
// drawn hand for that test (2018: they rode the VR hands by themselves), and a missed axe / Blades swing is tested once
// more with the weapon's spheres carried onto the drawn hand(s), all of them switched on, radius hit_radius (2018 D-153 /
// D-185 laid them along the drawn weapon; axe_hit_retest / blades_hit_retest 0 = off). The game still makes the hit, the
// reaction and the damage itself. gowrvr.ini hit_radius_hook 0 = not installed.
constexpr HookSite kVolTest{"VolTest", 0x140d0fe90, 5,
    {0x48, 0x8b, 0xc4, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48}};
using PFN_VolTest = uint32_t(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
PFN_VolTest o_volTest = nullptr;
std::atomic<int> g_volLogs{0};
std::atomic<uint64_t> g_volHeroTests{0}, g_volHeroHits{0};
// D-151: the last time the game tested Kratos' attack volume against a target - his hit spheres are live only between the
// attack animation's CombatCollision On / Off events, so the first test of an attack = its wind-up is over
std::atomic<ULONGLONG> g_heroVolAt{0};
std::atomic<float> g_hitRadius{-1.f}, g_hitRadiusFist{-1.f};
bool IsHeroEntry(int64_t entry) {
    if (!entry || IsBadReadPtr((void*)entry, 8)) return false;
    const int64_t o = *(const int64_t*)entry;
    uint8_t* obj = FpHeroObject();
    if (!obj || !o) return false;
    if (o == (int64_t)obj) return true;
    return !IsBadReadPtr(obj + 0x198, 8) && o == *(const int64_t*)(obj + 0x198);  // (the creature)
}
// the hands' corrections game wrist -> drawn wrist (world) of the latest / previous hero copy
struct HandK { bool valid[2] = {false, false}; V3 at[2]; Mat4 K[2]; };
HandK HandCorrections(bool previous) {
    HandK h;
    for (int s = 0; s < 2; ++s) {
        Mat4 g, d;
        h.valid[s] = DrawnHandCorrection(s, previous, &g, &d);
        if (h.valid[s]) { h.at[s] = Pos(g); h.K[s] = Mul(AffineInverse(g), d); }
    }
    return h;
}
// a world point within lim of a game wrist (hands: bit 0 left, bit 1 right) -> the same spot on the drawn hand
bool CarryPoint(const HandK& h, int hands, float lim, float* p) {
    int best = -1;
    float bd = lim * lim;
    for (int s = 0; s < 2; ++s) {
        if (!((hands >> s) & 1) || !h.valid[s]) continue;
        const float dx = p[0] - h.at[s].x, dy = p[1] - h.at[s].y, dz = p[2] - h.at[s].z, d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < bd) { bd = d2; best = s; }
    }
    if (best < 0) return false;
    const V3 q = XformPoint(V3{p[0], p[1], p[2]}, h.K[best]);
    p[0] = q.x; p[1] = q.y; p[2] = q.z;
    return true;
}
void ToLocal(const float* m, const float* w, float* o) {  // w x m^-1 for a rigid (scaled) row-major m
    const float d[3] = {w[0] - m[12], w[1] - m[13], w[2] - m[14]};
    for (int r = 0; r < 3; ++r) {
        const float l2 = m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2];
        o[r] = l2 > 1e-8f ? (d[0] * m[r * 4] + d[1] * m[r * 4 + 1] + d[2] * m[r * 4 + 2]) / l2 : 0.f;
    }
}
void FromLocal(const float* m, const float* l, float* o) {
    for (int c = 0; c < 3; ++c) o[c] = m[12 + c] + l[0] * m[c] + l[1] * m[4 + c] + l[2] * m[8 + c];
}
// the volume's spheres as they were (restored after each test of ours)
struct VolSave {
    float* s = nullptr;
    float* cur = nullptr;
    float* prev = nullptr;
    int n = 0;
    float sv[32 * 4], spv[32 * 4], bound[8];
    struct Ch { float* a; float v[4]; } ch[256];
    int nch = 0;
};
void VolSaveAll(int64_t volA, VolSave& v) {
    memcpy(v.sv, v.cur, (size_t)v.n * 16);
    memcpy(v.spv, v.prev, (size_t)v.n * 16);
    memcpy(v.bound, v.s + 0x10, 16);
    memcpy(v.bound + 4, v.s + 0x2c, 16);
    v.nch = 0;
    int64_t node = !IsBadReadPtr((void*)(volA + 0x68), 8) ? *(const int64_t*)(volA + 0x68) : 0;
    for (int guard = 0; node && guard < 16 && !IsBadReadPtr((void*)node, 0x34); ++guard) {
        float* ac = *(float**)node;
        float* ap = *(float**)(node + 8);
        const int cnt = *(const int*)(node + 0x2c);
        if (ac && ap && cnt > 0 && cnt <= 32 && !IsBadWritePtr(ac, (size_t)cnt * 16) && !IsBadWritePtr(ap, (size_t)cnt * 16))
            for (int i = 0; i < cnt && v.nch + 2 <= 256; ++i) {
                v.ch[v.nch].a = ac + i * 4; memcpy(v.ch[v.nch].v, ac + i * 4, 16); ++v.nch;
                v.ch[v.nch].a = ap + i * 4; memcpy(v.ch[v.nch].v, ap + i * 4, 16); ++v.nch;
            }
        node = *(const int64_t*)(node + 0x20);
    }
}
void VolRestore(const VolSave& v) {
    for (int i = v.nch - 1; i >= 0; --i) memcpy(v.ch[i].a, v.ch[i].v, 16);
    memcpy(v.cur, v.sv, (size_t)v.n * 16);
    memcpy(v.prev, v.spv, (size_t)v.n * 16);
    memcpy(v.s + 0x10, v.bound, 16);
    memcpy(v.s + 0x2c, v.bound + 4, 16);
}
// GoWR: the spheres near the game's wrists (hands, lim) carried onto the drawn hands - this frame's with the latest copy's
// correction, last frame's with the one before; radius > 0: those spheres get it and their mask bits (out). The coarse
// bound is put round the result. Returns how many spheres were carried; *farM = the farthest carry (m)
int VolOnDrawnHands(VolSave& v, int hands, float lim, float radius, int64_t* maskOut, float* farM) {
    const HandK hc = HandCorrections(false), hp = HandCorrections(true);
    const HandK& hpv = hp.valid[0] || hp.valid[1] ? hp : hc;
    if (!hc.valid[0] && !hc.valid[1]) return 0;
    float* s = v.s;
    const float* M = s;
    const float* Mp = s + 0x1c;
    const float tx = v.cur[0] - M[12], ty = v.cur[1] - M[13], tz = v.cur[2] - M[14];
    const bool world = tx * tx + ty * ty + tz * tz < 25.f || fabsf(M[12]) + fabsf(M[13]) + fabsf(M[14]) < 1.f;
    int moved = 0;
    float mc[3] = {0.f, 0.f, 0.f}, mp[3] = {0.f, 0.f, 0.f};
    int nc = 0;
    float wcs[32][3];
    *farM = 0.f;
    for (int i = 0; i < v.n; ++i) {
        float wc[3], wp[3];
        if (world) { memcpy(wc, v.cur + i * 4, 12); memcpy(wp, v.prev + i * 4, 12); }
        else { FromLocal(M, v.cur + i * 4, wc); FromLocal(Mp, v.prev + i * 4, wp); }
        const float w0[3] = {wc[0], wc[1], wc[2]};
        const bool a = CarryPoint(hc, hands, lim, wc);
        const bool b = CarryPoint(hpv, hands, lim, wp);
        if (a || b) {
            ++moved;
            const float dx = wc[0] - w0[0], dy = wc[1] - w0[1], dz = wc[2] - w0[2];
            *farM = fmaxf(*farM, sqrtf(dx * dx + dy * dy + dz * dz));
            if (world) { memcpy(v.cur + i * 4, wc, 12); memcpy(v.prev + i * 4, wp, 12); }
            else { ToLocal(M, wc, v.cur + i * 4); ToLocal(Mp, wp, v.prev + i * 4); }
            if (radius > 0.f) {
                v.cur[i * 4 + 3] = radius;
                v.prev[i * 4 + 3] = radius;
                if (i < 63) *maskOut |= (int64_t)(1ull << i);
            }
        }
        for (int c = 0; c < 3; ++c) { mc[c] += wc[c]; mp[c] += wp[c]; }
        memcpy(wcs[nc++], wc, 12);
    }
    for (int i = 0; i + 1 < v.nch; i += 2) {  // the chained world-space sets (this frame / last frame entries in pairs)
        float* ac = v.ch[i].a;
        float* ap = v.ch[i + 1].a;
        const bool a = CarryPoint(hc, hands, lim, ac);
        const bool b = CarryPoint(hpv, hands, lim, ap);
        if (a || b) {
            ++moved;
            if (radius > 0.f) { ac[3] = radius; ap[3] = radius; }
        }
    }
    if (!moved || !nc) return moved;
    for (int c = 0; c < 3; ++c) { mc[c] /= (float)nc; mp[c] /= (float)nc; }
    float reach = 0.f;
    for (int i = 0; i < nc; ++i) {
        const float dx = wcs[i][0] - mc[0], dy = wcs[i][1] - mc[1], dz = wcs[i][2] - mc[2];
        reach = fmaxf(reach, sqrtf(dx * dx + dy * dy + dz * dz));
    }
    const float bx = s[0x10] - M[12], by = s[0x11] - M[13], bz = s[0x12] - M[14];
    const bool boundWorld = bx * bx + by * by + bz * bz < 25.f || fabsf(M[12]) + fabsf(M[13]) + fabsf(M[14]) < 1.f;
    if (boundWorld) { memcpy(s + 0x10, mc, 12); memcpy(s + 0x2c, mp, 12); }
    else { ToLocal(M, mc, s + 0x10); ToLocal(Mp, mp, s + 0x2c); }
    const float rr = fmaxf(radius, 0.1f);
    s[0x13] = fmaxf(s[0x13], reach + rr + 0.5f);
    s[0x2f] = fmaxf(s[0x2f], reach + rr + 0.5f);
    return moved;
}
// GoWR owner 2026-11-02 ("swinging at a tree in front of me only gives particles when I turn my head 15 degrees right, body and hands still"; "the hit is wrong
// by 45 degrees to the left"; "it's like all hits"): the head turns the attack (D-066: aimed at the view), so the game's own weapon swings somewhere else while the
// drawn one stays. STATIC: FUN_1409bdb60 -> FUN_1409bd7b0(participant, item, entry = {joint hash, reach, back}, ..) casts FUN_1403e9a50 along a joint of the item's
// skeleton read through FUN_140601bc0. Weapons: those reads are answered on the drawn weapon (drawbody_gowr AttackJointFix), so the game's own ray, reach and back
// are used. Fists: Kratos' joints stay the game's for everything else, so only this ray is carried by the hand's correction. The participant is *creature, whose +8 is
// the object (FUN_1409bd7b0 ignores that object in its query). The first version asked item +8 / parent +0x140 and may never have matched. gowrvr.ini weapon_ray_on_hand 0 = off
thread_local bool t_rayFist = false;
using PFN_WeaponRay = void(__fastcall*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
using PFN_RayCast = int(__fastcall*)(float*, float*, void*, void*);
PFN_WeaponRay o_weaponRay = nullptr;
PFN_RayCast o_rayCast = nullptr;
constexpr HookSite kWeaponRay{"WeaponRay", 0x1409bd7b0, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56}};
constexpr HookSite kRayCast{"RayCast", 0x1403e9a50, 5,
    {0x40, 0x53, 0x55, 0x56, 0x57, 0x48, 0x81, 0xec, 0x58, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x05, 0xd5}};
bool RayIsHeroSeh(uint64_t participant) {
    __try {
        uint8_t* cr = participant ? *(uint8_t**)participant : nullptr;
        return cr && *(uint8_t**)(cr + 8) == FpHeroObject();
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void __fastcall hk_WeaponRay(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h, uint64_t i) {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> on{true};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        on = config::GetFloat("weapon_ray_on_hand", 1.f) > 0.5f;
    }
    t_rayFist = on.load() && g_attackStartMs.load() && FpMode() == 1 && MotionControls() && FistAttack() && RayIsHeroSeh(a);
    o_weaponRay(a, b, c, d, e, f, g, h, i);
    t_rayFist = false;
}
int __fastcall hk_RayCast(float* start, float* end, void* query, void* result) {
    if (!t_rayFist || !start || !end) return o_rayCast(start, end, query, result);
    const HandK hc = HandCorrections(false);
    float a[4] = {start[0], start[1], start[2], start[3]}, b[4] = {end[0], end[1], end[2], end[3]};
    const bool ca = CarryPoint(hc, 3, 1.f, a), cb = CarryPoint(hc, 3, 1.f, b);
    return ca || cb ? o_rayCast(a, b, query, result) : o_rayCast(start, end, query, result);
}
// GoW 2018 D-198 (the melee test's stages, counted while Kratos' held attack is tested, results unchanged): STATIC GoWR
// FUN_140d0fe90 volume test -> FUN_140d0fc70 target spheres (a sphere counts when its definition flags have 0x200 and it is
// active, FUN_1403b8ac0) -> FUN_140d10420 the sweep of one sphere pair (time of impact) -> FUN_140d10bd0 the contact, which
// builds the hit: the contact point comes from where the two swept spheres meet, so WHERE an enemy is hit is where the spheres
// are. 2018's direction-only body parts (D-199, flag 0x4000; off there since D-200) do not exist in GoWR's contact code.
// gowrvr.ini hit_stage_log 0 = not installed
thread_local bool t_meleeTest = false;
std::atomic<uint64_t> g_stSweep{0}, g_stSweepHit{0}, g_stContact{0}, g_stContactRej{0};
using PFN_Sweep = uint64_t(__fastcall*)(int64_t);
PFN_Sweep o_sweep = nullptr, o_contact = nullptr;
uint64_t __fastcall hk_Sweep(int64_t c) {
    const uint64_t r = o_sweep(c);
    if (t_meleeTest) { ++g_stSweep; if ((uint8_t)r) ++g_stSweepHit; }
    return r;
}
uint64_t __fastcall hk_Contact(int64_t c) {
    const uint64_t r = o_contact(c);
    if (t_meleeTest) { ++g_stContact; if (!(uint8_t)r) ++g_stContactRej; }
    return r;
}
constexpr HookSite kSweep{"VolSweep", 0x140d10420, 11,
    {0x40, 0x55, 0x56, 0x48, 0x8d, 0xac, 0x24, 0x48, 0xff, 0xff, 0xff, 0x48, 0x81, 0xec, 0xb8, 0x01}};
constexpr HookSite kContact{"VolContact", 0x140d10bd0, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20, 0x55}};
void StageLog() {
    static std::atomic<ULONGLONG> last{0};
    const ULONGLONG now = GetTickCount64();
    if (now - last.load() < 10000) return;
    last = now;
    const uint64_t sw = g_stSweep.exchange(0);
    if (!sw) return;
    Log("combat: melee test stages, 10 s - sphere-pair sweeps %llu -> contact %llu | contact checks %llu, rejected %llu (D-198)",
        (unsigned long long)sw, (unsigned long long)g_stSweepHit.exchange(0), (unsigned long long)g_stContact.exchange(0),
        (unsigned long long)g_stContactRej.exchange(0));
}
// GoW 2018 D-196 / D-197 TargetDiag, for all three weapons: per target within 3 m of the drawn weapon, hit or miss, how far its centre
// and its nearest hurt sphere are from it (6 lines per attack, 300 in all). Read only
float SegDistance(const float* p, const float* a, const float* b) {
    const float ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const float l2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    float t = l2 > 1e-8f ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / l2 : 0.f;
    t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
    const float q[3] = {a[0] + ab[0] * t - p[0], a[1] + ab[1] * t - p[1], a[2] + ab[2] * t - p[2]};
    return sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
}
void TargetDiagSeh(int64_t volB, const float seg[][2][3], int nseg, bool hit, bool retested, const char* weapon) {
    __try {
        const float* sh = *(const float**)(volB + 0x90);
        const int64_t def = *(const int64_t*)(volB + 0x30);
        if (!sh || !def) return;
        const int n = *(const uint8_t*)(def + 0x20);
        if (n <= 0 || n > 64) return;
        const float* sp = *(const float* const*)((const uint8_t*)sh + 0x50);
        auto dist = [&](const float* w) {
            float d = 1e9f;
            for (int g = 0; g < nseg; ++g) d = fminf(d, SegDistance(w, seg[g][0], seg[g][1]));
            return d;
        };
        float c[3];
        const float ox = sh[0x10] - sh[12], oy = sh[0x11] - sh[13], oz = sh[0x12] - sh[14];
        if (ox * ox + oy * oy + oz * oz < 25.f) memcpy(c, sh + 0x10, 12);
        else FromLocal(sh, sh + 0x10, c);
        const float centre = dist(c);
        if (centre > 3.f || !sp) return;
        float nearD = 1e9f, nearR = 0.f;
        for (int i = 0; i < n; ++i) {
            float w[3];
            FromLocal(sh, sp + i * 4, w);
            const float d = dist(w) - sp[i * 4 + 3];
            if (d < nearD) { nearD = d; nearR = sp[i * 4 + 3]; }
        }
        static ULONGLONG attack = 0;
        static int perAttack = 0;
        static std::atomic<int> total{0};
        const ULONGLONG a = g_attackStartMs.load();
        if (a != attack) { attack = a; perAttack = 0; }
        if (perAttack >= 6 || total.load() >= 300) return;
        ++perAttack;
        ++total;
        Log("combat: %s vs target (%s%s): its centre %.2f m from the weapon, %d hurt spheres, the nearest %.2f m beyond its radius %.2f",
            weapon, hit ? "HIT" : "miss", retested ? ", re-tested" : "", centre, n, nearD, nearR);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// what VolAlongWeapon laid (the evidence lines): the first list's spheres, the weapon's length, the capsule's radius round it, the
// first sphere's radius, the farthest point from the grip (0 = D-153's layout), the chained sets' spheres
struct CapsuleNote { int n = 0; float len = 0.f, around = 0.f, first = 0.f, reach = 0.f; int chained = 0; };
// GoW 2018 D-153 / D-185 hk_VolTest, 1:1: BOTH sphere lists laid along the weapon in the player's hand (grip -> head, this
// frame's and the last, spread over the segments), radius R, every sphere of the first list switched on, the coarse bound
// round all of it. Restored by VolRestore. Returns the mask to add; *gameSphere = the game's sphere 0 (world), *mid = the
// first segment's middle.
// GoWR owner 2026-12-09 night ("make spear and blade of olympus have range of up to 2.5 meters, dont do hit radius only at the
// top ... it should be the whole radius"): capReach > 0 (one segment: the spear / the Blade of Olympus) = fp/hitreach.h's
// capsule - sphere k of K at the middle of its K-th of the weapon with its own radius, a capsule round the whole weapon that
// reaches capReach from the grip (D-153's layout put a list of ONE sphere at the head only). *cap = what was laid (may be null)
int64_t VolAlongWeapon(int64_t volA, VolSave& v, const float segC[2][2][3], const float segP[2][2][3], int nseg, float R, float* gameSphere,
                       float* mid, float capReach = 0.f, CapsuleNote* cap = nullptr) {
    float* s = v.s;
    const float* M = s;
    const float* Mp = s + 0x1c;
    const float tx = v.sv[0] - M[12], ty = v.sv[1] - M[13], tz = v.sv[2] - M[14];
    const bool world = tx * tx + ty * ty + tz * tz < 25.f || fabsf(M[12]) + fabsf(M[13]) + fabsf(M[14]) < 1.f;
    const bool capsule = capReach > 0.f && nseg == 1;
    float capL = 0.f, radMax = R;
    if (capsule) {
        const float dx = segC[0][1][0] - segC[0][0][0], dy = segC[0][1][1] - segC[0][0][1], dz = segC[0][1][2] - segC[0][0][2];
        capL = sqrtf(dx * dx + dy * dy + dz * dz);
        radMax = 0.f;
    }
    // point k of K along the segments, and its radius
    auto along = [&](int k, int K, float* wc, float* wp, float* rad) {
        *rad = R;
        float ct = 1.f, cr = R;
        if (capsule && hitreach::CapsuleSphere(k, K, capL, capReach, &ct, &cr)) {
            for (int c = 0; c < 3; ++c) {
                wc[c] = segC[0][0][c] + (segC[0][1][c] - segC[0][0][c]) * ct;
                wp[c] = segP[0][0][c] + (segP[0][1][c] - segP[0][0][c]) * ct;
            }
            *rad = cr;
            radMax = fmaxf(radMax, cr);
            return;
        }
        const int per = (K + nseg - 1) / nseg;
        int sg = per > 0 ? k / per : 0;
        if (sg >= nseg) sg = nseg - 1;
        const int kk = k - sg * per;
        const float t = per > 1 ? (float)kk / (float)(per - 1) : 1.f;
        for (int c = 0; c < 3; ++c) {
            wc[c] = segC[sg][0][c] + (segC[sg][1][c] - segC[sg][0][c]) * t;
            wp[c] = segP[sg][0][c] + (segP[sg][1][c] - segP[sg][0][c]) * t;
        }
        radMax = fmaxf(radMax, R);
    };
    if (world) memcpy(gameSphere, v.sv, 12);
    else FromLocal(M, v.sv, gameSphere);
    for (int i = 0; i < v.n; ++i) {
        float wc[3], wp[3], rad = R;
        along(i, v.n, wc, wp, &rad);
        if (world) { memcpy(v.cur + i * 4, wc, 12); memcpy(v.prev + i * 4, wp, 12); }
        else { ToLocal(M, wc, v.cur + i * 4); ToLocal(Mp, wp, v.prev + i * 4); }
        v.cur[i * 4 + 3] = rad;
        v.prev[i * 4 + 3] = rad;
    }
    if (cap) {
        cap->n = v.n;
        cap->len = capL;
        cap->around = capsule ? hitreach::CapsuleRadius(capL, capReach) : R;
        cap->first = v.n > 0 ? v.cur[3] : R;
        cap->reach = capsule ? hitreach::CapsuleReach(v.n, capL, capReach) : 0.f;
        cap->chained = 0;
    }
    // the chained world-space sets (vol + 0x68; saved by VolSaveAll, which keeps at most 128 of them)
    int64_t node = !IsBadReadPtr((void*)(volA + 0x68), 8) ? *(const int64_t*)(volA + 0x68) : 0;
    int left = v.nch / 2;
    for (int guard = 0; node && guard < 16 && !IsBadReadPtr((void*)node, 0x34); ++guard) {
        float* ac = *(float**)node;
        float* ap = *(float**)(node + 8);
        const int cnt = *(const int*)(node + 0x2c);
        if (ac && ap && cnt > 0 && cnt <= 32 && !IsBadWritePtr(ac, (size_t)cnt * 16) && !IsBadWritePtr(ap, (size_t)cnt * 16))
            for (int i = 0; i < cnt && left > 0; ++i, --left) {
                float wc[3], wp[3], rad = R;
                along(i, cnt, wc, wp, &rad);
                memcpy(ac + i * 4, wc, 12);
                memcpy(ap + i * 4, wp, 12);
                ac[i * 4 + 3] = rad;
                ap[i * 4 + 3] = rad;
                if (cap) ++cap->chained;
            }
        node = *(const int64_t*)(node + 0x20);
    }
    float mc[3], mp[3], reach = 0.f;
    for (int c = 0; c < 3; ++c) { mc[c] = 0.5f * (segC[0][0][c] + segC[0][1][c]); mp[c] = 0.5f * (segP[0][0][c] + segP[0][1][c]); }
    for (int sg = 0; sg < nseg; ++sg)
        for (int e = 0; e < 2; ++e) {
            const float dx = segC[sg][e][0] - mc[0], dy = segC[sg][e][1] - mc[1], dz = segC[sg][e][2] - mc[2];
            reach = fmaxf(reach, sqrtf(dx * dx + dy * dy + dz * dz));
        }
    const float bx = v.bound[0] - M[12], by = v.bound[1] - M[13], bz = v.bound[2] - M[14];
    const bool boundWorld = bx * bx + by * by + bz * bz < 25.f || fabsf(M[12]) + fabsf(M[13]) + fabsf(M[14]) < 1.f;
    if (boundWorld) { memcpy(s + 0x10, mc, 12); memcpy(s + 0x2c, mp, 12); }
    else { ToLocal(M, mc, s + 0x10); ToLocal(Mp, mp, s + 0x2c); }
    s[0x13] = s[0x2f] = reach + radMax + 0.5f;
    memcpy(mid, mc, 12);
    return v.n >= 63 ? -1 : (int64_t)((1ull << v.n) - 1);
}
uint32_t __fastcall hk_VolTest(int64_t volA, int64_t volB, int64_t A, int64_t B, int64_t ctx, int64_t p6, int64_t p7,
                               int64_t p8, int64_t p9) {
    const uint64_t perfA = __rdtsc();  // (perf: the mod's look at every volume test, up to the game's own)
    if (g_hitRadius.load() < -0.5f) g_hitRadius = config::GetFloat("hit_radius", 1.0f);
    if (g_hitRadiusFist.load() < -0.5f) g_hitRadiusFist = config::GetFloat("hit_radius_fist", 0.1f);
    const float R0 = g_hitRadius.load();
    {   // diagnostic: the first calls' attacker / victim entries vs Kratos' object and creature
        static std::atomic<int> diag{0};
        if (diag.fetch_add(1) < 12) {
            uint8_t* obj = FpHeroObject();
            const int64_t a0 = A && !IsBadReadPtr((void*)A, 8) ? *(const int64_t*)A : 0;
            const int64_t b0 = B && !IsBadReadPtr((void*)B, 8) ? *(const int64_t*)B : 0;
            Log("combat: volume test A[0] %p B[0] %p | Kratos object %p creature %p | heroA %d heroB %d", (void*)a0, (void*)b0,
                obj, obj && !IsBadReadPtr(obj + 0x198, 8) ? *(void**)(obj + 0x198) : nullptr, (int)IsHeroEntry(A),
                (int)IsHeroEntry(B));
        }
    }
    float* s = nullptr;
    const bool heroA = FpMode() == 1 && g_on.load() && IsHeroEntry(A);
    if (heroA) g_heroVolAt = GetTickCount64();  // D-151
    if (R0 > 0.f && heroA && MotionControls() && volA && !IsBadReadPtr((void*)(volA + 0x90), 8)) {  // D-244: no boost without
        s = *(float**)(volA + 0x90);
        if (s && IsBadReadPtr(s, 0x30 * 4)) s = nullptr;
    }
    perf::Add(perf::kVolTest, __rdtsc() - perfA);
    if (!s) return o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9);
    // GoWR owner 2026-11-28 (Atreus as Kratos, B1): Atreus' bow melee is a weapon hit along the drawn bow (drawbody slot 3,
    // limb tip to limb tip), as the spear - not a punch (his weapon reads 0, which FistAttack takes for bare hands)
    static const bool bowRetestOn = config::GetFloat("bow_hit_retest", 1.f) > 0.5f;
    static const int bowHandHits = config::GetFloat("bow_hand", 1.f) > 0.5f ? 2 : 1;
    const bool bowMelee = bowRetestOn && !PlayerIsKratos() && AtreusBowInHand();
    const bool fist = FistAttack() && !bowMelee;
    const float R = fist ? g_hitRadiusFist.load() : R0;  // (Kratos attacking only: the weapon read is not free)
    const int64_t def = !IsBadReadPtr((void*)(volA + 0x30), 8) ? *(const int64_t*)(volA + 0x30) : 0;
    const int n = def && !IsBadReadPtr((void*)(def + 0x20), 1) ? *(const uint8_t*)(def + 0x20) : 0;
    float* cur = *(float**)((uint8_t*)s + 0x50);
    float* prev = *(float**)((uint8_t*)s + 0xc0);
    if (n <= 0 || n > 32 || !cur || !prev || IsBadWritePtr(cur, (size_t)n * 16) || IsBadWritePtr(prev, (size_t)n * 16))
        return o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9);
    static thread_local VolSave v;
    v.s = s; v.cur = cur; v.prev = prev; v.n = n;
    VolSaveAll(volA, v);
    if (g_volLogs.fetch_add(1) < 16) {
        char t[256];
        int o = 0;
        for (int i = 0; i < n && o < 230; ++i) o += sprintf_s(t + o, sizeof(t) - o, " %.2f", cur[i * 4 + 3]);
        Log("combat: Kratos' attack volume %p: %d spheres, radii%s (bound %.2f) -> %.2f%s", (void*)volA, n, t, s[0x13], R,
            fist ? " (punch: on the drawn hands)" : "");
    }
    // GoWR owner 2026-11-08 ("too close to the enemies the hits don't register - Thor didn't feel good to fight; look up how
    // the GoW 2018 VR mod did it"). 2018's punch hit with the game's own punch sphere, 0.60 m (D-081's "Kratos' real
    // sphere radii ... and 0.60"); its hit_radius_fist 0.1 (D-231) only RAISES, so that sphere stayed 0.60. GoWR's punch
    // volume has no such sphere (owner log 2026-11-03: radii 0.10 x 5, 0.75, 0.37, 0.15, 0.22, 0.15), so with 0.1 the
    // drawn fist had to touch the enemy's hurt sphere itself - a short punch up close went by. Now the spheres the punch
    // switched on (mask) get 2018's punch sphere: hit_radius_punch (0.60); the rest hit_radius_fist as before
    static const float punchR = config::GetFloat("hit_radius_punch", 0.60f);
    float Rmax = R;
    for (int i = 0; i < n; ++i) {
        const float Ri = fist && punchR > R && i < 64 && ((uint64_t)p9 >> i & 1) ? punchR : R;
        Rmax = fmaxf(Rmax, Ri);
        if (cur[i * 4 + 3] > 0.f && cur[i * 4 + 3] < Ri) cur[i * 4 + 3] = Ri;
        if (prev[i * 4 + 3] > 0.f && prev[i * 4 + 3] < Ri) prev[i * 4 + 3] = Ri;
    }
    if (fist) {  // (evidence: which spheres a punch switches on - each new mask once, the first 12)
        static uint64_t masks[12];
        static int nMasks = 0;
        bool known = false;
        for (int i = 0; i < nMasks; ++i) known |= masks[i] == (uint64_t)p9;
        if (!known && nMasks < 12) {
            masks[nMasks++] = (uint64_t)p9;
            Log("combat: punch spheres switched on: mask %llx of %d - raised to %.2f (hit_radius_punch), the rest %.2f (anim '%s')",
                (unsigned long long)p9, n, punchR, R, FpAnimName());
        }
    }
    if (s[0x13] > 0.f && s[0x13] < Rmax + 0.5f) s[0x13] = Rmax + 0.5f;  // the coarse bound must not reject the bigger spheres
    if (s[0x2f] > 0.f && s[0x2f] < Rmax + 0.5f) s[0x2f] = Rmax + 0.5f;
    if (fist) {  // GoWR: the punch's spheres on the drawn fists (2018: they rode the VR hands)
        int64_t unused = 0;
        float farM = 0.f;
        // (owner 2026-11-02: "like in gow 2018": there the punch's sphere rides the hand whatever the pose - 1 m, not 0.6)
        const int moved = VolOnDrawnHands(v, 3, 1.f, 0.f, &unused, &farM);
        static std::atomic<int> logs{0};
        if (moved && logs.fetch_add(1) < 12)
            Log("combat: punch spheres carried onto the drawn hands (%d of %d, up to %.2f m)", moved, n, farM);
    }
    // GoWR owner 2026-11-02 ("make the axe hit where I hit it in first person"). Owner logs: in 2018 the game's own spheres were 0.26 - 0.96 m
    // from the drawn axe, because the mod edits the pose the game reads (enemies hit at 1.0 - 1.65 m from the axe). GoWR moves only the
    // drawing: its spheres stay on the game's axe, 0.82 - 1.85 m off, and its own enlarged test hit enemies 2 - 2.6 m from the axe in the
    // player's hand. In a held weapon attack with the drawn weapon known that test is left out: the hit comes only from the spheres laid
    // along the weapon in the hand (below). gowrvr.ini hit_on_drawn_weapon 0 = the game's test first, as 2018
    static const bool drawnOnly = config::GetFloat("hit_on_drawn_weapon", 1.f) > 0.5f;
    bool skipGame = false;
    if (drawnOnly && !fist && g_attackStartMs.load()) {
        const int w = CurrentWeapon();
        float ta[2][3], tb[2][3];
        if (w == 1) skipGame = AxeInHand() && config::GetFloat("axe_hit_retest", 1.f) > 0.5f && WeaponHitSegment(0, ta, tb);
        // (GoWR 2026-12-09: the Blade of Olympus as the spear - the right hand's weapon segment, its whole 2.4 m blade)
        else if (w == 3 || w == boo::kWeapon) skipGame = config::GetFloat("axe_hit_retest", 1.f) > 0.5f && WeaponHitSegment(2, ta, tb);
        else if (w == 2) skipGame = !BladesOutRaw() && config::GetFloat("blades_hit_retest", 1.f) > 0.5f &&
                                    (WeaponHitSegment(1, ta, tb) || WeaponHitSegment(2, ta, tb));
        else if (bowMelee) skipGame = WeaponHitSegment(3, ta, tb);
    }
    t_meleeTest = g_attackStartMs.load() != 0;
    const uint32_t res = skipGame ? 0 : o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9);
    t_meleeTest = false;
    VolRestore(v);
    ++g_volHeroTests;
    if (res) ++g_volHeroHits;
    // D-153 / D-185: a missed axe / Blades swing once more with the weapon's spheres on the drawn hand(s)
    static const bool retestOn = config::GetFloat("axe_hit_retest", 1.f) > 0.5f;
    static const bool bladesRetestOn = config::GetFloat("blades_hit_retest", 1.f) > 0.5f;
    const int weapon = CurrentWeapon();
    const bool held = g_attackStartMs.load() != 0;
    int hands = 0;
    // axe / spear / the Blade of Olympus: the right hand
    if (!res && held && retestOn && !fist && ((weapon == 1 && AxeInHand()) || weapon == 3 || weapon == boo::kWeapon)) hands = 2;
    // (a spin / throw: the Blades are out on their chains - the game's own test, as the drawn Blades follow its move)
    else if (!res && held && bladesRetestOn && weapon == 2 && !BladesOutRaw()) hands = 3;   // the Blades: both
    // Atreus' bow: the bow hand (gowrvr.ini bow_hand 1 = right, the default; 0 = left)
    else if (!res && held && bowMelee) hands = bowHandHits;
    uint32_t out = res;
    // GoWR owner 2026-11-02 ("make sure the axe, fist and Blades hit radius and precision are like in the GoW 2018 VR mod"): the
    // spheres were only carried by the hand's correction, keeping the game's animated layout - not 2018's rule. Now as 2018
    float segC[2][2][3], segP[2][2][3];
    int nseg = 0;
    if (bowMelee && hands && WeaponHitSegment(3, segC[0], segP[0])) nseg = 1;
    else if (hands == 2 && weapon != 3 && weapon != boo::kWeapon && WeaponHitSegment(0, segC[0], segP[0])) nseg = 1;
    else if (hands == 2 && (weapon == 3 || weapon == boo::kWeapon) && WeaponHitSegment(2, segC[0], segP[0])) nseg = 1;
    else if (hands == 3) {
        if (WeaponHitSegment(1, segC[nseg], segP[nseg])) ++nseg;
        if (WeaponHitSegment(2, segC[nseg], segP[nseg])) ++nseg;
    }
    // GoWR owner 2026-12-09 night ("make spear and blade of olympus have range of up to 2.5 meters, dont do hit radius only at
    // the top (or atleast thats what it feels like rn), it should be the whole radius"): the spear and the Blade of Olympus are
    // a capsule round their whole length, grip -> hitSurfaceJoint, reaching gowrvr.ini spear_hit_reach / boo_hit_reach (2.5 m)
    // from the grip whatever the volume's sphere count (fp/hitreach.h; the evening's spear_hit_radius 1.3 m is gone); the rest
    // hit_radius along the weapon as before
    static const float spearReach = fminf(fmaxf(config::GetFloat("spear_hit_reach", hitreach::kSpearReach), 0.5f), 4.f);
    static const float booReach = fminf(fmaxf(config::GetFloat("boo_hit_reach", hitreach::kBooReach), 0.5f), 4.f);
    const float Rw = R0;
    const float capReach = !bowMelee && hitreach::CapsuleWeapon(weapon) ? (weapon == 3 ? spearReach : booReach) : 0.f;
    if (nseg > 0) {
        float g0[3], mc[3];
        CapsuleNote cn;
        const int64_t mask = VolAlongWeapon(volA, v, segC, segP, nseg, Rw, g0, mc, capReach, &cn);
        t_meleeTest = true;
        const uint32_t res2 = o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9 | mask);
        t_meleeTest = false;
        VolRestore(v);
        static std::atomic<uint32_t> nRetest{0}, nHit{0};
        static std::atomic<int> evid{0};
        ++nRetest;
        if (res2) { ++nHit; out = res2; }
        if (cn.reach > 0.f) {  // the capsule: once per weapon / sphere count (and every 10 s its hits)
            static std::atomic<int> seen[2][33];
            static std::atomic<uint32_t> capTests[2], capHits[2];
            static std::atomic<ULONGLONG> capLog{0};
            const int wi = weapon == 3 ? 0 : 1;
            ++capTests[wi];
            if (res2) ++capHits[wi];
            if (cn.n >= 1 && cn.n <= 32 && seen[wi][cn.n].exchange(1) == 0)
                Log("combat: %s hits - a capsule round the whole weapon: %.2f m grip -> its hit point, %d sphere%s laid along it "
                    "(radius %.2f each, %.2f m round the weapon everywhere; %d more in the chained sets), the farthest %.2f m from the "
                    "grip (%s_hit_reach %.2f)", WeaponText(weapon), cn.len, cn.n, cn.n == 1 ? "" : "s", cn.first, cn.around,
                    cn.chained, cn.reach, wi == 0 ? "spear" : "boo", capReach);
            const ULONGLONG tn = GetTickCount64();
            ULONGLONG t0 = capLog.load();
            if (!t0) capLog = tn;
            else if (tn - t0 > 10000 && capLog.compare_exchange_strong(t0, tn)) {
                const uint32_t a = capTests[0].exchange(0), ah = capHits[0].exchange(0), b = capTests[1].exchange(0),
                               bh = capHits[1].exchange(0);
                if (a || b)
                    Log("combat: capsule hits, 10 s - the spear %u of %u re-tests, the Blade of Olympus %u of %u", ah, a, bh, b);
            }
        }
        if (evid.fetch_add(1) < 3) {
            auto dist = [](const float* a, const float* b) {
                return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
            };
            float* sB = volB && !IsBadReadPtr((void*)(volB + 0x90), 8) ? *(float**)(volB + 0x90) : nullptr;
            float tgt = -1.f;
            if (sB && !IsBadReadPtr(sB, 0x14 * 4)) {
                float tw[3];
                const float ox = sB[0x10] - sB[12], oy = sB[0x11] - sB[13], oz = sB[0x12] - sB[14];
                if (ox * ox + oy * oy + oz * oz < 25.f) memcpy(tw, sB + 0x10, 12);
                else FromLocal(sB, sB + 0x10, tw);
                tgt = dist(tw, mc);
            }
            Log("combat: %s hit re-test %s - along the drawn weapon (%d segment%s, radius %.2f%s), the game's sphere 0 %.2f m from it, mask %llx, "
                "target %.2f m from the weapon's middle (%u re-tests, %u hits so far)", bowMelee ? "bow" : WeaponText(weapon),
                res2 ? "HIT" : "miss", nseg, nseg == 1 ? "" : "s", cn.reach > 0.f ? cn.first : Rw,
                cn.reach > 0.f ? ", a capsule round the whole weapon" : "", dist(g0, mc), (unsigned long long)p9, tgt, nRetest.load(),
                nHit.load());
        }
    } else if (hands) {  // (no drawn weapon known yet: the hand's correction, as before)
        int64_t mask = 0;
        float farM = 0.f;
        const int moved = VolOnDrawnHands(v, hands, 1.3f, Rw, &mask, &farM);
        if (moved) {
            const uint32_t res2 = o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9 | mask);
            VolRestore(v);
            static std::atomic<uint32_t> nRetest{0}, nHit{0};
            static std::atomic<int> evid{0};
            ++nRetest;
            if (res2) { ++nHit; out = res2; }
            if (evid.fetch_add(1) < 3)
                Log("combat: %s hit re-test %s - %d spheres carried onto the drawn hand (up to %.2f m), mask %llx | %llx (%u "
                    "re-tests, %u hits so farM)", bowMelee ? "bow" : WeaponText(weapon), res2 ? "HIT" : "miss", moved, farM,
                    (unsigned long long)p9, (unsigned long long)mask, nRetest.load(), nHit.load());
        }
    }
    if (held) StageLog();  // D-198 (hooks only with gowrvr.ini hit_stage_log 1)
    // 2018 D-079 hit log (GoWR: from this test - the game's per-hit handlers are not hooked): each target once per attack
    if (out && B) {
        g_lastHitMs = GetTickCount64();  // (the hit-sound rule / census, stereo/audio_gowr.cpp)
        const ULONGLONG t0 = g_attackStartMs.load();
        static ULONGLONG att = 0;
        static int64_t seen[8];
        static int nSeen = 0;
        if (t0 != att) { att = t0; nSeen = 0; }
        bool known = false;
        for (int i = 0; i < nSeen; ++i) known |= seen[i] == B;
        if (!known) {
            if (nSeen < 8) seen[nSeen++] = B;
            if (t0) ++g_attackHits;
            static std::atomic<int> hitLogs{0};
            if (hitLogs.fetch_add(1) < 400) {
                if (t0)
                    Log("combat: HIT (volume test%s, target %p) - %llu ms / %.2f s game time into the held attack",
                        out != res ? ", re-test" : "", (void*)B, (unsigned long long)(GetTickCount64() - t0), g_attackGameT.load());
                else
                    Log("combat: HIT (volume test%s, target %p) - no held attack", out != res ? ", re-test" : "", (void*)B);
            }
        }
    }
    return out;
}

}  // namespace

// GoW 2018 D-307 (fp/manual_gowr): the getting-on boost through the D-203 arbiter (owner 2)
bool CombatTimeScaleWish(int owner, float scale) { return HeroTimeScaleWish(owner, scale); }
int CurrentWeapon() { return g_weapon.load(); }
const char* CurrentWeaponName() { return g_weaponName; }
// GoWR owner: "when I throw the axe, recalling with the right grip doesn't work". Owner log 2026-10-21: the game names the
// weapon 'Bare' ~130 ms after the axe leaves the hand (thrown 243604, 'Bare' 243737) and the axe again only once it is
// caught - so the throw is the axe object seen off Kratos with the axe or no weapon out (GoW 2018 body.cpp: not held, full
// size, > 1 m from the hand - no weapon test); the Blades / the spear out = the axe hangs on the back
bool AxeThrown() {
    const int w = g_weapon.load();
    return (w == 1 || w == 0) && GetTickCount64() - g_axeSeenAt.load() < 600 && !g_axeOnKratos.load();
}
bool AxeInHand() { return g_weapon.load() == 1 && !AxeThrown(); }
unsigned long long CombatLastHitMs() { return g_lastHitMs.load(); }
bool CombatInRage() { return g_inRage.load(); }
bool CombatBusy() { return g_busy.load(); }
bool HeldAttackOn() { return g_attackStartMs.load(std::memory_order_relaxed) != 0; }
bool CombatSprinting() { return g_sprinting.load(); }
bool CombatInStance() { return g_inStance.load(); }
unsigned long long CombatIdleMs() {
    const ULONGLONG t = g_idleSince.load();
    if (g_busy.load()) return 0;
    return t ? GetTickCount64() - t : 1000000ull;  // never attacked yet: long idle
}
void CombatFastForward() { g_ffAt = GetTickCount64(); }
void CombatStanceFastForward() { g_ffStanceAt = GetTickCount64(); }
void CombatRequestAnimate() {
    g_animateReqMove = NameHash(FpAnimName());
    g_animateReq = GetTickCount64();
}
// D-154 (2018): the no-hold window after R3 lasts until the finisher's sync move has started and ended (or 3.5 s)
void CombatFinisherPressed() {
    const ULONGLONG now = GetTickCount64();
    g_finisherAt = now;
    g_finisherUntil = now + 3500;
    Log("combat: R3 pressed (finisher / lock-on) - no attack holds until the finisher is done (max 3.5 s)");
}
void CombatFinisherCancel() {
    if (g_finisherUntil.load() > GetTickCount64() && !g_syncNow.load()) g_finisherUntil = 0;
}
// GoW 2018 D-094 / D-094b: the Spartan Rage meter is the hero creature's meter "Blood" (2018 heroa00\main.lua:
// RageMeterCurrent = playerCreature:MeterGetValue("Blood"), next to HealthMeterCurrent = MeterGetValue("Health")).
// STATIC (GoWR decompile), as LuaInteract MeterGetValue / MeterGetMax (FUN_140c486e0 / FUN_140c48800) and goPlayer's own
// "Blood" lookup (FUN_140a1c0e0) read it: the list at creature +0x39a8 (2018 +0x968; node: +0x00 next, +0x18 definition
// (non-null), +0x20 the name hash, +0x28 the value as a float), the max = FUN_140b1e170(node) (2018 sub_1407c3850: the
// read-only attribute sum). The name hash as the game builds it: per character (a-z upper-cased) h = (c + h) * 0x401,
// h ^= h >> 6. 1 found, 0 list read but no such meter, -1 fault; `seen` collects the first name hashes (diagnostic)
static uint64_t MeterNameHash(const char* s) {
    uint64_t h = 0;
    for (; *s; ++s) {
        uint8_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 0x20);
        h = (c + h) * 0x401ull;
        h ^= h >> 6;
    }
    return h;
}
using PFN_MeterMax = float(__fastcall*)(uint8_t* node);
static int FindMeter(uint8_t* cr, uint64_t hash, float* value, float* max, uint64_t* seen, int* nSeen) {
    const PFN_MeterMax meterMax = (PFN_MeterMax)((uint8_t*)GameVa(0x140b1e170ull));
    __try {
        uint8_t* head = cr + 0x39a8;
        int guard = 0;
        for (uint8_t* node = *(uint8_t**)head; node && node != head && guard < 64; node = *(uint8_t**)node, ++guard) {
            if (!*(void**)(node + 0x18)) continue;
            const uint64_t h = *(const uint64_t*)(node + 0x20);
            if (*nSeen < 8) seen[(*nSeen)++] = h;
            if (h != hash) continue;
            *value = *(const float*)(node + 0x28);
            *max = meterMax(node);
            return 1;
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
static bool ReadHeroMeter(const char* name, uint64_t hash, float* value, float* max) {
    uint8_t* cr = HeroCreature(FpHeroObject());
    static std::atomic<int> logs{0};
    if (!cr) {
        if (logs.fetch_add(1) < 5) Log("combat: %s meter - no hero creature", name);
        return false;
    }
    uint64_t seen[8];
    int nSeen = 0;
    const int r = FindMeter(cr, hash, value, max, seen, &nSeen);
    if (r == 1) return true;
    if (logs.fetch_add(1) < 5) {
        char hs[8 * 18 + 1] = {};
        int o = 0;
        for (int i = 0; i < nSeen; ++i) o += sprintf_s(hs + o, sizeof(hs) - o, " %016llx", (unsigned long long)seen[i]);
        Log("combat: %s meter (%016llx) not found - creature list %s | meters seen:%s", name, (unsigned long long)hash,
            r == 0 ? "read" : "faulted", nSeen ? hs : " none");
    }
    return false;
}
bool CombatRageMeter(float* value, float* max) {
    static const uint64_t kBlood = MeterNameHash("Blood");
    float v = 0.f, m = 0.f;
    if (!ReadHeroMeter("Rage (\"Blood\")", kBlood, &v, &m)) return false;
    if (!(v == v) || !(m == m)) {
        static std::atomic<int> logs{0};
        if (logs.fetch_add(1) < 5) Log("combat: Rage meter read but not a number (%f / %f)", v, m);
        return false;
    }
    if (value) *value = v;
    if (max) *max = m;
    return true;
}
bool CombatRageReady() {
    float v = 0.f, m = 0.f;
    if (!CombatRageMeter(&v, &m)) return false;
    return m > 0.f && v >= m - fmaxf(0.001f, m * 0.001f);
}
// D-267: Kratos' health as a share of its max (hero meter "Health", read like "Blood"), for the low-health ring of the
// HUD layer (vr/xr.cpp). Read in the combat tick every 100 ms; -1 = not read
static std::atomic<float> g_healthFrac{-1.f};
float CombatHealthFraction() { return g_healthFrac.load(); }
static void HealthTick(ULONGLONG now) {
    static ULONGLONG last = 0;
    if (now - last < 100) return;
    last = now;
    static const uint64_t kHealth = MeterNameHash("Health");
    float v = 0.f, m = 0.f;
    const bool ok = ReadHeroMeter("Health", kHealth, &v, &m) && v == v && m == m && m > 0.f;
    // D-270 (owner 2018, D-269 build: "it only activates below 2 percent, not below 10 %"): the meter's max is the BASE
    // health - the value goes above it with the armour's vitality. The max is the larger of the meter's max and the
    // highest value seen, which starts again after a death (health 0; the respawn's full health sets it)
    static float peak = 0.f;
    if (ok) {
        if (v <= 0.f) peak = 0.f;
        else if (v > peak) peak = v;
        static bool aboveLogged = false;
        if (v > m * 1.01f && !aboveLogged) {
            aboveLogged = true;
            Log("combat: health %.0f above the meter's max %.0f - the highest health seen is the max (D-270)", v, m);
        }
    }
    const float effMax = fmaxf(m, peak);
    const float f = ok ? fminf(fmaxf(v / effMax, 0.f), 1.f) : -1.f;
    const float was = g_healthFrac.exchange(f);
    static int logs = 0;
    if ((was < 0.f) != (f < 0.f) && logs++ < 6) {
        if (ok) Log("combat: health meter read - %.0f / %.0f (D-267)", v, m);
        else Log("combat: health meter not read (D-267)");
    }
    {   // D-270 evidence: each 10 % step of the share logged (value, meter max, highest seen)
        static int lastStep = -1;
        const int step = ok ? (int)(f * 10.f + 0.5f) : -1;
        static int stepLogs = 0;
        if (step != lastStep && ok && stepLogs++ < 200)
            Log("combat: health %.0f %% (%.1f; meter max %.1f, highest seen %.1f)", f * 100.f, v, m, peak);
        lastStep = step;
    }
}
// D-080 diagnostic: during a held attack (and 0.6 s after) any time-scale slot other than ours dropping below 0.6 is
// logged with the time into the attack - candidate melee-hit timing (the hit pause)
static void HitPauseWatch(bool holding, ULONGLONG now) {
    static ULONGLONG lastHold = 0, lastLog = 0;
    static int logs = 0;
    if (holding) lastHold = now;
    if (!lastHold || now - lastHold > 600 || logs >= 300) return;
    uint8_t* cr = HeroCreature(FpHeroObject());
    if (!cr) return;
    float s[6];
    for (int i = 0; i < 6; ++i) s[i] = SlotRead(cr, i);
    for (int i = 0; i < 6; ++i) {
        if (i == kTsSlot || !(s[i] < 0.6f) || s[i] < 0.f) continue;
        if (now - lastLog < 120) return;
        lastLog = now;
        ++logs;
        const ULONGLONG t0 = g_attackStartMs.load();
        Log("combat: time-scale slot %d = %.2f (hit pause?) %llu ms into the attack | slots %.2f %.2f %.2f %.2f %.2f %.2f", i,
            s[i], t0 ? (unsigned long long)(now - t0) : 0ull, s[0], s[1], s[2], s[3], s[4], s[5]);
        return;
    }
}
bool ContextHandAuthored(int h) { return h >= 0 && h < 2 && g_ctxAuth[h].load(); }
bool ContextBodyLocked() { return g_ctxBodyLock.load(); }
bool ContextPlainButtons() { return g_ctxButtons.load(); }
bool ContextThrowable() { return g_ctxThrowable.load(); }
bool ContextNoAttack() { return g_ctxNoAttack.load(); }
int RideMount() { return g_riding.load() ? g_rideMount.load() : 0; }
const char* RideMountText() { return RideMountName(RideMount()); }
bool CombatHeroIdle() { return g_heroIdle.load(); }
void AxeRequest(bool) {}
// GoWR owner 2026-10-26 ("the throw of the axe after walking / running makes the game still move me forward"): the
// boost below is the CREATURE's time scale - his walk / run plays x throw_timescale too, so a throw while moving carried
// him ~4x as far as the same 0.2 s of walking (0.3 -> ~1 m at 1.5 m/s). From the throw press until throw_still_ms (250)
// after the release the left stick is let go (vrmap_gowr), so he plants for the throw; gowrvr.ini throw_still_ms 0 = off
bool CombatThrowStill() {
    static const float stillMs = config::GetFloat("throw_still_ms", 400.f);
    if (stillMs <= 0.f || !F1Now()) return false;
    const ULONGLONG t0 = g_throwAt.load(), now = GetTickCount64(), rel = g_throwReleasedAt.load();
    if (!t0) return false;
    if (!rel) return now - t0 < 700;  // (the boost's own limit while not released)
    return (float)(now - rel) < stillMs;
}
// STATIC (the script binding ForceMoveCrt, FUN_140c4f4e0 - level scripts make a creature play a named move): the move
// is found by its name hash (case-folded, (c + h) x 0x401, h ^= h >> 6) in the creature's move set - FUN_140b39e10(brain,
// hash), brain = **(creature + 0x6510), a move's hash at +0x68; a 168-byte parameter block (FUN_140b29df0 clears it,
// FUN_140b29cf0(params, 0x407, move)) goes into a 200-byte event (FUN_140b39290(event, 1, params)) queued on the brain
// (FUN_140b3ad30(brain, event), at most 4). The mod does the same on the game thread (the combat tick). Each function's
// first bytes are checked once (another build: never called)
std::atomic<uint64_t> g_fmHash{0};
std::atomic<ULONGLONG> g_fmAt{0};
std::atomic<int> g_fmState{0};  // 0 not tried, 1 works, -1 not available
std::atomic<uint64_t> g_fmAlt{0};  // the set's own bare-handed move, once found
char g_fmName[64] = "";
uint64_t MoveHash(const char* s) {
    uint64_t h = 0;
    for (; *s; ++s) {
        uint8_t c = (uint8_t)*s;
        if ((uint8_t)(c + 0x9f) <= 0x19) c = (uint8_t)(c - 0x20);
        h = (c + h) * 0x401;
        h ^= h >> 6;
    }
    return h;
}
bool ForceMoveCodeOk() {
    struct Sig { uint64_t va; uint8_t b[8]; };
    static const Sig sigs[] = {
        {0x140b39e10, {0x4c, 0x8b, 0x89, 0xc8, 0x10, 0x00, 0x00, 0x4c}},
        {0x140b29df0, {0xba, 0xab, 0x00, 0x00, 0x00, 0x44, 0x8d, 0x42}},
        {0x140b29cf0, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74}},
        {0x140b39290, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c}},
        {0x140b3ad30, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x83}},
    };
    for (const Sig& g : sigs)
        if (memcmp((const void*)GameVa(g.va), g.b, sizeof(g.b)) != 0) {
            Log("combat: the force-move code differs at %llx in this build - fist moves through R1 as before",
                (unsigned long long)g.va);
            return false;
        }
    return true;
}
// Kratos' move set, by name (owner run 2026-10-28: attBareDelayComboLight01 "not in Kratos' move set"): the names come
// from gowrvr_movenames.txt next to the game (the move-name table install.ps1 copies; the game's hash of each line).
// FUN_140b39e10's list: brain +0x10c8 -> +0x1f0 moves / +0x1f8 count, else brain +0x10d0 -> +0x08 / +0x10
std::atomic<std::unordered_map<uint64_t, std::string>*> g_mvNames{nullptr};
std::atomic<std::unordered_map<uint32_t, std::string>*> g_wwNames{nullptr};
// (a thread at install: the table has ~190 000 lines - not on the game thread)
DWORD WINAPI MvNamesThread(void*) {
    auto* m = new std::unordered_map<uint64_t, std::string>();
    auto* w = new std::unordered_map<uint32_t, std::string>();
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    *wcsrchr(path, L'\\') = 0;
    wcscat_s(path, L"\\gowrvr_movenames.txt");
    FILE* f = nullptr;
    if (!_wfopen_s(&f, path, L"rb") && f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
            if (n) m->emplace(MoveHash(line), line);
            // (the sound events among them, by Wwise's id: lower case FNV-1, 32 bit, of the name WITHOUT "SND_" - GoWR
            // notes round 25: plr_kratos_wpn_shield_close = cf26c0eb, SND_plr_... = 22f0d907 never plays)
            if (n && (!_strnicmp(line, "SND_", 4) || !_strnicmp(line, "VO_", 3))) {
                const char* nm = _strnicmp(line, "SND_", 4) == 0 ? line + 4 : line;
                uint32_t id = 0x811c9dc5u;
                for (const char* c = nm; *c; ++c) id = (id * 0x1000193u) ^ (uint8_t)tolower((unsigned char)*c);
                w->emplace(id, line);
            }
        }
        fclose(f);
    }
    // the game's whole event table (exec/wad/pc_le/soundbanks/*.sbp, 88-byte records: name, id at +64), written by
    // tools/re/sbptable.py as "<id hex> <bank> <name>" lines into data/sounds.txt (install.ps1: gowrvr_sounds.txt)
    size_t nSounds = 0;
    *wcsrchr(path, L'\\') = 0;
    wcscat_s(path, L"\\gowrvr_sounds.txt");
    if (!_wfopen_s(&f, path, L"rb") && f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            unsigned id = 0;
            char bank[96], name[160];
            if (sscanf_s(line, "%x %95s %159s", &id, bank, (unsigned)sizeof(bank), name, (unsigned)sizeof(name)) == 3) {
                (*w)[id] = name;
                ++nSounds;
            }
        }
        fclose(f);
    }
    g_wwNames = w;
    g_mvNames = m;
    Log("combat: %zu move names loaded (gowrvr_movenames.txt), %zu sound event names (gowrvr_sounds.txt)", m->size(), nSounds);
    return 0;
}
const char* MvName(uint64_t h) {
    const auto* m = g_mvNames.load();
    if (!m) return nullptr;
    auto it = m->find(h);
    return it == m->end() ? nullptr : it->second.c_str();
}
bool ContainsCI(const char* a, const char* p) {
    for (; *a; ++a) {
        size_t k = 0;
        while (p[k] && a[k] && tolower((unsigned char)a[k]) == tolower((unsigned char)p[k])) ++k;
        if (!p[k]) return true;
    }
    return false;
}
// the moves in the set: logged once (attack moves by name), and the best bare-fist light move (0 none)
uint64_t MoveSetSeh(uint8_t* brain, bool logIt) {
    uint64_t best = 0;
    int bestScore = 0;
    __try {
        uint8_t* l1 = *(uint8_t**)(brain + 0x10c8);
        uint8_t* l2 = *(uint8_t**)(brain + 0x10d0);
        const int n = l1 ? *(int*)(l1 + 0x1f8) : l2 ? *(int*)(l2 + 0x10) : 0;
        uint8_t** arr = l1 ? *(uint8_t***)(l1 + 0x1f0) : l2 ? *(uint8_t***)(l2 + 0x08) : nullptr;
        if (!arr || n <= 0 || n > 20000) return 0;
        char line[1100];
        int len = 0, shown = 0, unnamed = 0;
        if (logIt) Log("combat: Kratos' move set now - %d moves; the attacks among them:", n);
        for (int i = 0; i < n; ++i) {
            if (!arr[i]) continue;
            const uint64_t h = *(uint64_t*)(arr[i] + 0x68);
            const char* nm = MvName(h);
            if (!nm) { ++unnamed; continue; }
            if (_strnicmp(nm, "att", 3) != 0) continue;
            int score = 0;  // a bare-handed light punch first, then any bare punch / light
            if (ContainsCI(nm, "bare")) score += 4;
            if (ContainsCI(nm, "light")) score += 2;
            if (ContainsCI(nm, "punch")) score += 1;
            if (ContainsCI(nm, "shield") || ContainsCI(nm, "rage") || ContainsCI(nm, "heavy") || ContainsCI(nm, "kick")) score = 0;
            if (score > bestScore) { bestScore = score; best = h; }
            if (logIt && shown < 400) {
                if (len > 900) { Log("combat:   %s", line); len = 0; }
                len += sprintf_s(line + len, sizeof(line) - len, "%s%s", len ? ", " : "", nm);
                ++shown;
            }
        }
        if (logIt) {
            if (len) Log("combat:   %s", line);
            Log("combat: (%d moves without a name in the table)", unnamed);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return bestScore >= 6 ? best : 0;  // (a bare-handed LIGHT move only - not the superman punch / heavies)
}
uint8_t* HeroBrainSeh(uint8_t* hero) {
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        if (!cr || *(int*)(cr + 0x14) != 2) return nullptr;
        uint8_t** pb = *(uint8_t***)(cr + 0x6510);
        return pb ? *pb : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// game thread: 1 queued, 0 the move is not in Kratos' move set, -1 a fault
int ForceMoveSeh(uint8_t* hero, uint64_t hash) {
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        if (!cr || *(int*)(cr + 0x14) != 2) return -1;
        uint8_t** pb = *(uint8_t***)(cr + 0x6510);
        uint8_t* brain = pb ? *pb : nullptr;
        if (!brain) return -1;
        using PFN_Find = uint8_t*(__fastcall*)(uint8_t*, uint64_t);
        using PFN_Clear = void(__fastcall*)(void*);
        using PFN_Params = void(__fastcall*)(void*, uint32_t, void*);
        using PFN_Event = void*(__fastcall*)(void*, uint8_t, void*);
        using PFN_Post = void(__fastcall*)(uint8_t*, void*);
        uint8_t* move = ((PFN_Find)GameVa(0x140b39e10))(brain, hash);
        if (!move) return 0;
        alignas(16) uint8_t params[0xc0] = {};
        alignas(16) uint8_t evt[0x100] = {};
        ((PFN_Clear)GameVa(0x140b29df0))(params);
        ((PFN_Params)GameVa(0x140b29cf0))(params, 0x407, move);
        ((PFN_Event)GameVa(0x140b39290))(evt, 1, params);
        ((PFN_Post)GameVa(0x140b3ad30))(brain, evt);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void ForceMoveTick() {
    const ULONGLONG at = g_fmAt.load();
    if (!at) return;
    g_fmAt = 0;
    if (GetTickCount64() - at > 200 || g_fmState.load() < 0) return;
    static int checked = 0;  // 0 not yet, 1 ok, -1 not this build
    if (!checked) checked = ForceMoveCodeOk() ? 1 : -1;
    if (checked < 0) { g_fmState = -1; return; }
    int r = ForceMoveSeh(FpHeroObject(), g_fmHash.load());
    static int logs = 0;
    static bool setLogged = false;
    if (r == 0) {  // not in the set: the set logged (once), and its own bare-handed light move taken instead if it has one
        uint8_t* brain = HeroBrainSeh(FpHeroObject());
        const uint64_t alt = brain ? MoveSetSeh(brain, !setLogged) : 0;
        setLogged = true;
        if (alt && alt != g_fmHash.load()) {
            const char* nm = MvName(alt);
            Log("combat: '%s' is not in Kratos' move set - its bare-handed move '%s' instead", g_fmName, nm ? nm : "?");
            strncpy_s(g_fmName, nm ? nm : "?", _TRUNCATE);
            g_fmHash = alt;
            g_fmAlt = alt;
            r = ForceMoveSeh(FpHeroObject(), alt);
        }
    }
    if (r == 1) {
        if (g_fmState.exchange(1) != 1 || logs++ < 6) Log("combat: the game's move '%s' started (forced, as ForceMoveCrt)", g_fmName);
    } else {
        g_fmState = -1;
        Log("combat: the game's move '%s' could not be started (%s) - fist light attacks through R1 as before", g_fmName,
            r == 0 ? "not in Kratos' move set" : "fault");
    }
}
const char* WwiseEventName(uint32_t id) {
    const auto* m = g_wwNames.load();
    if (!m) return nullptr;
    auto it = m->find(id);
    return it == m->end() ? nullptr : it->second.c_str();
}
const char* SoundNameFromKey(uint64_t key) {
    if (const char* n = MvName(key)) return n;
    return MvName(key - 1);
}
bool CombatForceMove(const char* move) {
    if (!move || !move[0] || g_fmState.load() < 0 || !F1Now()) return false;
    if (g_fmAlt.load()) {  // (the move set's own bare-handed move, found before)
        g_fmHash = g_fmAlt.load();
        g_fmAt = GetTickCount64();
        return true;
    }
    if (strcmp(move, g_fmName) != 0) strncpy_s(g_fmName, move, _TRUNCATE);
    g_fmHash = MoveHash(move);
    g_fmAt = GetTickCount64();
    return true;
}
void ThrowStart() {
    if (!F1Now() || !AxeInHand()) return;
    g_throwAt = GetTickCount64();
    g_throwReleasedAt = 0;
    Log("fp: throw started (time boost until release, body held at the pre-throw pose)");
}
// D-063: the Blades' aimed throw (L2 + throw gesture / L2 + R2) - the Blades follow the game's throw (drawbody's D-077
// "free" state reads it through BladesFreeRaw)
std::atomic<ULONGLONG> g_bladeThrowAt{0}, g_bladeAimR2At{0};
void BladeThrowStart() {
    g_bladeThrowAt = GetTickCount64();
    Log("fp: Blades throw - the Blades follow the game's throw for 1.3 s");
}
void BladeAimHeld() { g_bladeAimR2At = GetTickCount64(); }
bool CombatBladesFree() { return g_bladesFree.load(); }
bool BladesFreeRaw() {
    const ULONGLONG now = GetTickCount64(), th = g_bladeThrowAt.load(), r2 = g_bladeAimR2At.load();
    return CombatBladesFree() || (th && now - th < 500) || (r2 && now - r2 < 200);
}
bool CombatBladesSpin() { return g_bladesSpin.load(); }
// Kratos is being hit / caught / in a sync move (a struggle's "Hold [InteractButton] to escape", a finisher): the face
// buttons stay the game's (vrmap_gowr: no spear long press then)
bool CombatHeroCaught() {
    const char* a = FpAnimName();
    return HeroInSyncMove() || HitMoveName(a) || (a && (ContainsI(a, "trap") || ContainsI(a, "struggle") || ContainsI(a, "escape")));
}
// a throw: the throw gesture's window or a throw move (attBladeToss*, the elemental tosses) - not the L2 + R2 hold, where
// Kratos keeps the chains in his hands (drawbody: the fists open only for this)
bool BladesThrowRaw() {
    const ULONGLONG th = g_bladeThrowAt.load();
    return CombatBladesFree() || (th && GetTickCount64() - th < 500);
}
bool BladesOutRaw() { return BladesFreeRaw() || CombatBladesSpin() || BladesFollowing(); }
bool GameplayFP() { return FpEnabled(1); }
bool CutsceneFP() { return FpEnabled(3); }
void SetGameplayFP(bool on) { FpSet(1, on); }
void SetCutsceneFP(bool on) { FpSet(3, on); }
float CombatHoldWeight() { return g_holdW.load(); }
float CombatStickNudge() { return g_nudge.load(); }
bool CombatBlockMove() { return g_blockMove.load(std::memory_order_relaxed); }
bool CombatHeldYaw(float* yaw) {
    if (!g_heldYawValid.load()) return false;
    *yaw = g_heldYaw.load();
    return true;
}
// the throw's held spot (below, the throw position hold): the view and the drawn body sit on it as on an attack's -
// the game root itself shows each frame's walk-stop step before the write takes it back
std::atomic<bool> g_throwSpotValid{false};
std::atomic<float> g_throwSpotX{0.f}, g_throwSpotZ{0.f};
bool CombatHeldRoot(float* x, float* z, float* y) {
    if (g_throwSpotValid.load() && !g_heldValid.load()) {
        *x = g_throwSpotX.load();
        *z = g_throwSpotZ.load();
        *y = NAN;
        return true;
    }
    if (!g_heldValid.load()) return false;
    *x = g_heldX.load();
    *z = g_heldZ.load();
    *y = g_heldYValid.load() ? g_heldY.load() : NAN;
    return true;
}
// GoWR owner 2026-11-02 ("while moving and attacking, after an attack it teleports me ~0.1 m back, opposite to where I was
// heading"; owner log: the offset came from the controller's read, one step behind the root the view is drawn from, so the
// view overshot by a step and dropped back). 2018 D-077's ease from the held spot, now taken against the root the view really
// uses, on the first frame after the release; and for 0.5 s any step of that root back against the heading is taken into the
// offset, so the view eases over it instead of jumping (a real wall or ledge still gets there, over release_ease_tau)
bool CombatReleaseOffset(float rootX, float rootZ, float* dx, float* dz) {
    const long long q = g_relQpc.load();
    if (!q || g_heldValid.load()) return false;
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER nq;
    QueryPerformanceCounter(&nq);
    const float t = (float)(nq.QuadPart - q) / (float)freq.QuadPart;
    if (t < 0.f || t > 0.5f) return false;
    static const float tau = config::GetFloat("release_ease_tau", 0.09f);
    static long long seen = 0, lastQ = 0;
    static float ox = 0.f, oz = 0.f, px = 0.f, pz = 0.f;
    if (q != seen) {
        seen = q;
        ox = g_relHeldX.load() - rootX;
        oz = g_relHeldZ.load() - rootZ;
    } else {
        const float dt = (float)(nq.QuadPart - lastQ) / (float)freq.QuadPart;
        const float k = tau > 0.f ? expf(-dt / tau) : 0.f;
        ox *= k;
        oz *= k;
        const float hx = g_relDirX.load(), hz = g_relDirZ.load();
        const float along = (rootX - px) * hx + (rootZ - pz) * hz;
        if (along < 0.f) {
            ox -= along * hx;
            oz -= along * hz;
        }
    }
    lastQ = nq.QuadPart;
    px = rootX;
    pz = rootZ;
    if (ox * ox + oz * oz > 0.36f) {  // (a real jump, over 0.6 m, still snaps)
        g_relQpc = 0;
        return false;
    }
    *dx = ox;
    *dz = oz;
    return true;
}
float Ease(float cur, float target, float dt, float tau) { return cur + (target - cur) * (1.f - expf(-dt / tau)); }
// D-084: walking during a held attack - the view's height without the attack's own bob (2018 CombatViewHeight)
bool CombatViewHeight(float gameY, float* y) {
    static float vy = 0.f;
    static bool have = false, filtering = false;
    static LARGE_INTEGER freq{}, last{};
    static long long heldQ = 0;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    float dt = last.QuadPart ? (float)(q.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.f;
    last = q;
    if (dt < 0.f || dt > 0.1f) dt = 1.f / 90.f;
    static const float tau = config::GetFloat("walk_view_height_tau", 0.35f);
    if (g_heldValid.load()) {
        heldQ = q.QuadPart;
        if (g_heldYValid.load()) {  // standing: the held height is in use
            vy = g_heldY.load();
            have = true;
            filtering = false;
            return false;
        }
        if (!have || fabsf(vy - gameY) > 0.6f) vy = gameY;
        have = true;
        filtering = true;
        vy = Ease(vy, gameY, dt, tau);
        *y = vy;
        return true;
    }
    if (!filtering) { have = false; return false; }  // after a standing hold: as before
    const float since = (float)(q.QuadPart - heldQ) / (float)freq.QuadPart;
    vy = Ease(vy, gameY, dt, 0.1f);
    if (since > 0.6f || fabsf(vy - gameY) > 0.6f || fabsf(vy - gameY) < 0.002f) {
        have = filtering = false;
        return false;
    }
    *y = vy;
    return true;
}
float CombatFreezeWeight() { return fmaxf(ThrowFreezeWeight(), g_holdW.load()); }
bool CombatArmsFromAnimation() { return g_armsAnim.load(); }
void CombatInstall() {
    if (HANDLE t = CreateThread(nullptr, 0, &MvNamesThread, nullptr, 0, nullptr)) CloseHandle(t);  // (move names, background)
    const bool a = DetourInstall(kMoverUpdate, (void*)&hk_MoverUpdate, (void**)&o_moverUpdate);
    const bool b = a && DetourInstall(kMoverSolve, (void*)&hk_MoverSolve, (void**)&o_moverSolve);
    Log("combat: character controller hooks %s (the attack position hold / aim / walking, GoW 2018 G1)", a && b ? "installed" : "FAILED");
    if (config::GetFloat("hit_radius_hook", 1.f) > 0.5f)
        Log("combat: hit radius hook %s (hit_radius %.2f m, hit_radius_fist %.2f m; punches / missed swings on the drawn hands)",
            DetourInstall(kVolTest, (void*)&hk_VolTest, (void**)&o_volTest) ? "installed" : "FAILED",
            config::GetFloat("hit_radius", 1.0f), config::GetFloat("hit_radius_fist", 0.1f));
    {
        const bool ra = DetourInstall(kRayCast, (void*)&hk_RayCast, (void**)&o_rayCast);
        const bool rb = ra && DetourInstall(kWeaponRay, (void*)&hk_WeaponRay, (void**)&o_weaponRay);
        Log("combat: world hit ray hooks %s (weapon_ray_on_hand)", rb ? "installed" : "FAILED");
    }
    if (config::GetFloat("hit_radius_hook", 1.f) > 0.5f && config::GetFloat("hit_stage_log", 0.f) > 0.5f)  // D-198 (off: the issue is fixed, owner 2026-11-03)
        Log("combat: melee stage counters %s", DetourInstall(kSweep, (void*)&hk_Sweep, (void**)&o_sweep) &&
                DetourInstall(kContact, (void*)&hk_Contact, (void**)&o_contact) ? "installed" : "FAILED");
}
void CombatTest(bool on) {
    g_test = on;
    Log("combat: test mode %s", on ? "ON (the F1 combat rules run in the flat game - time scale and logs, no drawing)" : "off");
}
bool CombatTesting() { return g_test.load(); }
bool CombatMotionControls() { return MotionControls(); }
void CombatPosHold(int base, int ptrOff, int off, int frames) {
    g_ph.base = base;
    g_ph.ptrOff = ptrOff;
    g_ph.off = off;
    g_ph.have = false;
    g_ph.frames = frames;
    Log("poshold: %s%s+0x%x held for %d game ticks", base ? "object" : "creature", ptrOff >= 0 ? " -> struct " : "", off, frames);
}
void CombatTsDump(int n) {
    g_tsDump = n;
    Log("tsdump: next %d frames (Kratos' time-scale slots 0..5, ours = %d)", n, kTsSlot);
}

void CombatLogWeaponNow() {
    char n[32];
    WeaponNameSeh(FpHeroObject(), n, sizeof(n));
    Log("combat: the game's current weapon now '%s' (cached '%s', kind %d)", n[0] ? n : "(unreadable)", g_weaponName,
        g_weapon.load());
}

void CombatAxeSeen(bool onKratos, int joint) {
    const bool was = g_axeOnKratos.exchange(onKratos);
    const int wasJ = g_axeJoint.exchange(joint);
    const ULONGLONG nowA = GetTickCount64(), lastSeen = g_axeSeenAt.exchange(nowA);
    {   // evidence for AxeThrown's 600 ms: is the thrown axe copied every frame while it is away (off screen too)?
        static ULONGLONG awayAt = 0, maxGap = 0;
        static unsigned seenAway = 0;
        if (was && !onKratos) { awayAt = nowA; maxGap = 0; seenAway = 0; }
        if (!was && !onKratos) { ++seenAway; maxGap = std::max<ULONGLONG>(maxGap, nowA - lastSeen); }
        static std::atomic<int> awayLogs{0};
        if (!was && onKratos && awayAt && awayLogs.fetch_add(1) < 60)
            Log("combat: the axe back on Kratos after %llu ms away - seen %u times off him, longest gap %llu ms (weapon %d)",
                (unsigned long long)(nowA - awayAt), seenAway, (unsigned long long)std::max<ULONGLONG>(maxGap, nowA - lastSeen),
                g_weapon.load());
    }
    static std::atomic<int> logs{0};
    if ((was != onKratos || wasJ != joint) && logs.fetch_add(1) < 200)
        Log("combat: the axe object %s (joint %d)", onKratos ? (joint == 1210 || joint == 108 ? "in Kratos' right hand" : joint == 1323 ? "on Kratos' back" : "on Kratos")
                                                             : "off Kratos - thrown", joint);
    // 2018 (body.cpp): the throw is released when the axe leaves the hand
    if (was && !onKratos && g_throwAt.load() && !g_throwReleasedAt.load()) {
        g_throwReleasedAt = GetTickCount64();
        Log("fp: throw released %llu ms after the throw button", (unsigned long long)(g_throwReleasedAt.load() - g_throwAt.load()));
    }
}

// ---- GoWR owner 2026-11-30 ("also make it so that i can spam the bow shooting cuz rn i think there is a bit of cooldown
// between shooting and then again shooting, might be because of the animations or idk"): the game's own cadence of Atreus'
// shots, in his loaded move data (fp/fastshots.h has the rules and the evidence; tools/fastshotstest checks them on the wad
// file): the charge lets go into the shot from frame 0 (was 8 / 12), a shot queues the next charge from frame 0 and takes it
// from frame 3 (was 12 / 23). While Atreus' VR archery is on (gameplay first person, motion controls, gowrvr.ini archery and
// bow_fast_shots 1); undone when it is off. Nothing is kept between ticks but the edits made: every tick the moves are found
// anew through the player's CURRENT move set (FUN_140b39e10's list), a field is written only if it holds the expected old
// value (an interlocked 16-bit exchange) on a writable page, and an undo only where the field is still reachable from the
// current set (the data may have been unloaded since - then the record is dropped without a write). Game thread (CombatTick)
namespace {
struct LiveMoveMem : fastshots::Mem {
    mutable uintptr_t lo = 0, hi = 0;  // the last readable region (VirtualQuery)
    bool Ok(uint64_t a, size_t n) const override {
        if (a < 0x10000 || a + n < a || a + n > 0x7fffffffffffull) return false;
        if (a >= lo && a + n <= hi) return true;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((void*)a, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
        const DWORD p = mbi.Protect & 0xff;
        if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || p == PAGE_EXECUTE) return false;
        lo = (uintptr_t)mbi.BaseAddress;
        hi = lo + mbi.RegionSize;
        return a + n <= hi;
    }
    uint64_t Ptr(uint64_t a) const override { return *(const uint64_t*)a; }
    uint64_t Q(uint64_t a) const override { return *(const uint64_t*)a; }
    uint32_t U(uint64_t a) const override { return *(const uint32_t*)a; }
    uint16_t H(uint64_t a) const override { return *(const uint16_t*)a; }
    uint8_t B(uint64_t a) const override { return *(const uint8_t*)a; }
};
bool PageWritable(uint64_t a) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery((void*)a, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD)) return false;
    const DWORD p = mbi.Protect & 0xff;
    return p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE || p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY;
}
// the player's move records that fastshots.h is about (0 = none / a fault)
int FastShotMovesSeh(uint8_t* hero, uint64_t* out, int cap, uint8_t** setOut) {
    __try {
        uint8_t* brain = HeroBrainSeh(hero);
        if (!brain) return 0;
        uint8_t* l1 = *(uint8_t**)(brain + 0x10c8);
        uint8_t* l2 = *(uint8_t**)(brain + 0x10d0);
        const int n = l1 ? *(int*)(l1 + 0x1f8) : l2 ? *(int*)(l2 + 0x10) : 0;
        uint8_t** arr = l1 ? *(uint8_t***)(l1 + 0x1f0) : l2 ? *(uint8_t***)(l2 + 0x08) : nullptr;
        if (!arr || n <= 0 || n > 20000) return 0;
        *setOut = (uint8_t*)arr;
        int k = 0;
        for (int i = 0; i < n && k < cap; ++i)
            if (arr[i] && fastshots::IsRelevant(*(uint64_t*)(arr[i] + 0x68))) out[k++] = (uint64_t)arr[i];
        return k;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int FastShotsFindSeh(const LiveMoveMem& m, const uint64_t* moves, int n, fastshots::Edit* e, int cap) {
    __try { return fastshots::Find(m, moves, n, e, cap); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int FastShotsReachSeh(const LiveMoveMem& m, const uint64_t* moves, int n, uint64_t at) {
    __try { return fastshots::Reachable(m, moves, n, at) ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// 1 written, 0 the field did not hold `from` (left), -1 a fault / not writable
int FastShotsWriteSeh(uint64_t at, uint16_t from, uint16_t to) {
    if ((at & 1) || !PageWritable(at)) return -1;
    __try {
        return (uint16_t)_InterlockedCompareExchange16((volatile short*)at, (short)to, (short)from) == from ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
fastshots::Edit g_fsDone[32];
int g_fsDoneN = 0;
void FastShotsTick(uint8_t* hero) {
    static const bool on = config::GetFloat("bow_fast_shots", 1.f) > 0.5f && config::GetFloat("archery", 1.f) > 0.5f;
    static ULONGLONG last = 0;
    static bool lastWant = false;
    const ULONGLONG now = GetTickCount64();
    const bool want = on && hero && !PlayerIsKratos() && FpMode() == 1 && CombatMotionControls();
    if (want == lastWant && now - last < 500) return;
    last = now;
    lastWant = want;
    if (!want && !g_fsDoneN) return;
    uint64_t moves[16];
    uint8_t* set = nullptr;
    const int nm = hero ? FastShotMovesSeh(hero, moves, 16, &set) : 0;
    LiveMoveMem mem;
    if (want) {
        if (!nm) return;
        fastshots::Edit e[32];
        const int n = FastShotsFindSeh(mem, moves, nm, e, 32);
        if (n <= 0) return;
        int wrote = 0, left = 0, bad = 0;
        for (int i = 0; i < n; ++i) {
            const int r = FastShotsWriteSeh(e[i].at, e[i].from, e[i].to);
            if (r == 1) {
                ++wrote;
                if (g_fsDoneN < 32) g_fsDone[g_fsDoneN++] = e[i];
            } else if (r == 0) ++left;
            else ++bad;
        }
        static int logs = 0;
        if (logs++ < 20)
            Log("combat: Atreus' bow cadence - %d of %d window fields of his shot moves changed (the charge lets go into the shot "
                "from frame 0, a shot takes the next charge from frame 3; %d moves in the set %p)%s%s", wrote, n, nm, (void*)set,
                left ? " - some no longer held the old value" : "", bad ? " - SOME NOT WRITABLE (left as the game has them)" : "");
        return;
    }
    // off: give back what was changed, where it is still the live data
    int back = 0, dropped = 0;
    for (int i = 0; i < g_fsDoneN; ++i) {
        const fastshots::Edit& d = g_fsDone[i];
        if (nm && FastShotsReachSeh(mem, moves, nm, d.at) == 1 && FastShotsWriteSeh(d.at, d.to, d.from) == 1) ++back;
        else ++dropped;
    }
    g_fsDoneN = 0;
    static int logs = 0;
    if (logs++ < 20)
        Log("combat: Atreus' bow cadence back to the game's (%d fields restored%s)", back,
            dropped ? ", the rest no longer in his current move data - left alone" : "");
}

// ---- GoWR owner 2026-11-30 23:00 ("when i get under 80 percent it will shoot because maybe the aiming mode turns off"): the
// way out of a held charge, in his loaded move data (fp/chargeexit.h has the rules and the evidence; tools/chargetest runs the
// game's branch rules on the wad file). Each charge move's branch list is replaced by a copy with the game's own exit branch
// behind it. The game reads a move's list pointer and count in either order, so never both at once: first the pointer (the
// copy has the same entries - nothing changes), the count + 1 on a later tick; taken back = the count only (the copy stays,
// it is the game's list again). The copies are never freed. A write only where the old value is still there (interlocked),
// on a writable page; every tick the moves are found anew through the player's CURRENT set. Game thread (CombatTick)
struct ExitDone {
    uint64_t move = 0, mine = 0;
    uint32_t count = 0;
    ULONGLONG at = 0;   // the pointer was set then
};
constexpr int kExitMax = 48;  // (12 moves x 4 loads of his data; a full table stops adding)
ExitDone g_ceDone[kExitMax];
int g_ceDoneN = 0;
alignas(16) uint64_t g_ceLists[kExitMax][chargeexit::kMaxList + 2];
alignas(16) uint8_t g_ceRec[4][chargeexit::kRecBytes];  // the exit copies (one per different source record)
int g_ceRecN = 0;
std::atomic<bool> g_ceThere{false};
int ChargeMovesSeh(uint8_t* hero, uint64_t* out, int cap) {
    __try {
        uint8_t* brain = HeroBrainSeh(hero);
        if (!brain) return 0;
        uint8_t* l1 = *(uint8_t**)(brain + 0x10c8);
        uint8_t* l2 = *(uint8_t**)(brain + 0x10d0);
        const int n = l1 ? *(int*)(l1 + 0x1f8) : l2 ? *(int*)(l2 + 0x10) : 0;
        uint8_t** arr = l1 ? *(uint8_t***)(l1 + 0x1f0) : l2 ? *(uint8_t***)(l2 + 0x08) : nullptr;
        if (!arr || n <= 0 || n > 20000) return 0;
        int k = 0;
        for (int i = 0; i < n && k < cap; ++i)
            if (arr[i] && chargeexit::IsRelevant(*(uint64_t*)(arr[i] + 0x68))) out[k++] = (uint64_t)arr[i];
        return k;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool ChargeFindSeh(const LiveMoveMem& m, const uint64_t* moves, int n, chargeexit::Plan* p) {
    __try { chargeexit::Find(m, moves, n, p); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ChargeBuildSeh(const LiveMoveMem& m, uint64_t exit, uint8_t* rec) {
    __try { return chargeexit::BuildExit(m, exit, rec); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ChargeCopySeh(uint64_t list, uint32_t n, uint64_t* to) {
    __try { memcpy(to, (const void*)list, (size_t)n * 8); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// 1 written, 0 the field did not hold `from`, -1 a fault / not writable
int ChargePtrSeh(uint64_t at, uint64_t from, uint64_t to) {
    if ((at & 7) || !PageWritable(at)) return -1;
    __try {
        return (uint64_t)_InterlockedCompareExchange64((volatile long long*)at, (long long)to, (long long)from) == from ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int ChargeCountSeh(uint64_t at, uint32_t from, uint32_t to) {
    if ((at & 3) || !PageWritable(at)) return -1;
    __try {
        return (uint32_t)_InterlockedCompareExchange((volatile long*)at, (long)to, (long)from) == from ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
uint64_t ChargeListSeh(uint64_t move) {
    __try { return *(uint64_t*)move; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
ExitDone* ExitDoneOf(uint64_t move, uint64_t list) {
    for (int i = 0; i < g_ceDoneN; ++i)
        if (g_ceDone[i].move == move && g_ceDone[i].mine == list) return &g_ceDone[i];
    return nullptr;
}
void ChargeExitTick(uint8_t* hero) {
    static const bool on = config::GetFloat("bow_charge_exit", 1.f) > 0.5f && config::GetFloat("archery", 1.f) > 0.5f &&
                           config::GetFloat("archery_charge", 1.f) > 0.5f;
    static ULONGLONG last = 0;
    static bool lastWant = false;
    const ULONGLONG now = GetTickCount64();
    const bool want = on && hero && !PlayerIsKratos() && FpMode() == 1 && CombatMotionControls();
    if (want == lastWant && now - last < 250) return;
    last = now;
    lastWant = want;
    if (!want && !g_ceDoneN) return;
    uint64_t moves[32];
    const int nm = hero ? ChargeMovesSeh(hero, moves, 32) : 0;
    if (!want) {
        // (a charge still running keeps its way out: the buttons may be let go a tick after the archery went off)
        unsigned long long h = 0;
        if (CombatActionMove(&h) && chargeexit::IsCharge(h)) { lastWant = true; return; }
        int back = 0;
        for (int i = 0; i < g_ceDoneN; ++i) {
            const ExitDone& d = g_ceDone[i];
            bool live = false;
            for (int k = 0; k < nm && !live; ++k) live = moves[k] == d.move && ChargeListSeh(d.move) == d.mine;
            if (live && ChargeCountSeh(d.move + 8, d.count + 1, d.count) == 1) ++back;
        }
        g_ceThere = false;
        static int logs = 0;
        if (back && logs++ < 20) Log("combat: the bow's charge has no way out again (%d moves as the game has them)", back);
        return;
    }
    if (!nm) { g_ceThere = false; return; }
    LiveMoveMem mem;
    chargeexit::Plan plan;
    if (!ChargeFindSeh(mem, moves, nm, &plan)) { g_ceThere = false; return; }
    int ptrs = 0, counts = 0, bad = 0;
    for (int i = 0; i < plan.n && plan.exit; ++i) {
        const chargeexit::Target& t = plan.t[i];
        if (ExitDone* d = ExitDoneOf(t.move, t.list)) {
            // (the copy is in place: the exit behind it, on a later tick than the pointer)
            if (t.count == d->count && now - d->at >= 100) {
                if (ChargeCountSeh(t.move + 8, d->count, d->count + 1) == 1) ++counts; else ++bad;
            }
            continue;
        }
        if (g_ceDoneN >= kExitMax) { ++bad; continue; }
        // the exit's copy (the source may be another load's record: the same bytes = the same copy)
        uint8_t rec[chargeexit::kRecBytes];
        if (!ChargeBuildSeh(mem, plan.exit, rec)) { ++bad; continue; }
        int r = -1;
        for (int k = 0; k < g_ceRecN && r < 0; ++k) if (!memcmp(g_ceRec[k], rec, sizeof(rec))) r = k;
        if (r < 0 && g_ceRecN < 4) { r = g_ceRecN++; memcpy(g_ceRec[r], rec, sizeof(rec)); }
        uint64_t* mine = g_ceLists[g_ceDoneN];
        if (r < 0 || t.count > chargeexit::kMaxList || !ChargeCopySeh(t.list, t.count, mine)) { ++bad; continue; }
        mine[t.count] = (uint64_t)g_ceRec[r];
        mine[t.count + 1] = 0;
        if (ChargePtrSeh(t.move, t.list, (uint64_t)mine) != 1) { ++bad; continue; }
        g_ceDone[g_ceDoneN++] = ExitDone{t.move, (uint64_t)mine, t.count, now};
        ++ptrs;
    }
    const bool there = plan.exit && plan.already > 0 && plan.n == 0;
    if (there != g_ceThere.exchange(there) || ptrs || counts || bad) {
        static int logs = 0;
        if (logs++ < 40)
            Log("combat: the bow's charge - its way out (the plain aim's L2-up exit, priority %d): exit record %p, %d charge "
                "moves with it, %d without (%d lists copied, %d counted on this tick%s) -> %s", chargeexit::kPrio,
                (void*)plan.exit, plan.already, plan.n, ptrs, counts, bad ? ", SOME NOT WRITABLE" : "",
                there ? "easing the string off gives no shot" : plan.exit ? "not yet" : "NOT IN THIS DATA (both buttons stay held while eased)");
    }
}
std::atomic<unsigned long long> g_actMove{0}, g_actAt{0};
uint64_t ActionMoveSeh(uint8_t* hero) {
    __try {
        uint8_t* brain = HeroBrainSeh(hero);
        uint8_t* act = brain ? *(uint8_t**)(brain + 0x1108) : nullptr;
        uint8_t* mv = act ? *(uint8_t**)(act + 0x160) : nullptr;
        return mv ? *(uint64_t*)(mv + 0x68) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void ActionTick(uint8_t* hero) {
    if (!hero) return;
    g_actMove = ActionMoveSeh(hero);
    g_actAt = GetTickCount64();
}
}  // namespace
bool CombatActionMove(unsigned long long* moveHash) {
    *moveHash = g_actMove.load();
    const ULONGLONG at = g_actAt.load();
    return at && GetTickCount64() - at <= 250;
}
bool AtreusCharge(bool* charge, bool* charged, bool* exit) {
    unsigned long long h = 0;
    const bool known = CombatActionMove(&h) && !PlayerIsKratos();
    *charge = known && chargeexit::IsCharge(h);
    *charged = known && chargeexit::IsCharged(h);
    *exit = g_ceThere.load();
    return known;
}

void CombatTick(uint8_t* hero, const char* prim, int sync) {
    {  // D-244
        const bool m = config::GetFloat("motion_controls", 1.f) > 0.5f;
        if (g_motionCtl.exchange(m) != m) Log("combat: motion controls %s (D-244)", m ? "ON" : "OFF - controllers as a gamepad, attacks animated");
    }
    static bool cfg = false;
    if (!cfg) { cfg = true; g_on = config::GetFloat("combat_f1", 1.f) > 0.5f; }
    static LARGE_INTEGER freq{}, last{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER nowq;
    QueryPerformanceCounter(&nowq);
    float dt = last.QuadPart ? (float)(nowq.QuadPart - last.QuadPart) / (float)freq.QuadPart : 1.f / 90.f;
    if (dt <= 0.f || dt > 0.1f) dt = 1.f / 90.f;
    last = nowq;
    const ULONGLONG now = GetTickCount64();
    HitPauseWatch(CombatHoldWeight() > 0.001f, now);
    HealthTick(now);  // D-267
    {   // the current weapon, every 6th tick
        static int tick = 0;
        if (++tick % 6 == 0) {
            char n[32];
            WeaponNameSeh(hero, n, sizeof(n));
            if (n[0]) {
                AcquireSRWLockExclusive(&g_nameLock);
                const bool changed = strcmp(n, g_weaponName) != 0;
                if (changed) strcpy_s(g_weaponName, n);
                ReleaseSRWLockExclusive(&g_nameLock);
                // GoWR owner 2026-11-28 (Atreus playable): the axe / Blades / spear rules are Kratos' - Atreus' bow and
                // knife leave them off (fists, grips, flips, Blades fire, the hit re-test by weapon)
                g_weapon = PlayerIsKratos() ? WeaponOf(n) : 0;
                if (changed) Log("combat: weapon -> '%s' (%s)", n, WeaponText(g_weapon.load()));
            }
        }
    }
    if (!prim) prim = "";
    TsDumpTick(hero, prim);
    PosHoldTick(hero);
    const bool syncNow = sync == 1;
    g_syncNow = syncNow;
    g_moveHash = prim[0] ? NameHash(prim) : 0;
    {   // 2018 SetGameCamYaw: the game camera's yaw (the stick moves Kratos in its frame)
        Mat4 cam;
        if (stereo::RvGameCamera(&cam)) g_camYaw = YawOf(cam);
    }
    CtlTickBegin();
    ForceMoveTick();  // (a forced move asked for by the pad thread: on the game thread, here)
    AtreusBowWeaponTick(hero);  // (Atreus' bow drawn / put away by the game's own functions, asked by the pad thread)
    KratosWeaponModeTick(hero);  // (Kratos' spear / bare hands by the game's own weapon-mode switch, asked by the pad thread)
    ActionTick(hero);     // (the move of his current action, for the archery and the charge's way out)
    FastShotsTick(hero);  // GoWR 2026-11-30: Atreus' shot cadence in his move data (fp/fastshots.h)
    ChargeExitTick(hero);  // GoWR 2026-11-30 23:00: the way out of a held charge (fp/chargeexit.h)
    const bool f1 = F1Now();
    const char* anim = prim;  // GoWR: the primary animation is the move (above)
    RideTick(prim);  // GoWR owner 2026-11-28: Atreus on the yak / sled / ibex (before Classify / ContextTick read it)
    Policy p = f1 && anim[0] ? Classify(anim, syncNow) : Policy::None;
    if (f1 && anim[0] && !PlayerIsKratos()) AtreusMoveLog(anim, PolicyName(p));  // (B2: his move names, once each)
    ContextTick(FpMode() == 1, prim, anim, syncNow);  // D-097
    {   // D-200: the axe-stuck follow-up plays to its end
        static const float holdMs = config::GetFloat("stuck_hold_ms", 0.f);  // D-201: off by default (owner: "feels kinda worse")
        auto stuckName = [](const char* a) {
            return a && (StartsWithI(a, "csaxelight") || StartsWithI(a, "csglobalmeleestick"));
        };
        const bool stuck = f1 && holdMs > 0.f && ((ActiveMoveHash() && stuckName(anim)) || stuckName(prim));
        static ULONGLONG since = 0;
        static int logs = 0;
        if (stuck && !since) {
            since = now;
            if (logs++ < 30) Log("combat: axe stuck in the target - the stick held centred while Kratos pulls it out (D-200)");
        }
        if (!stuck) since = 0;
        g_blockMove = stuck && (float)(now - since) < holdMs;
    }
    // D-098 (owner: "carrying the log, my right hand should be motion controlled, the left one not"): a per-hand context
    // rule wins over a sync move's ANIMATE
    if (p == Policy::Animate && g_ctxExplicit.load()) p = Policy::None;
    // GoW 2018 D-307 / D-308: climbing / rowing by hand - the climb's and the boat's sync moves are not ANIMATE
    if (p == Policy::Animate && (ManualClimbActive() || ManualRowActive())) p = Policy::None;
    // D-062 trackers (every mode; only F1 uses them)
    {
        static char lastPrim[96] = {};
        if (prim[0] && strcmp(prim, lastPrim) != 0) {
            strcpy_s(lastPrim, prim);
            const bool was = g_inRage.load();
            // D-264 (owner 2018: "I couldn't do any motion hits with the axe at the very end, after the finisher"; the stun
            // grab attRageGrabEnter -> cs*RageGrunt* took as "Spartan Rage ON", then axe swings were judged as missed
            // punches until a nav* name ended it): the stun grab's names hold "Rage" but it is not Spartan Rage, and
            // locomotion comes as "movement#navaxewalklf" / "axe_run_start#nav..." (the "nav" after the '#'). Now a grab /
            // finisher (*RageGrab*, cs*) never turns Rage on (only keeps it), any locomotion name (before or after the '#')
            // ends it, and so does the axe in the hand (Spartan Rage is bare-handed - below)
            const char* hashPart = strchr(prim, '#');
            const bool loco = StartsWithI(prim, "nav") || (hashPart && StartsWithI(hashPart + 1, "nav"));
            const bool grabOrScene = ContainsI(prim, "ragegrab") || StartsWithI(prim, "cs");
            if (ContainsI(prim, "rageexit")) g_inRage = false;
            else if (ContainsI(prim, "rage")) { if (!grabOrScene) g_inRage = true; }
            else if (loco) g_inRage = false;
            if (g_inRage.load() != was) Log("combat: Spartan Rage %s (%s)", g_inRage.load() ? "ON" : "off", prim);
            // GoWR owner 2026-10-26 ("while sprinting, axe attacks are broken - my character halts, then no attack, and
            // after a few seconds it does the attacks"; owner log: BrutalRunStartSprint -> the swing -> the attack gate let
            // go of the stick -> BrutalRunStop#navSprintStop45L for ~1.6 s -> the attack only once he stood in combat
            // idle): the sprint's STOP is not the sprint - the gate (2018 D-062: the sprint stops, then a normal attack)
            // now sends the attack as soon as the stop begins
            const bool sprint = (StartsWithI(prim, "navbrutalrun") || StartsWithI(prim, "brutalrun")) && !ContainsI(prim, "stop");
            if (sprint != g_sprinting.load()) g_sprinting = sprint;
        }
        if (g_inRage.load() && AxeInHand()) {  // D-264: the axe back in the hand - no Spartan Rage (bare-handed)
            g_inRage = false;
            Log("combat: Spartan Rage off (the axe is in the hand - D-264)");
        }
        static bool attPrev = false;
        static int attLogs = 0;
        const bool attNow = IsAttackAnim(anim);
        if (attNow && !attPrev) g_lastAttackAt = now;  // D-154
        if (attNow && !attPrev && attLogs < 200) {
            ++attLogs;
            Log("combat: attack started %s", anim);
        }
        attPrev = attNow;
        {   // D-154: one of Kratos' own attack follow-ups (D-100's list: the axe stuck in the enemy, ...)
            auto st = [&](const char* k) { return StartsWithI(prim, k); };
            g_ownFollowUp = st("csaxe") || st("csblade") || st("csglobalmelee") || st("csbare") || st("cskick") ||
                            st("csspartan") || st("cschain") || ContainsI(prim, "meleestick");
            // the finisher window: done once a sync move has started and ended
            static bool sawSync = false;
            if (now < g_finisherUntil.load()) {
                if (syncNow) sawSync = true;
                else if (sawSync) {
                    sawSync = false;
                    g_finisherUntil = now;
                    Log("combat: finisher done %llu ms after R3", (unsigned long long)(now - g_finisherAt.load()));
                }
            } else {
                sawSync = false;
            }
        }
        // the "delay stance" after an attack is the game's pause-combo window: busy too
        const bool stance = ContainsI(prim, "delaystance") || ContainsI(prim, "combatstance");
        g_inStance = stance;
        g_heroIdle = prim[0] && ContainsI(prim, "idle") && !stance;
        const bool busy = attNow || syncNow || stance;
        if (busy != g_busy.load()) {
            g_busy = busy;
            if (!busy) g_idleSince = now;
        }
    }
    // D-062 animate request: the first attack move that starts after a button-triggered request plays in full
    {
        static bool locked = false;
        static ULONGLONG lockT = 0, noAttSince = 0;
        const ULONGLONG req = g_animateReq.load();
        const uint64_t move = anim[0] ? NameHash(anim) : 0;
        if (!locked && req && now - req < 700 && move && move != g_animateReqMove.load() && IsAttackAnim(anim)) {
            locked = true;
            lockT = now;
            noAttSince = 0;
            g_animateReq = 0;
            Log("combat: button move -> full animation (%s)", anim);
        } else if (req && now - req >= 700) {
            g_animateReq = 0;
        }
        if (locked) {
            const bool att = IsAttackAnim(anim);
            if (att) noAttSince = 0;
            else if (!noAttSince) noAttSince = now;
            if ((noAttSince && now - noAttSince > 250) || now - lockT > 6000) locked = false;
            else if (f1 && p != Policy::None) p = Policy::Animate;
        }
    }
    // G1: hold the controller's horizontal position while a HELD-body attack plays (owner: no lunge / slide). Not for
    // evades, grabs / finishers, and not for full-animation moves (owner: "those are supposed to be sliding"): an
    // attack that turns out ANIMATE mid-way is released at once.
    // D-064 (owner): (1) the player keeps walking during a held attack - the held position moves with the left stick
    // (game-camera frame, attack_move_speed at full stick, max 3 m per attack); (2) after a held attack the game plays a
    // "delay stance" (with its sound) when the stick rests - walking avoided it (owner) because stick input sends the
    // recovery into locomotion: from nudge_after_ms into the attack until nudge_ms after it a small forward push is fed
    // while the player's stick rests, the position still held (no step); (3) the wind-up of a held attack plays at
    // attack_windup_boost x for attack_windup_ms (like the axe throw's time boost): the hit follows the swing sooner.
    {
        static bool holding = false, animated = false, boosted = false;
        static float hp[2], hp0[2], moved = 0.f, movedY = 0.f, savedTs = 1.f, heldYaw = 0.f, reachPeak = 0.f;
        static bool recaptureY = false;  // D-084
        static ULONGLONG attT0 = 0, endT = 0;
        static uint64_t holds = 0;
        // LIVE rootpos: Kratos walks 2.86 m/s at full stick, 1.36 m/s at half
        static const float moveSpeedCap = config::GetFloat("attack_move_speed", 5.0f);  // D-077: a cap (m/s)
        static const float nudgeAfter = config::GetFloat("nudge_after_ms", 300.f), nudgeMs = config::GetFloat("nudge_ms", 450.f);
        // GoWR: in the flat-game test mode (combattest) there is no view to aim at
        const bool aimOk = FpMode() == 1;
        const float nudgeAmt = g_nudgeAmt.load() >= 0.f ? g_nudgeAmt.load() : config::GetFloat("recovery_nudge", 0.9f);
        // D-151: the wind-up boost lasts until the hit spheres go live (was a fixed 120 ms at 2.5x)
        static const float boost = config::GetFloat("attack_windup_boost", 4.0f);
        const bool bladesFree = f1 && (IsBladesFreeAnim(anim) || IsBladesFreeAnim(prim));
        g_bladesFree = bladesFree;
        {   // GoWR owner 2026-11-28 (Y's spin): the Blades' whirling moves (IsBladesSpinAnim) - drawbody lets them follow
            // (rule 3, GoWR 2026-11-29: the twirl - by name or by the motion - and the other spins, not the twirl's R1 finisher)
            const bool rule3 = BladesRuleNow() >= 3;
            const bool spin = f1 && CurrentWeapon() == 2 &&
                              (rule3 ? (IsRule3SpinAnim(anim) || IsRule3SpinAnim(prim) || BladesTwirlNow())
                                     : (IsBladesSpinAnim(anim) || IsBladesSpinAnim(prim)));
            if (spin != g_bladesSpin.exchange(spin)) {
                static int logs = 0;
                if (logs++ < 60)
                    Log("combat: Blades spin %s ('%s'%s) - %s", spin ? "starts" : "over", spin ? anim : prim,
                        spin && BladesTwirlNow() ? ", the twirl found from the right Blade's motion" : "",
                        rule3 ? (spin ? "the right arm from the game's animation" : "the right arm back on its controller")
                              : (spin ? "the Blades follow the game's whirl from the drawn hands" : "the Blades go back into the fists"));
            }
        }
        // D-080 (owner: "the R3 finisher triggers some animation but doesn't execute the enemy; it should be full
        // animation, no motion controls, unfrozen body"): a sync move (finisher) or the 1.2 s after an R3 press is the
        // game's alone - no hold starts, and a running hold (an attack's tail kept writing Kratos' position / facing
        // every frame, LIVE owner log: HOLD re-entered during csaxelightcombo01blendlight) is released at once
        const bool syncMove = f1 && (HeroInSyncMove() || now < g_finisherUntil.load());
        // D-247 (owner: "in first person without motion controls, spamming R1 the axe got stuck in Baldur"; owner log:
        // the light combo ANIMATE, then its axe-stick follow-up csglobalmeleestickf01 went "none -> HOLD" and Baldur's
        // csBaldurAxeStuckCounter): the held-spot machinery (D-062: the position held - no lunge -, the attack aimed at the
        // view, the following moves held) still started for every F1 attack with motion controls off. Off, attacks are the
        // game's alone, as in third person (the stick into Baldur and his counter are the game's own combo outcome)
        // (riding, GoWR owner 2026-11-28: no position hold / facing write - the mount carries him, RideTick)
        const bool attack = f1 && MotionControls() && !syncMove && !bladesFree && !g_riding.load() &&
                            ((ActiveMoveHash() && IsAttackAnim(anim) && !StartsWithI(anim, "def")) ||
                             (IsAttackAnim(prim) && !StartsWithI(prim, "def")));
        float sx = 0.f, sy = 0.f;
        input::PlayerLeftStick(&sx, &sy);
        const float sm = sqrtf(sx * sx + sy * sy);
        float* cp = attack || holding ? ControllerPos() : nullptr;
        // D-077 (owner: "the head alignment when moving and attacking"): LIVE walk-attack trace - running 4.1 m/s, then the
        // attack moved the held spot at a fixed 2.9 m/s, and after it the game restarted the run from 0.1 m/s (~0.7 s to
        // get back to speed). Now the held spot carries the game's own velocity from before the attack, steered by the
        // stick and eased; after the attack, while the player walks on, it keeps driving the position until the game's own
        // run has caught up (handoff), then lets go
        static float gvel[2] = {0.f, 0.f}, vel[2] = {0.f, 0.f}, lastGp[2] = {0.f, 0.f}, refSpeed = 0.f, sm0 = 0.f;
        static bool haveLastGp = false, handoff = false, firstTick = false;
        static ULONGLONG handoffT = 0;
        static float lastWritten[2] = {0.f, 0.f}, writtenPrev[2] = {0.f, 0.f};
        static int catchN = 0, gapN = 0;
        static float prevRead[2] = {0.f, 0.f}, prevStep[2] = {0.f, 0.f}, blockDir[2] = {0.f, 0.f};
        static bool havePrevRead = false, blocked = false;
        static int staticN = 0;
        {
            float gp[3], gy;
            if (!holding && GameRoot(gp, &gy) && dt > 1e-4f) {
                if (haveLastGp) {
                    const float k = 1.f - expf(-dt / 0.08f);
                    for (int i = 0; i < 2; ++i) {
                        const float d = (i ? gp[2] - lastGp[1] : gp[0] - lastGp[0]) / dt;
                        gvel[i] += (fminf(fmaxf(d, -8.f), 8.f) - gvel[i]) * k;
                    }
                }
                lastGp[0] = gp[0]; lastGp[1] = gp[2];
                haveLastGp = true;
            } else if (holding) {
                haveLastGp = false;
            }
        }
        // the stick's target velocity: the game's speed at the attack start when the player was already moving, else a
        // speed curve measured LIVE (half stick 1.4 m/s, full 4.1 m/s)
        auto steer = [&]() {
            float tv[2] = {0.f, 0.f};
            if (sm > 0.2f) {
                const float cy = g_camYaw.load(), s = sinf(cy), c = cosf(cy);
                const float dx = (sx * c - sy * s) / sm, dz = (-sx * s - sy * c) / sm;  // right (c,-s), forward (-s,-c)
                float speed;
                if (refSpeed > 0.5f) speed = refSpeed * fminf(sm / fmaxf(sm0, 0.3f), 1.2f);
                else speed = sm < 0.5f ? 2.8f * sm : sm < 0.8f ? 1.4f + (sm - 0.5f) * 5.f : 2.9f + (sm - 0.8f) * 6.f;
                speed = fminf(speed, moveSpeedCap);
                tv[0] = dx * speed; tv[1] = dz * speed;
            }
            const float k = 1.f - expf(-dt / 0.12f);
            for (int i = 0; i < 2; ++i) vel[i] += (tv[i] - vel[i]) * k;
            if (blocked) {  // no motion into the direction the game held Kratos back in (sideways stays)
                const float into = vel[0] * blockDir[0] + vel[1] * blockDir[1];
                if (into > 0.f) { vel[0] -= into * blockDir[0]; vel[1] -= into * blockDir[1]; }
            }
            // D-230: the step is cast against the world first (walls, objects, ledges - WallsStep); a blocked part of it is
            // taken out of the velocity too, so the held spot does not keep pressing into the wall
            float gpw[3], gyw;
            if (dt > 1e-4f && GameRoot(gpw, &gyw)) {
                const float from[3] = {hp[0], gpw[1], hp[1]};
                const float to[3] = {hp[0] + vel[0] * dt, gpw[1], hp[1] + vel[1] * dt};
                float got[3];
                if (!WallsStep(from, to, got)) {
                    vel[0] = (got[0] - from[0]) / dt;
                    vel[1] = (got[2] - from[2]) / dt;
                }
                hp[0] = got[0];
                hp[1] = got[2];
            } else {
                hp[0] += vel[0] * dt;
                hp[1] += vel[1] * dt;
            }
            moved += sqrtf(vel[0] * vel[0] + vel[1] * vel[1]) * dt;
            movedY += sqrtf(vel[0] * vel[0] + vel[1] * vel[1]) * dt;
        };
        auto release = [&](const char* why) {
            holding = false;
            handoff = false;
            // D-081 (owner, reach 2.5 m back: "it teleports me when doing attacks, only the axe"): LIVE every release
            // 0.43-0.77 m off the held spot was "game blocked" - the first tail frame still had the game body lunged AHEAD
            // (the axe lunges furthest), read as a push back, let go there, > 0.6 m = no ease = a jump. The lunge (game
            // body ahead along the attack's facing) is put back on the held spot first; a real push back (behind, a
            // ledge / wall) keeps the game's position
            if (cp && g_attackHold.load() && !animated && !syncMove) {
                const float dx = cp[0] - hp[0], dz = cp[2] - hp[1];
                const float ahead = -(dx * sinf(heldYaw) + dz * cosf(heldYaw));
                // D-230: only through a clear path (walking backwards, the game body stopped at a wall is "ahead" too)
                const float from[3] = {cp[0], cp[1], cp[2]}, to[3] = {hp[0], cp[1], hp[1]};
                if (ahead > 0.02f && WallsClearPath(from, to)) { cp[0] = hp[0]; cp[2] = hp[1]; }
            }
            // the view eases from the held spot onto the game's position (where the game has Kratos this frame; a real
            // jump - over 0.6 m - still snaps); only when the view was on the held spot
            if (cp && g_heldValid.load()) {
                const float ex = hp[0] - cp[0], ez = hp[1] - cp[2];
                if (ex * ex + ez * ez < 0.36f) {
                    LARGE_INTEGER q;
                    QueryPerformanceCounter(&q);
                    const float vl = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
                    g_relHeldX = hp[0];
                    g_relHeldZ = hp[1];
                    g_relDirX = vl > 0.3f ? vel[0] / vl : 0.f;
                    g_relDirZ = vl > 0.3f ? vel[1] / vl : 0.f;
                    g_relQpc = q.QuadPart;
                }
            }
            float gp[3], gy;
            if (holds <= 400 && GameRoot(gp, &gy))
                Log("combat: attack over - %.2f m from the held spot, walked %.2f m (dir %.2f %.2f, camera forward %.2f %.2f), "
                    "game facing %.1f deg vs held %.1f, reach used %.2f m (%s), %d hit(s), %.2f s game time",
                    sqrtf((gp[0] - hp[0]) * (gp[0] - hp[0]) + (gp[2] - hp[1]) * (gp[2] - hp[1])), moved, hp[0] - hp0[0],
                    hp[1] - hp0[1], -sinf(g_camYaw.load()), -cosf(g_camYaw.load()), gy * 57.2958f, heldYaw * 57.2958f,
                    reachPeak, why, g_attackHits.load(), g_attackGameT.load());
            reachPeak = 0.f;
            g_attackStartMs = 0;
            // D-079 (owner: after an attack, moving, "the axe and the Blades misalign, then settle back" - not reproduced
            // with the harness's simulated hands): the weapons / hands vs the controllers per frame after such releases
            // (2018 D-079's automatic weapon trace after attacks: a GoW 2018 diagnostic, not ported)
        };
        if (attack && cp) {
            if (!holding || endT) {  // a new attack (or the next one right after the last)
                // D-079: every attack (also the next one of a spam chain, started while the last is still held) gets its
                // own clock - LIVE gatespam: the chained attacks inherited the first one's game time and were fast-
                // forwarded 74 ms after their start again
                g_attackGameT = 0.f;
                g_attackStartMs = now;
                if (!holding) {
                    firstTick = true;
                    g_attackHits = 0;
                    havePrevRead = false;
                    blocked = false;
                    staticN = 0;
                    hp[0] = cp[0]; hp0[0] = cp[0]; hp[1] = cp[2]; hp0[1] = cp[2]; moved = 0.f; movedY = 0.f;
                    vel[0] = gvel[0]; vel[1] = gvel[1];  // D-077: the game's own velocity carries into the attack
                    refSpeed = sqrtf(gvel[0] * gvel[0] + gvel[1] * gvel[1]);
                    sm0 = sm;
                } else if (movedY >= 0.05f && sm < 0.15f && sqrtf(vel[0] * vel[0] + vel[1] * vel[1]) < 0.15f) {
                    // D-084 (owner: "when you move and attack and then stand still it still goes up and down when doing
                    // attacks - I have to walk without attacking, then stand still"): the held height only applied while
                    // the hold had not moved 5 cm, counted over the WHOLE hold - chained attacks keep one hold, so after
                    // any walking every later attack bobbed (the game root's vertical attack motion) until a walk without
                    // an attack ended the hold. An attack that starts while the player stands takes its height again
                    movedY = 0.f;
                    recaptureY = true;
                }
                handoff = false;
                // D-066 (owner: "the attacks must go where I'm looking and where Kratos' body looks"): the game's facing
                // (controller+0x430, radians, LIVE ctldump = the game root yaw) is set to the view, turned about the
                // eye pivot like the drawn body (the eye point - and so the view - does not move), and then held for the
                // attack (the game turned Kratos during attacks: the eye swung "a little and came back" - owner)
                if (g_attackAim.load() && aimOk) {
                    float* yp = cp + kCtlYaw;
                    const float gy0 = yp[0], vy = ViewYaw();
                    float kR = 0.f, kB = 0.f;
                    BodyPivot(&kR, &kB);
                    const float ex = hp[0] + cosf(gy0) * kR + sinf(gy0) * kB, ez = hp[1] - sinf(gy0) * kR + cosf(gy0) * kB;
                    hp[0] = ex - (cosf(vy) * kR + sinf(vy) * kB);
                    hp[1] = ez - (-sinf(vy) * kR + cosf(vy) * kB);
                    if (!endT) { hp0[0] = hp[0]; hp0[1] = hp[1]; }
                    heldYaw = vy;
                    yp[0] = vy;
                    cp[0] = hp[0];
                    cp[2] = hp[1];
                    if (holds <= 80)
                        Log("combat: attack aimed at the view (game facing %.1f -> %.1f deg, turned about the eye)", gy0 * 57.2958f,
                            vy * 57.2958f);
                }
                holding = true;
                animated = p == Policy::Animate;
                attT0 = now;
                endT = 0;
                ++holds;
            }
            if (p == Policy::Animate) animated = true;
            if (g_attackHold.load() && !animated) {
                // walking while attacking (D-077: the game's velocity carried and eased). Not on the attack's first tick:
                // the controller read there already holds this frame's step (LIVE wkd0: the extra step put the view one
                // frame ahead - an 8 m/s frame, ~6 cm forward jolt, at every walking attack's start)
                // D-077 blocked (LIVE wkd2, ledge): the game stopped accepting our position - its own read stayed on the
                // edge while we stepped on (own step -0.06, -0.13 ... -0.33 m along our walk), so the view walked 0.33 m
                // past where Kratos stood (and would walk into walls). The game's read not moving while we step, and
                // behind us, for 2 frames: no more motion into that direction for this attack (sliding along it stays)
                if (havePrevRead) {
                    const float sl = sqrtf(prevStep[0] * prevStep[0] + prevStep[1] * prevStep[1]);
                    const float rx = cp[0] - prevRead[0], rz = cp[2] - prevRead[1];
                    const float behind = sl > 1e-4f ? ((cp[0] - hp[0]) * prevStep[0] + (cp[2] - hp[1]) * prevStep[1]) / sl : 0.f;
                    staticN = sl > 0.02f && sqrtf(rx * rx + rz * rz) < 0.25f * sl && behind < -0.03f ? staticN + 1 : 0;
                    // D-231 (owner: "I can't move during fist attacks, unlike axe attacks"): during the attack the game's
                    // position is not written (only the reach clamp), so a punch - no lunge - leaves it standing behind the
                    // held spot: after two frames this read it as "the game holds Kratos back" and stopped the walk. With
                    // the walls cast (D-230) every step is checked against the world itself - the guess is not needed
                    if (staticN >= 2 && !blocked && !WallsAttackActive()) {
                        blocked = true;
                        blockDir[0] = prevStep[0] / sl;
                        blockDir[1] = prevStep[1] / sl;
                        if (holds <= 80) Log("combat: the game holds Kratos back (%.2f m behind the held spot) - no walking that way", -behind);
                    }
                }
                prevRead[0] = cp[0];
                prevRead[1] = cp[2];
                const float hx0 = hp[0], hz0 = hp[1];
                if (!firstTick) steer();
                firstTick = false;
                prevStep[0] = hp[0] - hx0;
                prevStep[1] = hp[1] - hz0;
                havePrevRead = true;
                // D-075 reach (owner: "make the hits register up to 2.5 m"): the drawn body and the view stay on the held
                // spot (CombatHeldRoot / firstperson.cpp), but the game's own position may follow the attack's lunge up to
                // attack_reach m, so its hitboxes reach the enemies; it snaps back at the end of the attack (tail below)
                // D-076: default 0 (owner: enemies "float 2 m in front" during attacks = they are hit / aligned against the
                // game's invisible lunged body; and the teleport). gowvr.ini attack_reach=2.5 brings the reach back.
                // D-081 (owner: "please do the 2.5 m reach like I told you"): default 2.5 again (D-076 had set 0 because
                // of the enemies floating in front; the snap back at the attack's end stays)
                if (g_reach.load() < -0.5f) g_reach = config::GetFloat("attack_reach", 2.5f);
                // D-234 (owner, D-231 build: "fist combat now works while walking but the reach is still more than 2 m"):
                // the punches' reach was this lunge allowance, not the sphere size - the game's body (its fists and their
                // attack volume) followed the punch's lunge / target snap up to attack_reach (2.5 m) from the held spot.
                // Punches get attack_reach_fist (0.3 m) - their hits come from about the drawn fists' own reach
                static const float fistReach = config::GetFloat("attack_reach_fist", 0.3f);
                const float reach = FistAttack() ? fminf(fistReach, g_reach.load()) : g_reach.load();
                const float lx = cp[0] - hp[0], lz = cp[2] - hp[1], ll = sqrtf(lx * lx + lz * lz);
                if (reach <= 0.f) {
                    cp[0] = hp[0];
                    cp[2] = hp[1];
                } else if (ll > reach) {
                    cp[0] = hp[0] + lx * reach / ll;
                    cp[2] = hp[1] + lz * reach / ll;
                }
                if (ll > reachPeak) reachPeak = ll;
            }
        } else if (holding) {
            if (!endT) {
                endT = now;
                // a full-animation move (the kick) keeps its slide, but its stance afterwards is cut too: from where the
                // move ended, the recovery tail below holds the position and pushes like after a held attack (LIVE: 102
                // stance frames after spartankickrandom)
                if (animated && cp && g_attackHold.load()) {
                    float gp[3], gy;
                    if (holds <= 80 && GameRoot(gp, &gy))
                        Log("combat: full-animation move over - %.2f m game movement", sqrtf((gp[0] - hp0[0]) * (gp[0] - hp0[0]) +
                            (gp[2] - hp0[1]) * (gp[2] - hp0[1])));
                    hp[0] = cp[0];
                    hp0[0] = cp[0];
                    hp[1] = cp[2];
                    hp0[1] = cp[2];
                    animated = false;
                }
            }
            // the recovery window: keep the position (and the held body) while the push ends the attack and the game's
            // run start / stop that it triggers plays out (LIVE: nudge 0.9 -> attack cut after ~10 frames ->
            // axe_run_start -> axe_run_stop ~1.7 s -> idle; 0.35 / 0.6 did not cut it), unless the player walks on
            const bool runStartStop = ContainsI(prim, "run_st") || ContainsI(prim, "walk_st") || ContainsI(prim, "runstop") ||
                                      ContainsI(prim, "walkstop");
            if (syncMove) release("sync move / finisher: the game's movement");
            else if (animated || !g_attackHold.load() || !cp) release(animated ? "full animation: game movement" : "hold off");
            else if (sm > 0.25f || handoff) {
                // D-076: the game position (lunged up to attack_reach) is put back on the held spot before letting go.
                // D-077 handoff: the held spot keeps moving at the carried velocity; the game's own step this frame
                // (where it put Kratos minus where we wrote him) is watched, and once its run has caught up (3 frames at
                // >= 85 % of our speed), or the player stops, or after 1.5 s, the position is handed over
                // D-096 (owner: "during some attacks it still teleports me / misaligns my head, mostly walking and
                // attacking"; owner log: "handoff - the game holds Kratos back (145.85 m/s against our 3.87)" -> "attack
                // over - 2.55 m from the held spot ... (game blocked)"): on the handoff's FIRST frame the game's position
                // still holds the whole reach slack (the lunged / standing game body vs the held spot that walked on, up to
                // attack_reach), read as the game's own step = a huge push back -> released there -> the view jumped up to
                // 2.5 m. That frame now only puts the game on the held spot; the push-back test starts with the next
                // frame (the game's real answer to our position)
                const bool firstHandoff = !handoff;
                if (!handoff) {
                    handoff = true;
                    handoffT = now;
                    catchN = 0;
                    gapN = 0;
                    lastWritten[0] = hp[0];
                    lastWritten[1] = hp[1];
                    writtenPrev[0] = hp[0];
                    writtenPrev[1] = hp[1];
                }
                // D-230: the game is put on the held spot only through a clear path; else it keeps its own position
                bool behindWall = false;
                if (firstHandoff) {
                    const float from[3] = {cp[0], cp[1], cp[2]}, to[3] = {hp[0], cp[1], hp[1]};
                    behindWall = !WallsClearPath(from, to);
                    if (!behindWall) {
                        cp[0] = hp[0];
                        cp[2] = hp[1];
                    }
                }
                const float ox = firstHandoff ? 0.f : cp[0] - lastWritten[0], oz = firstHandoff ? 0.f : cp[2] - lastWritten[1];
                const float ours0 = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
                // the game pushing back against our motion (a rock / wall / ledge it stops Kratos at - LIVE: walk stop
                // mid-handoff, then a 0.22-0.43 m snap back and a fall) or playing a stop / fall: hand over now, at the
                // game's own (resolved) position, instead of pushing on
                const float back = ours0 > 0.3f && dt > 1e-4f ? -(ox * vel[0] + oz * vel[1]) / (ours0 * dt) : 0.f;
                // GoWR owner 2026-11-02 ("after an attack, moving, it teleports me ~0.1 m back"; owner log: 37 of 41 attack
                // ends "game blocked", "the game holds Kratos back (4.61 m/s against our 4.80)", (2.83 against 2.84) - the
                // same number: the controller reads about one step behind our write, every frame, with nothing in the way).
                // 2018's test took that for a push back on the handoff's second frame. A real push back leaves him further
                // and further behind: more than 2 steps + 12 cm behind our write, 2 frames in a row
                gapN = back * dt > 0.12f + 2.f * ours0 * dt ? gapN + 1 : 0;
                const bool blocked = gapN >= 2 || ContainsI(prim, "stop") || ContainsI(prim, "fall") || ContainsI(prim, "land");
                if (behindWall) {
                    release("held spot behind a wall - the game's own position kept");
                } else if (blocked) {
                    if (holds <= 80)
                        Log("combat: handoff - the game holds Kratos back (%.2f m/s against our %.2f, %s)", back, ours0, prim);
                    release("game blocked");
                } else {
                    // (the game's own step, forward, from the write its read has caught up with: the size of the read's lag
                    // behind our write was taken for his own run)
                    const float ownFwd = !firstHandoff && ours0 > 0.3f && dt > 1e-4f
                                             ? ((cp[0] - writtenPrev[0]) * vel[0] + (cp[2] - writtenPrev[1]) * vel[1]) / (ours0 * dt)
                                             : 0.f;
                    steer();
                    const float ours = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
                    catchN = ownFwd >= 0.85f * ours && ours > 0.3f ? catchN + 1 : 0;
                    cp[0] = hp[0];
                    cp[2] = hp[1];
                    writtenPrev[0] = lastWritten[0];
                    writtenPrev[1] = lastWritten[1];
                    lastWritten[0] = hp[0];
                    lastWritten[1] = hp[1];
                    if (catchN >= 3 || sm < 0.2f || now - handoffT > 1500)
                        release(catchN >= 3 ? "handed over to the game's run" : sm < 0.2f ? "player stopped" : "handoff timeout");
                }
            }
            else if ((runStartStop || g_inStance.load()) && now - endT < 2500) { cp[0] = hp[0]; cp[2] = hp[1]; }
            else if ((float)(now - endT) >= nudgeMs) release("position held");
            else { cp[0] = hp[0]; cp[2] = hp[1]; }
            // the body stays held too (no running legs in place) - not in the handoff, where Kratos really runs
            if (holding && !handoff && !syncMove && p == Policy::None) p = Policy::Hold;
        }
        // time scale (one owner for both boosts): the wind-up boost at a held attack's start, and D-067 spam: a new swing
        // queued while a held attack plays fast-forwards the rest of it (the owner: "attacks spammable - the motion
        // starts the animation again"; the next attack is still the combo's first, and it starts at normal speed)
        {
            // D-075 (owner: "spam the frozen attacks like Goku"): the whole held attack plays at attack_timescale (the body
            // is frozen, so only its timing shows: the hit lands sooner, the next attack can start sooner); a queued swing
            // fast-forwards the rest at attack_spam_timescale
            static const float ffScale = config::GetFloat("attack_spam_timescale", 20.f);
            static const float baseScale = config::GetFloat("attack_timescale", 2.0f);
            if (endT || !holding || animated) g_ffAt = 0;  // the old attack is over: never fast-forward the new one
            static float applied = 1.f;
            if (holding && g_attackStartMs.load()) g_attackGameT = g_attackGameT.load() + dt * applied;
            // D-079 (owner: hits register ~20 %): LIVE owner session - about half the axe swings in a burst fast-forwarded
            // the playing attack at 20x within 78-130 ms of its start; at 20x one frame plays ~0.33 s of the animation, so
            // its CombatCollision On..Off window (the only time the hit spheres are live) was skipped - no hit possible.
            // The fast-forward now waits until the attack has played attack_spam_after_s (0.5 s game time) - past the
            // light attacks' hit window - and only then plays the rest at 20x
            static const float ffAfter = config::GetFloat("attack_spam_after_s", 0.5f);
            const ULONGLONG ff = g_ffAt.load();
            const bool ffOn = ff && now - ff < 1500 && holding && !animated && !endT && ffScale > 1.01f &&
                              g_attackGameT.load() >= ffAfter;
            float want = 1.f;
            // D-156 (owner: "bring back the faster axe stuck animation"): Kratos' own attack follow-ups (D-100's cs list -
            // the axe stuck in the enemy after a connecting light swing, ~0.45 s) play at cs_followup_timescale (2x)
            static const float followScale = config::GetFloat("cs_followup_timescale", 2.0f);
            if (f1 && g_ownFollowUp.load() && followScale > 1.01f) want = followScale;
            if (holding && !animated && !endT && baseScale > 1.01f) want = baseScale;
            // D-151 (owner: "I do the motion and the enemy gets hit ~1 second later"; owner log D-148 build: gesture ->
            // attack start 2-140 ms, but start -> hit 110 ms (light axe), 235 ms (punch), 780 ms (the Spartan kick a hard
            // punch gives - a full-animation move, never sped up), and the heavy axe's long wind-up - most of the owner's
            // swings are heavies, peaks 6-10 m/s): the WIND-UP (attack start until Kratos' hit spheres go live, i.e. the
            // game first tests his attack volume against a target - CombatCollision On, D-079 / D-081) plays at
            // attack_windup_boost (4x), then the attack goes on at its normal held speed so the hit window is never
            // skipped (D-079). No target near (no volume test): the boost ends after attack_windup_max_s game time (0.9).
            // The bare-handed heavy kick (ANIMATE) gets the wind-up boost too (attack_windup_kick 0 = not).
            {
                static const float windupCap = config::GetFloat("attack_windup_max_s", 0.9f);
                static const bool windupKick = config::GetFloat("attack_windup_kick", 1.f) > 0.5f;
                static ULONGLONG windupFor = 0, windupLogged = 0;
                static int windupLogs = 0;
                // D-152 (owner: "the axe is still meh - the hit lands ~half a second after the motion"; owner log D-151:
                // light axe gate -> start 54 ms (the D-148 peak wait, gone with heavies off), start -> hit spheres live
                // 79-156 ms at 4x - the wind-up is 0.34-0.47 s of animation, and a game frame is ~20 ms in VR, so 4x
                // still takes ~5 frames). Per attack animation the game time at which its hit spheres went live is learned
                // (the lowest seen); the wind-up up to one fast frame before that plays at attack_windup_fast (10x), the
                // last part at attack_windup_boost (4x) - the hit window is still entered at 4x / held speed, never skipped
                struct LiveAt { uint64_t h; float t; };
                static LiveAt liveAt[48] = {};
                static int liveN = 0;
                static float windupPrevT = 0.f;
                static uint64_t windupAnim = 0;
                static const float fastBoost = config::GetFloat("attack_windup_fast", 10.f);
                uint64_t ah = 1469598103934665603ull;
                if (anim)
                    for (const char* c = anim; *c && *c != '#'; ++c) ah = (ah ^ (uint8_t)tolower((unsigned char)*c)) * 1099511628211ull;
                float learned = -1.f;
                for (int i = 0; i < liveN; ++i)
                    if (liveAt[i].h == ah) { learned = liveAt[i].t; break; }
                const ULONGLONG st = g_attackStartMs.load();
                const bool kick = anim && (StartsWithI(anim, "spartankick") || StartsWithI(anim, "attspartankick"));  // GoWR name
                const bool live = st && g_heroVolAt.load() >= st;  // D-151: the game tested his attack volume (hk_VolTest)
                const bool capped = g_attackGameT.load() >= windupCap;
                const bool windup = holding && !endT && st && !live && !capped && boost > 1.01f &&
                                    (!animated || (windupKick && kick));
                if (windup) {
                    const float gt = g_attackGameT.load();
                    const float margin = fastBoost * fmaxf(dt, 0.011f) + 0.03f;  // one fast frame + a little
                    const bool fast = fastBoost > boost && learned > 0.f && gt < learned - margin;
                    // D-202 (owner: on the Draugr "the axe passes through with no reaction at all: no sound, no flinch,
                    // no damage"; owner logs: about half the light axe swings "wind-up over ... no target tested, time
                    // cap" - the game never tested Kratos' attack volume during them): the last part of the wind-up ran at
                    // 4x until the hit spheres were seen live - at ~20 ms VR frames 0.08 s of animation per frame, about a
                    // light swing's whole CombatCollision window, so it could open and close between two of the game's
                    // collision steps (D-079 found the same at 20x). From one 4x frame before the learned live time (or
                    // 0.25 s game time when none is learned yet) the wind-up plays at most attack_window_step_s (0.03 s)
                    // of animation per frame - the window always gets collision steps. 0 = as before
                    static const float windowStep = config::GetFloat("attack_window_step_s", 0.03f);
                    const float slowFrom = learned > 0.f ? learned - (boost * fmaxf(dt, 0.011f) + 0.02f) : 0.25f;
                    const bool approach = windowStep > 0.f && !fast && gt >= slowFrom;
                    if (approach)  // (below the held attack's base speed too - D-075's 2x resumes once the window is seen)
                        want = fminf(boost, fmaxf(1.f, windowStep / fmaxf(dt, 0.005f)));
                    else
                        want = fmaxf(want, fast ? fastBoost : boost);
                    windupFor = st;
                    windupPrevT = gt;  // the last game time before the spheres went live (conservative)
                    windupAnim = ah;
                } else if (windupFor && windupFor == st && windupLogged != st) {
                    windupLogged = st;
                    float was = -1.f;
                    if (live && windupAnim) {
                        int k = -1;
                        for (int i = 0; i < liveN; ++i)
                            if (liveAt[i].h == windupAnim) { k = i; break; }
                        if (k < 0 && liveN < 48) { k = liveN++; liveAt[k] = {windupAnim, windupPrevT}; }
                        else if (k >= 0) { was = liveAt[k].t; if (windupPrevT < liveAt[k].t) liveAt[k].t = windupPrevT; }
                    }
                    if (windupLogs++ < 80)
                        Log("combat: wind-up over %llu ms after the attack start (%.2f s game time) - %s%s", (unsigned long long)(now - st),
                            g_attackGameT.load(), live ? "hit spheres live" : capped ? "no target tested, time cap" : "attack ended",
                            was > 0.f ? " (fast part learned for this attack)" : live ? " (learned now - faster next time)" : "");
                }
            }
            if (ffOn) want = fmaxf(want, ffScale);
            // D-076: a swing waiting on the post-attack stance fast-forwards the stance (instead of a block tap)
            const ULONGLONG fs = g_ffStanceAt.load();
            if (f1 && g_inStance.load() && fs && now - fs < 300 && ffScale > 1.01f) want = fmaxf(want, ffScale);
            // D-088 (owner: "remove the animation of unequipping the axe and the Blades in F1"): the put-away moves
            // (nav[Combat]Sheath{Axe,Blades}ToBare) play at unequip_timescale (15x) - the weapon is on the back in a few
            // frames. At most 150 ms per put-away (a move name lingering must not leave Kratos fast), and the game
            // body is held where it was meanwhile (a walk at 15x would lurch ~2 m)
            {
                static const float unequipScale = config::GetFloat("unequip_timescale", 15.f);
                static bool unequipOn = false;
                static ULONGLONG unequipT0 = 0;
                static float unequipPos[2] = {0.f, 0.f};
                const bool unequipAnim = f1 && unequipScale > 1.01f && anim &&
                                         (ContainsI(anim, "sheathaxetobare") || ContainsI(anim, "sheathbladestobare"));
                if (unequipAnim && !unequipOn && !unequipT0) {
                    if (float* c = ControllerPos()) {
                        unequipPos[0] = c[0];
                        unequipPos[1] = c[2];
                        unequipOn = true;
                        unequipT0 = now;
                        Log("combat: put-away (%s) played at %.0fx", anim, unequipScale);
                    }
                }
                if (unequipOn && (!unequipAnim || now - unequipT0 > 150)) unequipOn = false;
                if (!unequipAnim) unequipT0 = 0;  // the next put-away may fast-forward again
                if (unequipOn) {
                    want = fmaxf(want, unequipScale);
                    if (float* c = ControllerPos()) { c[0] = unequipPos[0]; c[2] = unequipPos[1]; }
                }
            }
            if (!MotionControls()) want = 1.f;  // D-244: no attack / follow-up / put-away speed-up without motion controls
            if (want != applied) {
                (void)savedTs;
                if (HeroTimeScaleWish(0, want)) applied = want;  // D-203: through the arbiter (owner 0 = combat)
                static int tsLogs = 0;
                if (tsLogs++ < 60) {
                    const float cur = SlotRead(HeroCreature(FpHeroObject()), kTsSlot);
                    Log("combat: time scale -> %.1f (slot reads %.2f)%s", want, cur, ffOn && want == ffScale ? " - next swing queued, fast-forward" : "");
                }
            }
            boosted = applied != 1.f;
        }
        // D-065: the drawn body is put on the held spot; the game root's per-frame deviation from it is measured (what the
        // owner saw as "the body moves a little") and logged at the release
        const bool locked = holding && !animated && g_attackHold.load();
        // D-066: the facing held too - D-077: not in the handoff (the game turns Kratos into his run like when walking;
        // the view then uses the game's facing again, continuous from the held one)
        if (locked && !handoff && cp && g_attackAim.load() && aimOk) cp[kCtlYaw] = heldYaw;
        g_heldYaw = heldYaw;
        g_heldYawValid = locked && !handoff && g_attackAim.load() && aimOk;
        // height: LIVE stilltrace - with x/z locked the drawn root still bobbed 5-12 cm (the attacks' vertical root
        // motion); the drawn height stays at the attack's start while the player stands (walking: the ground's height)
        // D-084: movedY = moved since the height was last taken (an attack starting while standing takes it again)
        {
            static bool haveY = false;
            float gp[3], gy;
            if (!locked) haveY = false;
            else if ((!haveY || recaptureY) && GameRoot(gp, &gy)) { g_heldY = gp[1]; haveY = true; recaptureY = false; }
            g_heldYValid = locked && haveY && movedY < 0.05f;
        }
        g_heldX = hp[0];
        g_heldZ = hp[1];
        g_heldValid = locked;
        {
            static float maxDev = 0.f;
            float gp[3], gy;
            if (locked && GameRoot(gp, &gy)) {
                const float dv = sqrtf((gp[0] - hp[0]) * (gp[0] - hp[0]) + (gp[2] - hp[1]) * (gp[2] - hp[1]));
                if (dv > maxDev) maxDev = dv;
            } else if (!holding && maxDev > 0.f) {
                if (holds <= 80) Log("combat: while held, the game's root was up to %.3f m off the held spot (drawn body locked)", maxDev);
                maxDev = 0.f;
            }
        }
        // the push: from nudge_after_ms into the attack while it plays, and after it only while the stance shows
        g_nudge = holding && !animated && g_attackHold.load() &&
                  ((!endT && (float)(now - attT0) >= nudgeAfter) || (endT && g_inStance.load())) ? nudgeAmt : 0.f;
    }


    // GoWR owner 2026-10-28 ("when walking and then throwing the axe it moves ~0.5 m in the direction I'm walking -
    // forwards, backwards"; owner log: every walking throw with the left stick let go): letting go of the stick starts
    // the game's walk stop - its own root motion carries Kratos on ~0.5 m, played x4 by the throw's time boost. As the
    // held attacks do (2018 G1: the character controller written in the tick, back after the next solve), from the
    // throw press until throw_still_ms after the release Kratos' position is the spot the throw began on (logged per
    // throw: how far the game would have carried him). gowrvr.ini throw_hold_position 0 = off
    {
        static const bool holdPos = config::GetFloat("throw_hold_position", 1.f) > 0.5f;
        static float spot[2] = {0.f, 0.f}, peak = 0.f;
        static ULONGLONG spotFor = 0;
        static int spotLogs = 0;
        float* cpT = ControllerPos();
        const ULONGLONG tT = g_throwAt.load();
        if (holdPos && cpT && tT && CombatThrowStill()) {
            if (spotFor != tT) {
                spotFor = tT;
                spot[0] = cpT[0];
                spot[1] = cpT[2];
                peak = 0.f;
            }
            const float dx = cpT[0] - spot[0], dz = cpT[2] - spot[1];
            peak = fmaxf(peak, sqrtf(dx * dx + dz * dz));
            cpT[0] = spot[0];
            cpT[2] = spot[1];
            g_throwSpotX = spot[0];
            g_throwSpotZ = spot[1];
            g_throwSpotValid = true;  // (the view and the drawn body on the spot too: CombatHeldRoot)
        } else if (spotFor) {
            g_throwSpotValid = false;
            if (spotLogs++ < 20)
                Log("combat: throw - Kratos, the view and the drawn body held on the spot it began on (the game's own step per "
                    "frame took him up to %.2f m off it)", peak);
            spotFor = 0;
        }
    }
    CtlTickEnd();  // GoWR: what the tick wrote into the controller goes back after the next solve
    static Policy lastP = Policy::None;
    static ULONGLONG holdSeen = 0;
    if (p != lastP) {
        Log("combat: %s -> %s (%s)", PolicyName(lastP), PolicyName(p), anim[0] ? anim : "-");
        lastP = p;
    }
    // HOLD weight: on at once, kept through short gaps between combo hits, faded out over hold_blend_ms
    static const float graceMs = config::GetFloat("hold_grace_ms", 300.f), blendMs = config::GetFloat("hold_blend_ms", 250.f);
    if (p == Policy::Hold) holdSeen = now;
    float w = 0.f;
    if (holdSeen && f1) {
        const float since = (float)(now - holdSeen);
        w = since <= graceMs ? 1.f : fmaxf(0.f, 1.f - (since - graceMs) / blendMs);
        if (w <= 0.f) holdSeen = 0;
    }
    g_holdW = w;
    // ANIMATE: arms from the animation (2018 g_armsAnim)
    g_armsAnim = p == Policy::Animate;
    ThrowTimeTick(f1);
}

}  // namespace gowvr::fp
