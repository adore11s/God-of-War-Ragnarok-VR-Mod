#include "combat.h"
#include "body.h"
#include "firstperson.h"
#include "movelog.h"
#include "../input/vpad.h"
#include "../core/log.h"
#include "../core/config.h"
#include "../core/detour.h"
#include <windows.h>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace gowvr::fp {
namespace {

constexpr uint64_t kNeckHash = 0xf14d9a553fdad7ccull;

enum class Policy { None, Hold, Animate };
const char* PolicyName(Policy p) { return p == Policy::Hold ? "HOLD" : p == Policy::Animate ? "ANIMATE" : "none"; }

std::atomic<bool> g_on{true};
std::atomic<float> g_holdW{0.f}, g_lift{0.f}, g_rise{0.f};
std::atomic<bool> g_armsAnim{false};
float g_camOff[3] = {0.f, 0.f, 0.f};
SRWLOCK g_camLock = SRWLOCK_INIT;

// ---- D-079 hit log (owner: "the hitting of enemies works but only ~20 % of the time registers"). STATIC: weapon hits
// go through sub_14088ba00 (OnHitGameObject / OnWeaponHitGameObject / HitCreature), called directly from 7 sites: the
// thrown axe (tThrowable), a shared helper, three weapon-attachment methods and the Blades' chain (tChainedWeapon).
// The hit spheres ride a hero joint (CombatCollision::HitJoint) between the attack animation's CombatCollision On / Off
// events, i.e. in F1 they follow the DRAWN pose (frozen body + the VR weapon). Each call site gets a relay that counts /
// logs the hit (which path, how far into the held attack) and calls the handler.
std::atomic<ULONGLONG> g_finisherUntil{0};  // D-080: an R3 press (stun finisher / lock-on): no holds until then
std::atomic<int> g_attackHits{0};          // hits during the current held attack
std::atomic<float> g_attackGameT{0.f};      // game time played of the current held attack (s)
std::atomic<ULONGLONG> g_attackStartMs{0};  // its start (0 = none)
std::atomic<int> g_hitLogs{0};
using PFN_Hit = uint64_t(__fastcall*)(int64_t, int64_t, int64_t, uint32_t);
PFN_Hit g_hitFn = nullptr;
const char* const kHitPath[7] = {"thrown axe", "thrown axe 2", "helper", "weapon A", "weapon B", "weapon C", "Blades chain"};
void OnHit(int path, int64_t target, uint32_t p4) {
    const ULONGLONG t0 = g_attackStartMs.load();
    if (t0) ++g_attackHits;
    if (g_hitLogs.fetch_add(1) >= 400) return;
    if (t0)
        Log("combat: HIT via %s (target %p, %u) - %llu ms / %.2f s game time into the held attack", kHitPath[path],
            (void*)target, p4, (unsigned long long)(GetTickCount64() - t0), g_attackGameT.load());
    else
        Log("combat: HIT via %s (target %p, %u) - no held attack", kHitPath[path], (void*)target, p4);
}
template <int I>
uint64_t __fastcall HitRelay(int64_t a, int64_t b, int64_t c, uint32_t d) {
    if (b) OnHit(I, b, d);  // the handler returns at once without a target
    return g_hitFn(a, b, c, d);
}
constexpr HookSite kHitSites[7] = {
    {"Hit_throwA", 0x1406b8f23, 5, {0xe8, 0xd8, 0x2a, 0x1d, 0x00, 0x48, 0x83, 0x7e, 0x08, 0x00, 0x0f, 0x84, 0xaa, 0x01, 0x00, 0x00}},
    {"Hit_throwB", 0x1406b97a5, 5, {0xe8, 0x56, 0x22, 0x1d, 0x00, 0xeb, 0x26, 0x48, 0x8d, 0x54, 0x24, 0x20, 0x49, 0x8b, 0xc8, 0xe8}},
    {"Hit_helper", 0x1406b9e30, 5, {0xe8, 0xcb, 0x1b, 0x1d, 0x00, 0x48, 0x85, 0xf6, 0x74, 0x56, 0x0f, 0xb6, 0x83, 0xa0, 0x15, 0x00}},
    {"Hit_weapA", 0x140882f97, 5, {0xe8, 0x64, 0x8a, 0x00, 0x00, 0x40, 0x0f, 0xb6, 0xcf, 0x83, 0xe9, 0x01, 0x74, 0x5b, 0x83, 0xe9}},
    {"Hit_weapB", 0x1408830f4, 5, {0xe8, 0x07, 0x89, 0x00, 0x00, 0x40, 0x0f, 0xb6, 0xce, 0x83, 0xe9, 0x01, 0x74, 0x7a, 0x83, 0xe9}},
    {"Hit_weapC", 0x140884945, 5, {0xe8, 0xb6, 0x70, 0x00, 0x00, 0x48, 0x8b, 0xce, 0xe8, 0x8e, 0x62, 0xe3, 0xff, 0x0f, 0x10, 0x96}},
    {"Hit_chain", 0x1408858b9, 5, {0xe8, 0x42, 0x61, 0x00, 0x00, 0x40, 0x0f, 0xb6, 0xcf, 0x83, 0xe9, 0x01, 0x74, 0x2d, 0x83, 0xe9}},
};
void InstallHitLog() {
    static bool done = false;
    if (done) return;
    done = true;
    if (config::GetFloat("hit_log", 1.f) <= 0.5f) return;
    g_hitFn = (PFN_Hit)((uint8_t*)GetModuleHandleW(nullptr) + (0x14088ba00ull - 0x140000000ull));
    void* relays[7] = {(void*)&HitRelay<0>, (void*)&HitRelay<1>, (void*)&HitRelay<2>, (void*)&HitRelay<3>,
                       (void*)&HitRelay<4>, (void*)&HitRelay<5>, (void*)&HitRelay<6>};
    int ok = 0;
    for (int i = 0; i < 7; ++i) ok += DetourCallSite(kHitSites[i], relays[i]) ? 1 : 0;
    Log("combat: hit log installed on %d of 7 call sites", ok);
}

// ---- D-080 hit probes (owner: hits should register within ~2 m; melee hits do not pass sub_14088ba00). Downstream
// functions that build hit data (strings HitType / Hit_Intensity) are hooked on command ("hitprobe on", in a fight) and
// log their call stack (module RVAs) - whichever runs on a melee hit shows the game's melee hit path.
std::atomic<int> g_probeLogs[4];
std::atomic<uint64_t> g_probeCount[4];
const char* const kProbeName[4] = {"HitType 140698590", "Hit_Intensity 140835920", "Hit_Intensity 140835e20",
                                   "Hit_Intensity 14087f5e0"};
void ProbeLog(int i) {
    const uint64_t c = ++g_probeCount[i];
    if (g_probeLogs[i].fetch_add(1) >= 40) return;
    void* fr[16];
    const USHORT nf = RtlCaptureStackBackTrace(1, 16, fr, nullptr);
    const uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
    char b[512];
    int o = 0;
    for (USHORT k = 0; k < nf && o < 480; ++k) {
        const uintptr_t a = (uintptr_t)fr[k];
        o += (a >= base && a < base + 0x6000000) ? sprintf_s(b + o, sizeof(b) - o, " %llx", (unsigned long long)(a - base + 0x140000000ull))
                                                  : sprintf_s(b + o, sizeof(b) - o, " -");
    }
    const ULONGLONG t0 = g_attackStartMs.load();
    Log("combat: probe %s #%llu%s | stack%s", kProbeName[i], (unsigned long long)c,
        t0 ? " (during a held attack)" : "", b);
}
using PFN_P0 = uint64_t(__fastcall*)(int64_t);
using PFN_P1 = void(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t);
using PFN_P2 = uint64_t(__fastcall*)(uint64_t, char, int64_t);
using PFN_P3 = void(__fastcall*)(float*);
PFN_P0 o_p0 = nullptr;
PFN_P1 o_p1 = nullptr;
PFN_P2 o_p2 = nullptr;
PFN_P3 o_p3 = nullptr;
uint64_t __fastcall hk_p0(int64_t a) { ProbeLog(0); return o_p0(a); }
void __fastcall hk_p1(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) { ProbeLog(1); o_p1(a, b, c, d, e); }
uint64_t __fastcall hk_p2(uint64_t a, char b, int64_t c) { ProbeLog(2); return o_p2(a, b, c); }
void __fastcall hk_p3(float* a) { ProbeLog(3); o_p3(a); }
constexpr HookSite kProbe0{"Probe_HitType", 0x140698590, 5, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xd9, 0x48, 0x8b, 0x49}};
constexpr HookSite kProbe1{"Probe_HitInt1", 0x140835920, 6, {0x40, 0x53, 0x55, 0x56, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xec, 0x90}};
constexpr HookSite kProbe2{"Probe_HitInt2", 0x140835e20, 6, {0x40, 0x57, 0x48, 0x83, 0xec, 0x30, 0x0f, 0xb6, 0xca, 0x49, 0x8b, 0xf8, 0x84, 0xd2, 0x0f, 0x84}};
constexpr HookSite kProbe3{"Probe_HitInt3", 0x14087f5e0, 6, {0x48, 0x8b, 0xc4, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0xa8, 0xb8}};

