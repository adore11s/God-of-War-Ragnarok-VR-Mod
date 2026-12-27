// GoWR camera-delivery seam: see rvseam.h. Offsets: reverse_engineering/docs/VR_SEAMS.md (view layout LIVE-in 2026-10-06:
// +0x10 world->view, +0x50 view*proj, +0x90 view*proj*viewport, +0xd0 projection, +0x150 camera->world, +0x1d0
// viewport - the GoW 2018 layout).
#include "rvseam.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/perf.h"
#include "../core/log.h"
#include "../core/vec3.h"
#include "r1gowr.h"
#include "../fp/drawplan.h"
#include "../fp/scenerules.h"
#include "../input/vpad_gowr.h"
#include "../input/vrmap_gowr.h"
#include "../fp/fp_gowr.h"
#include "../vr/xr.h"
#include "hud12.h"
#include "compasshead.h"
#include "sleyes.h"
#include "mvfix12.h"
#include "warp12.h"
#include "../diag/shot.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gowvr::stereo {
namespace {
// Atreus' drawn bow aims (BowAimOverride): the arrow's line, world
SRWLOCK g_bowAimLock = SRWLOCK_INIT;
bool g_bowAimOn = false;
float g_bowAimDir[3] = {0.f, 0.f, 1.f};
ULONGLONG g_bowAimAt = 0;

// tools/re/hookgen.py 0x1404e87b0: mov rax,rsp; mov [rax+0x10],rbx (7 bytes stolen)
constexpr HookSite kRenderViewBuild{"RenderViewBuild", 0x1404e87b0, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x20, 0x55, 0x57, 0x41, 0x54, 0x41}};
// tools/re/hookgen.py 0x140540da0: mov rax,rsp; mov [rax+8],rbx (7 bytes stolen)
constexpr HookSite kViewUpdate{"ViewUpdate", 0x140540da0, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57}};
constexpr uint64_t kMainRenderView = 0x1439c01b0;  // g_mainRenderView (0x510 bytes)
constexpr uint64_t kViews = 0x144032280;           // g_views[4]
constexpr size_t kViewBytes = 0x350;                // views are 0x350 apart (0x143da7450 / 0x143da77a0)

using PFN_RVBuild = void(__fastcall*)(uint8_t* rv, int kind, uint8_t* view, uint64_t mask);
PFN_RVBuild o_RVBuild = nullptr;
using PFN_ViewUpdate = void(__fastcall*)(uint8_t* view);
PFN_ViewUpdate o_ViewUpdate = nullptr;
uint8_t* g_base = nullptr;
template <class T> T* At(uint64_t va) { return (T*)(((uint8_t*)GameVa(va))); }

Mat4 Load(const void* p) { Mat4 m; memcpy(&m, p, sizeof(m)); return m; }
void Store(void* p, const Mat4& m) { memcpy(p, &m, sizeof(m)); }

// Mutates a (cam->world C, view*proj VP) pair consistently: P = C*VP, C' = D*C, VP' = inv(C')*P (gowvr Apply).
void Apply(uint8_t* v, const Mat4& delta) {
    Mat4 C = Load(v + 0x150), VP = Load(v + 0x50);
    Mat4 P = Mul(C, VP);
    Mat4 C2 = Mul(delta, C);
    Mat4 V2 = RigidInverse(C2);
    Mat4 VP2 = Mul(V2, P);
    Store(v + 0x150, C2);
    Store(v + 0x50, VP2);
    Store(v + 0x10, V2);
    Store(v + 0x90, Mul(VP2, Load(v + 0x1d0)));
}

// Camera->world with pitch and roll removed (world up +Y): the head supplies them (gowvr mutate.cpp Level).
Mat4 Level(const Mat4& c) {
    float bx = c.m[2][0], bz = c.m[2][2];  // back axis projected on the horizontal plane
    float n = sqrtf(bx * bx + bz * bz);
    if (n < 1e-4f) return c;
    bx /= n; bz /= n;
    Mat4 r = c;
    r.m[2][0] = bx; r.m[2][1] = 0.f; r.m[2][2] = bz;
    r.m[1][0] = 0.f; r.m[1][1] = 1.f; r.m[1][2] = 0.f;
    r.m[0][0] = bz; r.m[0][1] = 0.f; r.m[0][2] = -bx;  // X = Y x Z
    return r;
}

// Rewrites every projection-derived field of a view copy for a symmetric frustum (tanX, tanY), keeping near/far and the
// reverse-Z terms (gowvr OverrideProjection). GoWR layout (LIVE dump of view 0, 2026-10-09): +0x10 view, +0x50 view*proj,
// +0x90 view*proj*viewport, +0xd0 proj (P00 = 1/tanX, P11 = 1/tanY), +0x110 proj*viewport, +0x190 inverse proj (tanX,
// tanY on the diagonal), +0x1d0 viewport, +0x290 tanX, tanY, -near/far, -near, +0x2a0 / +0x2b0 side-plane normals
// (-k, 0, -tanX*k) / (0, -k, -tanY*k) with k = 1/sqrt(1 + tanX^2) (the 2018 formula), +0x2c0 tanX, tanY, -near, -far.
void OverrideProjection(uint8_t* v, float tx, float ty) {
    float* P = (float*)(v + 0xd0);
    P[0] = 1.f / tx;
    P[5] = 1.f / ty;
    float* Pi = (float*)(v + 0x190);
    Pi[0] = tx;
    Pi[5] = ty;
    const Mat4 vp = Load(v + 0x1d0);
    Store(v + 0x110, Mul(Load(v + 0xd0), vp));
    const Mat4 VP = Mul(Load(v + 0x10), Load(v + 0xd0));
    Store(v + 0x50, VP);
    Store(v + 0x90, Mul(VP, vp));
    float* t = (float*)(v + 0x290);
    t[0] = tx;
    t[1] = ty;
    const float k = 1.f / sqrtf(1.f + tx * tx);
    float* nx = (float*)(v + 0x2a0);
    nx[0] = -k; nx[1] = 0.f; nx[2] = -tx * k;
    float* ny = (float*)(v + 0x2b0);
    ny[0] = 0.f; ny[1] = -k; ny[2] = -ty * k;
    float* t2 = (float*)(v + 0x2c0);
    t2[0] = tx;
    t2[1] = ty;
}

alignas(16) uint8_t g_copy[kViewBytes];
std::atomic<int> g_mutFrames{0};
float g_mutYaw = 0.f, g_mutOff = 0.f;
uint64_t g_mutApplied = 0;
std::atomic<bool> g_eyeOn{false};
Mat4 g_eyeDelta{};
// head-tracked eye (RvSetEyePose): C' = E_eye * Level(C), frustum tangents (0 = the game's projection)
std::atomic<bool> g_poseOn{false};
Mat4 g_eyePose{};
float g_poseTan[2] = {0.f, 0.f};
bool g_poseLevel = true;
std::atomic<uint64_t> g_poseBuilds{0};
std::atomic<int> g_camLog{0};

// Freeze (diagnostic, menu scenes): the camera matrices of view 0 (+0x10 .. +0x2c0) captured at the first update after
// `freeze on` are written back after every View_Update, so stills are comparable (the title scene cuts between shots).
std::atomic<int> g_freeze{0};  // 0 off, 1 capture next, 2 frozen
alignas(16) uint8_t g_frozen[0x2c0 - 0x10];

// D-009 (GoW 2018): culling / shadow fits / secondary views may be derived from view 0 before the kick; with VR the
// head-centred camera (eye midpoint, VR frustum) is written into view 0 after its View_Update so they follow the head.
// The game's own camera is kept (g_viewOrig) as the base of the per-eye RenderView builds. GoWR: view 0 == view 1 is
// also the gameplay view (switch `viewhead`).
std::atomic<bool> g_viewHead{false};
// first person (fp_gowr): the eyes' base instead of Level(game camera) - set per frame on the game thread
std::atomic<bool> g_baseOn{false};
Mat4 g_baseOverride{};
// the game's own camera of this frame (view 0 cam->world before any write of ours), for first person
Mat4 g_gameCam{};
std::atomic<bool> g_gameCamValid{false};
std::atomic<bool> g_centerOn{false};
Mat4 g_center{};
SRWLOCK g_headLock = SRWLOCK_INIT;
Mat4 g_headCam{};
ULONGLONG g_headAt = 0;
float g_centerTan[2] = {0.f, 0.f};
alignas(16) uint8_t g_viewOrig[kViewBytes];
bool g_viewWritten = false;  // view 0 holds our camera this frame (main thread)
uint64_t g_viewWrites = 0;

