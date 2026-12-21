// Eye 1's skinned previous pose (port of GoW 2018 skin_per_frame, D-242 live gate).
// GoWR owner: "DLSS is good but there's a little bit of shimmer in the right eye on small objects' edges (like hair) -
// GoW 2018 had the same problem and fixed it". STATIC (the same structure as 2018's sub_140471c30):
// FUN_1404878f0(instance, renderObject, &current, &previous) builds the instance's skinning palette into frame scratch
// (current) and hands back as previous renderObject +0x1a0 when it was stored one frame-allocator epoch ago
// (DAT_14377fe30 - *(int*)(renderObject + 0x1a8) == 1), else current (no motion); its caller then stores current +
// the epoch there. The allocator steps once per GAME frame, so with both eyes in one frame eye 0's draw got the last
// frame's palette and eye 1's got eye 0's palette of this frame: no motion for anything animated in the right eye, and
// DLSS (each eye with its own history, sleyes) could not hold thin animated edges there.
// Now the previous palette eye 0 was given (a pointer into last frame's scratch, which stays valid through this frame:
// the game itself reads it for eye 0) is kept per render object, and the object's next palette build in the same frame
// (eye 1's) gets it too. Only while the game's DLSS runs (sleyes: an evaluate in the last 2 s) - with DLSS off, or
// gowrvr.ini skin_per_frame = 0, the game's own logic as before; dlss_fixes_auto = 0 keeps it on without DLSS too.
// AFR (one eye per frame) builds each palette once per frame - but each eye's DLSS history (and its camera history,
// rvseam bank) is TWO frames old, its own last render, while the game hands the previous palette of ONE frame ago (the
// other eye's frame): a skinned object moving with the camera (Kratos' own body while walking) got a motion vector one
// frame of travel off, and DLSS kept a second copy of it (GoWR owner 2026-10-22: "dlss double body copies still not
// fixed"; that session played AFR). With DLSS in AFR the previous pose handed over is the one two frames ago, extrapolated
// P(t-2) = 2 P(t-1) - P(t) per palette matrix (exact for steady motion) into a second block of the frame's own scratch
// (a second build: the same size, the same lifetime as the current one). gowrvr.ini afr_skin_prev 0 = the game's.
#include "skinprev.h"
#include "sleyes.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "r1gowr.h"
#include "rvseam.h"
#include "../core/perf.h"
#include "../core/log.h"
#include "../diag/crash_gowr.h"
#include "../fp/drawplan.h"
#include "mvfix12.h"
#include "prevtable.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace gowvr::stereo {
namespace {

// tools/re/hookgen.py 0x1404878f0: mov [rsp+8],rbx (5 bytes stolen, position-independent)
constexpr HookSite kSkinPalette{"SkinPalette", 0x1404878f0, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57}};
constexpr uint64_t kFrameEpochVa = 0x14377fe30;  // frame allocator generation (FUN_1403771a0 increments it)

using PFN_Palette = void(__fastcall*)(void* inst, uint8_t* ro, int64_t* cur, int64_t* prev);
PFN_Palette o_Palette = nullptr;

// GoWR 2026-12-01 (the axe's ghost round, PORT_STATUS H1): an open table instead of the direct-mapped one (stereo/prevtable.h, why)
prevtable::Table g_table;
SRWLOCK g_lock = SRWLOCK_INIT;
std::atomic<uint64_t> g_kept{0}, g_given{0}, g_missed{0};
// the 10 s counters: eye 1's builds given eye 0's previous pose / with no eye-0 entry / with an entry but no previous pose (a new
// object, or not drawn last frame: no motion in both eyes, as the game has it) / the table full along the probe / the old table
// would have missed one given now; the same for the axe; the longest probe
std::atomic<uint32_t> g_tGiven{0}, g_tNoEntry{0}, g_tNoPrev{0}, g_tFull{0}, g_tOldMiss{0}, g_tProbe{0};
std::atomic<uint32_t> g_aGiven{0}, g_aNoEntry{0}, g_aNoPrev{0}, g_aOldMiss{0}, g_aBuilt{0}, g_aOffDrawn{0}, g_aOffMm{0};
std::atomic<ULONGLONG> g_tAt{0};
std::atomic<int> g_lastActive{-1};

std::atomic<int> g_ptKicks{0};
std::atomic<uint64_t> g_ptUntil{0};
std::atomic<const void*> g_ptRo[3]{}, g_ptInst[3]{};
const char* const kPtName[3] = {"hero", "axe", "shield"};
bool PtOn() { return g_ptKicks.load(std::memory_order_relaxed) > 0 && R1Kicks() <= g_ptUntil.load(); }