// D-080 time-scale probe ("tsprobe on"): LIVE owner battle - a landed Blades / bare-hand hit shows as Kratos' creature
// time-scale slot 3 dropping to ~0.0 ~140-250 ms into the attack (the hit pause; never on whiffs). The game's slot setter
// (sub_14071db60, the one the mod uses for slot 5) is hooked and, for a slot < 0.6 that is not ours, logs the call
// stack: it leads back into the melee hit code.
using PFN_TsSet = void(__fastcall*)(int64_t, int, float, float);
PFN_TsSet o_tsSet = nullptr;
std::atomic<int> g_tsProbeLogs{0};
std::atomic<bool> g_tsProbeOn{false};
void __fastcall hk_TsSet(int64_t cr, int slot, float v, float blend) {
    if (g_tsProbeOn.load() && slot != 5 && v < 0.6f && g_tsProbeLogs.fetch_add(1) < 80) {
        void* fr[18];
        const USHORT nf = RtlCaptureStackBackTrace(1, 18, fr, nullptr);
        const uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
        char b[560];
        int o = 0;
        for (USHORT k = 0; k < nf && o < 530; ++k) {
            const uintptr_t a = (uintptr_t)fr[k];
            o += (a >= base && a < base + 0x6000000) ? sprintf_s(b + o, sizeof(b) - o, " %llx", (unsigned long long)(a - base + 0x140000000ull))
                                                      : sprintf_s(b + o, sizeof(b) - o, " -");
        }
        uint8_t* obj = HeroObject();
        const bool hero = obj && !IsBadReadPtr(obj + 0x220, 8) && *(int64_t*)(obj + 0x220) == cr;
        const ULONGLONG t0 = g_attackStartMs.load();
        Log("combat: tsprobe slot %d -> %.2f (blend %.2f) %s%s | stack%s", slot, v, blend, hero ? "KRATOS" : "other creature",
            t0 ? " (during a held attack)" : "", b);
    }
    o_tsSet(cr, slot, v, blend);
}
constexpr HookSite kTsSet{"TimeScaleSet", 0x14071db60, 6, {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0x79, 0x08, 0x00, 0x48, 0x8b, 0xd9, 0x48, 0x63}};