// D-083 (GoW 2018): the UI (HUD, prompts, menus) is drawn with the orthographic 2D views g_views[2] / [3] (LIVE dump
// 2026-10-10: P00 = 1/17.01, P11 = 1/9 = UI units +-17.01 x +-9, camera at z 30). In stereo frames their clip x / y is
// scaled about the centre so the UI sits in the middle of the wide eye view: projection columns 0 / 1 (x s), inverse
// projection rows 0 / 1 (/ s), view*proj, proj*viewport and view*proj*viewport rebuilt. Trade-off: markers placed over 3D
// points (prompts, enemy bars) move toward the centre too.
std::atomic<float> g_uiScale{1.f};
std::atomic<bool> g_uiActive{false};
uint64_t g_uiScaled = 0;
// GoWR owner (2026-10-20, "make all HUD UI smaller, like 0.5"): half the 0.35 of D-083 / D-094b -> ui_scale 0.18, and
// live - gowrvr.ini ui_scale is read again every second (the `uiscale` command writes it), so it can be tuned in the
// headset.
// GoW 2018 mutate.cpp UiScaleView, the sizes per mode (D-102: "make the aiming icon bigger in F3 and F1 mode"; D-103: also
// while aiming in third person, the left trigger / the pad's aim held and 400 ms after; D-257: the shop's UI keeps its
// own size). 2018's numbers relative to its third-person size (ui_scale 0.35 x ui_size 0.75): first person 0.5 x 0.75
// = x 1.43, the shop 0.35 = x 1.33. GoWR keeps the owner's 0.18 as the third-person size and derives the other two from
// it - gowrvr.ini ui_scale_fp / ui_scale_shop (0 = derived from ui_scale) set them on their own, read live
float UiScaleNow() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<float> sFp{0.f}, sShop{0.f};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        const float s = config::GetFloat("ui_scale", 0.18f);
        if (s > 0.05f && s <= 1.f && fabsf(s - g_uiScale.load()) > 1e-4f) {
            g_uiScale = s;
            Log("rvseam: UI scale %.2f (gowrvr.ini ui_scale, stereo frames)", s);
        }
        const float f = config::GetFloat("ui_scale_fp", 0.f), h = config::GetFloat("ui_scale_shop", 0.f);
        // GoW 2018 D-326 (v0.3.0, owner 2018: "the HUD in first person a little smaller"): 2018's ui_scale_fp 0.5 -> 0.42,
        // so the first-person ratio is 0.42 / 0.35 = x 1.2 (was x 1.43). D-335 (v0.3.0.1, owner 2018: "make the shop UI 10
        // percent smaller", then "10 percent smaller again"): the shop's size x ui_size_shop (0.81 = 0.9 x 0.9), the
        // hacksilver and the other money counters included
        static const float shopMul = [] { const float m = config::GetFloat("ui_size_shop", 0.81f); return m > 0.1f && m <= 2.f ? m : 1.f; }();
        sFp = f > 0.05f && f <= 1.f ? f : fminf(g_uiScale.load() * (0.42f / 0.35f), 1.f);
        sShop = h > 0.05f && h <= 1.f ? h * shopMul : fminf(g_uiScale.load() / 0.75f * shopMul, 1.f);
    }
    static ULONGLONG aimSeen = 0;
    {
        const vr::InputSnapshot in = vr::XrInput();
        if ((in.focused && in.hand[0].active && in.hand[0].trigger > 0.25f && input::LeftTriggerIsAim()) || input::PlayerAimInput())
            aimSeen = now;
    }
    const bool aiming = aimSeen && now - aimSeen < 400;
    const int fpm = fp::FpMode();
    const int mode = fp::InShop() ? 2 : (fpm == 1 || fpm == 3 || aiming) ? 1 : 0;
    static int lastMode = -1;
    static int modeLogs = 0;
    // GoW 2018 D-285 (Steam Link: "the UI is tiny"; a share of the rendered frustum, tuned on the PS VR2's 133 deg, covers about
    // half the angle on a 100 deg headset): x ui_ref_tan (2.3) / the rendered tanX, 0.5 .. 2.5, at most 0.95 of the frustum =
    // the same angle on every headset; PS VR2 x 1.00. gowrvr.ini ui_same_angle 0 = a share of the frustum, as before
    float fit = 1.f;
    {
        static const float ref = config::GetFloat("ui_ref_tan", 2.3f);
        static const bool same = config::GetFloat("ui_same_angle", 1.f) > 0.5f;
        const float tx = g_poseTan[0];
        if (same && tx > 0.1f && ref > 0.1f) fit = fminf(fmaxf(ref / tx, 0.5f), 2.5f);
        static float told = 0.f;
        if (fabsf(fit - told) > 0.01f) {
            told = fit;
            Log("rvseam: HUD x %.2f (the rendered tanX %.2f, the same angle on every headset; D-285)", fit, tx);
        }
    }
    const float out = fminf((mode == 2 ? sShop.load() : mode == 1 ? sFp.load() : g_uiScale.load()) * fit, 0.95f);
    if (mode != lastMode) {
        lastMode = mode;
        if (modeLogs++ < 20)
            Log("rvseam: UI scale %.2f (%s)", out, mode == 2 ? "the shop" : mode == 1 ? "first person / aiming" : "third person");
    }
    return out;
}

// GoW 2018 mutate.cpp UiVerticalFix: the game lays its 2D UI out in square pixels of its frame, but each eye frame holds
// the eye frustum (tanX x tanY), so in the headset the UI is stretched vertically by (tanY / tanX) x (its width / height)
// (2018 LIVE: PSVR2 1.26, Quest 3 1.66 - a tester: "the apple of Idun pickup stretched the whole screen"; with the square
// picture PSVR2 0.70 - owner: "the HUD is a bit squashed on the y axis"). The UI's vertical scale is divided by it.
// gowrvr.ini ui_aspect_fix 0 = off
float UiVerticalFix(float uiAspect) {
    static const bool on = config::GetFloat("ui_aspect_fix", 1.f) > 0.5f;
    if (!on || uiAspect <= 0.f || g_centerTan[0] <= 0.f || g_centerTan[1] <= 0.f) return 1.f;
    const float stretch = g_centerTan[1] / g_centerTan[0] * uiAspect;
    return fminf(fmaxf(1.f / stretch, 0.3f), 3.f);
}
void ScaleUiView(uint8_t* v, float s) {
    float* P = (float*)(v + 0xd0);
    // (the orthographic P gives the UI's width / height: P11 / P00)
    const float sy = s * UiVerticalFix(fabsf(P[0]) > 1e-9f ? fabsf(P[5] / P[0]) : 0.f);
    static float loggedSy = 0.f;
    if (fabsf(sy / s - loggedSy) > 0.01f) {
        loggedSy = sy / s;
        Log("rvseam: UI vertical scale x%.2f against the eye frustum's stretch (ui_aspect_fix)", loggedSy);
    }
    for (int r = 0; r < 4; ++r) { P[r * 4 + 0] *= s; P[r * 4 + 1] *= sy; }
    float* Pi = (float*)(v + 0x190);
    for (int c = 0; c < 4; ++c) { Pi[0 * 4 + c] /= s; Pi[1 * 4 + c] /= sy; }
    const Mat4 vp = Load(v + 0x1d0);
    Store(v + 0x110, Mul(Load(v + 0xd0), vp));
    const Mat4 VP = Mul(Load(v + 0x10), Load(v + 0xd0));
    Store(v + 0x50, VP);
    Store(v + 0x90, Mul(VP, vp));
    float* ext = (float*)(v + 0x290);  // ortho half extents (17.01, 9): the RenderView builder reads these
    ext[0] /= s;
    ext[1] /= sy;
}

// diagnostic `camoff right up back` (metres, camera space; back < 0 = forward): view 0's camera moved after every
// View_Update (the flat game: does the game hide Kratos when the camera is inside him? owner: "when I look down my
// whole body disappears, not the shield - like a line I cross")
float g_camOff[3] = {0.f, 0.f, 0.f};
std::atomic<float> g_gameNear{0.f};  // view 0's near plane as the game set it (+0x2c8, stored negated)

// GoW 2018 mutate.cpp CombatHudTick (D-102 / D-218 / D-262; owner 2018: "in F1 hide the health / Spartan Rage / runic
// bars so they only show on some action"): the game's own HUD option Combat HUD ("Display Kratos and Atreus combat
// information"). STATIC (GoWR decompile): Lua SetUserCombatHUDSetting FUN_140b4dc90 -> byte 0x1424c4267 (2018
// 0x141078feb; 0 Off, 1 On, 2 Touch); FUN_140902d00 shows the bars when it is 1, or 2 with the touch timer 0x14256e3ec
// (2018 0x141079150) < 3.5 s. Entering F1 sets f1_combat_hud (2 Touch: hidden until called; -1 leaves the game's
// setting); leaving F1 puts the player's own value back (kept in gowrvr.ini combat_hud_restore). D-218: the left hand
// held at the head shows them; D-262: in the PlayStation pad mode as a finger on the virtual touchpad (vpad_gowr), so the
// game calls the bars up its own way; when the hand comes down the timer is put at 3.45 s, so they go at once. Only in
// first person (F1 / F3); on a 2D screen (pause menu, loading) the byte is the player's own setting even in F1
// D-262 for GoWR (GoWR owner 2026-10-22: "the shortcut for reaching left head doesn't show anything"; owner log: "Combat
// HUD shown (On) (setting 2 kept underneath)" at every peek, nothing on screen). STATIC (the HUD's touch tick around
// 0x1408fe232): the bars come and go by UI events - EVT_TOUCH_STARTED when a touch begins (FUN_1403ae4a0, the input
// manager's "touchpad touched", true: the touch timer 0x14256e3ec set to 0) and EVT_TOUCH_ENDED when the timer passes
// 3.5 s. Writing the setting byte tells the UI nothing, so the byte 1 showed nothing; and without libScePad (no
// PlayStation pad reaches the game) the virtual touchpad (vpad_gowr) cannot touch either. Now the HUD tick's own call of
// that query is answered "touched" while the left hand is at the head: the game calls the bars up its own way in every
// pad mode. GoWR owner 2026-10-26 ("the health bar doesn't show up when I hover my left hand over my head"; owner log:
// the tick's query answered "touched", no bars): the HUD's script asks the pad itself - the Lua binding
// FingerOnTouchpad (FUN_140dab8c0) is the query's other caller (0x140dab8d7), and 2018's virtual finger on the touchpad
// answered both. That call is answered "touched" too while the hand is at the head. gowrvr.ini hud_peek_touch 0 = off
constexpr HookSite kHudTouchCall{"HudTouchQuery", 0x1408fe232, 5,
    {0xe8, 0x69, 0x02, 0xab, 0xff, 0x84, 0xc0, 0x74, 0x27, 0x44, 0x38, 0x35, 0xe5, 0x1b, 0x0c, 0x03}};
