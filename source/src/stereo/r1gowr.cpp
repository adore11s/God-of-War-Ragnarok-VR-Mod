// R1 (native re-entry) work for GoWR: the frame-graph build + kick FrameGraph_BuildAndKick 0x14038a3a0
// (docs/FRAME_MAP.md; GoW 2018: FrameGraphKick 0x140426da0, src/stereo/r1.cpp).
// Stage 1 - observe: per main-thread kick, the main-queue submissions and Presents seen so far, and the render-frame
//           globals before -> after the kick (which job counters, queue entries and allocations the kick creates).
// Stage 2 - zero-delta double kick: original kick, the between-eyes bracket (mask), original kick again;
//           Game_FrameUpdate then runs its own tail / frame end / reset for the second kick.
//   Without a reset, kick 2 appends its passes to kick 1's RenderView queue 0x143d59fb0 (0xa0 entries, ~98 slots, count
//   0x143d5dd04 right behind it), which is reset only at the end of Game_FrameUpdate (0x14036ddc5 -> 0x14037d5e0):
//   r1double with the tail alone crashed every job worker at 0x140482460 (null RenderView in the queue, phase 3).
//   D3D12 (no 2018 analogue): every recording (FUN_14037e910, per kick) advances each of the 32 chunk command contexts
//   to its next of 3 allocator/list pairs (FUN_140e9e690); the lists are only collected at the frame's submit
//   (FUN_14036cfb0 -> FUN_140367530 -> FUN_14037f730 registers them by type, FUN_140e959c0 builds the one packet of
//   36 lists). Kick 2 without a submit left kick 1's lists open; 3 recordings later ID3D12CommandAllocator::Reset
//   returned E_FAIL and the engine's ThrowIfFailed (FUN_140e8da20) wrote to null (phase 4, mask 0x1b).
//   Fix: each eye is a complete engine submit (eye 0 submitted between the eyes, main contexts begun again in the other
//   of their 2 slots), and eye 1 records into the second chunk-context set the engine creates but never uses
//   (FUN_14037eb50 builds 2 x 32 contexts; selector FUN_140367720 returns 0, patched to return g_ctxSet). Each set
//   then advances once per frame, so allocator reuse stays 3 frames apart as with 2 frames in flight
//   (FUN_140e95500 waits for GPU completed >= submitted - 1).
#include "r1gowr.h"
#include "../core/addr.h"
#include "../core/detour.h"
#include "../core/perf.h"
#include "../core/log.h"
#include "../frame/d3d12_hooks.h"
#include "../diag/crash_gowr.h"
#include "../core/mat.h"
#include "../core/config.h"
#include "rvseam.h"
#include "headcam_gowr.h"
#include "eyes12.h"
#include "framealloc.h"
#include "../fp/fp_gowr.h"
#include "../fp/drawplan.h"
#include "../vr/xr.h"
#include "../vr/welcomerules.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gowvr::stereo {
namespace {

// tools/re/hookgen.py 0x14038a3a0: push r13; push r14; push r15 (6 bytes stolen)
constexpr HookSite kFrameGraphKick{"FrameGraphKick", 0x14038a3a0, 6,
    {0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x50, 0xe8, 0xf1, 0xe0, 0xfd, 0xff, 0x84}};
constexpr uint64_t kFrameTail = 0x14038b040;   // FUN_14038b040: wait/release kick counters, per-pass +0x18, signal
constexpr uint64_t kFrameEnd = 0x14037d070;    // FUN_14037d070: wait/release recording counters 0x143d598c0..,
                                               // light-server job, per-pass +0x50, kick reference 0x142515890
constexpr uint64_t kQueueReset = 0x14037d5e0;  // FUN_14037d5e0: RenderView queue + per-frame allocators, FUN_1404d9420
                                               // (also empties the object lists 0x14250c8b8/8e0: kick 2 draws nothing)
constexpr uint64_t kRenderBegin = 0x14047b580; // FUN_14047b580: kick reference +1, FUN_140480330 (shuffle the object
                                               // lists, render-prep jobs -> counters 0x143d598b0/b8/e0/e8 (+918/920),
                                               // fresh per-frame array 0x143d59fa0 of 0x14250c8e8 slots)
constexpr uint64_t kSubmit = 0x140367530;      // FUN_140367530(1): close/register main contexts (slot 0x14377dd0c) +
                                               // chunk contexts (selected set), build the packet, toggle the main slot
constexpr uint64_t kMainBegin = 0x140367390;   // FUN_140367390: prepare + begin the 4 main contexts of the slot
constexpr uint64_t kCtxSelector = 0x140367720; // FUN_140367720: chunk-context set selector (xor eax,eax; ret; 13x int3)

alignas(8) volatile int g_ctxSet = 0;          // read by the patched selector
bool g_selectorPatched = false;

// FUN_140367720 -> mov rax, &g_ctxSet; mov eax, [rax]; ret (13 bytes; the function is 3 bytes + 13 bytes int3 padding up
// to FUN_140367730). Written in DllMain before any game thread exists; guarded by the exact original 16 bytes.
bool PatchSelector() {
    uint8_t* at = ((uint8_t*)GameVa(kCtxSelector));
    static const uint8_t kOrig[16] = {0x33, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
                                      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc};
    if (memcmp(at, kOrig, sizeof(kOrig)) != 0) return false;
    uint8_t code[13] = {0x48, 0xb8};
    const uint64_t addr = (uint64_t)&g_ctxSet;
    memcpy(code + 2, &addr, 8);
    code[10] = 0x8b;
    code[11] = 0x00;
    code[12] = 0xc3;
    DWORD old = 0;
    if (!VirtualProtect(at, sizeof(code), PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, code, sizeof(code));
    VirtualProtect(at, sizeof(code), old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof(code));
    return true;
}

struct Global { const char* name; uint64_t va; int bytes; };
const Global kGlobals[] = {
    {"c8b0", 0x143d598b0, 8}, {"c8b8", 0x143d598b8, 8}, {"c8c0", 0x143d598c0, 8}, {"c8c8", 0x143d598c8, 8},
    {"c8d0", 0x143d598d0, 8}, {"c8d8", 0x143d598d8, 8}, {"c8e0", 0x143d598e0, 8}, {"c8e8", 0x143d598e8, 8},
    {"c8f0", 0x143d598f0, 8}, {"c8f8", 0x143d598f8, 8}, {"c900", 0x143d59900, 8}, {"c908", 0x143d59908, 8},
    {"c910", 0x143d59910, 8}, {"c918", 0x143d59918, 8}, {"c920", 0x143d59920, 8}, {"e9e0", 0x14400e9e0, 8},
    {"dee8", 0x143d5dee8, 8}, {"kref", 0x142515890, 8}, {"queue", 0x143d5dd04, 4}, {"pkts", 0x143d59938, 4},
    {"p934", 0x143d59934, 4}, {"passes", 0x1437c7ac4, 4}, {"a8c0", 0x14250c8c0, 8}, {"a8c8", 0x14250c8c8, 8},
    {"a8e8", 0x14250c8e8, 8}, {"a8f0", 0x14250c8f0, 8}, {"a910", 0x14250c910, 8}, {"a918", 0x14250c918, 8},
};
constexpr int kN = sizeof(kGlobals) / sizeof(kGlobals[0]);

using PFN_Void = void(__fastcall*)();
using PFN_Int = void(__fastcall*)(int);
PFN_Void o_Kick = nullptr;
uint8_t* g_base = nullptr;
template <class F> F Fn(uint64_t va) { return (F)(((uint8_t*)GameVa(va))); }

std::atomic<int> g_observe{0};
std::atomic<int> g_double{0};
std::atomic<unsigned> g_mask{0xfb};
std::atomic<uint64_t> g_kicks{0}, g_doubled{0};
std::atomic<unsigned long> g_mainTid{0};
std::atomic<float> g_eyeSep{0.f};
std::atomic<bool> g_vr{false};  // r1vr: continuous double kick with head-tracked eyes
// D-241 (GoW 2018 owner: "add a VR settings option AFR rendering - make it switch in real time"): with afr_rendering on,
// the VR frame is ONE kick for the alternating eye (its camera, its DLSS viewport and camera history), no between-eyes
// step; eyes12 pairs it with the other eye's last image (each with the pose it was rendered with)
std::atomic<int> g_afrEye{-1};
std::atomic<bool> g_flat2DNow{false};
int g_afrNext = 0;
int g_methodWas = 0;  // 0 native, 1 AFR, 2 mono
// GoW 2018 D-294 (owner: "add Mono rendering to the VR settings panel"; GoWR owner 2026-11-17 "do mono rendering in vr
// panel"): gowrvr.ini mono_rendering (live; it wins over afr_rendering) - AFR's single kick every frame, always eye 0's
// slot, rendered from the HEAD'S CENTRE (the eyes' midpoint, eye 0's orientation) with the symmetric frustum that
// already covers both eyes. eyes12 gives that one picture to both eyes and both submitted views sit at the centre: the
// same picture in both eyes as if far away - no stereo depth, about half the GPU work like AFR, no eye-to-eye time
// difference. One history: eye 0's (R1AfrEye 0 every frame: the camera history, skinning, DLSS eye 0). hud12 resolves the
// HUD layer for both eyes
std::atomic<bool> g_monoNow{false};

// 2D screens (GoW 2018 D-083 / D-085): frames that are flat UI (pause menu, loading) are one plain kick with the game's
// camera, shown by the eye pairing as the screen in the dark (mono packet -> xr.cpp quad). GoWR signals (STATIC):
//   pause menu  byte 0x1439bfe27 (Lua SetInPauseMenu 0x140b47670)
//   paused      byte 0x14256e550[1] (Lua IsPaused 0x140afa190 -> FUN_140908380(1))
//   faded       GoW 2018 D-085 (mutate.cpp): the game's two full-screen FADE colours (RGBA x 2) 0x1440532e8..0x144053304
//               - 2018's 0x1422ae730..74c, the same layout. STATIC (2026-10-21): "Quitting to main menu" sets the first
//               to opaque black (FUN_140cb0820 -> FUN_140549570; the second: FUN_140cb0880 -> FUN_140549600), Lua
//               IsInLoadingState (FUN_140a7ca80) tests whether either is set. As in 2018: a screen covered by a fade
//               (either alpha 0.9 .. 1.01) is a 2D screen (was: any channel > 0); one left on for 20 s while Kratos keeps
//               being posed is a stuck overlay (2018: 1200 posed frames) and ignored. gowrvr.ini screen_2d_fades 0 = off
//   cinematic   FUN_1403f64b0 (Lua IsInCinematicMode), logged only (F3 later)
//   video       GoW 2018 (owner + a tester: the PlayStation Studios logo at startup was stretched over the whole view): the
//               game's one Bink player - FUN_1403b10a0 BinkOpenWithOptions -> handle 0x143ac6d38, its closing-frame count
//               0x143ac6d60 (0 while it plays), "playing" as the game itself tests it: handle set and not closing
//   fake death  GoWR only (owner 2026-11-17, the Thor fight: "in the middle of the fight there is a fake loading screen ...
//               it shows up in 3D environment and not in 2D floating screen in black void"; no 2018 equivalent). STATIC:
//               the Thor level script (mid_cal100_thorfightmaster.wad, after MOV_CS_ThorTransition_2_FakeDeath) sends
//               EVT_SHOW_FAKE_DEATH_SCREEN; r_ui.wad globalmenu.lua's handler calls UI.ShowFakeDeathScreen (0x140b494f0 ->
//               FUN_1408ffa10(2, ...): UI event 0x135 EVT_DeadMenu, 2 = fake, 1 = a real death) and moves the subtitles
//               to x 112.136 (UI.SetSubtitlePosition -> FUN_140b16a40 -> float 0x1425a8468); EVT_CLOSE_FAKE_DEATH_SCREEN
//               puts them back at x 0. No other script uses 112.136 (0 / -10 / 11 elsewhere), so subtitle x = 112.136 is
//               the game's own "fake death screen up" state. Kratos stays posed (his scripted scene) and no fade covers it,
//               so neither the loading nor the fade rule saw it. The Thor script sends no CLOSE itself (HIDE only), so a
//               value left on for screen_2d_fake_death_s (60) seconds is a leftover and ignored. 0 = off
// Every change of each signal is logged. screen2d off|on|force.
enum : unsigned { kSigPauseMenu = 1, kSigPaused = 2, kSigLoading = 4, kSigCinematic = 8, kSigVideo = 16, kSigNoHero = 32,
                  kSigFakeDeath = 64, kSigFrontEndOptions = 128 };
// GoWR owner 2026-11-28 ("lets make the settings from main menu shows in 2d and let it show the vr panels settings"): the
// game's Options opened from the main menu (playbook 10.6, hk_VsNamedEvent below) is a 2D screen too - the VR panel stands
// beside it as in pause. (below)
extern std::atomic<bool> g_frontEndOptions;
extern std::atomic<int> g_frontEndOptionsLoads;
std::atomic<int> g_screen2d{1};  // 0 off, 1 auto, 2 force
unsigned g_lastSignals = 0xffffffff;
// GoWR owner 2026-12-09 ("the welcome cards showed up late: they showed when i loaded an save and not in main menu"): the main
// menu (vr/welcomerules.h MainMenu) - set by the scripts' UI_Hooks_OnFrontEndShellLoadedEvent (hk_VsNamedEvent), left at a
// loading screen / the pause menu / 5 s of gameplay (ReadSignals); the welcome windows may show there (R1MainMenu)
vr::welcomegate::MainMenu g_mainMenu;
SRWLOCK g_mainMenuLock = SRWLOCK_INIT;
std::atomic<bool> g_mainMenuOn{false};
// GoW 2018 D-271 LoadsFinished: how many loading states have ended this session (the loading timers falling to 0)
std::atomic<int> g_loadsFinished{0};

// GoW 2018 mutate.cpp loading rule (owner 2018: "make loadings be in the 2D floating space too"; GoWR owner 2026-10-22:
// "the first 10 seconds of the game are not in 2D, and when I start loading into a map it's not in 2D - there is a 3D
// environment loaded but it should be 2D"): the start-up / tip / loading screens are drawn by ordinary kicks and no game
// flag marks all of them, but Kratos is not posed while they show (every frame in gameplay; 2018 LIVE: no hero pass for a
// whole load). screen_2d_loading_frames (10) kicks in a row without his render pose copy = a 2D screen (240 in a
// cinematic, where his poses may pause while others are shown); back after 10 posed kicks in a row (single poses inside a
// load do not flash it). 0 = off
uint64_t g_nhKick = 0, g_nhPoses = 0;
int g_noHero = 0, g_heroRun = 0;
bool g_noHeroScreen = false;
void NoHeroTick(bool cine) {
    const uint64_t k = g_kicks.load();
    if (k == g_nhKick) return;  // (once per kick)
    g_nhKick = k;
    const uint64_t poses = fp::DrawBodyHeroPoses();
    if (poses != g_nhPoses) { g_nhPoses = poses; g_noHero = 0; ++g_heroRun; }
    else { ++g_noHero; g_heroRun = 0; }
    static const int frames = (int)config::GetFloat("screen_2d_loading_frames", 10.f);
    const int need = cine ? (frames > 0 ? 240 : 0) : frames;
    const bool was = g_noHeroScreen;
    // GoWR owner 2026-11-28 ("why did it turn 2d even in 3d environemnt? i couldnt get back into vr": Kratos in a boat
    // was not counted as posed, 2D until the game was closed): a safety net - outside a cinematic the "not posed" 2D
    // screen ends after screen_2d_nohero_max_s (45 s; loads are far shorter) and stays off until he is posed again
    static const float maxS = config::GetFloat("screen_2d_nohero_max_s", 45.f);
    static ULONGLONG since = 0;
    static bool capped = false;
    const ULONGLONG nowMs = GetTickCount64();
    if (g_heroRun > 0) capped = false;
    if (need > 0 && g_noHero >= need && !capped) g_noHeroScreen = true;
    else if (need <= 0 || g_heroRun >= 10) g_noHeroScreen = false;
    if (g_noHeroScreen && !was) since = nowMs;
    if (g_noHeroScreen && !cine && maxS > 0.f && nowMs - since > (ULONGLONG)(maxS * 1000.f)) {
        g_noHeroScreen = false;
        capped = true;
        Log("r1: the player not posed for %.0f s outside a cinematic - not a loading screen: back to VR (screen_2d_nohero_max_s)",
            maxS);
    }
    if (g_noHeroScreen != was)
        Log("r1: %s (screen_2d_loading_frames %d)", g_noHeroScreen ? "the player (Kratos / Atreus) not posed - a loading / start-up screen, shown as the 2D screen"
                                                                 : "the player posed again - the loading screen is over", frames);
}

// the fade rule's state (ReadSignals is a __try function: no statics with initialisers in it)
std::atomic<int> g_fadeOn{-1};  // gowrvr.ini screen_2d_fades, read on first use
std::atomic<uint64_t> g_fadeLastPoses{0};
std::atomic<ULONGLONG> g_fadeLastPoseAt{0}, g_fadePosedSince{0};
// the fake death screen rule's state (subtitle x = 112.136 since g_fakeSince; g_fakeX the last value read)
std::atomic<int> g_fakeCapS{-1};  // gowrvr.ini screen_2d_fake_death_s, read on first use
std::atomic<ULONGLONG> g_fakeSince{0};
std::atomic<float> g_fakeX{0.f};
bool g_fakeLeftover = false;
unsigned ReadSignals() {
    unsigned s = 0;
    bool fakeUp = false;
    __try {
        if (*(volatile uint8_t*)(((uint8_t*)GameVa(0x1439bfe27)))) s |= kSigPauseMenu;
        if (*(volatile uint8_t*)(((uint8_t*)GameVa(0x14256e551)))) s |= kSigPaused;
        const float* t = (const float*)(((uint8_t*)GameVa(0x1440532e8)));
        const float fadeA = fmaxf(t[3], t[7]);
        if (g_fadeOn.load() < 0) g_fadeOn = config::GetFloat("screen_2d_fades", 1.f) > 0.5f ? 1 : 0;
        const bool cover = g_fadeOn.load() == 1 && fadeA >= 0.9f && fadeA <= 1.01f;
        const ULONGLONG now = GetTickCount64();
        const uint64_t poses = fp::DrawBodyHeroPoses();
        if (poses != g_fadeLastPoses.load()) { g_fadeLastPoses = poses; g_fadeLastPoseAt = now; }
        const bool posed = g_fadeLastPoseAt.load() && now - g_fadeLastPoseAt.load() < 200;
        if (!(cover && posed)) g_fadePosedSince = 0;
        else if (!g_fadePosedSince.load()) g_fadePosedSince = now;
        if (cover && !(g_fadePosedSince.load() && now - g_fadePosedSince.load() > 20000)) s |= kSigLoading;
        using PFN_Bool = bool(__fastcall*)();
        if (Fn<PFN_Bool>(0x1403f64b0)()) s |= kSigCinematic;
        if (*(volatile uint64_t*)(((uint8_t*)GameVa(0x143ac6d38))) != 0 && *(volatile int32_t*)(((uint8_t*)GameVa(0x143ac6d60))) == 0)
            s |= kSigVideo;
        // last: the fake death screen (the subtitle x the game's fake death screen sets)
        if (g_fakeCapS.load() < 0) g_fakeCapS = (int)fmaxf(config::GetFloat("screen_2d_fake_death_s", 60.f), 0.f);
        const float subX = *(volatile float*)(((uint8_t*)GameVa(0x1425a8468)));
        g_fakeX = subX;
        fakeUp = g_fakeCapS.load() > 0 && fabsf(subX - 112.136f) < 0.01f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    NoHeroTick((s & kSigCinematic) != 0);
    if (g_noHeroScreen) s |= kSigNoHero;
    if (g_frontEndOptions.load() && g_loadsFinished.load() == g_frontEndOptionsLoads.load()) s |= kSigFrontEndOptions;
    if (!fakeUp) {
        if (g_fakeSince.load()) Log("r1: fake death screen closed (subtitles back at x %.3f)", g_fakeX.load());
        g_fakeSince = 0;
        g_fakeLeftover = false;
    } else {
        const ULONGLONG now = GetTickCount64();
        if (!g_fakeSince.load()) {
            g_fakeSince = now;
            Log("r1: the game's fake death screen is up (UI.ShowFakeDeathScreen moved the subtitles to x 112.136) - shown as "
                "the 2D screen (screen_2d_fake_death_s %d)", g_fakeCapS.load());
        }
        if (now - g_fakeSince.load() < (ULONGLONG)g_fakeCapS.load() * 1000ull) s |= kSigFakeDeath;
        else if (!g_fakeLeftover) {
            g_fakeLeftover = true;
            Log("r1: fake death screen state left on for %d s - a leftover (the script sent no close), back to the 3D "
                "rules until it changes", g_fakeCapS.load());
        }
    }
    if (s != g_lastSignals) {
        if (g_lastSignals != 0xffffffff && (g_lastSignals & kSigLoading) && !(s & kSigLoading)) ++g_loadsFinished;
        Log("r1: game state pauseMenu=%d paused=%d faded=%d cinematic=%d video=%d noHero=%d fakeDeath=%d mainMenuOptions=%d",
            !!(s & kSigPauseMenu), !!(s & kSigPaused), !!(s & kSigLoading), !!(s & kSigCinematic), !!(s & kSigVideo),
            !!(s & kSigNoHero), !!(s & kSigFakeDeath), !!(s & kSigFrontEndOptions));
        g_lastSignals = s;
    }
    if (g_mainMenuOn.load(std::memory_order_relaxed)) {  // GoWR owner 2026-12-09: the main menu left (vr/welcomerules.h)
        AcquireSRWLockExclusive(&g_mainMenuLock);
        const bool left = g_mainMenu.Signals((double)GetTickCount64() / 1000.0, (s & kSigNoHero) != 0, (s & kSigPauseMenu) != 0,
                                             (s & kSigCinematic) != 0, (s & kSigLoading) != 0);
        g_mainMenuOn = g_mainMenu.on;
        ReleaseSRWLockExclusive(&g_mainMenuLock);
        if (left)
            Log("r1: the main menu left (%s) - the welcome windows wait for the 3D view again",
                (s & kSigNoHero) ? "a loading screen" : (s & kSigPauseMenu) ? "the pause menu" : "5 s of gameplay");
    }
    return s;
}

bool Screen2D() {
    const int mode = g_screen2d.load();
    if (mode == 0) return false;
    if (mode == 2) return true;
    return (ReadSignals() & (kSigPauseMenu | kSigLoading | kSigVideo | kSigNoHero | kSigFakeDeath | kSigFrontEndOptions)) != 0;
}  // r1eyes: eye separation (metres) along the camera's right axis in double frames

// Command lists of the two chunk-context sets (FUN_14037eb50: 2 sets x 32 contexts at frame-graph context
// DAT_1439bfdd0 + 0x1f63f8 + (set + chunk * 2) * 0x58; wrapper at +0x50 holds 3 lists at +0x08/+0x10/+0x18).
struct SetList { const void* list; int set; };
SetList g_setLists[2 * 32 * 3];
std::atomic<int> g_nSetLists{0};

void BuildSetLists() {
    uint8_t* ctx = *(uint8_t**)(((uint8_t*)GameVa(0x1439bfdd0)));
    if (!ctx) return;
    int n = 0;
    for (int set = 0; set < 2; ++set)
        for (int c = 0; c < 32; ++c) {
            const uint64_t* w = *(const uint64_t**)(ctx + 0x1f63f8 + (uint64_t)(set + c * 2) * 0x58 + 0x50);
            if (!w) return;  // not created yet
            for (int i = 1; i <= 3; ++i) g_setLists[n++] = {(const void*)w[i], set};
        }
    g_nSetLists = n;
    Log("r1: chunk-context command lists indexed (%d, set 0 / set 1)", n);
}

// Render thread, per main-queue submit: which chunk-context set recorded it (0 = eye 0 / mono, 1 = eye 1).
int __cdecl ClassifySubmit(unsigned n, ID3D12CommandList* const* lists) {
    if (g_nSetLists.load() == 0) BuildSetLists();
    const int m = g_nSetLists.load();
    for (unsigned i = 0; i < n; ++i)
        for (int k = 0; k < m; ++k)
            if (g_setLists[k].list == (const void*)lists[i]) {
                EyesOnGamePacket(g_setLists[k].set);
                return g_setLists[k].set;
            }
    return -1;
}
uint64_t g_lastPresents = 0, g_lastSubmits = 0;

uint64_t Read(const Global& g) {
    uint64_t v = 0;
    memcpy(&v, ((uint8_t*)GameVa(g.va)), g.bytes);
    return v;
}

void Snap(uint64_t* out) {
    for (int i = 0; i < kN; ++i) out[i] = Read(kGlobals[i]);
}

void LogDiff(const char* tag, const uint64_t* a, const uint64_t* b) {
    char line[1800];
    int len = sprintf_s(line, "%s:", tag);
    for (int i = 0; i < kN && len < 1700; ++i)
        len += a[i] == b[i] ? sprintf_s(line + len, sizeof(line) - len, " %s=%llx", kGlobals[i].name, (unsigned long long)a[i])
                            : sprintf_s(line + len, sizeof(line) - len, " %s=%llx->%llx", kGlobals[i].name,
                                        (unsigned long long)a[i], (unsigned long long)b[i]);
    Log("%s", line);
}

// Between the eyes, in the engine's own order across a frame boundary (Game_FrameUpdate: kick, tail ... frame end ...
// submit, reset | next frame: main contexts begin ... render begin ... kick).
void BetweenEyes(unsigned m) {
    if (m & 0x1) Fn<PFN_Void>(kFrameTail)();
    if (m & 0x2) Fn<PFN_Void>(kFrameEnd)();
    if ((m & 0x20) && g_selectorPatched) Fn<PFN_Int>(kSubmit)(1);  // eye 0's packet (no Present: FUN_14047a8f0 skipped)
    if (m & 0x4) Fn<PFN_Void>(kQueueReset)();
    if (m & 0x8) {
        // per-frame indices only; allocations (packets 0x143d59938, frame allocator) keep growing so eye 0's data stays
        // intact. 0x143d59934 indexes the array render begin reallocates with 0x14250c8e8 slots: it must restart at 0
        // before a second render begin (FUN_140484970 writes array[index]).
        *(int*)(((uint8_t*)GameVa(0x143d5dd04))) = 0;  // RenderView queue count
        *(int*)(((uint8_t*)GameVa(0x143d59934))) = 0;  // render-prep index
    }
    if ((m & 0x40) && g_selectorPatched) Fn<PFN_Int>(kMainBegin)(0);  // main contexts for eye 1 (other slot)
    if (m & 0x10) Fn<PFN_Void>(kRenderBegin)();
    if ((m & 0x80) && g_selectorPatched) g_ctxSet = 1;  // eye 1 records into the second chunk-context set
}

// GoWR owner 2026-11-03 ("the stomped snow changes as the camera moves - it morphs, it doesn't stay still"). STATIC: the snow's
// carving texture is a 50 m window centred on view 0 (the head, rvseam), scrolled whenever that centre crosses a texel (4.9 cm):
// FUN_1403c7440 (once per game frame, Game_FrameUpdate) writes the step in texels to 0x1424cea34 / 38, and
// PassHeightFieldCarvingScrollClear (FUN_1403c9650, the only reader) shifts the texture by it when its pass is recorded - in
// EVERY kick. With both eyes kicked, the footprints were shifted twice per head move and slid through the world. After eye 0
// is recorded the step is 0 for eye 1's kick (the next frame computes its own). gowrvr.ini snow_scroll_once 0 = off
std::atomic<uint64_t> g_snowScrollCut{0};
// GoWR owner 2026-11-03 (after the scroll fix: "the shadows inside the stomped snow morph like crazy when I move my head"; calm with
// DLSS off, the same with view 0 on the game's own camera). STATIC: the snow material's constants (FUN_1403c8680) carry this frame's
// world -> window transform (0x1424ce8b0, 64 bytes) and the LAST frame's (0x1424ce970, copied by FUN_1403c7440 at its start) - the
// snow's motion vectors sample the "previous" carving buffer with it. That double buffer flips at every KICK (FUN_14037ca50 ->
// FUN_1403782f0, DAT_1437800f9): eye 1's "previous" is eye 0's buffer of this frame, already in this frame's window. So for eye 1
// the previous transform is this frame's; on a scroll (a head move over a texel) the old one gave the trench walls a false motion
// and DLSS smeared their shading. FUN_1403c7440 sets it back for the next frame
bool SnowStepZeroSeh() {  // true: a step was there (now 0)
    __try {
        uint8_t* cur = (uint8_t*)GameVa(0x1424ce8b0);
        memcpy((uint8_t*)GameVa(0x1424ce970), cur, 64);
        int32_t* step = (int32_t*)GameVa(0x1424cea34);
        if (step[0] == 0 && step[1] == 0) return false;
        step[0] = step[1] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void SnowScrollOnce() {
    static const bool on = config::GetFloat("snow_scroll_once", 1.f) > 0.5f;
    if (!on || !SnowStepZeroSeh()) return;
    if (++g_snowScrollCut == 1) Log("r1: the snow's carving scroll applied once per frame (eye 1's kick does not scroll it again)");
}

double Ms() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
}

void __fastcall hk_Kick() {
    const uint64_t kickA = __rdtsc();  // (the mod's main-thread share before the render: perf KickMod)
    const uint64_t k = ++g_kicks;
    if (!g_vr.load()) ReadSignals();  // the loads (D-271) are counted in the flat game too (VR reads them in Screen2D)
    g_mainTid = GetCurrentThreadId();
    FrameAllocWatch();
    g_ctxSet = 0;  // eye 0 / mono: the engine's own set (eye 1's set stays selected until its frame-end submit)
    const bool vrMode = g_vr.load();
    static bool was2D = false;
    const bool flat2D = vrMode && Screen2D();
    g_flat2DNow = flat2D;
    if (flat2D != was2D) {
        Log("r1: %s", flat2D ? "2D screen (plain kick, the game's camera, shown as the screen)" : "back to stereo");
        was2D = flat2D;
    }
    if (flat2D) RvSetViewCenter(false, nullptr, 0.f, 0.f);  // view 0 = the game's camera too
    if (vrMode) RvUiActive(!flat2D);  // the UI scaled into the middle of the eyes; full size on the 2D screen
    vr::EyeViews used;
    const bool headOn = vrMode && !flat2D && HeadcamPrepare() && HeadcamUsed(&used);
    // first person: the eyes' base for this frame (rvseam base override; off outside VR / on the 2D screen), after the
    // head is prepared (the view yaw, the body and the hands use this frame's head and controllers)
    if (vrMode && !flat2D) {
        fp::FpTick();
        fp::BladesChainCarryTick();  // GoW 2018 D-072: the Blades' ropes onto this frame's drawn hands, before the kick
    } else {
        RvSetBase(false, nullptr);
        fp::FpTick(false);  // flat / 2D screen: no first person (D-235)
    }
    // D-241 AFR: one kick for the alternating eye; GoW 2018 D-294 mono: one kick from the head's centre for both eyes
    const bool single = vrMode && headOn;
    const bool mono = single && config::GetFloat("mono_rendering", 0.f) > 0.5f;
    // (GoW 2018 D-326 had AFR by default; owner 2026-12-01 "remove afr from vr panel, keep the code in mod": Native by
    // default, AFR only with gowrvr.ini afr_rendering=1)
    const bool afr = single && !mono && config::GetFloat("afr_rendering", 0.f) > 0.5f;
    const int method = mono ? 2 : afr ? 1 : 0;
    if (method != g_methodWas) {
        g_methodWas = method;
        EyesAfrReset();
        Log("r1: rendering method %s", mono ? "MONO (one picture from the head's centre for both eyes, D-294)"
                                       : afr ? "AFR (one eye per frame, alternating)" : "native (both eyes every frame)");
    }
    if (afr || mono) {
        const int e = mono ? 0 : g_afrNext;
        if (!mono) g_afrNext ^= 1;
        g_afrEye = e;
        g_monoNow = mono;
        Mat4 pose;
        float tx = 0.f, ty = 0.f;
        HeadcamEye(e, &pose, &tx, &ty);
        Mat4 pose0, pose1;
        HeadcamEye(0, &pose0, &tx, &ty);
        HeadcamEye(1, &pose1, &tx, &ty);
        Mat4 center = pose0;
        for (int j = 0; j < 3; ++j) center.m[3][j] = 0.5f * (pose0.m[3][j] + pose1.m[3][j]);
        RvSetViewCenter(true, &center, tx, ty);
        RvSetEyePose(true, mono ? &center : &pose, tx, ty);
        if (mono) {  // both submitted views where the picture was taken: the eyes' midpoint, eye 0's orientation
            vr::EyeViews c = used;
            for (int j = 0; j < 3; ++j) c.pose[0].p[j] = c.pose[1].p[j] = 0.5f * (used.pose[0].p[j] + used.pose[1].p[j]);
            memcpy(c.pose[1].q, used.pose[0].q, sizeof(c.pose[1].q));
            c.fov[1] = c.fov[0];  // (the symmetric frustum the picture was rendered with; ownFov stays per eye for the crop)
            EyesPushPacket(PacketKind::MonoEyes, &c);
        } else {
            EyesPushPacket(e ? PacketKind::AfrEye1 : PacketKind::AfrEye0, &used);
        }
        diag::CrashSetPhase(1);
        perf::Add(perf::kKickMod, __rdtsc() - kickA);
        o_Kick();
        RvSetEyePose(false, nullptr, 0.f, 0.f);
        diag::CrashSetPhase(0);
        static uint64_t afrKicks = 0, monoKicks = 0;
        uint64_t& kicks = mono ? monoKicks : afrKicks;
        if (++kicks <= 3 || kicks % 1800 == 0) Log("r1: %s kick #%llu eye %d", mono ? "mono" : "AFR", (unsigned long long)kicks, e);
        return;
    }
    g_afrEye = -1;
    g_monoNow = false;
    if (g_double.load() > 0 && (!vrMode || headOn)) {
        const unsigned mask = g_mask.load();
        const bool eye0Packet = (mask & 0x20) && g_selectorPatched, eye1Set = (mask & 0x80) && g_selectorPatched;
        const uint64_t p0 = d3d::PresentCount(), s0 = d3d::MainQueueSubmits();
        const uint64_t d = g_doubled.load() + 1;
        const bool snap = d <= 3;
        uint64_t g0[kN], g1[kN], g2[kN], g3[kN];
        if (snap) Snap(g0);
        const double t0 = Ms();
        const float sep = g_eyeSep.load();
        Mat4 eye0 = LocalOffsetX(-0.5f * sep), eye1 = LocalOffsetX(0.5f * sep);
        Mat4 pose[2];
        float tx = 0.f, ty = 0.f;
        if (headOn) {
            HeadcamEye(0, &pose[0], &tx, &ty);
            HeadcamEye(1, &pose[1], &tx, &ty);
            Mat4 center = pose[0];  // eyes share orientation; head = their midpoint
            for (int j = 0; j < 3; ++j) center.m[3][j] = 0.5f * (pose[0].m[3][j] + pose[1].m[3][j]);
            RvSetViewCenter(true, &center, tx, ty);
            RvSetEyePose(true, &pose[0], tx, ty);
        } else if (sep != 0.f) {
            RvSetEyeDelta(true, &eye0);
        }
        diag::CrashSetPhase(1);
        perf::Add(perf::kKickMod, __rdtsc() - kickA);
        o_Kick();                          // eye 0 (zero delta)
        const double t1 = Ms();
        if (snap) Snap(g1);
        diag::CrashSetPhase(2);
        if (eye0Packet) EyesPushPacket(PacketKind::Eye0, nullptr, k);  // built by the submit inside the bracket
        const uint64_t betweenA = __rdtsc();
        BetweenEyes(mask);
        perf::Add(perf::kBetweenEyes, __rdtsc() - betweenA);
        SnowScrollOnce();  // (eye 0's recording - the scroll pass's read - is over: BetweenEyes waited for it)
        RecordsNoteEye0();  // (2018 D-223: eye 0's render-object records, for the log)
        const double t2 = Ms();
        if (snap) Snap(g2);
        if (headOn) RvSetEyePose(true, &pose[1], tx, ty);
        else if (sep != 0.f) RvSetEyeDelta(true, &eye1);
        diag::CrashSetPhase(3);
        o_Kick();                          // eye 1 (zero delta); Game_FrameUpdate runs the tail for it
        if (sep != 0.f) RvSetEyeDelta(false, nullptr);
        if (headOn) RvSetEyePose(false, nullptr, 0.f, 0.f);
        // the engine's own submit at the end of this Game_FrameUpdate builds eye 1's packet
        EyesPushPacket(eye1Set ? PacketKind::Eye1 : PacketKind::Mono, headOn ? &used : nullptr, k);
        const double t3 = Ms();
        diag::CrashSetPhase(4);            // back in Game_FrameUpdate (its own tail for kick 2)
        g_doubled = d;
        if (snap) {
            Snap(g3);
            LogDiff("r1snap k1", g0, g1);
            LogDiff("r1snap between", g1, g2);
            LogDiff("r1snap k2", g2, g3);
        }
        if (d <= 5 || d % 300 == 0)
            Log("r1: double kick #%llu k1=%.2fms between=%.2fms k2=%.2fms | since last: presents=%llu submits=%llu",
                (unsigned long long)d, t1 - t0, t2 - t1, t3 - t2, (unsigned long long)(p0 - g_lastPresents),
                (unsigned long long)(s0 - g_lastSubmits));
        g_lastPresents = p0;
        g_lastSubmits = s0;
        if (--g_double == 0) {
            diag::CrashSetPhase(0);
            Log("r1: double-kick window over after %llu frames", (unsigned long long)d);
        }
        return;
    }
    if (g_observe.load() > 0) {
        const uint64_t p0 = d3d::PresentCount(), s0 = d3d::MainQueueSubmits(), l0 = d3d::MainQueueLists();
        uint64_t before[kN], after[kN];
        Snap(before);
        const double t0 = Ms();
        EyesPushPacket(PacketKind::Mono);
        o_Kick();
        const double t1 = Ms();
        Snap(after);
        Log("r1observe: kick #%llu %.2fms tid=%lu | since last kick: presents=%llu submits=%llu lists=%llu",
            (unsigned long long)k, t1 - t0, GetCurrentThreadId(), (unsigned long long)(p0 - g_lastPresents),
            (unsigned long long)(s0 - g_lastSubmits), (unsigned long long)l0);
        LogDiff("r1observe globals", before, after);
        g_lastPresents = p0;
        g_lastSubmits = s0;
        --g_observe;
        return;
    }
    EyesPushPacket(PacketKind::Mono);
    o_Kick();
}

// GoW 2018 D-225 (owner 2018: "fire flames at Brok's shop produce light flares that get stretched all over my VR screen"):
// the lens flares are screen-space sprites along the line from a light's projected spot through the screen centre,
// sized for the flat picture - in each eye's ~130 deg view they stretch across the image; VR mods turn them off. STATIC
// (GoWR): PassLensFlare::vfunc_3 0x14056c380 fills the frame's flare count (+0xb778, reset to 0 at its start); the
// visibility job (vfunc_4) and the draw (vfunc_7) run only while it is non-zero. While VR stereo runs the count is set
// to 0 after it: no flares that frame; the flat game keeps them. gowrvr.ini vr_lens_flares 1 = keep them in VR
constexpr HookSite kFlarePrepare{"LensFlarePrepare", 0x14056c380, 6,
    {0x40, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x48, 0x81, 0xec, 0x98, 0x01, 0x00, 0x00, 0x45}};
using PFN_FlarePrepare = void(__fastcall*)(uint8_t* pass, int64_t* p2);
PFN_FlarePrepare o_FlarePrepare = nullptr;
void __fastcall hk_FlarePrepare(uint8_t* pass, int64_t* p2) {
    o_FlarePrepare(pass, p2);
    static const bool keep = config::GetFloat("vr_lens_flares", 0.f) > 0.5f;
    if (keep || !pass || !g_vr.load()) return;
    int* count = (int*)(pass + 0xb778);
    if (*count > 0) {
        static std::atomic<uint64_t> n{0};
        if (n.fetch_add(1) == 0) Log("r1: lens flares off in VR (%d this frame; vr_lens_flares 1 keeps them, D-225)", *count);
        *count = 0;
    }
}

// Playbook 10.6 (every port): the VR panel also stands beside the game's own Options screen when it is opened from the
// MAIN MENU (no pause menu there). STATIC (GoWR, r_ui.wad optionsmenu.lua, Lua 5.2 bytecode disassembled): the Options
// menu's Enter, when OptionsMenu.fromShell, calls game.SendVisualScriptNamedEvent("UI_Hooks_EnterSettingsFromFrontEnd");
// its Exit, fromShell, sends "UI_Hooks_ExitSettingsFromFrontEnd" (after EVT_SHELL_SETTINGS_MENU_CLOSED). The pause menu's
// Options never send them (fromShell false - the pause byte covers that route). The binding is FUN_140afe4d0 (registered
// by FUN_140098483 under the name "SendVisualScriptNamedEvent", 0x141dd9d98); it reads its argument with
// lua_tolstring FUN_1414f10a0(L, 1, nullptr). The hook reads the same argument (read-only for a string) and keeps the
// front-end Options state; the binding then runs as before. The main menu itself is the 2D screen (no player posed:
// kSigNoHero), so the panel stands beside it there as in pause.
constexpr HookSite kVsNamedEvent{"SendVisualScriptNamedEvent", 0x140afe4d0, 10,
    {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7c, 0x24, 0x20, 0x55}};
using PFN_LuaFn = int(__fastcall*)(void* L);
using PFN_ToLString = const char*(__fastcall*)(void* L, int idx, size_t* len);
PFN_LuaFn o_VsNamedEvent = nullptr;
std::atomic<bool> g_frontEndOptions{false};
std::atomic<int> g_frontEndOptionsLoads{0};  // R1LoadsFinished when it opened (a load since = it is closed)
const char* LuaArg1(void* L) {
    __try { return Fn<PFN_ToLString>(0x1414f10a0)(L, 1, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}
// GoWR owner 2026-11-28 ("lets make the settings from main menu shows in 2d and let it show the vr panels settings, so idk
// maybe setup some probe?"; owner log: the Options-from-the-main-menu event never showed): the probe - every distinct
// event name the game's scripts send through SendVisualScriptNamedEvent is logged once (up to 300, "r1: probe: ..."), so
// a log of opening Options at the main menu names what it sends. Beside the two names from optionsmenu.lua, any name with
// "EnterSettings" / "ExitSettings" (any case) opens / closes the main menu's Options the same way.
// gowrvr.ini named_event_probe 0 = no probe lines
bool ContainsNoCase(const char* s, const char* sub) {
    const size_t n = strlen(sub);
    for (; *s; ++s)
        if (_strnicmp(s, sub, n) == 0) return true;
    return false;
}
void ProbeNamedEvent(const char* s) {
    static const bool on = config::GetFloat("named_event_probe", 1.f) > 0.5f;
    if (!on) return;
    static SRWLOCK lock = SRWLOCK_INIT;
    static uint64_t seen[300];
    static int n = 0;
    uint64_t h = 1469598103934665603ull;
    size_t len = 0;
    for (const char* c = s; *c && len < 200; ++c, ++len) h = (h ^ (uint8_t)*c) * 1099511628211ull;
    AcquireSRWLockExclusive(&lock);
    bool fresh = n < 300;
    for (int i = 0; i < n && fresh; ++i)
        if (seen[i] == h) fresh = false;
    if (fresh) seen[n++] = h;
    const int k = n;
    ReleaseSRWLockExclusive(&lock);
    if (fresh) Log("r1: probe: the game's scripts sent the named event '%.*s' (#%d; pause %d, 2D %d)", (int)len, s, k,
                   PauseMenuOpen() ? 1 : 0, R1Flat2DNow() ? 1 : 0);
}
int __fastcall hk_VsNamedEvent(void* L) {
    const char* s = LuaArg1(L);
    if (s) ProbeNamedEvent(s);
    if (s) {
        // GoWR owner 2026-12-09 ("the welcome cards showed up late ... not in main menu"): the main menu is up (its shell loaded)
        AcquireSRWLockExclusive(&g_mainMenuLock);
        const bool up = g_mainMenu.Event(s);
        g_mainMenuOn = g_mainMenu.on;
        ReleaseSRWLockExclusive(&g_mainMenuLock);
        if (up) Log("r1: the main menu is up (UI_Hooks_OnFrontEndShellLoadedEvent) - the welcome windows may show there");
        if (!strcmp(s, "UI_Hooks_EnterSettingsFromFrontEnd") ||
            (ContainsNoCase(s, "EnterSettings") && !PauseMenuOpen())) {
            g_frontEndOptionsLoads = g_loadsFinished.load();
            g_frontEndOptions = true;
            Log("r1: the game's Options opened from the main menu (UI_Hooks_EnterSettingsFromFrontEnd) - the VR panel stands "
                "beside it (playbook 10.6)");
        } else if (!strcmp(s, "UI_Hooks_ExitSettingsFromFrontEnd") || ContainsNoCase(s, "ExitSettings")) {
            g_frontEndOptions = false;
            Log("r1: the game's Options closed at the main menu (UI_Hooks_ExitSettingsFromFrontEnd)");
        }
    }
    return o_VsNamedEvent(L);
}

// Playbook 14.13 point 4 (offline cuff picture) / the Blades pictures, DIAGNOSTIC - only with gowrvr.ini mesh_dump 1 (never
// in a release ini):
// the mesh record -> GPU buffer setup FUN_1405e56f0(record, cpuBlob, buffers, p4) (STATIC: render_scene, the stream /
// index pointers are record offsets + cpuBlob) gets the decoded MG_<name>_0_gpu blob as a CPU pointer while the game
// builds the buffers - the blob is not stored raw in the wad image (tools/re/mesh_gowr.py). On Kratos' first record
// (MESH_heroa00_0 record 0: index offset 15008, 375 vertices, 668 triangles) the blob (7,621,980 bytes, the WTOC entry's
// size) is written to gowrvr_logs\MG_heroa00_0_gpu.bin, and the first 40 records' (cpuBlob, counts) are logged
constexpr HookSite kMeshBuffers{"MeshBuffersFromRecord", 0x1405e56f0, 13,
    {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x48, 0x83, 0xec, 0x78, 0x48, 0x8b, 0x05}};
using PFN_MeshBuffers = uint64_t(__fastcall*)(uint8_t* rec, uint8_t* blob, int64_t* out, int64_t p4);
PFN_MeshBuffers o_MeshBuffers = nullptr;
std::atomic<int> g_meshLogLeft{40};
// GoWR owner 2026-11-28 evening ("do visualisations kratos hands, blades and chains under it WITH THE MODELS"): the models
// come from memory - the MG blob is compressed in the wad (MESH_olympusblade00_0's one record needs 72,976 bytes of
// streams + indices, its MG_olympusblade00_0_gpu entry holds 53,008). With mesh_dump 1 the records the game sets up are
// written to gowrvr_logs\meshdump.bin ("GMD2"), each 'MSH3': u64 record, u64 data, u64 group (the mesh group's buffer
// slots: out - mesh index x 0x40, the same for every record of one MESH), u32 record bytes, u32 data bytes, the record
// (0x90 + its attribute list + stream-offset array), the data [data, data + span) - span = the farthest of the index
// buffer, every stream and the bone buffers (FUN_1405e56f0's own sizes). Data only for skinned records (bone attributes
// 9 / 10), small rigid ones (<= 4096 vertices) and the Blades' (index offset 59920, 2140 vertices, 2176 triangles); at
// most 1 GB. Everything is copied to a private buffer first (a fault skips the record - the file never reads game
// memory). tools/re/meshdump_gowr.py reads it. Diagnostic only: never in a release ini
SRWLOCK g_meshDumpLock = SRWLOCK_INIT;
FILE* g_meshDumpFile = nullptr;
bool g_meshDumpFailed = false;
uint64_t g_meshDumpBytes = 0;
uint8_t* g_meshScratch = nullptr;
constexpr uint32_t kMeshScratch = 33u << 20;
uint32_t g_meshRecs = 0, g_meshRecsData = 0, g_meshSkinned = 0;
struct MeshInfo { uint32_t span = 0, recBytes = 0, nv = 0, ib = 0, np = 0; bool skinned = false; };
// the record's sizes (FUN_1405e56f0: index buffer, streams, bone buffers); SEH: an unreadable record = none
bool MeshInfoSeh(const uint8_t* rec, MeshInfo* mi) {
    __try {
        mi->ib = *(const uint32_t*)(rec + 0x30);
        mi->nv = *(const uint32_t*)(rec + 0x44);
        mi->np = *(const uint32_t*)(rec + 0x48);
        const uint32_t isz = rec[0x81], per = (0xfc3333u >> ((rec[0x83] & 7) << 2)) & 0xf;
        const uint32_t a60 = *(const uint32_t*)(rec + 0x60), a64 = *(const uint32_t*)(rec + 0x64);
        const uint32_t nAttr = (uint32_t)rec[0x84] + rec[0x85], ns = rec[0x80];
        uint64_t rb = 0x90;
        if (a60 + 8ull * nAttr > rb) rb = a60 + 8ull * nAttr;
        if (a64 + 4ull * (ns + 1) > rb) rb = a64 + 4ull * (ns + 1);
        mi->recBytes = rb > 4096 ? 0 : (uint32_t)rb;
        uint64_t span = (uint64_t)mi->ib + (uint64_t)isz * per * mi->np;
        uint32_t streamBytes[16] = {};
        const uint8_t* at = rec + a60;
        for (uint32_t i = 0; i < rec[0x84]; ++i, at += 8) {
            const uint8_t usage = at[0], fmt = at[1], comps = at[2], stream = at[4];
            const uint32_t sz = fmt == 0 || fmt == 2 || fmt == 3 ? 4 : fmt == 1 || (fmt >= 4 && fmt <= 7) ? 2 : 1;
            if (stream < 16) streamBytes[stream] += comps * sz;
            if (usage == 9 || usage == 10) mi->skinned = true;
        }
        for (uint32_t i = 0; i < rec[0x85]; ++i, at += 8)
            if (at[0] == 9 || at[0] == 10) mi->skinned = true;
        const uint32_t* so = (const uint32_t*)(rec + a64);
        uint32_t used = 0;
        for (int s = 0; s < 15 && used < ns; ++s) {
            if (!streamBytes[s]) continue;
            const uint64_t e = (uint64_t)so[used] + (uint64_t)streamBytes[s] * mi->nv;
            if (e > span) span = e;
            ++used;
        }
        if (rec[0x82] && rec[0x85] && used < ns) {  // (the interleaved stream after the separate ones)
            const uint64_t e = (uint64_t)so[used] + (uint64_t)rec[0x82] * mi->nv;
            if (e > span) span = e;
        }
        if (const uint16_t nb = *(const uint16_t*)(rec + 0x52)) {  // bone buffers (+0x34, sizes +0x58 / +0x59 per bone)
            const uint64_t o = *(const uint32_t*)(rec + 0x34);
            const uint64_t e1 = o + (uint64_t)rec[0x58] * nb;
            const uint64_t e2 = ((o + 0xf + (uint64_t)rec[0x58] * nb) & ~0xfull) + (uint64_t)rec[0x59] * nb;
            if (e1 > span) span = e1;
            if (e2 > span) span = e2;
        }
        mi->span = span > (32u << 20) ? 0 : (uint32_t)span;
        return mi->recBytes != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool MeshCopySeh(uint8_t* dst, const uint8_t* src, uint32_t n) {
    __try {
        memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool MeshDumpOpen() {
    if (g_meshDumpFile) return true;
    if (g_meshDumpFailed) return false;
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    *wcsrchr(path, L'\\') = 0;
    wcscat_s(path, L"\\gowrvr_logs\\meshdump.bin");
    g_meshScratch = (uint8_t*)VirtualAlloc(nullptr, kMeshScratch, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_meshScratch || _wfopen_s(&g_meshDumpFile, path, L"wb") || !g_meshDumpFile) {
        g_meshDumpFailed = true;
        return false;
    }
    const uint32_t hdr[2] = {0x32444d47u /* "GMD2" */, 2u};
    fwrite(hdr, sizeof(hdr), 1, g_meshDumpFile);
    g_meshDumpBytes = sizeof(hdr);
    Log("meshdump: writing gowrvr_logs\\meshdump.bin (mesh_dump 1: skinned / small meshes and the Blades' with their data)");
    return true;
}
// under g_meshDumpLock; reads game memory only through MeshInfoSeh / MeshCopySeh
void MeshDumpWrite(uint8_t* rec, uint8_t* blob, int64_t* out) {
    ++g_meshRecs;
    if (g_meshDumpBytes > (1ull << 30) || !MeshDumpOpen()) return;
    MeshInfo mi;
    if (!MeshInfoSeh(rec, &mi) || !MeshCopySeh(g_meshScratch, rec, mi.recBytes)) return;
    const bool blade = mi.ib == 59920 && mi.nv == 2140 && mi.np == 2176;
    const bool want = mi.span && blob && mi.span + mi.recBytes <= kMeshScratch && (mi.skinned || mi.nv <= 4096 || blade);
    uint32_t dataBytes = 0;
    if (want && MeshCopySeh(g_meshScratch + mi.recBytes, blob, mi.span)) dataBytes = mi.span;
    const uint16_t meshIndex = *(const uint16_t*)(g_meshScratch + 0x50);
    const uint64_t a[3] = {(uint64_t)rec, (uint64_t)blob, (uint64_t)out - (uint64_t)meshIndex * 0x40};
    const uint32_t u[2] = {mi.recBytes, dataBytes};
    const uint32_t magic = 0x3348534du;  // "MSH3"
    fwrite(&magic, 4, 1, g_meshDumpFile);
    fwrite(a, sizeof(a), 1, g_meshDumpFile);
    fwrite(u, sizeof(u), 1, g_meshDumpFile);
    fwrite(g_meshScratch, 1, (size_t)mi.recBytes + dataBytes, g_meshDumpFile);
    g_meshDumpBytes += 4 + sizeof(a) + sizeof(u) + (uint64_t)mi.recBytes + dataBytes;
    if (dataBytes) ++g_meshRecsData;
    if (dataBytes && mi.skinned) ++g_meshSkinned;
    if (blade || g_meshRecs % 4000 == 0) {
        fflush(g_meshDumpFile);
        Log("meshdump: %s%u records so far, %u with data (%u skinned), %.1f MB", blade ? "the Blades' mesh record written - " : "",
            g_meshRecs, g_meshRecsData, g_meshSkinned, g_meshDumpBytes / 1048576.0);
    }
}
bool MeshDumpSeh(uint8_t* rec, uint8_t* blob, int64_t* out) {
    __try {
        const uint32_t ib = *(uint32_t*)(rec + 0x30), nv = *(uint32_t*)(rec + 0x44), np = *(uint32_t*)(rec + 0x48);
        if (g_meshLogLeft.load() > 0) {
            --g_meshLogLeft;
            Log("meshdump: record %p blob %p | index offset %u, base %u, vertices %u, triangles %u, mesh %u", (void*)rec,
                (void*)blob, ib, *(uint32_t*)(rec + 0x40), nv, np, (unsigned)*(uint16_t*)(rec + 0x50));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("meshdump: unreadable record / blob");
        return false;
    }
    AcquireSRWLockExclusive(&g_meshDumpLock);
    MeshDumpWrite(rec, blob, out);
    ReleaseSRWLockExclusive(&g_meshDumpLock);
    return true;
}
uint64_t __fastcall hk_MeshBuffers(uint8_t* rec, uint8_t* blob, int64_t* out, int64_t p4) {
    if (rec && blob) {
        GOWVR_PERF(kMeshBuf);
        MeshDumpSeh(rec, blob, out);
    }
    return o_MeshBuffers(rec, blob, out, p4);
}

}  // namespace

bool R1MainMenu() { return g_mainMenuOn.load(std::memory_order_relaxed); }
bool FrontEndOptionsOpen() {
    if (!g_frontEndOptions.load()) return false;
    if (g_loadsFinished.load() != g_frontEndOptionsLoads.load()) {  // a load finished since: the main menu is gone
        g_frontEndOptions = false;
        return false;
    }
    return true;
}

bool R1Install() {
    static bool done = false;
    if (done) return true;
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    done = DetourInstall(kFrameGraphKick, (void*)&hk_Kick, (void**)&o_Kick);
    Log("r1: lens flare hook %s (D-225: off in VR)", DetourInstall(kFlarePrepare, (void*)&hk_FlarePrepare, (void**)&o_FlarePrepare)
                                                        ? "installed" : "FAILED");
    Log("r1: Options-from-the-main-menu hook %s (playbook 10.6: the VR panel beside the game's Options there)",
        DetourInstall(kVsNamedEvent, (void*)&hk_VsNamedEvent, (void**)&o_VsNamedEvent) ? "installed" : "FAILED");
    if (config::GetFloat("mesh_dump", 0.f) > 0.5f)  // playbook 14.13 point 4 diagnostic (off by default)
        Log("r1: mesh dump hook %s (gowrvr.ini mesh_dump 1)",
            DetourInstall(kMeshBuffers, (void*)&hk_MeshBuffers, (void**)&o_MeshBuffers) ? "installed" : "FAILED");
    g_selectorPatched = PatchSelector();
    d3d::SetEclObserver(&ClassifySubmit);
    d3d::SetPresentHandler(&EyesOnPresent);
    vr::XrSetRecenterCallback(&HeadcamRecenter);
    Log("r1: FrameGraph_BuildAndKick hook %s; chunk-context selector 0x140367720 %s", done ? "installed" : "FAILED",
        g_selectorPatched ? "patched (g_ctxSet)" : "NOT patched (bytes differ) - submit/eye-1 set bits disabled");
    return done;
}

void R1Observe(int frames) {
    g_lastPresents = d3d::PresentCount();
    g_lastSubmits = d3d::MainQueueSubmits();
    g_observe = frames;
    Log("r1: observing %d kicks", frames);
}

void R1Double(int frames, unsigned mask) {
    g_mask = mask;
    g_doubled = 0;
    g_lastPresents = d3d::PresentCount();
    g_lastSubmits = d3d::MainQueueSubmits();
    g_double = frames;
    Log("r1: zero-delta double kick for %d frames, between-eyes mask=0x%x (1 tail, 2 frame end, 4 queue+alloc reset, "
        "8 queue count + prep index, 10 render begin, 20 submit eye 0, 40 main contexts begin, 80 eye-1 context set); "
        "main thread=%lu", frames, mask, g_mainTid.load());
}

uint64_t R1Kicks() { return g_kicks.load(); }

int R1ListSet(const void* list) {
    if (g_nSetLists.load() == 0) BuildSetLists();
    const int m = g_nSetLists.load();
    for (int k = 0; k < m; ++k)
        if (g_setLists[k].list == list) return g_setLists[k].set;
    return -1;
}

int R1CtxSet() { return g_ctxSet; }
bool R1Doubling() { return g_double.load() > 0; }

void R1Vr(bool on) {
    if (on) {
        g_mask = 0xfb;
        HeadcamRecenter();
        g_vr = true;
        g_double = 0x7fffffff;
    } else {
        g_vr = false;
        g_double = 0;
        RvSetEyePose(false, nullptr, 0.f, 0.f);
        RvSetViewCenter(false, nullptr, 0.f, 0.f);
        RvUiActive(false);
    }
    Log("r1: VR stereo %s", on ? "on (continuous double kick, head-tracked eyes, mask 0xfb)" : "off");
}

bool R1VrOn() { return g_vr.load(); }

int R1AfrEye() { return g_afrEye.load(); }
bool R1MonoNow() { return g_monoNow.load(); }
bool R1Flat2DNow() { return g_flat2DNow.load(); }
int R1LoadsFinished() { return g_loadsFinished.load(); }

bool PauseMenuOpen() {
    __try { return *(volatile uint8_t*)(((uint8_t*)GameVa(0x1439bfe27))) != 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

void R1Screen2D(int mode) {
    g_screen2d = mode;
    Log("r1: 2D screens %s", mode == 0 ? "off" : mode == 2 ? "forced" : "auto (pause menu / loading)");
}

void R1Eyes(float sep) {
    g_eyeSep = sep;
    Log("r1: eye separation %.4f m (double frames: eye 0 at -%.4f, eye 1 at +%.4f along camera right)", sep, 0.5f * sep,
        0.5f * sep);
}

}  // namespace gowvr::stereo