// ---- D-081 hit radius (owner: "I need a radius of ~2 m of hits registering"). LIVE (owner battles, watchpoint on the
// hit pause + stacks): melee hits are found by the combat-collision step of the main loop on the system 0x1411c01e0 -
// sub_140729c40 tests every participant pair (sub_14072a780 "can A hit B", sub_1408a76e0 A's volumes x B's volumes),
// the volume test sub_1408a54b0(volA, volB, A, B, ctx) sweeps two spheres from the last frame to this one; the hit records
// are then dispatched (sub_1407282b0 -> sub_140727180: hit pause, reactions, listeners). A volume's shape data
// (*(vol+0x88), floats): this frame's world matrix [0..15], sphere centre + RADIUS [0x10..0x13], last frame's matrix
// [0x1c..0x2b], centre + radius [0x2c..0x2f]. In first-person gameplay, while Kratos is the attacker, his sphere radius is
// raised to hit_radius (default 1.0 m around the weapon - with the weapon ~1 m out, ~2 m from Kratos) for the game's own
// test, then restored: no movement, no lunge; the game still makes the hit, reaction and damage itself.
using PFN_VolTest = uint32_t(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
PFN_VolTest o_volTest = nullptr;
std::atomic<int> g_volLogs{0};
std::atomic<uint64_t> g_volHeroTests{0}, g_volHeroHits{0};
std::atomic<float> g_hitRadius{-1.f};
// D-108 (owner: "make the radius lower when doing the fist combat - the hit detection radius"): bare-handed attacks
// (weapon slot Bare, or the axe slot with the axe not in the hand: sheathed / thrown - also Spartan Rage) use
// hit_radius_fist (default 0.5 m, half the weapon's 1.0 m); command "hitradiusfist <m>"
std::atomic<float> g_hitRadiusFist{-1.f};
bool FistAttack() {
    const int w = CurrentWeapon();
    return w == 3 || (w == 1 && !AxeInHand());
}
bool IsHeroEntry(int64_t entry) {
    if (!entry || IsBadReadPtr((void*)entry, 8)) return false;
    const int64_t o = *(const int64_t*)entry;
    uint8_t* obj = HeroObject();
    if (!obj || !o) return false;
    if (o == (int64_t)obj) return true;
    return !IsBadReadPtr(obj + 0x220, 8) && o == *(const int64_t*)(obj + 0x220);
}
uint32_t __fastcall hk_VolTest(int64_t volA, int64_t volB, int64_t A, int64_t B, int64_t ctx, int64_t p6, int64_t p7,
                               int64_t p8, int64_t p9) {
    if (g_hitRadius.load() < -0.5f) g_hitRadius = config::GetFloat("hit_radius", 1.0f);
    if (g_hitRadiusFist.load() < -0.5f) g_hitRadiusFist = config::GetFloat("hit_radius_fist", 0.5f);
    const float R0 = g_hitRadius.load();
    {   // diagnostic: the first calls' attacker / victim entries vs Kratos' object and creature
        static std::atomic<int> diag{0};
        if (diag.fetch_add(1) < 12) {
            uint8_t* obj = HeroObject();
            const int64_t a0 = A && !IsBadReadPtr((void*)A, 8) ? *(const int64_t*)A : 0;
            const int64_t b0 = B && !IsBadReadPtr((void*)B, 8) ? *(const int64_t*)B : 0;
            Log("combat: volume test A[0] %p B[0] %p | Kratos object %p creature %p | heroA %d heroB %d", (void*)a0, (void*)b0,
                obj, obj && !IsBadReadPtr(obj + 0x220, 8) ? *(void**)(obj + 0x220) : nullptr, (int)IsHeroEntry(A), (int)IsHeroEntry(B));
        }
    }
    float* s = nullptr;
    if (R0 > 0.f && FpMode() == 1 && g_on.load() && IsHeroEntry(A) && volA && !IsBadReadPtr((void*)(volA + 0x88), 8)) {
        s = *(float**)(volA + 0x88);
        if (s && IsBadReadPtr(s, 0x30 * 4)) s = nullptr;
    }
    if (!s) return o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9);
    const float R = FistAttack() ? g_hitRadiusFist.load() : R0;  // (Kratos attacking only: the weapon read is not free)
    // D-081 v2 (LIVE: s[0x13] / s[0x2f] read 0.00 / 43.7 / 44.4 - the volume's coarse bound, not a hit radius): the fine
    // test walks the volume's spheres - count = byte +0x43 of the definition at *(vol+0x30), (x y z radius) entries of
    // 16 bytes at the pointers in the shape data +0x50 (this frame) / +0xc0 (last frame). Each radius -> max(r, R)
    const int64_t def = !IsBadReadPtr((void*)(volA + 0x30), 8) ? *(const int64_t*)(volA + 0x30) : 0;
    const int n = def && !IsBadReadPtr((void*)(def + 0x43), 1) ? *(const uint8_t*)(def + 0x43) : 0;
    float* cur = *(float**)((uint8_t*)s + 0x50);
    float* prev = *(float**)((uint8_t*)s + 0xc0);
    if (n <= 0 || n > 32 || !cur || !prev || IsBadReadPtr(cur, (size_t)n * 16) || IsBadReadPtr(prev, (size_t)n * 16))
        return o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9);
    float saveC[32], saveP[32];
    const float b0 = s[0x13], b1 = s[0x2f];
    if (g_volLogs.fetch_add(1) < 16) {
        char t[256];
        int o = 0;
        for (int i = 0; i < n && o < 230; ++i) o += sprintf_s(t + o, sizeof(t) - o, " %.2f", cur[i * 4 + 3]);
        Log("combat: Kratos' attack volume %p: %d spheres, radii%s (bound %.2f) -> %.2f", (void*)volA, n, t, b0, R);
    }
    for (int i = 0; i < n; ++i) {
        saveC[i] = cur[i * 4 + 3];
        saveP[i] = prev[i * 4 + 3];
        if (saveC[i] > 0.f && saveC[i] < R) cur[i * 4 + 3] = R;
        if (saveP[i] > 0.f && saveP[i] < R) prev[i * 4 + 3] = R;
    }
    if (b0 > 0.f && b0 < R + 0.5f) s[0x13] = R + 0.5f;  // the coarse bound must not reject the bigger spheres
    if (b1 > 0.f && b1 < R + 0.5f) s[0x2f] = R + 0.5f;
    const uint32_t res = o_volTest(volA, volB, A, B, ctx, p6, p7, p8, p9);
    for (int i = 0; i < n; ++i) {
        cur[i * 4 + 3] = saveC[i];
        prev[i * 4 + 3] = saveP[i];
    }
    s[0x13] = b0;
    s[0x2f] = b1;
    ++g_volHeroTests;
    if (res) ++g_volHeroHits;
    return res;
}
constexpr HookSite kVolTest{"VolTest", 0x1408a54b0, 6, {0x4c, 0x8b, 0xdc, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x49, 0x8d, 0xab, 0x08}};
void InstallHitRadius() {
    static bool done = false;
    if (done) return;
    done = true;
    if (config::GetFloat("hit_radius_hook", 1.f) <= 0.5f) return;
    Log("combat: hit radius hook %s (hit_radius %.2f m)", DetourInstall(kVolTest, (void*)&hk_VolTest, (void**)&o_volTest) ? "installed" : "FAILED",
        config::GetFloat("hit_radius", 1.0f));
}

bool StartsWithI(const char* s, const char* p) { return _strnicmp(s, p, strlen(p)) == 0; }
bool ContainsI(const char* s, const char* p) {
    std::string a(s), b(p);
    for (auto& c : a) c = (char)tolower((unsigned char)c);
    for (auto& c : b) c = (char)tolower((unsigned char)c);
    return a.find(b) != std::string::npos;
}

// Owner-editable override: gowrvr.ini move_policy_<animation base name>=0 none / 1 hold / 2 animate.
bool IsBladesFreeAnim(const char* a);
Policy Classify(const char* anim, bool sync) {
    if (sync) return Policy::Animate;
    if (!anim || !anim[0]) return Policy::None;
    std::string base(anim);
    base = base.substr(0, base.find('#'));
    const float o = config::GetFloat(("move_policy_" + base).c_str(), -1.f);
    if (o >= 0.f) return o > 1.5f ? Policy::Animate : o > 0.5f ? Policy::Hold : Policy::None;
    // D-062 (owner attack review): the bare-hand R2 kick and the Rage rock throw play in full as well
    if (IsBladesFreeAnim(anim)) return Policy::None;  // D-073: body from the game, arms on the controllers
    static const char* kAnimate[] = {"attRageEnter", "attRageGrabEnter", "attRageProjectileEnter", "attRageProjectileToss",
                                     "spartankick"};
    for (const char* a : kAnimate)
        if (StartsWithI(anim, a)) return Policy::Animate;
    if (StartsWithI(anim, "att") || StartsWithI(anim, "defevade") || StartsWithI(anim, "spartankick") ||
        ContainsI(anim, "delaystance"))
        return Policy::Hold;
    return Policy::None;
}

float Ease(float cur, float target, float dt, float tau) { return cur + (target - cur) * (1.f - expf(-dt / tau)); }

// D-062 combat rework (docs/F1_ATTACK_REVIEW.md). State read by the VR input mapping (input thread):
//   in Rage   - the hero's primary animation names ("attRage*", "navRage*", "navCombatRageIdle*" on; "*RageExit*" or any
//               other locomotion "nav*" off; attacks / evades of other names leave it as it is)
//   sprinting - locomotion "navBrutalRun*" (the game's sprint)
//   busy      - an attack / evade / kick animation is playing; the input gate holds new attacks until it has ended, so
//               every attack is the FIRST of its combo (no combos, no sprint / dodge attacks)
//   animate request - a button-triggered move the owner wants in full (kick, shield + R2, runic, Rage L1+R1 / L1+R2):
//               the next attack move that starts gets ANIMATE for as long as it (and its follow-up att* parts) plays
std::atomic<bool> g_inRage{false}, g_sprinting{false}, g_busy{false};
std::atomic<ULONGLONG> g_idleSince{0}, g_animateReq{0};
std::atomic<uint64_t> g_animateReqMove{0};
std::atomic<int> g_trace{0};  // diagnostic "combattrace N": per-frame move / animation / busy