constexpr HookSite kLuaTouchCall{"LuaFingerOnTouchpad", 0x140dab8d7, 5,
    {0xe8, 0xc4, 0x2b, 0x60, 0xff, 0x0f, 0xb6, 0xd0, 0x48, 0x8b, 0xcb, 0xe8, 0xc9, 0x3f, 0x74, 0x00}};
constexpr uint64_t kTouchQuery = 0x1403ae4a0;
using PFN_TouchQuery = uint64_t(__fastcall*)(int* pad);
std::atomic<bool> g_touchHook{false}, g_peekTouch{false};
std::atomic<uint32_t> g_peekTouchAnswers{0};
// GoWR owner 2026-10-26 (the peek: "the health bar doesn't show up"; owner log of the 22:05 build: the game draws its HUD
// in F1 - ~30 UI draws a frame, all into the HUD layer - the same count while peeking: the touch changed nothing).
// STATIC (the UI scripts, r_ui.wad: LZ4 blocks of Lua 5.2 bytecode, disassembled): Ragnarok's HUD option value 2 is
// not 2018's Touch but Immersive (hudconsts.lua DisplayConsts: Normal 0, Hidden 1, Immersive 2, Custom 3; settingsmenu
// compares GetUserCombatHUDSetting() with it and offers SelectImmersiveSwipe). mainhud.lua shows the combat HUD from a
// priority list (TouchPad, TempShow, Blocking, Status Effect, In Combat, Attacking, Low Health, HUD Display Setting ...);
// no script listens to EVT_TOUCH_STARTED. In Immersive the bars come up on the game's touchpad SWIPE: the touch tick
// FUN_1408fdfd0 turns a swipe mapped to ImmersiveHUD into the script event "ImmersiveHUD" (FUN_1403ef4e0), and
// mainhud's handler (line 1236) toggles its TouchPad item - on, or off when it was on / in a world pause / a cinematic.
// Now the peek is that swipe: with the setting Immersive the event goes out once when the hand comes up and once more
// when it comes down (only if the peek turned it on), from inside the touch tick - where the game sends it itself
std::atomic<int> g_swipeReq{0};  // 1 = send now (show), 2 = send now (hide)
std::atomic<bool> g_swipeOn{false};
std::atomic<uint32_t> g_swipesSent{0};
void SendImmersiveSwipe(const char* why) {
    using PFN_ScriptEvent = void(__fastcall*)(const char* name);
    __try {
        ((PFN_ScriptEvent)GameVa(0x1403ef4e0ull))("ImmersiveHUD");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("hud: the touchpad swipe event faulted - left");
        return;
    }
    if (g_swipesSent.fetch_add(1) < 12) Log("hud: the game's touchpad swipe \"ImmersiveHUD\" sent - %s", why);
}
uint64_t __fastcall hk_TouchQuery(int* pad) {
    if (const int req = g_swipeReq.exchange(0)) SendImmersiveSwipe(req == 1 ? "combat HUD up (the peek)" : "combat HUD down");
    const uint64_t r = ((PFN_TouchQuery)GameVa(kTouchQuery))(pad);
    if (!g_peekTouch.load(std::memory_order_relaxed)) return r;
    if (g_peekTouchAnswers.fetch_add(1) == 0)
        Log("hud: the game's touch query answered \"touched\" while the left hand is at the head (D-262)");
    return (r & ~0xffull) | 1u;
}
std::atomic<uint32_t> g_luaTouchAnswers{0}, g_luaTouchCalls{0};
uint64_t __fastcall hk_LuaTouchQuery(int* pad) {
    const uint64_t r = ((PFN_TouchQuery)GameVa(kTouchQuery))(pad);
    g_luaTouchCalls.fetch_add(1, std::memory_order_relaxed);  // (does the HUD script ask the pad at all? the peek log)
    if (!g_peekTouch.load(std::memory_order_relaxed)) return r;
    if (g_luaTouchAnswers.fetch_add(1) == 0)
        Log("hud: the HUD script's FingerOnTouchpad answered \"touched\" while the left hand is at the head (D-262)");
    return (r & ~0xffull) | 1u;
}

// GoWR owner 2026-12-09 ("make compass work for first person and third person, based off where i look with my head it will
// show in the compass ui"): the HUD compass' layout FUN_140b002f0 takes its heading from the game camera's matrix - its
// `call FUN_140503d10` (lea rax, [rcx + 0xec0]; ret) on DAT_144025928 at 0x140b00407 (stereo/compasshead.h: the decompile).
// That one call returns the head camera instead (view 0 of this frame, RvHeadCamera - in first person the view at Kratos' /
// Atreus' eyes, in third person the game's camera with the head's look around it), kept level, at the head's place: the bar
// and its markers turn with the head. Every other reader of the camera keeps the game's. No fresh head camera (a 2D screen,
// the flat game) = the game's. gowrvr.ini compass_head 0 = the game camera's (read live)
// tools/re (raw_disasm): e8 04 39 a0 ff = call 0x140503d10; then movups xmm0, [rax]; movaps [rbp+0x20], xmm0; movups xmm1, [rax+0x10]
constexpr HookSite kCompassCamCall{"CompassCameraCall", 0x140b00407, 5,
    {0xe8, 0x04, 0x39, 0xa0, 0xff, 0x0f, 0x10, 0x00, 0x0f, 0x29, 0x45, 0x20, 0x0f, 0x10, 0x48, 0x10}};
constexpr uint64_t kCameraMatrix = 0x140503d10;
using PFN_CameraMatrix = float*(__fastcall*)(uint8_t* cam);
alignas(16) float g_compassMat[16];  // (the layout copies it at once, on the game thread that asked)
std::atomic<bool> g_compassHook{false};
std::atomic<uint32_t> g_compassHead{0}, g_compassGame{0};
float* __fastcall hk_CompassCamera(uint8_t* cam) {
    float* m = ((PFN_CameraMatrix)GameVa(kCameraMatrix))(cam);
    static ULONGLONG readAt = 0;
    static bool on = true;
    if (const ULONGLONG t = GetTickCount64(); !readAt || t - readAt > 1000) {
        readAt = t;
        const bool was = on;
        on = config::GetFloat("compass_head", 1.f) > 0.5f;
        if (was != on) Log("compass: %s (compass_head)", on ? "follows the head" : "the game camera's again");
    }
    Mat4 h;
    float game[16];
    if (!on || !m || !RvHeadCamera(&h)) {
        g_compassGame.fetch_add(1, std::memory_order_relaxed);
        return m;
    }
    __try {
        memcpy(game, m, sizeof(game));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return m;
    }
    if (!CompassHeadMatrix(game, &h.m[0][0], g_compassMat)) {
        g_compassGame.fetch_add(1, std::memory_order_relaxed);
        return m;
    }
    const uint32_t n = g_compassHead.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n % 5400 == 0) {
        float gx = 0.f, gz = -1.f, hx = 0.f, hz = -1.f;
        CompassHeading(game, &gx, &gz);
        CompassHeading(g_compassMat, &hx, &hz);
        Log("compass: the HUD compass reads where the head looks - head bearing %.0f deg, the game camera's %.0f deg (%u frames "
            "by the head, %u by the game camera)", atan2f(hx, -hz) * 57.2958f, atan2f(gx, -gz) * 57.2958f, n,
            g_compassGame.load());
    }
    return g_compassMat;
}