void MaxTo(std::atomic<uint32_t>& a, uint32_t v) {
    uint32_t was = a.load();
    while (v > was && !a.compare_exchange_weak(was, v)) {}
}
void TableLog() {
    const ULONGLONG now = GetTickCount64();
    ULONGLONG at = g_tAt.load();
    if (!at) { g_tAt.compare_exchange_strong(at, now); return; }
    if (now - at < 10000 || !g_tAt.compare_exchange_strong(at, now)) return;
    const uint32_t given = g_tGiven.exchange(0), noEntry = g_tNoEntry.exchange(0), noPrev = g_tNoPrev.exchange(0),
                   full = g_tFull.exchange(0), oldMiss = g_tOldMiss.exchange(0), probe = g_tProbe.exchange(0);
    const uint32_t aGiven = g_aGiven.exchange(0), aNoEntry = g_aNoEntry.exchange(0), aNoPrev = g_aNoPrev.exchange(0),
                   aOld = g_aOldMiss.exchange(0), aBuilt = g_aBuilt.exchange(0), aOff = g_aOffDrawn.exchange(0), aOffMm = g_aOffMm.exchange(0);
    if (!given && !noEntry && !noPrev) return;
    Log("skinprev: 10 s - eye 1's builds: %u given eye 0's previous pose, %u with no eye-0 entry, %u without a previous pose (new / not "
        "drawn last frame), table full %u, longest probe %u; the old direct-mapped table would have missed %u of them | the axe: %u given, "
        "%u no entry, %u no previous, the old table %u; its palettes %u, built from a root %u times NOT the one it is drawn with (up to %u mm)",
        given, noEntry, noPrev, full, probe, oldMiss, aGiven, aNoEntry, aNoPrev, aOld, aBuilt, aOff, aOffMm);
}

bool Active() {
    // read again every second: gowrvr.ini skin_per_frame / dlss_fixes_auto switch it while the game runs (the owner
    // can A/B the right eye in the headset)
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true}, autoA{true};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        onA = config::GetFloat("skin_per_frame", 1.f) > 0.5f;
        autoA = config::GetFloat("dlss_fixes_auto", 1.f) > 0.5f;
    }
    const bool on = onA.load(), autoOn = autoA.load();
    const bool a = on && (!autoOn || SlEyesDlssActive());
    if (g_lastActive.exchange(a ? 1 : 0) != (a ? 1 : 0))
        Log("dlss: the game's DLSS is %s - the right eye's skinned previous pose (hair / animated edges) %s",
            SlEyesDlssActive() ? "ON" : "off", a ? "on (D-242)" : on ? "off - the pre-DLSS-fix logic" : "off (skin_per_frame 0)");
    return a;
}