bool IsAttackAnim(const char* a) {
    return a && (StartsWithI(a, "att") || StartsWithI(a, "def") || StartsWithI(a, "spartan"));
}
// D-073 (owner): the Blades' aimed moves (L2 + R1 throw "Hyperion", L2 + R2 / hold elemental toss / spin): the body is
// NOT frozen and not held in place, the hands stay motion-controlled, and the Blades follow the game's own throw / spin in
// the world (placed relative to the controller-driven wrist the throw went the wrong way - "the blade went the opposite
// way, its particles the right way")
bool IsBladesFreeAnim(const char* a) {
    return a && (StartsWithI(a, "attBladeToss") || StartsWithI(a, "attbladeselementaltoss") || StartsWithI(a, "attChaosElemental"));
}
std::atomic<bool> g_bladesFree{false};
std::atomic<bool> g_inStance{false};
std::atomic<float> g_camYaw{0.f}, g_nudge{0.f};
std::atomic<float> g_nudgeAmt{-1.f};
std::atomic<bool> g_heldValid{false};
std::atomic<float> g_heldX{0.f}, g_heldZ{0.f}, g_heldY{0.f};
std::atomic<bool> g_heldYValid{false};
std::atomic<float> g_heldYaw{0.f};
std::atomic<bool> g_heldYawValid{false}, g_attackAim{true};
std::atomic<float> g_relOffX{0.f}, g_relOffZ{0.f};
std::atomic<long long> g_relQpc{0};
std::atomic<ULONGLONG> g_ffAt{0}, g_ffStanceAt{0};
std::atomic<float> g_reach{-1.f};  // D-075/076 attack reach (m), command "attackreach <m>", -1 = gowrvr.ini attack_reach  // D-067: a new swing is queued (vrmap gate) - fast-forward the held attack  // command "nudge <0..1>" (A/B; -1 = gowrvr.ini recovery_nudge)

// D-062 G1 (owner: attacks must not move the player forward): the player's character controller - the game's
// authoritative position. LIVE (posscanall / postrack / poshold, 2026-09-30): of 125 position copies only one holds
// Kratos when written every frame (walk 0.08 m vs 2-2.8 m); its only writer is sub_1407930b0 (animation, watchpoint
// GoW.exe+0x7934ee); the struct is the creature's controller: creature+0x3bf8 (creature[0x77f], STATIC animation_070.c),
// a static in GoW.exe (+0x2c31c90), back pointer controller+0x918 = creature, position (x y z w) at controller+0x410.
std::atomic<bool> g_attackHold{true};
float* ControllerPos() {
    uint8_t* obj = HeroObject();
    if (!obj || IsBadReadPtr(obj + 0x220, 8)) return nullptr;
    uint8_t* cr = *(uint8_t**)(obj + 0x220);
    if (!cr || IsBadReadPtr(cr + 0x3bf8, 8)) return nullptr;
    uint8_t* ctl = *(uint8_t**)(cr + 0x3bf8);
    if (!ctl || IsBadReadPtr(ctl + 0x410, 0x510) || *(uint8_t**)(ctl + 0x918) != cr) return nullptr;
    return (float*)(ctl + 0x410);
}

}  // namespace

// diagnostic "ctldump": the character controller's floats around the position (+0x3c0..+0x4c0) and the game root yaw -
// where is the facing kept?
void CombatCtlDump() {
    float* p = ControllerPos();
    float gp[3], gy = 0.f;
    GameRoot(gp, &gy);
    if (!p) { Log("ctldump: no controller"); return; }
    const float* base = p - (0x410 - 0x3c0) / 4;
    char line[512];
    for (int row = 0; row < 16; ++row) {
        int o = 0;
        for (int k = 0; k < 4; ++k) o += sprintf_s(line + o, sizeof(line) - o, " %9.4f", base[row * 4 + k]);
        Log("ctldump: +0x%03x%s", 0x3c0 + row * 16, line);
    }
    Log("ctldump: game yaw %.2f deg (sin %.4f cos %.4f, half-angle sin %.4f cos %.4f)", gy * 57.2958f, sinf(gy), cosf(gy),
        sinf(gy * 0.5f), cosf(gy * 0.5f));
}
bool CombatInRage() { return g_inRage.load(); }