// GoW 2018 D-311 (v0.2.9; owner 2018: "add an option in VR settings: Compass (first person) Always / Head - with Head it
// only displays the compass UI as long as you hold the left hand near the left side of your head"; "Always should just be
// the game's normal rendering"). STATIC (GoWR decompile + r_ui.wad, Lua 5.2 bytecode disassembled 2026-11-17): Lua
// SetUserCompassSetting FUN_140b4dcb0 -> byte 0x1424c4262 (next to the Combat HUD byte 0x1424c4267); the compass module's
// UpdateCompass hides the compass for 0 (Off), for 2 while swiped off, shows it for 1 / 3 - and also hides it in a
// cinematic, in combat, with a boss bar up, in photo mode, without the compass item or with a menu open. mainhud's
// OnUpdate calls UpdateCompass every 0.1 s (its update_timer), so unlike 2018 no HUD refresh has to be provoked: the byte
// alone shows / hides the compass within 0.1 s, its markers and labels with it. The settings save (FUN_140386... around
// decomp_06 163932) copies the byte into the profile (stored inverted, DAT_14256e997). So, as 2018: with Head, in
// gameplay first person and no 2D screen / menu, the byte is 1 while the left hand is at the left side of the head
// (input::LeftHandAtHead) and 0 otherwise; the player's own value is back outside first person, with Always, and on every
// 2D screen / menu (the pause menu shows, changes and saves it), and while a settings save is pending; gowrvr.ini
// compass_restore / compass_forced put it back next session if the game ended while forced (until the pause menu is first
// opened). STATIC (GoWR decompile, 2026-11-17 - 2018's 0x1422c6930): the settings tick FUN_140951dc0 runs the save
// FUN_140958850 (it copies the byte into the profile) while DAT_145b2fa1e is set and then clears it; FUN_140954c60 /
// FUN_1409560c0 set it. While it is set (at most 3 s) the byte holds the player's own value. Always (compass_fp 0, the
// default): the mod never touches the compass
void CompassTick(bool menu) {
    if (!AddrHave({0x1424c4262ull, 0x145b2fa1eull})) return;  // (not in this build: the setting stays the player's)
    uint8_t* c = (uint8_t*)GameVa(0x1424c4262ull);
    const uint8_t* savePending = (const uint8_t*)GameVa(0x145b2fa1eull);
    const ULONGLONG now = GetTickCount64();
    static ULONGLONG saveSince = 0;
    static bool forcing = false;
    static uint8_t real = 1;
    static int shown = -1, leftover = -1;
    if (leftover < 0) leftover = config::GetFloat("compass_forced", 0.f) > 0.5f ? 1 : 0;
    const bool head = config::GetFloat("compass_fp", 0.f) > 0.5f;
    const bool f1 = fp::FpMode() == 1 && !menu;
    if (f1 && head) {
        if (!forcing) {
            forcing = true;
            leftover = 0;
            real = *c <= 3 ? *c : (uint8_t)1;
            config::SetFloat("compass_restore", (float)real);
            config::SetFloat("compass_forced", 1.f);
            shown = -1;
            Log("hud: Compass (first person) = Head - shown only with the left hand at the left side of the head (the "
                "game's own compass setting %d kept underneath, D-311)", (int)real);
        }
        if (*savePending) { if (!saveSince) saveSince = now; } else saveSince = 0;
        const bool holdReal = saveSince && now - saveSince < 3000;  // a settings save is being written: the player's value
        const int want = input::LeftHandAtHead() ? 1 : 0;
        const uint8_t put = holdReal ? real : (uint8_t)want;
        if (*c != put) *c = put;
        {
            static bool held = false;
            static int logs = 0;
            if (holdReal != held && logs++ < 20)
                Log("hud: settings save %s - compass byte %s (D-311)", holdReal ? "pending" : "done",
                    holdReal ? "holds the player's own value" : "back to Head mode");
            held = holdReal;
        }
        if (want != shown) {
            static int logs = 0;
            if (logs++ < 40) Log("hud: compass %s (Head mode, D-311)", want ? "shown - left hand at the head" : "hidden");
            shown = want;
        }
    } else if (forcing) {
        forcing = false;
        *c = real;
        config::SetFloat("compass_forced", 0.f);
        Log("hud: compass back to the game's own setting %d (%s, D-311)", (int)real,
            menu ? "a menu / 2D screen" : !head ? "Compass = Always" : "not in gameplay first person");
    } else if (leftover == 1 && !menu) {
        // the game ended while the compass was forced - the profile may hold the forced value: the player's own goes back
        // until the pause menu is first opened (from then on the player's own changes count)
        const int restore = (int)config::GetFloat("compass_restore", 1.f);
        if (restore >= 0 && restore <= 3 && *c != (uint8_t)restore) {
            *c = (uint8_t)restore;
            static int logs = 0;
            if (logs++ < 5) Log("hud: compass setting %d put back (the game ended while Head mode forced it, D-311)", restore);
        }
    }
    if (leftover == 1 && PauseMenuOpen()) {
        leftover = 0;
        config::SetFloat("compass_forced", 0.f);
    }
}

void CombatHudTick() {
    if (!AddrHave({0x1424c4267ull})) return;
    static int want = -2;
    if (want == -2) want = (int)config::GetFloat("f1_combat_hud", 2.f);
    uint8_t* v = (uint8_t*)GameVa(0x1424c4267ull);
    // GoW 2018 D-311 (v0.2.9; owner 2018: "remove the head based UI code (but keep the left side of the head so you can use
    // it here)"): the D-218 / D-262 head peek - the byte On, the touchpad touch / the Immersive swipe while the left hand
    // was at the head - is gone (its call-site hooks above stay installed and pass through: nothing asks them any more);
    // the left hand at the left side of the head now calls up the compass (CompassTick)
    uint8_t real = *v;
    const bool menu = R1Flat2DNow() || PauseMenuOpen();
    // GoW 2018 D-284 / D-291 / D-311: the health / Rage / runic bars are always on the left hand in F1 - the Combat HUD is
    // On (1) there (xr.cpp puts the two bottom corner blocks above the left controller); hud_bars_hand (the head option)
    // is gone; f1_combat_hud -1 still leaves the game's setting alone
    if (want >= 0 && want <= 2) {
        static bool applied = false;
        constexpr int wantNow = 1;
        const bool f1 = fp::FpMode() == 1 && !menu;
        if (f1 && !applied) {
            applied = true;
            const int cur = real;
            if (cur != want && cur != wantNow && cur <= 2) config::SetFloat("combat_hud_restore", (float)cur);
            real = (uint8_t)wantNow;
            Log("hud: F1 - Combat HUD %d -> 1 (On - the health bars on the left hand)", cur);
        } else if (!f1 && applied) {
            applied = false;
            const int restore = (int)config::GetFloat("combat_hud_restore", 1.f);
            if (real == want || real == wantNow) {
                real = (uint8_t)restore;
                Log("hud: %s - Combat HUD back to %d", menu ? "menu open in F1 (the player's own setting meanwhile)" : "F1 off",
                    restore);
            }
        }
    }
    if (*v != real) *v = real;
    CompassTick(menu);  // D-311
}

// GoWR owner 2026-10-22 ("subtitles: the blur behind them, an optional setting, is misaligned with the subtitles - the
// blur is bigger than the subtitles and way too much down"). STATIC: the subtitle line's backdrop blur
// (gosubtitle_line_background_blur; its setting byte 0x1424c4275 - FUN_1403837b0 / FUN_140383770, read whenever a
// subtitle line is shown) blurs the SCENE behind the line - it stays in the eye image at the flat screen's place and
// size, while the sharp HUD shows the subtitles themselves smaller about the middle (ui_scale): bigger and lower, as
// reported. In stereo frames (not on a 2D screen / in a menu) the byte is 0; on a 2D screen, in menus and in the flat
// game the player's own setting is back (the plain dark line background, gosubtitle_line_background, stays).
// gowrvr.ini vr_subtitle_blur 1 = the game's setting in VR too
void SubtitleBlurTick(bool stereoNow) {
    static const bool keep = config::GetFloat("vr_subtitle_blur", 0.f) > 0.5f;
    uint8_t* b = (uint8_t*)GameVa(0x1424c4275ull);
    if (keep || !AddrHave({0x1424c4275ull})) return;
    static bool forced = false;
    static uint8_t own = 0;
    if (stereoNow) {
        if (!forced) {
            own = *b;
            forced = true;
            if (own) Log("hud: subtitle background blur off in VR (the player's setting %d kept for 2D screens / flat)", (int)own);
        }
        if (*b) *b = 0;
    } else if (forced) {
        forced = false;
        if (*b != own) *b = own;
    }
}