// AFR: `out` = 2 x `p1` - `p0`, n palette matrices (0x40 bytes each); false: a fault (nothing handed over)
std::atomic<uint64_t> g_afrExtrap{0};
bool ExtrapolateSeh(float* out, const float* p1, const float* p0, int n) {
    __try {
        for (int i = 0; i < n * 16; ++i) out[i] = 2.f * p1[i] - p0[i];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int JointsSeh(void* inst) {
    __try {
        const uint8_t* sk = *(uint8_t* const*)((uint8_t*)inst + 0x10);  // (FUN_140541f90: the palette's matrix count)
        return sk ? *(const short*)(sk + 0xba) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool AfrSkinOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        onA = config::GetFloat("afr_skin_prev", 1.f) > 0.5f;
    }
    return onA.load();
}

// what eye 0's draw is handed as previous, read before the build: the stored palette if one epoch old
void ReadSeh(uint8_t* ro, uint32_t ep, int64_t* pal, int* stamp) {
    __try {
        *stamp = *(int*)(ro + 0x1a8);
        *pal = ep - (uint32_t)*stamp == 1 ? *(int64_t*)(ro + 0x1a0) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { *stamp = 0; *pal = 0; }
}

// GoWR owner 2026-11-03 ("with DLSS Kratos' body - with or without motion controls - is 5 cm off while I move: the first eye in native, both in AFR"). STATIC:
// after a palette build with the flag ro +0x19c & 1, FUN_140489570 hands the same current / previous palettes to FUN_1406032c0(skeleton, cur, prev): the
// skeleton's ring of 3 buffers (+0x40 / +0x48 / +0x50) steps (+0x40 <- old +0x50, +0x48 <- old +0x40, +0x50 <- old +0x48; while the counter +0xbe, set to 3
// by every pose change, lasts), cur is written into the new +0x40 and prev into the new +0x48 - the buffer that was the LAST build's current. The game only
// ever passes a prev equal to what that buffer holds, so the write changes nothing. The buffers are queued (FUN_14047a3f0) and mapped + copied by
// PassSharedBuffers (FUN_14047a100), whose list is cleared once per game frame (FUN_14047a190): eye 1's pass copies eye 0's buffers again.
// This file broke that rule: eye 1 handed eye 0's previous pose, AFR an extrapolated one, so the previous pose was written over the buffer the
// other eye was still drawing its current pose from - one frame behind = the 5 cm. Only with DLSS (off: the game's own prev).
// Now: native eye 1 - the ring steps without the prev write, then +0x48 / +0x50 swap: +0x50 is the buffer eye 0's build wrote ITS previous pose into
// (what eye 1 wants), and the one eye 0 draws from is not touched; AFR - the ring keeps the game's previous pose (three buffers cannot hold the eye's
// own last frame without writing over the other eye's), the palette's own previous pose is still the extrapolated one. gowrvr.ini skin_ring_safe 0 = as before
thread_local int t_ringMode = 0;  // set by the palette build for the ring call that follows it: 1 native eye 1, 2 AFR
constexpr HookSite kSkelRing{"SkeletonPaletteRing", 0x1406032c0, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x20, 0x55, 0x48, 0x83, 0xec, 0x20, 0x80, 0xb9, 0xbe, 0x00, 0x00, 0x00}};
using PFN_SkelRing = void(__fastcall*)(uint8_t* skel, int64_t cur, int64_t prev);
PFN_SkelRing o_SkelRing = nullptr;
std::atomic<uint64_t> g_ringSwapped{0}, g_ringKept{0};
bool RingSwapSeh(uint8_t* skel, bool* stepped) {
    __try {
        *stepped = *(const char*)(skel + 0xbe) > 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void RingSwapAfterSeh(uint8_t* skel) {
    __try {
        int64_t* r = (int64_t*)(skel + 0x48);
        const int64_t t = r[0];
        r[0] = r[1];
        r[1] = t;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void __fastcall hk_SkelRing(uint8_t* skel, int64_t cur, int64_t prev) {
    GOWVR_PERF(kSkelRing);
    const int mode = t_ringMode;
    t_ringMode = 0;
    static const bool on = config::GetFloat("skin_ring_safe", 1.f) > 0.5f;
    bool stepped = false;
    if (!on || mode == 0 || !skel || !RingSwapSeh(skel, &stepped) || !stepped) {
        o_SkelRing(skel, cur, prev);
        return;
    }
    o_SkelRing(skel, cur, 0);  // (no previous-pose write)
    if (mode == 1) {
        RingSwapAfterSeh(skel);
        const uint64_t k = ++g_ringSwapped;
        if (k == 1 || k % 200000 == 0)
            Log("r1: eye 1's skeleton palette ring - previous pose from the buffer eye 0 wrote it into, eye 0's current left alone (#%llu)", (unsigned long long)k);
    } else {
        const uint64_t k = ++g_ringKept;
        if (k == 1 || k % 200000 == 0)
            Log("r1: AFR skeleton palette ring - the game's previous pose, nothing written over the other eye's frame (#%llu)", (unsigned long long)k);
    }
}
void PaletteBody(void* inst, uint8_t* ro, int64_t* cur, int64_t* prev);
void __fastcall hk_Palette(void* inst, uint8_t* ro, int64_t* cur, int64_t* prev) {
    GOWVR_PERF(kPalette);
    t_ringMode = 0;
    PaletteBody(inst, ro, cur, prev);
}
// the axe's palette build (PORT_STATUS H4): is the root the game skins it with the one the mod drew it with this frame (fp/drawbody
// CorrectSeh -> MvFixItemPlaced)? Not yet placed this frame but last frame = built BEFORE its placement (the pending copy)
bool InstRootSeh(void* inst, const void** obj, Mat4* r) {
    __try {
        *obj = ((void* const*)inst)[0];
        const float* w = ((const float* const*)inst)[3];
        if (!*obj || !w) return false;
        memcpy(r, w, sizeof(Mat4));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void AxeRootCheck(void* inst, uint32_t ep) {
    const void* obj = nullptr;
    Mat4 r{}, d{};
    if (!inst || !InstRootSeh(inst, &obj, &r)) return;
    ++g_aBuilt;
    float off = 0.f;
    if (MvFixItemRootAt(obj, ep, &d)) {
        for (int i = 0; i < 4; ++i) {
            float q = 0.f;
            for (int c = 0; c < 3; ++c) q += (r.m[i][c] - d.m[i][c]) * (r.m[i][c] - d.m[i][c]);
            off = fmaxf(off, sqrtf(q) * (i == 3 ? 1.f : 0.7f));
        }
    } else if (MvFixItemRootAt(obj, ep - 1, &d)) {
        off = 1.f;  // (not placed yet this frame)
    }
    if (off > 0.001f) {
        ++g_aOffDrawn;
        MaxTo(g_aOffMm, (uint32_t)fminf(off * 1000.f, 1e6f));
    }
}
void PaletteBody(void* inst, uint8_t* ro, int64_t* cur, int64_t* prev) {
    fp::ShieldPaletteFold(inst, ro);  // (before the game reads the matrices: the shield's fold, drawbody_gowr)
    const uint32_t ep = *(volatile uint32_t*)((uint8_t*)GameVa(kFrameEpochVa));
    if (ro && (const void*)ro == g_ptRo[1].load(std::memory_order_relaxed)) AxeRootCheck(inst, ep);
    int64_t pal = 0;
    int stamp = 0;
    const bool active = ro && prev && Active();
    if (active) ReadSeh(ro, ep, &pal, &stamp);
    int ptSlot = -1;
    if (PtOn())
        for (int i = 0; i < 3 && ptSlot < 0; ++i)
            if ((const void*)ro == g_ptRo[i].load() || inst == g_ptInst[i].load()) ptSlot = i;
    if (ptSlot >= 0) {
        int st = 0;
        int64_t pp = 0;
        ReadSeh(ro, ep, &pp, &st);
        Log("posetiming: kick %llu phase %d tid %lu - %s palette build (ro %p inst %p) epoch %u, stored epoch %d (%s)",
            (unsigned long long)R1Kicks(), diag::CrashPhase(), GetCurrentThreadId(), kPtName[ptSlot], (void*)ro, inst, ep, st,
            (uint32_t)st == ep ? "second build this epoch" : "first build this epoch");
    }
    o_Palette(inst, ro, cur, prev);
    if (!active) return;
    // GoWR owner 2026-11-30 ("idk why mono and native are so bad at rendering"): MONO (GoW 2018 D-294) is AFR's single kick
    // with eye 0's slot EVERY frame (R1AfrEye 0) - its DLSS history is one frame old, so the game's own previous pose (one
    // frame back) is the right one. The AFR rule below ran in mono too (it asked only R1AfrEye() >= 0): every skinned
    // object's previous pose went two frames back, its motion vectors doubled - DLSS smeared the hands, the bow and every
    // character whenever they moved. Mono now keeps the game's previous pose, as the native first build does
    if (R1MonoNow()) {
        static std::atomic<uint64_t> monoKept{0};
        const uint64_t k = ++monoKept;
        if (k == 1 || k % 200000 == 0)
            Log("r1: MONO - skinned objects keep the game's previous pose (one frame back: the DLSS history's own; #%llu)",
                (unsigned long long)k);
        return;
    }
    if (R1AfrEye() >= 0) {  // AFR: the previous pose of this eye's own last frame (above)
        if (!AfrSkinOn() || !*cur || !*prev || *prev == *cur) return;
        const int n = JointsSeh(inst);
        if (n < 1 || n > 4096) return;
        int64_t blk = 0, unused = 0;
        o_Palette(inst, ro, &blk, &unused);  // a second block of the frame's scratch (not stored by the caller)
        if (!blk || blk == *cur || blk == *prev) return;
        if (!ExtrapolateSeh((float*)blk, (const float*)*prev, (const float*)*cur, n)) return;
        *prev = blk;
        t_ringMode = 2;
        const uint64_t k = ++g_afrExtrap;
        if (k == 1 || k % 200000 == 0)
            Log("r1: AFR - skinned objects get the previous pose of their eye's own last frame (#%llu, extrapolated two "
                "frames back: each eye's DLSS history is two frames old)", (unsigned long long)k);
        return;
    }
    const bool isAxe = (const void*)ro == g_ptRo[1].load(std::memory_order_relaxed);
    TableLog();
    if ((uint32_t)stamp != ep) {  // the object's first build this frame (eye 0): keep what it was given
        unsigned steps = 0;
        AcquireSRWLockExclusive(&g_lock);
        const bool kept = prevtable::Keep(g_table, ro, pal, ep, &steps);
        ReleaseSRWLockExclusive(&g_lock);
        MaxTo(g_tProbe, steps);
        if (!kept) ++g_tFull;
        if (pal) ++g_kept;
        return;
    }
    // built again in the same frame (eye 1): eye 0's previous pose instead of eye 0's current one
    bool oldHad = false;
    AcquireSRWLockShared(&g_lock);
    const prevtable::Prev* f = prevtable::Find(g_table, ro, ep, &oldHad);
    const prevtable::Prev q = f ? *f : prevtable::Prev{nullptr, 0, 0};
    ReleaseSRWLockShared(&g_lock);
    if (q.ro == ro && q.palette) {
        *prev = q.palette;
        t_ringMode = 1;
        ++g_tGiven;
        if (isAxe) ++g_aGiven;
        if (!oldHad) {
            ++g_tOldMiss;
            if (isAxe) ++g_aOldMiss;
        }
        const uint64_t n = ++g_given;
        if (n == 1 || n % 200000 == 0)
            Log("r1: eye 1 skinned objects get eye 0's previous pose (#%llu) - their motion vectors match eye 0's (kept %llu, "
                "no previous %llu)", (unsigned long long)n, (unsigned long long)g_kept.load(), (unsigned long long)g_missed.load());
    } else {
        ++g_missed;
        ++(q.ro ? g_tNoPrev : g_tNoEntry);
        if (isAxe) ++(q.ro ? g_aNoPrev : g_aNoEntry);
    }
}

}  // namespace

void PoseTiming(int kicks) {
    g_ptUntil = R1Kicks() + (uint64_t)(kicks > 0 ? kicks : 0);
    g_ptKicks = kicks;
    Log("posetiming: the next %d kicks", kicks);
}
void PoseTimingNote(int slot, const char* what, const void* ro, const void* inst, const float* root) {
    if (slot < 0 || slot > 2) return;
    g_ptRo[slot] = ro;
    g_ptInst[slot] = inst;
    if (!PtOn()) return;
    const uint32_t ep = *(volatile uint32_t*)((uint8_t*)GameVa(kFrameEpochVa));
    Log("posetiming: kick %llu phase %d tid %lu - %s %s (ro %p inst %p) epoch %u root (%.3f %.3f %.3f)",
        (unsigned long long)R1Kicks(), diag::CrashPhase(), GetCurrentThreadId(), kPtName[slot], what, ro, inst, ep, root ? root[12] : 0.f,
        root ? root[13] : 0.f, root ? root[14] : 0.f);
}

// FUN_140397560: the blend shape solve of one block (the PsdUpdate job, FUN_140398a60), its driver values just copied in
// (the shield's are held closed there, drawbody_gowr ShieldPsdHold). push rbp; push r13; push r15 (6 bytes)
constexpr HookSite kPsdSolve{"PsdSolve", 0x140397560, 6,
    {0x40, 0x55, 0x41, 0x55, 0x41, 0x57, 0x48, 0x81, 0xec, 0xa0, 0x08, 0x00, 0x00, 0x48, 0x8b, 0x05}};
using PFN_PsdSolve = void(__fastcall*)(void*);
PFN_PsdSolve o_PsdSolve = nullptr;
void __fastcall hk_PsdSolve(void* psd) {
    fp::ShieldPsdHold(psd);
    o_PsdSolve(psd);
}

bool SkinPrevInstall() {
    Log("skinprev: blend shape solve hook %s (the shield's drivers held closed, gowrvr.ini shield_fold_psd)",
        DetourInstall(kPsdSolve, (void*)&hk_PsdSolve, (void**)&o_PsdSolve) ? "installed" : "FAILED");
    const bool ok = DetourInstall(kSkinPalette, (void*)&hk_Palette, (void**)&o_Palette);
    Log("skinprev: skeleton palette ring hook %s (DLSS: no previous pose written over the other eye's buffer, gowrvr.ini skin_ring_safe)",
        ok && DetourInstall(kSkelRing, (void*)&hk_SkelRing, (void**)&o_SkelRing) ? "installed" : "FAILED");
    Log("skinprev: palette build hook %s (the right eye's skinned previous pose with DLSS, gowrvr.ini skin_per_frame %.0f, "
        "dlss_fixes_auto %.0f)", ok ? "installed" : "FAILED", config::GetFloat("skin_per_frame", 1.f),
        config::GetFloat("dlss_fixes_auto", 1.f));
    return ok;
}

}  // namespace gowvr::stereo