// D-094 (owner: "when Spartan Rage is ready (L3+R3), pressing both thumbsticks must not turn on F1"): the Spartan Rage
// meter is the hero creature's meter "Blood" (r_heroa00.wad, heroa00\main.lua: RageMeterCurrent =
// playerCreature:MeterGetValue("Blood"), next to HealthMeterCurrent = MeterGetValue("Health")). STATIC, as
// LuaInteract::MeterGetValue / MeterGetMax (0x1407d45f0 / 0x1407d4430) read it: the stats owner = the creature (object
// +0x220, type 2) -> its +0x3a58 interface, vfunc +0x18 -> [1]; meters = list at +0x968 (node: next, prev, context, def
// whose first qword is the name hash; the value is the float at node+0x20); max = sub_1407c3850(context, def + 8, 0)
// (read-only attribute sum, clamped). The name hash as the game builds it: per character (a-z upper-cased)
// h = (c + h) * 0x401, h ^= h >> 6.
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
using PFN_MeterMax = float(__fastcall*)(void*, const void*, void*);
// D-094b (owner log: "Rage meter NOT read" at every press): the stats owner depends on the Lua handle's type
// (sub_1407dea20): a Creature handle - the player's - resolves with sub_140549bc0 to the creature ITSELF (object
// +0x220, type 2) and the binding reads creature+0x968; only a GameObject handle goes through the +0x3a58 interface
// (the first version used that one alone). Both are tried, the creature first. 1 found, 0 list read but no such meter,
// -1 fault; `seen` collects the first name hashes (diagnostic)
static int FindMeter(uint8_t* owner, uint64_t hash, PFN_MeterMax meterMax, float* value, float* max, uint64_t* seen,
                     int* nSeen) {
    __try {
        uint8_t* head = owner + 0x968;
        int guard = 0;
        for (uint8_t* node = *(uint8_t**)head; node && node != head && guard < 64; node = *(uint8_t**)node, ++guard) {
            const uint64_t* def = *(const uint64_t**)(node + 0x18);
            if (!def) continue;
            if (*nSeen < 8) seen[(*nSeen)++] = *def;
            if (*def != hash) continue;
            *value = *(const float*)(node + 0x20);
            *max = meterMax(*(void**)(node + 0x10), def + 1, nullptr);
            return 1;
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
static uint8_t* MeterOwnerViaInterface(uint8_t* cr) {
    __try {
        uint8_t* iface = *(uint8_t**)(cr + 0x3a58);
        if (!iface) return nullptr;
        using PFN_Get = uint8_t*(__fastcall*)(uint8_t*);
        uint8_t* got = (*(PFN_Get**)iface)[0x18 / 8](iface);
        return got ? *(uint8_t**)(got + 8) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
static bool ReadHeroMeter(uint8_t* cr, uint64_t hash, PFN_MeterMax meterMax, float* value, float* max) {
    uint64_t seen[8];
    int nSeen = 0;
    const int direct = FindMeter(cr, hash, meterMax, value, max, seen, &nSeen);
    if (direct == 1) return true;
    uint8_t* owner = MeterOwnerViaInterface(cr);
    int viaIf = -2;
    if (owner && owner != cr) {
        viaIf = FindMeter(owner, hash, meterMax, value, max, seen, &nSeen);
        if (viaIf == 1) return true;
    }
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 5) {
        char hs[8 * 18 + 1] = {};
        int o = 0;
        for (int i = 0; i < nSeen; ++i) o += sprintf_s(hs + o, sizeof(hs) - o, " %016llx", (unsigned long long)seen[i]);
        Log("combat: Rage meter (\"Blood\" %016llx) not found - creature list %s, interface owner %p %s | meters seen:%s",
            (unsigned long long)hash, direct == 0 ? "read" : "faulted", owner,
            viaIf == -2 ? "not tried" : viaIf == 0 ? "read" : "faulted", nSeen ? hs : " none");
    }
    return false;
}
bool CombatRageMeter(float* value, float* max) {
    static const uint64_t kBlood = MeterNameHash("Blood");
    static const PFN_MeterMax meterMax =
        (PFN_MeterMax)((uint8_t*)GetModuleHandleW(nullptr) + (0x1407c3850ull - 0x140000000ull));
    static std::atomic<int> logs{0};
    uint8_t* obj = HeroObject();
    uint8_t* cr = obj && !IsBadReadPtr(obj + 0x220, 8) ? *(uint8_t**)(obj + 0x220) : nullptr;
    if (!cr || IsBadReadPtr(cr, 0x3a60) || *(int32_t*)(cr + 0x14) != 2) {
        if (logs.fetch_add(1) < 5) Log("combat: Rage meter - no hero creature (object %p, creature %p)", obj, cr);
        return false;
    }
    float v = 0.f, m = 0.f;
    if (!ReadHeroMeter(cr, kBlood, meterMax, &v, &m)) return false;
    if (!(v == v) || !(m == m)) {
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
bool CombatBladesFree() { return g_bladesFree.load(); }
bool CombatInStance() { return g_inStance.load(); }
static std::atomic<bool> g_heroIdle{false};
bool CombatHeroIdle() { return g_heroIdle.load(); }
void SetGameCamYaw(float yaw) { g_camYaw = yaw; }
float CombatStickNudge() { return g_nudge.load(); }
void CombatFastForward() { g_ffAt = GetTickCount64(); }
void CombatStanceFastForward() { g_ffStanceAt = GetTickCount64(); }
void CombatReach(float m) { g_reach = m; Log("combat: attack reach %.2f m", m); }
float CombatReachNow() { return g_reach.load(); }
bool CombatHeldYaw(float* yaw) {
    if (!g_heldYawValid.load()) return false;
    *yaw = g_heldYaw.load();
    return true;
}
void CombatAttackAim(bool on) { g_attackAim = on; Log("combat: attacks aimed at the view (facing held) %s", on ? "ON" : "OFF"); }
bool CombatHeldRoot(float* x, float* z, float* y) {
    if (!g_heldValid.load()) return false;
    *x = g_heldX.load();
    *z = g_heldZ.load();
    *y = g_heldYValid.load() ? g_heldY.load() : NAN;
    return true;
}
bool CombatReleaseOffset(float* dx, float* dz) {
    const long long q = g_relQpc.load();
    if (!q || g_heldValid.load()) return false;
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER nq;
    QueryPerformanceCounter(&nq);
    const float t = (float)(nq.QuadPart - q) / (float)freq.QuadPart;
    if (t < 0.f || t > 0.5f) return false;
    static const float tau = config::GetFloat("release_ease_tau", 0.09f);
    const float k = tau > 0.f ? expf(-t / tau) : 0.f;
    *dx = g_relOffX.load() * k;
    *dz = g_relOffZ.load() * k;
    return true;
}
// D-084 (owner: "while moving and doing attacks the camera moves up and down"): walking during a held attack the view
// took the game root's height, which carries the attack's own vertical root motion (LIVE stilltrace: 5-12 cm). VIEW
// only (the drawn body is untouched - owner: the reverted body-height hold broke the Blades): while a hold is on and
// its height is not held, the eye height follows the game's through a low-pass (walk_view_height_tau 0.35 s: the bob
// is damped, slopes are followed), starting from the height in use; after such a hold it eases onto the game's height
// (0.1 s, at most 0.6 s / 0.6 m). gameY in, the height to use out; false = use gameY as it is.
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
void CombatNudgeAmount(float a) { g_nudgeAmt = a; Log("combat: recovery nudge %.2f", a); }
void CombatAttackHold(bool on) { g_attackHold = on; Log("combat: attack position hold (no lunge) %s", on ? "ON" : "OFF"); }
bool CombatSprinting() { return g_sprinting.load(); }
bool CombatBusy() { return g_busy.load(); }
ULONGLONG CombatIdleMs() {
    const ULONGLONG t = g_idleSince.load();
    if (g_busy.load()) return 0;
    return t ? GetTickCount64() - t : 1000000ull;  // never attacked yet: long idle
}
void CombatTrace(int frames) { g_trace = frames; }
void CombatFinisherPressed() { g_finisherUntil = GetTickCount64() + 1200; }
void CombatHitRadius(float m) {
    g_hitRadius = m;
    Log("combat: hit radius %.2f m (Kratos' volume tests so far %llu, hits %llu)", m, (unsigned long long)g_volHeroTests.load(),
        (unsigned long long)g_volHeroHits.load());
}
void CombatHitRadiusFist(float m) {
    g_hitRadiusFist = m;
    config::SetFloat("hit_radius_fist", m);
    Log("combat: fist hit radius %.2f m (weapon %d, axe in hand %d)", m, CurrentWeapon(), (int)AxeInHand());
}
void CombatTsProbe(bool on) {
    static bool installed = false;
    if (on && !installed) {
        installed = true;
        Log("combat: time-scale probe installed %d", (int)DetourInstall(kTsSet, (void*)&hk_TsSet, (void**)&o_tsSet));
    }
    g_tsProbeLogs = 0;
    g_tsProbeOn = on;
    Log("combat: time-scale probe %s", on ? "ON (stacks of slot dips below 0.6, 80 max)" : "off");
}
void CombatHitProbe(bool on) {
    static bool installed = false;
    if (on && !installed) {
        installed = true;
        const bool a = DetourInstall(kProbe0, (void*)&hk_p0, (void**)&o_p0);
        const bool b = DetourInstall(kProbe1, (void*)&hk_p1, (void**)&o_p1);
        const bool c = DetourInstall(kProbe2, (void*)&hk_p2, (void**)&o_p2);
        const bool d = DetourInstall(kProbe3, (void*)&hk_p3, (void**)&o_p3);
        Log("combat: hit probes installed %d %d %d %d", (int)a, (int)b, (int)c, (int)d);
    }
    if (!on) {
        for (int i = 0; i < 4; ++i)
            Log("combat: probe %s called %llu times", kProbeName[i], (unsigned long long)g_probeCount[i].load());
        return;
    }
    for (int i = 0; i < 4; ++i) { g_probeLogs[i] = 0; g_probeCount[i] = 0; }
    Log("combat: hit probes armed (stacks of the first 40 calls each)");
}
void CombatRequestAnimate() {
    g_animateReqMove = ActiveMoveHash();
    g_animateReq = GetTickCount64();
}

float CombatHoldWeight() { return g_holdW.load(); }
bool CombatArmsFromAnimation() { return g_armsAnim.load(); }
float CombatBodyLift() { return g_lift.load(); }
void CombatReportRise(float rise) { g_rise = rise; }
void CombatCameraOffset(float out[3]) {
    AcquireSRWLockShared(&g_camLock);
    for (int i = 0; i < 3; ++i) out[i] = g_camOff[i];
    ReleaseSRWLockShared(&g_camLock);
}
void CombatEnable(bool on) {
    g_on = on;
    Log("combat: F1 body rules %s", on ? "on" : "off");
}

// D-080 diagnostic: melee hits never reached the hooked per-hit handler (owner session: 200 held attacks, 0 hits there;
// the 23 logged hits were thrown-axe hits). A melee hit's hit pause should slow Kratos' creature time scale for a few
// frames: during a held attack (and 0.6 s after) any time-scale slot other than ours (5) dropping below 0.6 is logged
// with the time into the attack - candidate melee-hit timing from the owner's sessions.
void HitPauseWatch(bool holding, ULONGLONG now) {
    static ULONGLONG lastHold = 0, lastLog = 0;
    static int logs = 0;
    if (holding) lastHold = now;
    if (!lastHold || now - lastHold > 600 || logs >= 300) return;
    uint8_t* obj = HeroObject();
    if (!obj || IsBadReadPtr(obj + 0x220, 8)) return;
    uint8_t* cr = *(uint8_t**)(obj + 0x220);
    if (!cr || IsBadReadPtr(cr + 0x308, 0x28)) return;
    const float* s = (const float*)(cr + 0x308);
    for (int i = 0; i < 10; ++i) {
        if (i == 5 || !(s[i] < 0.6f) || s[i] < 0.f) continue;
        if (now - lastLog < 120) return;
        lastLog = now;
        ++logs;
        const ULONGLONG t0 = g_attackStartMs.load();
        Log("combat: time-scale slot %d = %.2f (hit pause?) %llu ms into the attack | slots %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f",
            i, s[i], t0 ? (unsigned long long)(now - t0) : 0ull, s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]);
        return;
    }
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
struct InteractCtx { bool auth[2] = {false, false}; bool bodyLock = false, buttons = false, throwable = false, explicitHands = false; const char* why = ""; };
std::atomic<bool> g_ctxAuth[2] = {false, false}, g_ctxBodyLock{false}, g_ctxButtons{false}, g_ctxThrowable{false}, g_ctxExplicit{false};
static InteractCtx ClassifyContext(const char* prim, const char* anim, bool sync) {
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
    // D-100 (owner: "I hit an enemy, the axe stayed in place on the enemy where I hit it, and I couldn't hit again for
    // a few seconds"; owner log: a connecting light axe swing turns into the combat-sync follow-up move
    // csaxelightcombo01blendlight / anim csglobalmeleestickf01 - the axe sticking in the enemy - which the cs* scene
    // rule below made "both hands animated, plain buttons, no swings"): Kratos' own attack follow-ups are combat, not
    // scenes - no context (the Rage grabs / beatdowns csRage*, the ogre ride, the Modi / Baldur scenes keep theirs)
    if (starts("csaxe") || starts("csblade") || starts("csglobalmelee") || has("meleestick") || starts("csbare") ||
        starts("cskick") || starts("csspartan") || starts("cschain"))
        return c;
    // a throwable in the hand: it rides the animated right hand; swings throw it (no fist needed), trigger = R2
    if (has("throwable") || has("crystalsprintthrow")) {
        c.auth[1] = true;
        c.throwable = true;
        c.explicitHands = true;
        c.why = "throwable in hand";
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
    // climbing, chains, cranks, levers, pushing / dragging: hands on the object, body keeps the game's facing
    if (!attackName && (has("climb") || has("chainpulley") || has("crank") || has("lever") || has("winch") ||
                        has("push") || has("pull") || has("drag") || has("debrislift"))) {
        both(true, true, "climbing / chain / crank / lever / push / drag");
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
static void ContextTick(bool f1, const char* prim, const char* anim, bool sync) {
    InteractCtx c;
    if (f1) c = ClassifyContext(prim, anim, sync);
    // held 300 ms after a context ends: the animation changes between parts of one interaction (enter / idle / exit)
    static ULONGLONG lastOn[2] = {0, 0}, lastLock = 0, lastButtons = 0, lastThrow = 0, lastExplicit = 0;
    const ULONGLONG now = GetTickCount64();
    auto hold = [&](bool on, ULONGLONG& last) { if (on) last = now; return on || (f1 && last && now - last < 300); };
    g_ctxAuth[0] = hold(c.auth[0], lastOn[0]);
    g_ctxAuth[1] = hold(c.auth[1], lastOn[1]);
    g_ctxBodyLock = hold(c.bodyLock, lastLock);
    g_ctxButtons = hold(c.buttons, lastButtons);
    g_ctxThrowable = hold(c.throwable, lastThrow);
    g_ctxExplicit = hold(c.explicitHands, lastExplicit);
    if (!f1) return;
    // log each new animation combination with its decision (capped)
    static std::string lastKey;
    static int logs = 0;
    std::string pb(prim ? prim : ""), ab(anim ? anim : "");
    pb = pb.substr(0, pb.find('#'));
    ab = ab.substr(0, ab.find('#'));
    const std::string key = pb + "|" + ab + (sync ? "|S" : "");
    if (key != lastKey) {
        lastKey = key;
        const bool any = c.auth[0] || c.auth[1] || c.bodyLock || c.buttons || c.throwable;
        static std::string lastAnyKey;
        if ((any || !lastAnyKey.empty()) && logs < 400) {
            ++logs;
            Log("context: anim '%s' move '%s'%s -> hands %s%s, body %s, %s%s", pb.c_str(), ab.c_str(), sync ? " (sync move)" : "",
                c.auth[0] ? "L" : "", c.auth[1] ? "R" : "", c.bodyLock ? "keeps the game's facing" : "follows the head",
                c.buttons ? "grip/trigger = R1/R2" : c.throwable ? "swings throw" : "gestures", any ? (std::string(" (") + c.why + ")").c_str() : "");
        }
        lastAnyKey = any ? key : std::string();
    }
}
bool ContextHandAuthored(int h) { return h >= 0 && h < 2 && g_ctxAuth[h].load(); }
bool ContextBodyLocked() { return g_ctxBodyLock.load(); }
bool ContextPlainButtons() { return g_ctxButtons.load(); }
bool ContextThrowable() { return g_ctxThrowable.load(); }

void CombatTick() {
    static bool cfg = false;
    if (!cfg) { cfg = true; g_on = config::GetFloat("combat_f1", 1.f) > 0.5f; }
    InstallHitLog();
    InstallHitRadius();
    HitPauseWatch(CombatHoldWeight() > 0.001f, GetTickCount64());
    static LARGE_INTEGER freq{}, last{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER nowq;
    QueryPerformanceCounter(&nowq);
    float dt = last.QuadPart ? (float)(nowq.QuadPart - last.QuadPart) / (float)freq.QuadPart : 1.f / 90.f;
    if (dt <= 0.f || dt > 0.1f) dt = 1.f / 90.f;
    last = nowq;
    const ULONGLONG now = GetTickCount64();

    const bool f1 = g_on.load() && FpMode() == 1;
    const char* anim = ActiveMoveAnim();
    Policy p = f1 && ActiveMoveHash() ? Classify(anim, HeroInSyncMove()) : Policy::None;

    char prim[96];
    HeroPrimaryAnim(prim, sizeof(prim));
    ContextTick(FpMode() == 1, prim, ActiveMoveHash() ? anim : "", HeroInSyncMove());  // D-097 (the move name only while one plays)
    // D-098 (owner: "carrying the log, my right hand should be motion controlled, the left one not"; owner log: the carry
    // navCarryTreeTrunk* is a sync move -> ANIMATE -> BOTH arms from the animation): a per-hand context rule wins
    if (p == Policy::Animate && g_ctxExplicit.load()) p = Policy::None;
    // D-062 trackers (every mode; only F1 uses them)
    {
        static char lastPrim[96] = {};
        if (prim[0] && strcmp(prim, lastPrim) != 0) {
            strcpy_s(lastPrim, prim);
            const bool was = g_inRage.load();
            if (ContainsI(prim, "rage")) g_inRage = !ContainsI(prim, "rageexit");
            else if (StartsWithI(prim, "nav")) g_inRage = false;
            if (g_inRage.load() != was) Log("combat: Spartan Rage %s (%s)", g_inRage.load() ? "ON" : "off", prim);
            const bool sprint = StartsWithI(prim, "navbrutalrun");
            if (sprint != g_sprinting.load()) g_sprinting = sprint;
        }
        static bool attPrev = false;
        static int attLogs = 0;
        const bool attNow = ActiveMoveHash() && IsAttackAnim(anim);
        if (attNow && !attPrev && attLogs < 200) {
            ++attLogs;
            Log("combat: attack started %s", anim);
        }
        attPrev = attNow;
        // the "delay stance" after an attack is the game's pause-combo window (LIVE trace: R1 during
        // navBareDelayStanceEnter01 -> attShieldBackHandedUpper, not the first attack): busy too
        // (the Blades' version: navLightBladeCombatStanceIdleRight, ~4.3 s - R1 in it = the pause variant attbladeslight00)
        const bool stance = ContainsI(prim, "delaystance") || ContainsI(anim, "delaystance") ||
                            ContainsI(prim, "combatstance") || ContainsI(anim, "combatstance");
        g_inStance = stance;
        g_heroIdle = prim[0] && ContainsI(prim, "idle") && !stance;
        const bool busy = (ActiveMoveHash() && IsAttackAnim(anim)) || IsAttackAnim(prim) || HeroInSyncMove() || stance;
        if (g_trace.load() > 0) {
            g_trace.fetch_sub(1);
            float tsx = 0.f, tsy = 0.f;
            input::PlayerLeftStick(&tsx, &tsy);
            float rp[3] = {}, ry = 0.f;
            RenderRoot(rp, &ry);
            Mat4 nk{};
            StableJoint(kNeckHash, &nk);
            float ey[3];
            FpEye(ey);
            // D-077: the controller as the game left it (before this tick's write) and the game-built root
            float ctl[2] = {NAN, NAN}, gr[3] = {NAN, NAN, NAN}, gry = 0.f;
            if (float* c = ControllerPos()) { ctl[0] = c[0]; ctl[1] = c[2]; }
            GameRoot(gr, &gry);
            Log("combattrace: move %016llx '%s' prim '%s' busy %d nudge %.2f stick %.2f %.2f | root %.3f %.3f %.3f yaw %.1f neck %.3f %.3f %.3f"
                " eye %.3f %.3f %.3f ctl %.3f %.3f game %.3f %.3f held %d %.3f %.3f", (unsigned long long)ActiveMoveHash(), anim, prim,
                (int)busy, g_nudge.load(), tsx, tsy, rp[0], rp[1], rp[2], ry * 57.2958f, nk.m[3][0], nk.m[3][1], nk.m[3][2], ey[0],
                ey[1], ey[2], ctl[0], ctl[1], gr[0], gr[2], (int)g_heldValid.load(), g_heldX.load(), g_heldZ.load());
        }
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
        if (!locked && req && now - req < 700 && ActiveMoveHash() && ActiveMoveHash() != g_animateReqMove.load() &&
            IsAttackAnim(anim)) {
            locked = true;
            lockT = now;
            noAttSince = 0;
            g_animateReq = 0;
            Log("combat: button move -> full animation (%s)", anim);
        } else if (req && now - req >= 700) {
            g_animateReq = 0;
        }
        if (locked) {
            const bool att = ActiveMoveHash() && IsAttackAnim(anim);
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
        const float nudgeAmt = g_nudgeAmt.load() >= 0.f ? g_nudgeAmt.load() : config::GetFloat("recovery_nudge", 0.9f);
        static const float boost = config::GetFloat("attack_windup_boost", 2.5f), boostMs = config::GetFloat("attack_windup_ms", 120.f);
        const bool bladesFree = f1 && (IsBladesFreeAnim(anim) || IsBladesFreeAnim(prim));
        g_bladesFree = bladesFree;
        // D-080 (owner: "the R3 finisher triggers some animation but doesn't execute the enemy; it should be full
        // animation, no motion controls, unfrozen body"): a sync move (finisher) or the 1.2 s after an R3 press is the
        // game's alone - no hold starts, and a running hold (an attack's tail kept writing Kratos' position / facing
        // every frame, LIVE owner log: HOLD re-entered during csaxelightcombo01blendlight) is released at once
        const bool syncMove = f1 && (HeroInSyncMove() || now < g_finisherUntil.load());
        const bool attack = f1 && !syncMove && !bladesFree &&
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
        static float lastWritten[2] = {0.f, 0.f};
        static int catchN = 0;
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
            hp[0] += vel[0] * dt;
            hp[1] += vel[1] * dt;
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
                if (ahead > 0.02f) { cp[0] = hp[0]; cp[2] = hp[1]; }
            }
            // the view eases from the held spot onto the game's position (where the game has Kratos this frame; a real
            // jump - over 0.6 m - still snaps); only when the view was on the held spot
            if (cp && g_heldValid.load()) {
                const float ex = hp[0] - cp[0], ez = hp[1] - cp[2];
                if (ex * ex + ez * ez < 0.36f) {
                    LARGE_INTEGER q;
                    QueryPerformanceCounter(&q);
                    g_relOffX = ex;
                    g_relOffZ = ez;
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
            static int autoTraces = 0;
            if (autoTraces < 25 && config::GetFloat("wtrace_after_attacks", 1.f) > 0.5f) {
                ++autoTraces;
                WeaponTrace(160);  // ~1.8 s: covers starting to walk right after the attack
            }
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
                    hp[0] = hp0[0] = cp[0]; hp[1] = hp0[1] = cp[2]; moved = 0.f; movedY = 0.f;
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
                if (g_attackAim.load()) {
                    float* yp = cp + (0x430 - 0x410) / 4;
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
                    if (staticN >= 2 && !blocked) {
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
                // game's invisible lunged body; and the teleport). gowrvr.ini attack_reach=2.5 brings the reach back.
                // D-081 (owner: "please do the 2.5 m reach like I told you"): default 2.5 again (D-076 had set 0 because
                // of the enemies floating in front; the snap back at the attack's end stays)
                if (g_reach.load() < -0.5f) g_reach = config::GetFloat("attack_reach", 2.5f);
                const float reach = g_reach.load();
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
                    hp[0] = hp0[0] = cp[0];
                    hp[1] = hp0[1] = cp[2];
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
                    lastWritten[0] = hp[0];
                    lastWritten[1] = hp[1];
                }
                if (firstHandoff) {
                    cp[0] = hp[0];
                    cp[2] = hp[1];
                }
                const float ox = firstHandoff ? 0.f : cp[0] - lastWritten[0], oz = firstHandoff ? 0.f : cp[2] - lastWritten[1];
                const float own = dt > 1e-4f ? sqrtf(ox * ox + oz * oz) / dt : 0.f;
                const float ours0 = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
                // the game pushing back against our motion (a rock / wall / ledge it stops Kratos at - LIVE: walk stop
                // mid-handoff, then a 0.22-0.43 m snap back and a fall) or playing a stop / fall: hand over now, at the
                // game's own (resolved) position, instead of pushing on
                const float back = ours0 > 0.3f && dt > 1e-4f ? -(ox * vel[0] + oz * vel[1]) / (ours0 * dt) : 0.f;
                const bool blocked = back > 0.5f || ContainsI(prim, "stop") || ContainsI(prim, "fall") || ContainsI(prim, "land");
                if (blocked) {
                    if (holds <= 80)
                        Log("combat: handoff - the game holds Kratos back (%.2f m/s against our %.2f, %s)", back, ours0, prim);
                    release("game blocked");
                } else {
                    steer();
                    const float ours = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
                    catchN = own >= 0.85f * ours ? catchN + 1 : 0;
                    cp[0] = hp[0];
                    cp[2] = hp[1];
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
            if (holding && !animated && !endT && baseScale > 1.01f) want = baseScale;
            if (holding && !animated && !endT && (float)(now - attT0) < boostMs && boost > 1.01f) want = fmaxf(want, boost);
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
                                         (ContainsI(anim, "SheathAxeToBare") || ContainsI(anim, "SheathBladesToBare"));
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
            if (want != applied) {
                if (applied == 1.f) {
                    float prev = 1.f;
                    if (HeroTimeScale(want, &prev)) { savedTs = prev > 0.05f && prev < 20.f ? prev : 1.f; applied = want; }
                } else {
                    HeroTimeScale(want == 1.f ? savedTs : want, nullptr);
                    applied = want;
                }
                static int tsLogs = 0;
                if (tsLogs++ < 60) {
                    float cur = -1.f;
                    if (uint8_t* obj = HeroObject())
                        if (uint8_t* cr = *(uint8_t**)(obj + 0x220)) cur = *(float*)(cr + 0x308 + 5 * 4);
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
        if (locked && !handoff && cp && g_attackAim.load()) cp[(0x430 - 0x410) / 4] = heldYaw;
        g_heldYaw = heldYaw;
        g_heldYawValid = locked && !handoff && g_attackAim.load();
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

    static Policy lastP = Policy::None;
    static ULONGLONG holdSeen = 0;
    if (p != lastP) {
        Log("combat: %s -> %s (%s)", PolicyName(lastP), PolicyName(p), anim && anim[0] ? anim : "-");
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

    // leaps under HOLD: the animated neck rises above the held one -> lift body and view (vertical only)
    // D-065 (owner: the body must stay completely still in held attacks): the leap lift is off by default (leaps are
    // full-animation moves now); gowrvr.ini leap_rise=0.3 brings it back
    static const float leapThr = config::GetFloat("leap_rise", 99.f);
    static float lift = 0.f;
    const float rise = w > 0.f ? g_rise.load() : 0.f;
    const float liftTarget = rise > leapThr ? rise : 0.f;
    lift = Ease(lift, liftTarget, dt, liftTarget > lift ? 0.06f : 0.12f);
    if (fabsf(lift) < 0.002f && liftTarget == 0.f) lift = 0.f;
    g_lift = lift;
    static float liftPeak = 0.f;
    if (lift > liftPeak) liftPeak = lift;
    if (lift == 0.f && liftPeak > 0.f) {
        Log("combat: leap under HOLD, body and view lifted up to %.2f m", liftPeak);
        liftPeak = 0.f;
    }

    // ANIMATE: arms from the animation; the view follows the animated neck's translation relative to its start
    const bool anim8 = p == Policy::Animate;
    g_armsAnim = anim8;
    static bool haveStart = false;
    static float n0[3] = {0.f, 0.f, 0.f};
    static float off[3] = {0.f, 0.f, 0.f};
    float target[3] = {0.f, 0.f, 0.f};
    float rp[3], ry;
    Mat4 nk;
    if (anim8 && RenderRoot(rp, &ry) && StableJoint(kNeckHash, &nk)) {
        const float s = sinf(ry), c = cosf(ry);
        const float dx = nk.m[3][0] - rp[0], dy = nk.m[3][1] - rp[1], dz = nk.m[3][2] - rp[2];
        const float l[3] = {dx * c - dz * s, dy, dx * s + dz * c};  // body frame: right, up, back
        if (!haveStart) { memcpy(n0, l, sizeof(n0)); haveStart = true; }
        const float d[3] = {l[0] - n0[0], l[1] - n0[1], l[2] - n0[2]};
        target[0] = d[0] * c + d[2] * s;  // back to world (rendered facing)
        target[1] = d[1];
        target[2] = -d[0] * s + d[2] * c;
    } else {
        haveStart = false;
    }
    static const float camTau = config::GetFloat("animate_cam_tau", 0.12f);
    for (int i = 0; i < 3; ++i) off[i] = Ease(off[i], target[i], dt, camTau);
    AcquireSRWLockExclusive(&g_camLock);
    g_camOff[0] = off[0];
    g_camOff[1] = off[1] + lift;
    g_camOff[2] = off[2];
    ReleaseSRWLockExclusive(&g_camLock);
}

}  // namespace gowvr::fp