// Playbook 11.5 (revision 35 / 38, the owner's "z axis", every port): "Camera closer (third person)". The game's OWN
// third-person camera is moved toward the player's character for the headset's sake (an authored camera that looks right
// on a flat screen is often far away or behind a wall the wide headset view shows). Once per frame here, from the game's
// camera of this frame: f = its horizontal view direction (-row 2, Y 0; nothing when |f| < 0.3, looking straight up /
// down), d = the character's root minus the camera (horizontal), ahead = d . f; nothing when ahead <= 0.5 |d| (the
// character behind or beside the view) or ahead <= 0.75 m; else push = min(camera_forward, ahead - 0.75) - so the camera
// ends at most 0.75 m in front of him and never passes him (Heavy Rain 0.36.11's rule). The offset f * push (Y 0: the
// camera keeps its height) is added to the base of every eye build and of view 0's head camera (Level(C) + offset), and the
// sound listener hears from there (audio_gowr). Only in VR third person (no first-person base), never on a 2D screen /
// pause menu, only with the player character known (Kratos / Atreus in the player record) and after the session's first
// load (never the title scene). gowrvr.ini camera_forward (metres, 0 .. 5, default 0.25; the panel row).
std::atomic<float> g_push[3] = {};
std::atomic<bool> g_pushOn{false};
void ThirdPersonPushTick(const Mat4& c) {
    float off[3] = {0.f, 0.f, 0.f};
    float want = config::GetFloat("camera_forward", kCameraForwardDefault);
    want = !(want > 0.f) ? 0.f : want > 5.f ? 5.f : want;
    float root[3];
    const char* why = nullptr;
    if (want <= 0.f) why = "camera_forward 0";
    else if (!R1VrOn()) why = "VR off";
    else if (R1Flat2DNow() || PauseMenuOpen()) why = "a 2D screen";
    else if (g_baseOn.load() || fp::FpMode() != 0) why = "first person";
    else if (R1LoadsFinished() <= 0) why = "before the first load (title)";
    else if (!fp::PlayerRootPos(root)) why = "no player character";
    float push = 0.f;
    if (!why) {
        float fx = -c.m[2][0], fz = -c.m[2][2];
        const float fl = sqrtf(fx * fx + fz * fz);
        if (!(fl >= 0.3f)) why = "looking straight up / down";
        else {
            fx /= fl;
            fz /= fl;
            const float dx = root[0] - c.m[3][0], dz = root[2] - c.m[3][2];
            const float dl = sqrtf(dx * dx + dz * dz), ahead = dx * fx + dz * fz;
            constexpr float kKeep = 0.75f;
            if (!std::isfinite(ahead) || ahead <= 0.5f * dl || ahead <= kKeep) why = "the character not ahead";
            else {
                push = fminf(want, ahead - kKeep);
                off[0] = fx * push;
                off[2] = fz * push;
            }
        }
    }
    const bool on = push > 0.f;
    g_push[0] = off[0];
    g_push[1] = 0.f;
    g_push[2] = off[2];
    g_pushOn = on;
    static bool was = false;
    static int lines = 0;
    if (on != was && lines < 20) {
        ++lines;
        if (on) Log("STEREO third-person camera moved closer (camera_forward %.2f m, this frame %.2f m)", want, push);
        else Log("STEREO third-person camera at the game's place (%s)", why ? why : "-");
    }
    was = on;
}
// the eyes' base in third person: Level(C) (or C) moved by this frame's push
Mat4 Pushed(Mat4 b) {
    if (g_pushOn.load()) {
        b.m[3][0] += g_push[0].load();
        b.m[3][2] += g_push[2].load();
    }
    return b;
}

void __fastcall hk_ViewUpdate(uint8_t* view) {
    o_ViewUpdate(view);
    GOWVR_PERF(kViewUpdate);
    uint8_t** views = At<uint8_t*>(kViews);
    if (view == views[2] || view == views[3]) Hud12MarkView(view, g_uiActive.load());  // the sharp HUD's marker (hud12)
    if (view != views[0]) return;
    if (R1VrOn()) CombatHudTick();  // D-102 (VR only: the flat game keeps the player's setting)
    SubtitleBlurTick(R1VrOn() && !R1Flat2DNow() && !PauseMenuOpen());
    g_gameNear = -*(float*)(view + 0x2c8);
    if (g_camOff[0] != 0.f || g_camOff[1] != 0.f || g_camOff[2] != 0.f) {
        Mat4 t{};
        t.m[0][0] = t.m[1][1] = t.m[2][2] = t.m[3][3] = 1.f;
        t.m[3][0] = g_camOff[0];
        t.m[3][1] = g_camOff[1];
        t.m[3][2] = g_camOff[2];
        Apply(view, t);
    }
    g_viewWritten = false;
    g_gameCam = Load(view + 0x150);
    g_gameCamValid = true;
    ThirdPersonPushTick(g_gameCam);  // playbook 11.5
    const int f = g_freeze.load();
    if (f == 1) {
        memcpy(g_frozen, view + 0x10, sizeof(g_frozen));
        g_freeze = 2;
        Log("rvseam: camera frozen at T(%.3f %.3f %.3f)", *(float*)(view + 0x180), *(float*)(view + 0x184), *(float*)(view + 0x188));
    } else if (f == 2) {
        memcpy(view + 0x10, g_frozen, sizeof(g_frozen));
    }
    if (!g_viewHead.load()) return;
    const bool mut = g_mutFrames.load() > 0, center = g_centerOn.load();
    if (!mut && !center) return;
    memcpy(g_viewOrig, view, sizeof(g_viewOrig));
    if (mut) {
        Apply(view, Mul(LocalOffsetX(g_mutOff), LocalYaw(g_mutYaw)));
    } else {
        const Mat4 c = Load(view + 0x150);
        const Mat4 base = g_baseOn.load() ? g_baseOverride : Pushed(Level(c));  // (playbook 11.5 push in third person)
        Apply(view, Mul(g_center, Mul(base, RigidInverse(c))));
        // GoW 2018 mutate.cpp headset aiming (owner 2018: "when I throw something it throws it a bit lower than it should"):
        // while aiming (any device, D-245; not in the boat) the head camera the game aims with is pitched up by
        // aim_pitch_deg (3). GoWR: view 0 is the gameplay view too (2018 wrote the head into view B while aiming); the
        // eyes are built from the game's own camera, so the drawing does not move
        const vr::InputSnapshot in = vr::XrInput();
        // GoWR owner 2026-12-09 ("read how god of war aiming with atreus made the cursor work for head tracking ... you dont
        // have to make changes to the shooting icon png (its already centered)"): GoW 2018 D-106 ("the aiming with Atreus'
        // bow - the cursor icon is head tracked, but it's not shooting where I look": its sections aimed without the left
        // trigger, so headset aiming - and D-107's reticle alignment - never ran there) - aiming is also the game aiming
        // Atreus' bow by itself: his BowAim* / BowChargeShot* moves and the level's shots (fp/scenerules.h AtreusGameAimName:
        // attBowAimNew*, attBowShootNew*, the *_Turret R2 hold - played as a scene with the plain controller since today, no
        // left trigger held). Then the game's reticle ray is the head's ray through the drawn (centred) reticle: the arrow
        // goes where the cursor is. gowrvr.ini aim_head_atreus 0 = only the left trigger / the pad's aim, as before
        static const bool atreusAim = config::GetFloat("aim_head_atreus", 1.f) > 0.5f;
        const bool gameAimsBow = atreusAim && !fp::PlayerIsKratos() && fp::scene::AtreusGameAimName(fp::FpAnimName());
        const bool aiming = ((in.focused && in.hand[0].active && in.hand[0].trigger > 0.3f && input::LeftTriggerIsAim()) ||
                             input::PlayerAimInput() || gameAimsBow) &&
                            !fp::InBoat();
        {
            static bool wasGame = false;
            static int logs = 0;
            if (gameAimsBow != wasGame && logs++ < 40)
                Log("aim: the game %s Atreus' bow ('%s') - headset aiming %s (GoW 2018 D-106)", gameAimsBow ? "aims" : "no longer aims",
                    fp::FpAnimName(), gameAimsBow ? "on: the arrow goes along the head's ray through the cursor" : "as the triggers say");
            wasGame = gameAimsBow;
        }
        static const float aimPitch = config::GetFloat("aim_pitch_deg", 3.f);
        static bool wasAiming = false;
        if (aiming != wasAiming) {
            wasAiming = aiming;
            Log("aim: headset aiming %s", aiming ? "on (the head camera the game aims with, pitched up by aim_pitch_deg)" : "off");
        }
        // GoW 2018 D-107 / D-154 ui_reticle_mode 2 (owner 2018: "make the aiming icon small again", "the frost icon is split
        // in two"): with the sharp HUD the reticle is drawn scaled with the whole HUD, at (0.5 + (u - 0.5) s, 0.5 + (v -
        // 0.5) s fy) of the eye image, while the game shoots along view 0's ray through its own reticle spot (u, v) at
        // full size - so view 0 is turned until that ray is the head's ray through the DRAWN reticle (replacing the aim
        // pitch). GoWR's reticle spot (flat `sharpui hudshot` while aiming, 2026-10-22: bare-handed dot and the axe's
        // crosshair both centred at UI 0.4997 / 0.4403 - 2018's was 0.5 / 0.4366): gowrvr.ini ui_reticle_x / ui_reticle_y
        // (-1 = the aim pitch as before); aim_reticle_align 0 = off
        static const float retU = config::GetFloat("ui_reticle_x", 0.5f), retV = config::GetFloat("ui_reticle_y", 0.4403f);
        static const bool retAlign = config::GetFloat("aim_reticle_align", 1.f) > 0.5f;
        const bool mode2 = aiming && retAlign && retU >= 0.f && retV >= 0.f && Hud12Active() && g_centerTan[0] > 0.f &&
                           g_centerTan[1] > 0.f;
        // GoWR owner 2026-11-28 (Atreus' bow, Longbow-like): the drawn bow aims - the game's reticle ray (its own spot,
        // ui_reticle_x / _y, toward -Z of view 0) is turned onto the arrow's line, from the head; the eyes keep the head
        float bowDir[3];
        bool bowAim = false;
        {
            AcquireSRWLockShared(&g_bowAimLock);
            bowAim = g_bowAimOn && GetTickCount64() - g_bowAimAt < 150;
            memcpy(bowDir, g_bowAimDir, sizeof(bowDir));
            ReleaseSRWLockShared(&g_bowAimLock);
        }
        if (bowAim) {
            const Mat4 hc = Load(view + 0x150);
            const V3 f = Norm(V3{bowDir[0], bowDir[1], bowDir[2]}, V3{0, 0, 1});
            V3 right = Cross(V3{0, 1, 0}, V3{-f.x, -f.y, -f.z});  // (camera: +X right, +Y up, looking down -Z)
            if (Len(right) < 1e-3f) right = Row(hc, 0);
            right = Norm(right);
            const V3 back{-f.x, -f.y, -f.z};
            const V3 up = Cross(back, right);
            Mat4 B = hc;
            SetRow(B, 0, right * Len(Row(hc, 0)));
            SetRow(B, 1, up * Len(Row(hc, 1)));
            SetRow(B, 2, back * Len(Row(hc, 2)));
            Mat4 hw = B;
            if (retU >= 0.f && retV >= 0.f && g_centerTan[0] > 0.f && g_centerTan[1] > 0.f) {
                // the game's own reticle ray (not -Z) onto the arrow's line
                auto rayToForward = [](float x, float y) {
                    const float a = atanf(x), L = sqrtf(1.f + x * x), b = atan2f(-y, L);
                    Mat4 Ry{}, Rx{};
                    Ry.m[0][0] = cosf(a); Ry.m[0][2] = -sinf(a); Ry.m[1][1] = 1.f; Ry.m[2][0] = sinf(a); Ry.m[2][2] = cosf(a);
                    Ry.m[3][3] = 1.f;
                    Rx.m[0][0] = 1.f; Rx.m[1][1] = cosf(b); Rx.m[1][2] = sinf(b); Rx.m[2][1] = -sinf(b); Rx.m[2][2] = cosf(b);
                    Rx.m[3][3] = 1.f;
                    return Mul(Ry, Rx);
                };
                hw = Mul(rayToForward((retU - 0.5f) * 2.f * g_centerTan[0], (0.5f - retV) * 2.f * g_centerTan[1]), B);
            }
            if (Finite(hw)) {
                Apply(view, Mul(hw, RigidInverse(hc)));
                static uint64_t nb = 0;
                if (++nb == 1 || nb % 900 == 0)
                    Log("aim: the drawn bow aims - the game's reticle ray on the arrow's line (%.2f %.2f %.2f) #%llu", f.x, f.y,
                        f.z, (unsigned long long)nb);
            }
        } else if (mode2) {
            const float s = UiScaleNow(), sy = s * UiVerticalFix(Hud12Aspect());  // (as hud12 places the HUD)
            const float du = 0.5f + (retU - 0.5f) * s, dv = 0.5f + (retV - 0.5f) * sy;  // where the HUD draws the reticle
            // RayToForward(x, y): the rotation (row vectors) turning the ray (x, y, -1) onto -Z - yaw about Y, pitch about X
            auto rayToForward = [](float x, float y) {
                const float a = atanf(x), L = sqrtf(1.f + x * x), b = atan2f(-y, L);
                Mat4 Ry{}, Rx{};
                Ry.m[0][0] = cosf(a); Ry.m[0][2] = -sinf(a); Ry.m[1][1] = 1.f; Ry.m[2][0] = sinf(a); Ry.m[2][2] = cosf(a);
                Ry.m[3][3] = 1.f;
                Rx.m[0][0] = 1.f; Rx.m[1][1] = cosf(b); Rx.m[1][2] = sinf(b); Rx.m[2][1] = -sinf(b); Rx.m[2][2] = cosf(b);
                Rx.m[3][3] = 1.f;
                return Mul(Ry, Rx);
            };
            const Mat4 toDrawn = rayToForward((2.f * du - 1.f) * g_centerTan[0], (1.f - 2.f * dv) * g_centerTan[1]);
            Mat4 fromDrawn{};  // its inverse (the transpose) turns -Z onto the head's ray through the drawn reticle
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) fromDrawn.m[i][j] = toDrawn.m[j][i];
            fromDrawn.m[3][3] = 1.f;
            const Mat4 toGame = rayToForward((retU - 0.5f) * 2.f * g_centerTan[0], (0.5f - retV) * 2.f * g_centerTan[1]);
            const Mat4 hc = Load(view + 0x150);
            const Mat4 hw = Mul(toGame, Mul(fromDrawn, hc));  // the game's reticle ray = the head's ray through the drawn one
            Apply(view, Mul(hw, RigidInverse(hc)));
            static uint64_t n = 0;
            if (++n == 1 || n % 900 == 0)
                Log("aim: the game's reticle (%.3f %.3f) aligned to where the HUD draws it (%.3f %.3f) - D-107 mode 2", retU, retV,
                    du, dv);
        } else if (aiming && aimPitch != 0.f) {
            const Mat4 hc = Load(view + 0x150);
            Mat4 hw = hc;  // pitch up about the camera's right axis (it looks down -Z)
            const float ap = aimPitch * 0.0174533f, ca = cosf(ap), sa = sinf(ap);
            for (int j = 0; j < 3; ++j) {
                const float y = hc.m[1][j], z = hc.m[2][j];
                hw.m[1][j] = y * ca + z * sa;
                hw.m[2][j] = z * ca - y * sa;
            }
            Apply(view, Mul(hw, RigidInverse(hc)));
        }
        if (g_centerTan[0] > 0.f && g_centerTan[1] > 0.f) OverrideProjection(view, g_centerTan[0], g_centerTan[1]);
    }
    g_viewWritten = true;
    {   // the head camera of this frame for other threads (audio_gowr: the Wwise listener on its job)
        AcquireSRWLockExclusive(&g_headLock);
        g_headCam = Load(view + 0x150);
        g_headAt = GetTickCount64();
        ReleaseSRWLockExclusive(&g_headLock);
    }
    if (++g_viewWrites == 1 || g_viewWrites % 3600 == 0)
        Log("rvseam: view 0 = head camera (%s) #%llu", mut ? "mutation" : "VR centre", (unsigned long long)g_viewWrites);
}

// rvprobe (gowvr D-109 method): which main-RenderView fields carry the previous build's current matrices - eye 1's RV
// (built right after eye 0's) blocks equal to eye 0's blocks at another offset = "previous <- current" copies.
constexpr size_t kRvBytes = 0x510;
std::atomic<int> g_rvProbe{0};
alignas(16) uint8_t g_rvSnap[2][kRvBytes];

void RvProbeAfter(const uint8_t* rv) {
    const int eye = R1CtxSet() == 1 ? 1 : 0;
    memcpy(g_rvSnap[eye], rv, kRvBytes);
    if (eye != 1) return;
    char line[1600];
    int len = sprintf_s(line, "rvprobe: eye-1 RV blocks equal to eye-0 blocks:");
    for (size_t a = 0; a + 64 <= kRvBytes; a += 16)
        for (size_t b = 0; b + 64 <= kRvBytes; b += 16)
            if (a != b && memcmp(g_rvSnap[1] + a, g_rvSnap[0] + b, 64) == 0 &&
                memcmp(g_rvSnap[1] + a, g_rvSnap[1] + b, 64) != 0 && len < 1500)
                len += sprintf_s(line + len, sizeof(line) - len, " eye1+%zx=eye0+%zx", a, b);
    int diff = 0;
    for (size_t a = 0; a + 16 <= kRvBytes; a += 16) diff += memcmp(g_rvSnap[1] + a, g_rvSnap[0] + a, 16) != 0;
    Log("%s | %d of %zu rows differ between the eyes", line, diff, kRvBytes / 16);
    --g_rvProbe;
}

// Per-eye camera history (gowvr mutate.cpp g_eyeHist, D-109). GoWR RenderView_Build 0x1404e87b0 (STATIC + rvprobe
// 2026-10-10): +0x00 projection (view +0xd0), +0x40 world->view (view +0x10), +0xc0 cam->world (view +0x150); BEFORE
// overwriting them it writes previous cam->world +0x80 = old +0xc0 and previous view*proj +0x100 = old +0x40 x old +0x00.
// So before each eye's build +0x00..+0x7f and +0xc0..+0xff get THIS eye's last values: the previous camera that
// velocity / TAA / DLSS reprojection uses is the same eye's.
std::atomic<bool> g_eyeHistOn{true};
alignas(16) uint8_t g_eyeHist[2][192];
uint64_t g_eyeHistKick[2] = {0, 0};  // R1Kicks() of the eye's last build (stale after 4 kicks: no seeding)

// GoW 2018 D-242 (owner 2018: "without DLSS the VR view shimmers - DLSS on = the new logic, off = the old logic"; GoWR
// owner: "native rendering without DLSS looks shimmering"): the per-eye history is a DLSS-era fix - with DLSS each eye
// has its own history (sleyes viewport 1), but the game's TAA keeps ONE history, last written by the other eye, so it
// must be reprojected with the other eye's camera (the game's own "previous" = the last build): seeded only while the
// game's DLSS runs (an evaluate in the last 2 s), read live. gowrvr.ini dlss_fixes_auto 0 = always on
bool DlssFixesOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> autoA{true};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        autoA = config::GetFloat("dlss_fixes_auto", 1.f) > 0.5f;
    }
    const bool on = !autoA.load() || SlEyesDlssActive();
    static std::atomic<int> last{-1};
    if (last.exchange(on ? 1 : 0) != (on ? 1 : 0))
        Log("rvseam: per-eye camera history %s", on ? "ON (the game's DLSS runs: each eye's own history)"
                                                    : "off (no DLSS: the game's TAA history, the pre-DLSS-fix logic)");
    return on;
}

// GoWR owner 2026-11-03 (snow / torch shadows morphing with DLSS): while mvfix12 is active the RenderView keeps the
// game's previous camera (the last build's - what its single shading histories were drawn from) and DLSS gets each
// eye's own camera motion from mvfix12's corrected motion vectors; every stereo build hands mvfix12 its cameras.
// The eye's last values are kept in every stereo build (not only seeded ones), so seeding resumes from fresh ones.
bool SeedEyeHistory() {
    return g_eyeHistOn.load() && (R1Doubling() || R1AfrEye() >= 0) && DlssFixesOn() && !MvFixActive();
}

void __fastcall hk_RVBuild(uint8_t* rv, int kind, uint8_t* view, uint64_t mask);
void BuildMain(uint8_t* rv, int kind, uint8_t* view, uint64_t mask) {
    const int afrEye = R1AfrEye();  // D-241 AFR: one eye per frame, alternating
    const bool stereo = R1Doubling() || afrEye >= 0;
    const bool bank = SeedEyeHistory();
    const int eye = afrEye >= 0 ? afrEye : R1CtxSet() == 1 ? 1 : 0;
    const uint64_t k = R1Kicks();
    const bool ownFresh = g_eyeHistKick[eye] && k - g_eyeHistKick[eye] <= 4;
    const Mat4 prevLast = Load(rv + 0xc0), prevOwn = Load(g_eyeHist[eye] + 128);
    if (bank && ownFresh) {
        memcpy(rv + 0x00, g_eyeHist[eye], 128);
        memcpy(rv + 0xc0, g_eyeHist[eye] + 128, 64);
    }
    o_RVBuild(rv, kind, view, mask);
    if (stereo) {
        // (the jitter of this build: RenderView_Build 0x1404e87b0 writes it as the translation of the matrix at +0x140 - +0x170 / +0x174 - when
        // +0x33c is set, and FUN_1404e6de0 multiplies BOTH the current and the previous view-projection of the constants by it)
        float jitter[2] = {0.f, 0.f};
        if (rv[0x33c]) memcpy(jitter, rv + 0x170, sizeof(jitter));
        MvFixRecord(k, eye, Load(rv + 0x00), Load(rv + 0xc0), prevLast, prevOwn, ownFresh, g_eyeHistKick[eye], afrEye < 0 && g_poseOn ? &g_eyePose : nullptr, jitter);
        // (native's space warp: this eye's camera, and the one the game's motion vectors of this build are from)
        if (afrEye < 0 && g_poseOn) WarpRecord(k, eye, Load(rv + 0x00), Load(rv + 0xc0), bank && ownFresh ? prevOwn : prevLast, g_eyePose);
        memcpy(g_eyeHist[eye], rv + 0x00, 128);
        memcpy(g_eyeHist[eye] + 128, rv + 0xc0, 64);
        g_eyeHistKick[eye] = k;
    }
}

// GoWR owner 2026-11-03: the stomped snow's inner shading "morphs like crazy" with DLSS while the head moves; `eyehist off`
// calmed it ("fixed!") but brought back DLSS's edge shimmer in both eyes ("like hair") - DLSS needs each eye's own
// previous camera. The game's temporal AO keeps ONE history (ping-pong ids 0x7a / 0x83, flipped at every kick by
// FUN_1403782f0), i.e. the other eye's, and reprojects it with this eye's camera. Its switch DAT_142513534 is rebuilt at
// every kick by FUN_1404dd6f0 (settings update after the main RenderView build, FUN_14038c360) from the AO option; the
// passes read it afterwards (PassSSAOAndReflections FUN_140573370 / FUN_1405746d0, DeferredLighting FUN_1404e3960 /
// FUN_1404e3c10 - off = the game's own spatial-only AO). So while the eyes have their own previous cameras the game's
// temporal AO is off and DLSS (per eye) does the temporal smoothing. gowrvr.ini vr_temporal_ao 1 = the game's (read live)
// While mvfix12 is active the RenderView keeps the game's previous camera, so its AO history matches it again: the game's
// own setting.
constexpr HookSite kRenderSettingsCall{"RenderSettingsUpdate", 0x14038c59c, 5,
    {0xe8, 0x4f, 0x11, 0x15, 0x00, 0x48, 0x8d, 0x0d, 0x08, 0x3c, 0x63, 0x03, 0xe8, 0xe3, 0x37, 0x14}};
constexpr uint64_t kRenderSettingsUpdate = 0x1404dd6f0, kTemporalAo = 0x142513534;
using PFN_RenderSettings = void(__fastcall*)(uint8_t* rv, uint64_t arg);
void __fastcall hk_RenderSettings(uint8_t* rv, uint64_t arg) {
    ((PFN_RenderSettings)GameVa(kRenderSettingsUpdate))(rv, arg);
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> keep{false};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        keep = config::GetFloat("vr_temporal_ao", 0.f) > 0.5f;
    }
    uint8_t* flag = At<uint8_t>(kTemporalAo);
    const bool off = SeedEyeHistory() && !keep.load() && *flag != 0;
    if (off) *flag = 0;
    static std::atomic<int> last{-1};
    if (last.exchange(off ? 1 : 0) != (off ? 1 : 0))
        Log("rvseam: the game's temporal AO %s", off ? "OFF (per-eye cameras: its one history is the other eye's; DLSS smooths it per eye)"
                                                     : "the game's own setting");
}

std::atomic<int> g_rvCensus{0};

void __fastcall hk_RVBuild(uint8_t* rv, int kind, uint8_t* view, uint64_t mask) {
    GOWVR_PERF(kRVBuild);
    if (g_rvCensus.load() > 0 && g_rvCensus.fetch_sub(1) > 0) {
        uint8_t** views = At<uint8_t*>(kViews);
        int vi = -1;
        for (int i = 0; i < 4; ++i) if (view == views[i]) vi = i;
        const float* P = view ? (const float*)(view + 0xd0) : nullptr;
        Log("rvcensus: rv=%p (+%llx) kind=%d view=%p (g_views[%d]) mask=%llx P00=%.4f P11=%.4f P23=%.2f type=%llu tid=%lu",
            (void*)rv, (unsigned long long)(rv - g_base + 0x140000000ull), kind, (void*)view, vi,
            (unsigned long long)mask, P ? P[0] : 0.f, P ? P[5] : 0.f, P ? P[11] : 0.f,
            view ? (unsigned long long)*(uint64_t*)(view + 0x310) : 0ull, GetCurrentThreadId());
    }
    // UI RenderViews (kinds 2 / 3 from g_views[2] / [3]): the view's projection is rebuilt after View_Update (LIVE: the
    // post-hook's scale was gone at the build), so a scaled COPY is handed to the builder.
    {
        uint8_t** views = At<uint8_t*>(kViews);
        const float s = UiScaleNow();
        // (GoW 2018 D-104: while the sharp HUD draws the UI into its own targets the views stay unscaled - hud12 pastes
        // the HUD scaled)
        if (view && (view == views[2] || view == views[3]) && view != views[0] && g_uiActive.load() && s > 0.05f &&
            s < 0.999f && !Hud12Active()) {
            // static: the RenderView keeps a pointer to the view it was built from (+0x308) and later code reads it
            // (a stack copy crashed at 0x14048d3a1 reading the freed copy)
            static alignas(16) uint8_t uiCopy[2][kViewBytes];
            uint8_t* copy = uiCopy[view == views[3] ? 1 : 0];
            memcpy(copy, view, kViewBytes);
            ScaleUiView(copy, s);
            if (++g_uiScaled == 1) Log("rvseam: UI RenderViews scaled to %.2f about the centre", s);
            o_RVBuild(rv, kind, copy, mask);
            return;
        }
    }
    const bool main = rv == At<uint8_t>(kMainRenderView) && view && view == At<uint8_t*>(kViews)[0];
    const bool camLog = main && g_camLog > 0;
    if (camLog) {
        const float* c = (const float*)(view + 0x150);
        Log("camlog: kind=%d view=%p T(%.3f %.3f %.3f) back(%.3f %.3f %.3f) tid=%lu", kind, (void*)view, c[12], c[13],
            c[14], c[8], c[9], c[10], GetCurrentThreadId());
        --g_camLog;
    }
    if (!main || (!g_eyeOn && !g_poseOn && g_mutFrames <= 0)) {
        o_RVBuild(rv, kind, view, mask);
        return;
    }
    memcpy(g_copy, g_viewWritten ? g_viewOrig : view, sizeof(g_copy));  // the game's own camera is the eyes' base
    if (g_poseOn) {
        const Mat4 c = Load(g_copy + 0x150);
        const Mat4 base = g_baseOn.load() ? g_baseOverride : Pushed(g_poseLevel ? Level(c) : c);  // (playbook 11.5)
        Apply(g_copy, Mul(g_eyePose, Mul(base, RigidInverse(c))));  // one local delta on C: C' = E * base
        if (camLog) {  // (GoWR owner: "when I move, the left eye shows my body misaligned") the eye camera as built
            const float* b = (const float*)(g_copy + 0x150);
            Log("camlog:   eye %d kick %llu built T(%.3f %.3f %.3f) | base T(%.3f %.3f %.3f)%s | eye pose T(%.3f %.3f %.3f)",
                R1AfrEye() >= 0 ? R1AfrEye() : R1CtxSet() == 1 ? 1 : 0, (unsigned long long)R1Kicks(), b[12], b[13], b[14],
                base.m[3][0], base.m[3][1], base.m[3][2], g_baseOn.load() ? " (first person)" : "", g_eyePose.m[3][0],
                g_eyePose.m[3][1], g_eyePose.m[3][2]);
        }
        if (g_poseTan[0] > 0.f && g_poseTan[1] > 0.f) OverrideProjection(g_copy, g_poseTan[0], g_poseTan[1]);
        if (++g_poseBuilds == 1)
            Log("rvseam: first head-tracked build tan=(%.3f %.3f) level=%d", g_poseTan[0], g_poseTan[1], g_poseLevel);
    } else if (g_eyeOn) {
        Apply(g_copy, g_eyeDelta);
    } else {
        Apply(g_copy, Mul(LocalOffsetX(g_mutOff), LocalYaw(g_mutYaw)));
        if (g_mutApplied++ == 0) Log("rvseam: first mutated build rv=%p view=%p yaw=%.3f rad offX=%.3f", rv, view, g_mutYaw, g_mutOff);
        if (--g_mutFrames == 0) Log("rvseam: mutation window over after %llu builds", (unsigned long long)g_mutApplied);
    }
    BuildMain(rv, kind, g_copy, mask);
    if (g_rvProbe.load() > 0 && R1Doubling()) RvProbeAfter(rv);
}

}  // namespace

bool RvSeamInstall() {
    static bool done = false;
    if (done) return true;
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    const bool a = DetourInstall(kRenderViewBuild, (void*)&hk_RVBuild, (void**)&o_RVBuild);
    const bool b = DetourInstall(kViewUpdate, (void*)&hk_ViewUpdate, (void**)&o_ViewUpdate);
    done = a && b;
    Log("rvseam: hooks RenderView_Build=%d View_Update=%d", a, b);
    // GoWR owner 2026-11-03: off, DLSS edges shimmered in both eyes ("like hair") - on by default (the snow's shading is
    // hk_RenderSettings' job). gowrvr.ini eye_history 0 = the game's previous camera (the last build) with DLSS too
    g_eyeHistOn = config::GetFloat("eye_history", 1.f) > 0.5f;
    Log("rvseam: per-eye camera history %s (eye_history)", g_eyeHistOn.load() ? "on with DLSS" : "off");
    const bool tao = DetourCallSite(kRenderSettingsCall, (void*)&hk_RenderSettings, kRenderSettingsUpdate);
    Log("rvseam: the render settings update %s (the game's temporal AO follows the per-eye cameras)", tao ? "taken over" : "NOT taken over");
    if (config::GetFloat("hud_peek_touch", 1.f) > 0.5f) {
        g_touchHook = DetourCallSite(kHudTouchCall, (void*)&hk_TouchQuery, kTouchQuery);
        const bool lua = g_touchHook.load() && DetourCallSite(kLuaTouchCall, (void*)&hk_LuaTouchQuery, kTouchQuery);
        Log("rvseam: the HUD's touch queries %s / the script's FingerOnTouchpad %s (the left-hand HUD peek, D-262)",
            g_touchHook.load() ? "taken over" : "NOT taken over", lua ? "taken over" : "NOT taken over");
    }
    // GoWR owner 2026-12-09: the compass' camera call (kCompassCamCall) - installed whatever compass_head says (read live)
    g_compassHook = DetourCallSite(kCompassCamCall, (void*)&hk_CompassCamera, kCameraMatrix);
    Log("rvseam: the HUD compass' camera call %s (in VR it reads where the head looks; compass_head 0 = the game camera's)",
        g_compassHook.load() ? "taken over" : "NOT taken over");
    return done;
}

float RvGameNear() { return g_gameNear.load(); }

void RvCamOffset(float right, float up, float back) {
    g_camOff[0] = right;
    g_camOff[1] = up;
    g_camOff[2] = back;
    Log("rvseam: diagnostic camera offset right %.2f up %.2f back %.2f m (view 0, after every View_Update)", right, up, back);
}

void RvMutate(float yawDeg, float offX, int frames) {
    g_mutYaw = yawDeg * 0.0174532925f;
    g_mutOff = offX;
    g_mutApplied = 0;
    g_mutFrames = frames;
    Log("rvseam: mutate yaw=%.2f deg offX=%.3f m for %d builds", yawDeg, offX, frames);
}

void RvSetEyeDelta(bool on, const Mat4* delta) {
    if (on && delta) g_eyeDelta = *delta;
    g_eyeOn = on && delta;
}

void RvSetEyePose(bool on, const Mat4* eyeFromOrigin, float tanX, float tanY, bool level) {
    if (on && eyeFromOrigin) {
        g_eyePose = *eyeFromOrigin;
        g_poseTan[0] = tanX;
        g_poseTan[1] = tanY;
        g_poseLevel = level;
    }
    g_poseOn = on && eyeFromOrigin;
}

void RvSetViewCenter(bool on, const Mat4* centerFromOrigin, float tanX, float tanY) {
    if (on && centerFromOrigin) {
        g_center = *centerFromOrigin;
        g_centerTan[0] = tanX;
        g_centerTan[1] = tanY;
    }
    g_centerOn = on && centerFromOrigin;
}

void RvViewHead(bool on) {
    g_viewHead = on;
    Log("rvseam: view 0 head camera %s", on ? "ON (culling / shadows follow the head)" : "off");
}

void RvSetBase(bool on, const Mat4* base) {
    if (on && base) g_baseOverride = *base;
    g_baseOn = on && base;
}

bool RvHeadCamera(Mat4* out) {
    AcquireSRWLockShared(&g_headLock);
    const bool fresh = g_headAt && GetTickCount64() - g_headAt < 250;
    if (fresh) *out = g_headCam;
    ReleaseSRWLockShared(&g_headLock);
    return fresh;
}

bool RvThirdPersonPush(float out[3]) {
    if (!g_pushOn.load()) return false;
    out[0] = g_push[0].load();
    out[1] = 0.f;
    out[2] = g_push[2].load();
    return true;
}

bool RvGameCamera(Mat4* out) {
    if (!g_gameCamValid.load()) return false;
    *out = g_gameCam;
    return true;
}

float RvUiScaleNow() { return UiScaleNow(); }
float RvUiVerticalFix(float uiAspect) { return UiVerticalFix(uiAspect); }

void RvUiScale(float s) {
    g_uiScale = s;
    Log("rvseam: UI scale %.2f (stereo frames)", s);
}
void RvUiActive(bool on) { g_uiActive = on; }

void RvCamLog(int n) { g_camLog = n; }
void RvEyeHistory(bool on) {
    g_eyeHistOn = on;
    g_eyeHistKick[0] = g_eyeHistKick[1] = 0;
    Log("rvseam: per-eye camera history %s", on ? "ON" : "off");
}
void RvCensus(int n) { g_rvCensus = n; }
void RvProbe(int n) { g_rvProbe = n; Log("rvprobe: next %d double frames", n); }

void RvFreeze(bool on) {
    g_freeze = on ? 1 : 0;
    Log("rvseam: freeze %s", on ? "on" : "off");
}

void BowAimOverride(bool on, const float dir[3]) {
    AcquireSRWLockExclusive(&g_bowAimLock);
    g_bowAimOn = on;
    if (on && dir) memcpy(g_bowAimDir, dir, sizeof(g_bowAimDir));
    g_bowAimAt = GetTickCount64();
    ReleaseSRWLockExclusive(&g_bowAimLock);
}

}  // namespace gowvr::stereo
