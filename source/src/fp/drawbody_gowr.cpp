// GoWR first-person body, draw time (port of gowvr fp/body.cpp + fp/arms.cpp to GoWR's render pose copy).
//
// STATIC (decompile, render_scene): every skinned object is drawn from a per-frame render instance built by the
// "TransProc" job (FUN_140541f40 -> FUN_140542920 per instance): inst[0] game object, inst[1] its render component,
// inst[2] skeleton, inst[3] a copy of the skeleton's matrix cache (joint 0 = the WORLD root, every other joint in
// character space = relative to joint 0), inst[6] a copy of the component's world matrix. The skinning palette
// (FUN_140542190) is invBind[j] x copy[j] x copy[0], so editing the copy changes only what is DRAWN (and its shadow):
// the game's skeleton, physics, AI and hit volumes keep the game's pose (no GoW 2018 world-pass races, D-051 / D-130).
// Attached objects carry their link on the game object: obj+0x140 parent object, obj+0x14c parent joint (the 2018
// ADDR-018 layout, same offsets in GoWR).
//
// Hero (Kratos) instance, per frame, in this order:
//  1. head + face collapsed into the chest (D-018 / D-120 / D-228: draw-time only)
//  2. the drawn root turned to the plan's facing about the vertical through his eyes (D-014 / D-040 / D-066 / D-114:
//     the body follows the head, his eyes stay where the view is)
//  3. two-bone arm IK onto the controllers (D-011 / D-038: absolute frames; hinge + bone axes measured on the rig,
//     forearm takes half the wrist's twist, 2018 D-157 / D-159 "60 % on the elbow" -> arm_twist_share 0.5)
//  4. weapon points the game holds in a hand (JOMeleeWeapon1/2, Blade points, the shield point) carried by that hand
//  5. fingers: the controller's finger sensing / grip / trigger (D-033 / D-080), the bind pose = open; a held weapon
//     keeps the animation's grip (D-089)
//  6. everything below a changed joint follows it rigidly
// Then every instance attached (directly or through other objects) to a Kratos joint is moved by that joint's change
// (game joint^-1 x drawn joint): the axe / shield / Blades in the drawn hands, the sheathed axe and Mimir on the turned
// body (D-146 / D-162 / D-229 in one rule). Items whose copy comes before Kratos' in the frame wait for it (pending).
// A per-item continuity check (D-229i) skips an item that is already on the drawn joint.
#include "drawplan.h"
#include "roomscalerules.h"  // [ROOMSCALE 2026-12-09]
#include "bladerules.h"
#include "bladebinds.h"
#include "objnamerules.h"
#include "chestrules.h"
#include "bowrules.h"
#include "atreusshield.h"
#include "arrowshow.h"
#include "arrowflight.h"
#include "handcarry.h"
#include "arrowfx.h"
#include "bowroot.h"
#include "rigbinds.h"
#include "spearcloth.h"
#include "speargrip.h"
#include "boorules.h"
#include "hitreach.h"
#include "paddlerules.h"
#include "../vr/hudcuts.h"
#include "combat_gowr.h"
#include "fp_gowr.h"
#include "../input/vpad_gowr.h"
#include "../input/vrmap_gowr.h"
#include "../vr/xr.h"
#include "../stereo/headcam_gowr.h"
#include "../stereo/skinprev.h"
#include "../stereo/mvfix12.h"
#include "../diag/crash_gowr.h"
#include "../diag/shot.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/log.h"
#include "../core/perf.h"
#include "../core/blend.h"
#include "../core/vec3.h"
#include "../stereo/r1gowr.h"
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gowvr::fp {
namespace hudcuts = gowvr::vr::hudcuts;  // (vr/hudcuts.h: the headset HUD's cuts around the DLC's screens)
namespace {

// tools/re/hookgen.py 0x140542920: push rbp; push rbx; push rsi; push rdi (5 bytes stolen)
constexpr HookSite kRenderPoseCopy{"RenderPoseCopy", 0x140542920, 5,
    {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x8d, 0x6c, 0x24, 0xc9, 0x48, 0x81, 0xec, 0xa0}};
using PFN_PoseCopy = void(__fastcall*)(int64_t* inst);
PFN_PoseCopy o_PoseCopy = nullptr;
uint8_t* g_base = nullptr;
constexpr uint64_t kFrameEpochVa = 0x14377fe30;  // frame allocator generation (FUN_1403771a0 increments it)

constexpr uint64_t kHashRoot = 0xfe57caacf699afe4ull;   // HeroA00
constexpr uint64_t kHashHead = 0xf2648c102f472469ull;   // JOHead1
constexpr uint64_t kHashNeck = 0xf14d9a553fdad7ccull;   // JONeck1
constexpr uint64_t kHashChest = 0xf1bc142992438c01ull;  // JOBack3
constexpr uint64_t kHashEyeL = 0xe5c906c7cf6a0d27ull, kHashEyeR = 0xe2b5b598d6973beeull;
// [ROOMSCALE 2026-12-09] the legs for the physical crouch: JO<Side>UpperLeg1 -> JO<Side>LowerLeg1 -> JO<Side>Ankle1, the same
// names and chain on Kratos, teen and young Atreus (tools/re/rigcheck_gowr.py loader on the game files: Kratos 168 / 187 / 213
// and 167 / 181 / 208, thigh 0.48 shin 0.49 m; teen Atreus 0.41 / 0.41; young Atreus 0.31 / 0.31)
constexpr uint64_t kLegHip[2] = {0x05c1013a10bd64fbull, 0xe783ffc2237c87fdull};
constexpr uint64_t kLegKnee[2] = {0xa468a016804c74d7ull, 0x21f5fa8bcf6cde5cull};
constexpr uint64_t kLegAnkle[2] = {0xdb45674570ee77c5ull, 0xc2724253fd17817dull};
// [side] 0 left, 1 right
constexpr uint64_t kUpper[2] = {0x05c2b5ca793d4bf2ull, 0xe783988515993319ull};
constexpr uint64_t kLower[2] = {0xa46a6b3097288180ull, 0x21ead304ebcdad0bull};
constexpr uint64_t kWrist[2] = {0x6de47b0b82506234ull, 0x3626a7d4c72e93aeull};
// playbook 14.13 point 3: <Side>LowerArm1Twist0..4 (the game's hash of the names; tools/re/rigcheck_gowr.H)
constexpr uint64_t kTwist[2][5] = {
    {0xf6c3c17b3a8a2a13, 0xf6c3c17b3a8a2e00, 0xf6c3c17b3a8a2231, 0xf6c3c17b3a8a261e, 0xf6c3c17b3a8a3a6f},
    {0x5662ede04ea240d4, 0x5662ede04ea24cfb, 0x5662ede04ea248ea, 0x5662ede04ea25499, 0x5662ede04ea25088}};
// fingers [side][thumb, index, middle, ring, little][segment A, B, C]
constexpr uint64_t kFinger[2][5][3] = {
    {{0x28051124829b21d7ull, 0x2805112482c892a4ull, 0x2805112482b92b32ull},
     {0xe73cb9464e14a710ull, 0xe73cb9464e245ffdull, 0xe73cb9464ef9aa93ull},
     {0x209a00cb35e9fec1ull, 0x209a00cb35f9454full, 0x209a00cb3584ed3eull},
     {0x370cd28a73035265ull, 0x370cd28a73305531ull, 0x370cd28a72a4b700ull},
     {0x6971584a26dcf51aull, 0x6971584a26e34064ull, 0x6971584a26fcc7b5ull}},
    {{0x09ca0df5cebe86aaull, 0x09ca0df5ce8f819bull, 0x09ca0df5cf5a1b4eull},
     {0xa1f7239146863d2bull, 0xa1f7239146962478ull, 0xa1f7239146a63fcaull},
     {0x268ead8706316598ull, 0x268ead870640668full, 0x268ead870650c506ull},
     {0xa3d81037359dbae7ull, 0xa3d8103735adb831ull, 0xa3d8103735bdb902ull},
     {0x31e720ba87a19f6aull, 0x31e720ba87b1967full, 0x31e720ba87818d0cull}}};
// weapon points (children of zeroJoint, animated by the game into the hands / onto the arm)
constexpr uint64_t kWeaponPts[] = {
    0xb41408d8ad411e00ull,  // JOMeleeWeapon1 (the axe in the right hand)
    0xb41408d8ad410271ull,  // JOMeleeWeapon2
    0x08eae59373302b22ull,  // JORightBladeWeapon1
    0x6fc442db7837895aull,  // JOLeftBladeWeapon1
    0x64d3729a5b874c38ull,  // JOshieldWeapon1
    0xbc64c9f97f158a57ull,  // JOBowWeapon1
    0x8b8c63fb5753ceb3ull,  // JOSpearWeapon1 (GoWR owner 2026-11-28: the spear's point in the right hand - carried by it)
    0x8b8c63fb5753caa2ull,  // JOSpearWeapon2
    // GoWR owner 2026-12-07 ("make sure the item will be good in hand and appear right"): Atreus' Mask - its weapon point
    // JOMaskWeapon1 (Atreus00 joint 72, a child of zeroJoint; the Mask object hangs on it), which the game moves onto a hand
    // holster (JOMaskHolster1_JOLeftWrist1_0 / _JORightWrist1_0, ANM_atreus00's outputs) while he holds it. Carried with the
    // game's own grip by the drawn hand that holds it - only during his Mask moves (MaskMoveNow): stowed on the quiver at his
    // back-left hip (JOMaskHolster1_JOQuiverWeapon1_0) it is ~0.25 m from a lowered left wrist
    0x9fd47de1e2e0800aull,  // JOMaskWeapon1 (keep LAST: kMaskPt)
};
constexpr int kNumWeaponPts = (int)(sizeof(kWeaponPts) / sizeof(kWeaponPts[0]));
constexpr int kMaskPt = kNumWeaponPts - 1;
// his Mask moves (wad_r_atreus00.dcb: envAtreusMaskEquip / _Fast, envAtreusMaskEquipLoop, envAtreusMaskUnequip / _Fast)
bool MaskMoveNow() {
    const char* a = FpAnimName();
    return a && strstr(a, "AtreusMask") != nullptr;
}
constexpr int kMaxJ = 4096;

struct Rig {
    uint8_t* skel = nullptr;
    int count = 0;
    bool ordered = false;  // every parent index below its child (one pass propagates)
    int head = -1, neck = -1, chest = -1, eyeL = -1, eyeR = -1;
    int upper[2] = {-1, -1}, lower[2] = {-1, -1}, wrist[2] = {-1, -1};
    int clav[2] = {-1, -1}, clavChest[2] = {-1, -1};  // GoW 2018: the shoulder's parent (clavicle) and its parent
    int finger[2][5][3];
    int weapon[kNumWeaponPts];
    int nHide = 0;
    uint16_t hide[1024];
    int nNeckHide = 0;  // GoW 2018 D-120 / D-228b: the neck list, shrunk onto the neck base before the head collapse
    uint16_t neckHide[512];
    uint8_t headJ[kMaxJ];  // 1 = in the head / neck hide lists (drawn collapsed)
    int nGem = 0;  // GoW 2018 D-164..D-174: the axe-gem glow joints (axegem_* under the root, their part_ / emit_ children)
    uint16_t gem[16];
    int16_t parent[kMaxJ];
    uint8_t role[kMaxJ];  // 0 none, 1 finger joint (explicit), 2 weapon point
    bool armOk[2] = {false, false};
    bool fingersOk[2] = {false, false};
    // from the bind pose (rig constants)
    Mat4 wristFromHand[2];  // O: the wrist joint's frame relative to the hand frame (vec3.h HandFrame)
    const float* invBind = nullptr;  // count x 4x4 (skeleton definition)
    // playbook 14.12 / 14.13: each finger joint's BIND local rotation on its parent (the rig's rest shape: the knuckles'
    // splay and twist) and that rotation's curl about the joint's own X (deg, toward -Z), [side][finger][A, B, C]
    Mat4 fingerRest[2][5][3];
    float fingerRestCurl[2][5][3];
    // playbook 14.13 point 3: the forearm twist joints <Side>LowerArm1Twist0..4 (Kratos 1065 .. 1068 / 1104 .. 1107, teen
    // Atreus the same names; -1 = none)
    int twist[2][5];
    // [ROOMSCALE 2026-12-09] the legs (hip, knee, ankle joints; legOk: both chains found, parent to child)
    int legHip[2] = {-1, -1}, legKnee[2] = {-1, -1}, legAnkle[2] = {-1, -1};
    bool legOk = false;
};
Rig g_rig;  // built / rebuilt under g_heroLock
// the gem joints for the link hook (job threads): joints < 128 as bits
std::atomic<uint64_t> g_gemBits[2] = {0, 0};
// one of Kratos' weapon points (JOMeleeWeapon joints) in the current rig (read without the lock: ints, rebuilt rarely)
bool IsWeaponPoint(int j) {
    if (j <= 0) return false;
    for (int w = 0; w < kNumWeaponPts; ++w)
        if (g_rig.weapon[w] == j) return true;
    return false;
}
bool IsGemJoint(int j) { return j > 0 && j < 128 && ((g_gemBits[j >> 6].load(std::memory_order_relaxed) >> (j & 63)) & 1); }
// GoWR rig (player dump 2026-10-21): axegem_dots_after1 / axegem_dots_burst1 / axegem_smoke1 (joints 2-4, under the
// root, flags 0x22 - the game writes them on ITS axe every frame), part_ / emit_ children 72-78
constexpr uint64_t kGemRoots[3] = {0xd3d21adde185e87dull, 0xa2e8aac1dc8933cdull, 0x538adb57e22e5967ull};
SRWLOCK g_heroLock = SRWLOCK_INIT;

SRWLOCK g_planLock = SRWLOCK_INIT;
DrawPlan g_plan;
bool g_planOn = false;

// the hero's published copy of the current frame (items read it)
struct HeroPub {
    uint32_t epoch = 0;
    bool valid = false;
    int count = 0;
    Mat4 root{}, rootD{};
    Mat4 orig[kMaxJ];
    Mat4 drawn[kMaxJ];
    uint8_t changed[kMaxJ];  // 1 = drawn differs from orig (arms, carried weapon points)
};
HeroPub g_pub;
SRWLOCK g_pubLock = SRWLOCK_INIT;

// items whose copy came before Kratos' in this frame
struct Pending { int64_t* inst; uint8_t* obj; int joint; uint32_t epoch; };
constexpr int kMaxPending = 96;
Pending g_pending[kMaxPending];
int g_nPending = 0;  // under g_pubLock (exclusive)

// per-item continuity (D-229i): the local placement on the drawn joint accepted last time
struct ItemTrack { uint8_t* obj = nullptr; Mat4 local{}; uint32_t epoch = 0; };
constexpr unsigned kTracks = 256;
ItemTrack g_track[kTracks];  // under g_pubLock (exclusive)

// weapon points with an item hanging on them (time of the last sighting) - "the axe is in the hand"
std::atomic<ULONGLONG> g_weaponSeen[kNumWeaponPts];
// items carried at a game hand without a link (ItemCopy, the 2018 rule): the last time per hand / the axe / the shield
std::atomic<ULONGLONG> g_handCarry[2], g_axeCarry{0}, g_shieldCarry{0};
bool g_carryWas[2] = {false, false};  // under g_pubLock (exclusive): a hand carried an item at the last hero copy
// under g_pubLock (exclusive): what it carried. GoWR owner 2026-12-15 crash (GoWR.exe.28624.dmp: 0xc0000409 in
// sprintf_s<48> from ItemCopy on the Blade of Olympus' first light attack): the 12-10 name "the Blade of Olympus (on the left
// wrist holster 1163, kept in the right hand)" is 78 characters - sprintf_s ends the process on a name that does not fit.
// 96 characters now, every write truncates (_snprintf_s _TRUNCATE), and kBooKeptName is checked to fit when compiled
char g_carryName[2][96] = {};
#define kBooKeptName "the Blade of Olympus (on the left wrist holster %d, kept in the right hand)"
static_assert(sizeof("the Blade of Olympus (on the left wrist holster -2147483648, kept in the right hand)") <=
                  sizeof(g_carryName[0]),
              "the longest carry name must fit g_carryName");
std::atomic<int> g_carryLogs{0};
// the axe's weapon point in the right hand with nothing following it (auto item diagnostic, once a session)
ULONGLONG g_axePtSince = 0;
bool g_autoDiagDone = false;
std::atomic<int> g_weaponCarrier[kNumWeaponPts];  // -1 none, 0 left, 1 right (last hero copy)

SRWLOCK g_stateLock = SRWLOCK_INIT;
BodyDrawState g_state;
std::atomic<uint64_t> g_heroCopies{0}, g_itemsMoved{0}, g_itemsKept{0}, g_hidden{0}, g_pendingDropped{0};
std::atomic<bool> g_hideTest{false};
std::atomic<uint8_t*> g_testSkel{nullptr};
std::atomic<bool> g_inBoat{false};  // the boat's docking state (hk_BoatDock, below); a new hero rig starts outside it
// the hands' game / drawn wrists of the last two hero copies (DrawnHandCorrection: the hit test's spheres on the drawn hands)
struct HandCorr { bool valid = false; uint32_t epoch = 0; Mat4 game{}, drawn{}; };
HandCorr g_handCorr[2][2];  // [0 latest, 1 previous][hand]
SRWLOCK g_handCorrLock = SRWLOCK_INIT;

uint32_t Epoch() { return *(volatile uint32_t*)(((uint8_t*)GameVa(kFrameEpochVa))); }

Mat4 Load(const float* p) {
    Mat4 m;
    memcpy(&m, p, sizeof(m));
    return m;
}
void Store(float* p, const Mat4& m) { memcpy(p, &m, sizeof(m)); }
Mat4 WithScaleOf(const Mat4& rot, const Mat4& like) {  // rot's unit rows scaled by like's row lengths
    Mat4 r = rot;
    for (int i = 0; i < 3; ++i) SetRow(r, i, Row(rot, i) * Len(Row(like, i)));
    return r;
}

// ---- rig ------------------------------------------------------------------------------------------------------------
// GoWR owner 2026-11-29 ("his both hands need to be turned 90 degrees to the right and then 90 degrees forward"): the
// owner's 00:50 log - "drawbody: left hand bind (1257 joints): wrist 358 at (-0.00 -0.00 -0.00), middle-wrist (0.00 0.00
// 1.00), index-little (1.00 0.00 0.00)": Atreus' runtime inverse-bind table is IDENTITY (every joint at the origin; those
// axes are HandFrame's fallbacks), so his hand frame (wristFromHand), his fingers' rest shapes and the neck list were
// built from nothing - the hands came out ~90 deg off the controllers (the 21:30 build's atreus_grip_yaw / _pitch 90 / 90
// was a guess on top of it; tools/re: from that build the closest simple turn back is "90 right, then 90 forward" - the
// owner's own words). The game skins in the rig file's model space (MESH_atreus00_0 record 25 - his forearms and hands -
// sits on the rig file's bind hands), so his rigs (teen Atreus00, young Son00) take the RIG FILE's bind pose (fp/rigbinds.h,
// generated by tools/re/genrigbinds_gowr.py): matched by joint count, root hash and both wrists' hashes; its inverse binds
// built once. Kratos keeps the runtime table (it is his rig's: wrist 1064 at -0.60 1.29 -0.19). gowrvr.ini rig_file_binds 0
// = the runtime table as before
void SetBowWeaponPoint(int j);  // (below, BowCarrierAnswer)
const float* RigFileInvBind(int count, const uint64_t* h, const float* runtime) {
    static const bool on = config::GetFloat("rig_file_binds", 1.f) > 0.5f;
    if (!on || !h) return nullptr;
    constexpr int kN = (int)(sizeof(rigbinds::kTables) / sizeof(rigbinds::kTables[0]));
    static std::vector<float> inv[kN];
    static int told[kN] = {};
    for (int t = 0; t < kN; ++t) {
        const rigbinds::RigTable& T = rigbinds::kTables[t];
        if (T.count != count || h[0] != T.rootHash || h[T.wristL] != T.wristLHash || h[T.wristR] != T.wristRHash) continue;
        if (inv[t].empty()) {
            inv[t].resize((size_t)count * 16);
            for (int j = 0; j < count; ++j) {
                const float* b = T.bind + (size_t)j * 12;
                Mat4 W = Identity();
                SetRow(W, 0, V3{b[0], b[1], b[2]});
                SetRow(W, 1, V3{b[3], b[4], b[5]});
                SetRow(W, 2, V3{b[6], b[7], b[8]});
                SetPos(W, V3{b[9], b[10], b[11]});
                const Mat4 I = AffineInverse(W);
                memcpy(&inv[t][(size_t)j * 16], &I, sizeof(I));
            }
        }
        if (!told[t]++) {
            // (the evidence: how far the runtime table is from the rig file's - identity entries, the worst place)
            int ident = 0;
            float worst = 0.f;
            for (int j = 0; runtime && j < count; ++j) {
                const Mat4 rt = Load(runtime + (size_t)j * 16);
                bool id = true;
                for (int r = 0; r < 4 && id; ++r)
                    for (int c = 0; c < 4 && id; ++c) id = fabsf(rt.m[r][c] - (r == c ? 1.f : 0.f)) < 1e-5f;
                ident += id;
                const Mat4 bw = AffineInverse(rt), fw = AffineInverse(Load(&inv[t][(size_t)j * 16]));
                if (Finite(bw)) worst = fmaxf(worst, Len(Pos(bw) - Pos(fw)));
            }
            Log("drawbody: %s rig (%d joints) - the RIG FILE's bind pose used (fp/rigbinds.h); the runtime inverse-bind "
                "table: %d of %d joints identity, places up to %.3f m from the rig file's%s", T.name, count, ident, count, worst,
                runtime ? "" : " (no runtime table)");
        }
        return inv[t].data();
    }
    return nullptr;
}
bool BuildRig(uint8_t* skel) {
    Rig& r = g_rig;
    r = Rig{};
    r.skel = skel;
    r.count = *(short*)(skel + 0xba);
    if (r.count < 2 || r.count > kMaxJ) return false;
    const uint64_t* h = *(const uint64_t**)(skel + 0x70);
    const uint64_t* hier = *(const uint64_t**)(skel + 0x58);
    for (auto& tw : r.twist)
        for (int& x : tw) x = -1;
    for (auto& s : r.finger)
        for (auto& f : s)
            for (int& k : f) k = -1;
    for (int& w : r.weapon) w = -1;
    r.ordered = true;
    for (int j = 0; j < r.count; ++j) {
        r.parent[j] = (int16_t)(hier[j] >> 48);
        if (j > 0 && (r.parent[j] < 0 || r.parent[j] >= j)) r.ordered = false;
        const uint64_t x = h[j];
        if (x == kHashHead) r.head = j;
        else if (x == kHashNeck) r.neck = j;
        else if (x == kHashChest) r.chest = j;
        else if (x == kHashEyeL) r.eyeL = j;
        else if (x == kHashEyeR) r.eyeR = j;
        for (int s = 0; s < 2; ++s) {
            if (x == kUpper[s]) r.upper[s] = j;
            if (x == kLower[s]) r.lower[s] = j;
            if (x == kWrist[s]) r.wrist[s] = j;
            for (int f = 0; f < 5; ++f)
                for (int g = 0; g < 3; ++g)
                    if (x == kFinger[s][f][g]) { r.finger[s][f][g] = j; r.role[j] = 1; }
            for (int k = 0; k < 5; ++k)
                if (x == kTwist[s][k]) r.twist[s][k] = j;
            if (x == kLegHip[s]) r.legHip[s] = j;  // [ROOMSCALE 2026-12-09]
            if (x == kLegKnee[s]) r.legKnee[s] = j;
            if (x == kLegAnkle[s]) r.legAnkle[s] = j;
        }
        for (int w = 0; w < kNumWeaponPts; ++w)
            if (x == kWeaponPts[w]) { r.weapon[w] = j; r.role[j] = 2; }
    }
    r.legOk = true;  // [ROOMSCALE 2026-12-09]
    for (int s = 0; s < 2; ++s)
        r.legOk = r.legOk && r.legHip[s] > 0 && r.legKnee[s] > 0 && r.legAnkle[s] > 0 &&
                  r.parent[r.legKnee[s]] == r.legHip[s] && r.parent[r.legAnkle[s]] == r.legKnee[s];
    r.nGem = 0;
    for (int j = 1; j < r.count && r.nGem < 16; ++j)
        for (uint64_t g : kGemRoots)
            if (h[j] == g || (r.parent[j] > 0 && h[r.parent[j]] == g)) { r.gem[r.nGem++] = (uint16_t)j; break; }
    {
        uint64_t bits[2] = {0, 0};
        for (int i = 0; i < r.nGem; ++i)
            if (r.gem[i] < 128) bits[r.gem[i] >> 6] |= 1ull << (r.gem[i] & 63);
        g_gemBits[0] = bits[0];
        g_gemBits[1] = bits[1];
    }
    auto under = [&](int j, int a) {  // j is a or below it
        for (int k = j, guard = 0; k >= 0 && guard < 64; k = k > 0 ? r.parent[k] : -1, ++guard)
            if (k == a) return true;
        return false;
    };
    if (r.head >= 0) {
        // GoW 2018 body.cpp: the head anchor and everything under it, plus the anchor's siblings (2018 410, the upper
        // neck / beard base)
        const int par = r.head > 0 ? r.parent[r.head] : -1;
        for (int j = 0; j < r.count && r.nHide < 1024; ++j)
            if (under(j, r.head) || (j > 0 && par >= 0 && r.parent[j] == par)) r.hide[r.nHide++] = (uint16_t)j;
    }
    memset(r.headJ, 0, sizeof(r.headJ));
    for (int i = 0; i < r.nHide; ++i) r.headJ[r.hide[i]] = 1;
    // bind pose: skeleton definition +0x60, inverse bind matrices at def + u32[def + 8] (FUN_140542190)
    const uint8_t* def = *(const uint8_t**)(skel + 0x60);
    if (def && *(const int*)(def + 4) != 0) r.invBind = (const float*)(def + *(const uint32_t*)(def + 8));
    // GoWR 2026-11-29: Atreus' rigs - the rig file's bind pose (RigFileInvBind, above: his runtime table is identity)
    if (const float* rb = RigFileInvBind(r.count, h, r.invBind)) r.invBind = rb;
    {   // GoWR 2026-11-29: his bow weapon point JOBowWeapon1 (BowCarrierAnswer: its reads on the drawn bow)
        int bwp = -1;
        for (int w = 0; w < kNumWeaponPts; ++w)
            if (kWeaponPts[w] == 0xbc64c9f97f158a57ull) bwp = r.weapon[w];
        SetBowWeaponPoint(bwp);
    }
    for (int s = 0; s < 2; ++s) {
        r.armOk[s] = r.upper[s] > 0 && r.lower[s] > 0 && r.wrist[s] > 0 && r.parent[r.lower[s]] == r.upper[s] &&
                     r.parent[r.wrist[s]] == r.lower[s];
        r.clav[s] = r.upper[s] > 0 ? r.parent[r.upper[s]] : -1;
        r.clavChest[s] = r.clav[s] > 0 ? r.parent[r.clav[s]] : -1;
        bool fok = r.invBind != nullptr;
        for (int f = 0; f < 5; ++f)
            for (int g = 0; g < 3; ++g) fok &= r.finger[s][f][g] > 0;
        r.fingersOk[s] = fok;
        for (int f = 0; f < 5 && fok; ++f)  // playbook 14.12 / 14.13: the rest shape and its curl, per joint (both hands)
            for (int g = 0; g < 3; ++g) {
                const int j = r.finger[s][f][g], p = r.parent[j];
                Mat4 R{};
                R.m[0][0] = R.m[1][1] = R.m[2][2] = R.m[3][3] = 1.f;
                float curlDeg = 0.f;
                if (p > 0) {
                    const Mat4 bj = Unscaled(AffineInverse(Load(r.invBind + (size_t)j * 16)));
                    const Mat4 bp = Unscaled(AffineInverse(Load(r.invBind + (size_t)p * 16)));
                    R = Mul(bj, RigidInverse(bp));
                    SetPos(R, V3{0, 0, 0});
                    // the X part of R (tools/re/fingercheck_gowr.py curl_x): angle x (-axis.x), axis from R's skew part
                    const float ax = R.m[1][2] - R.m[2][1], ay = R.m[2][0] - R.m[0][2], az = R.m[0][1] - R.m[1][0];
                    const float n2 = sqrtf(ax * ax + ay * ay + az * az);
                    const float ang = acosf(fminf(fmaxf((R.m[0][0] + R.m[1][1] + R.m[2][2] - 1.f) * 0.5f, -1.f), 1.f));
                    if (n2 > 1e-6f) curlDeg = -ax / n2 * ang * 57.29578f;
                    if (!Finite(R) || !std::isfinite(curlDeg)) {
                        R = Mat4{};
                        R.m[0][0] = R.m[1][1] = R.m[2][2] = R.m[3][3] = 1.f;
                        curlDeg = 0.f;
                    }
                }
                r.fingerRest[s][f][g] = R;
                r.fingerRestCurl[s][f][g] = curlDeg;
            }
        if (r.armOk[s] && r.invBind && r.finger[s][1][0] > 0 && r.finger[s][2][0] > 0 && r.finger[s][4][0] > 0) {
            const Mat4 bw = AffineInverse(Load(r.invBind + (size_t)r.wrist[s] * 16));
            const Mat4 bi = AffineInverse(Load(r.invBind + (size_t)r.finger[s][1][0] * 16));
            const Mat4 bm = AffineInverse(Load(r.invBind + (size_t)r.finger[s][2][0] * 16));
            const Mat4 bl = AffineInverse(Load(r.invBind + (size_t)r.finger[s][4][0] * 16));
            const Mat4 hb = HandFrame(Pos(bm) - Pos(bw), Pos(bl) - Pos(bi), s == 1, Pos(bw));
            r.wristFromHand[s] = Mul(Unscaled(bw), RigidInverse(hb));
            {   // (GoWR owner 2026-11-28, Atreus' hands turned 90 deg: the runtime bind data, against the wad's - rigcheck)
                const V3 f = Norm(Pos(bm) - Pos(bw), V3{0, 0, 1}), l = Norm(Pos(bl) - Pos(bi), V3{1, 0, 0});
                const Mat4& O = r.wristFromHand[s];
                Log("drawbody: %s hand bind (%d joints): wrist %d at (%.2f %.2f %.2f), middle-wrist (%.2f %.2f %.2f), "
                    "index-little (%.2f %.2f %.2f) | wrist in the hand frame x(%.2f %.2f %.2f) y(%.2f %.2f %.2f) z(%.2f %.2f %.2f)",
                    s ? "right" : "left", r.count, r.wrist[s], Pos(bw).x, Pos(bw).y, Pos(bw).z, f.x, f.y, f.z, l.x, l.y, l.z,
                    O.m[0][0], O.m[0][1], O.m[0][2], O.m[1][0], O.m[1][1], O.m[1][2], O.m[2][0], O.m[2][1], O.m[2][2]);
            }
        } else {
            r.armOk[s] = false;
        }
    }
    // GoW 2018 D-120 / D-228b (owner 2018: "remove the upper neck and bottom neck beard"): the neck bone, everything under
    // it that the head collapse does not take, and any other joint (not an ancestor of the head) within 9 cm of the neck ->
    // head segment - never the arm chains (clavicle, shoulder and below; a helper under a clavicle can go). 2018 measured
    // it on a clean third-person pose; here on the bind pose. gowrvr.ini neck_hide 0 = the head alone
    static const bool neckOn = config::GetFloat("neck_hide", 1.f) > 0.5f;
    if (neckOn && r.head > 0 && r.neck > 0) {
        static uint8_t inHead[kMaxJ];
        memset(inHead, 0, (size_t)r.count);
        for (int i = 0; i < r.nHide; ++i) inHead[r.hide[i]] = 1;
        auto bindPos = [&](int j) { return Pos(AffineInverse(Load(r.invBind + (size_t)j * 16))); };
        const V3 a = r.invBind ? bindPos(r.neck) : V3{0, 0, 0}, d = r.invBind ? bindPos(r.head) - a : V3{0, 0, 0};
        const float dd = Dot(d, d);
        for (int j = 1; j < r.count && r.nNeckHide < 512; ++j) {
            if (inHead[j]) continue;
            bool arm = false;
            for (int s = 0; s < 2 && !arm; ++s)
                arm = (r.clav[s] > 0 && j == r.clav[s]) || (r.upper[s] > 0 && under(j, r.upper[s]));
            if (arm) continue;
            bool take = under(j, r.neck);
            if (!take && r.invBind && dd > 1e-8f && !under(r.head, j)) {  // (not the chest / spine / root chain)
                const V3 q = bindPos(j) - a;
                const float t = fmaxf(0.f, fminf(1.f, Dot(q, d) / dd));
                take = Len(q - d * t) < 0.09f;
            }
            if (take) r.neckHide[r.nNeckHide++] = (uint16_t)j;
        }
        for (int i = 0; i < r.nNeckHide; ++i) r.headJ[r.neckHide[i]] = 1;
    }
    Log("drawbody: hero rig %p - %d joints (ordered %d), head %d (%d hidden, neck list %d) neck %d chest %d eyes %d/%d; "
        "arms L %d R %d (upper %d/%d lower %d/%d wrist %d/%d), fingers L %d R %d, bind pose %s; weapon points %d %d %d %d %d %d",
        (void*)skel, r.count, r.ordered, r.head, r.nHide, r.nNeckHide, r.neck, r.chest, r.eyeL, r.eyeR, r.armOk[0],
        r.armOk[1], r.upper[0], r.upper[1], r.lower[0], r.lower[1], r.wrist[0], r.wrist[1], r.fingersOk[0], r.fingersOk[1],
        r.invBind ? "found" : "MISSING", r.weapon[0], r.weapon[1], r.weapon[2], r.weapon[3], r.weapon[4], r.weapon[5]);
    return true;
}

// ---- the arm --------------------------------------------------------------------------------------------------------
struct ArmWork {
    Mat4 newUpper, newLower, newWrist;
    bool done = false;
    float short_ = 0.f;
    float wristTwist = 0.f;  // playbook 14.13: the part of the controller's extra roll left at the wrist (rad, about axis)
    V3 axis{0, 0, 0};        // the drawn forearm's direction (character space)
};
// hinge axes (elbow bend) in the upper / lower arm frames, measured on bent animation frames (rig constant)
V3 g_hingeU[2], g_hingeL[2];
bool g_haveHinge[2] = {false, false};

ArmWork SolveArm(int s, const float* m, const Mat4& handChar) {
    const Rig& r = g_rig;
    ArmWork w;
    const Mat4 U = Load(m + (size_t)r.upper[s] * 16), L = Load(m + (size_t)r.lower[s] * 16),
               W = Load(m + (size_t)r.wrist[s] * 16);
    const V3 S = Pos(U), E0 = Pos(L), W0 = Pos(W);
    const float a = Len(E0 - S), b = Len(W0 - E0);
    if (a < 0.05f || b < 0.05f || a > 1.f || b > 1.f) return w;
    const Mat4 Ur = Unscaled(U), Lr = Unscaled(L);
    // hinge axis from the animation when the elbow is clearly bent (|sin| > 0.25), kept per rig
    const V3 cr = Cross(E0 - S, W0 - E0);
    if (Len(cr) > 0.25f * a * b) {
        const V3 n0 = Norm(cr);
        const V3 hu = XformDir(n0, RigidInverse(RotPart(Ur))), hl = XformDir(n0, RigidInverse(RotPart(Lr)));
        if (!g_haveHinge[s]) { g_hingeU[s] = hu; g_hingeL[s] = hl; g_haveHinge[s] = true; }
        else { g_hingeU[s] = Norm(g_hingeU[s] * 0.98f + hu * 0.02f); g_hingeL[s] = Norm(g_hingeL[s] * 0.98f + hl * 0.02f); }
    }
    // target wrist (character space of the DRAWN root). GoW 2018 arms.cpp: the elbow pole from the BODY (the hand's
    // rotation must not swing the elbow): down, out, a bit back = norm((0,-1,0) + right x 0.45 side + back x 0.25)
    static const float bend = config::GetFloat("arm_pole_side", 0.45f), back = config::GetFloat("arm_pole_back", 0.25f);
    const float side = s == 1 ? 1.f : -1.f;
    const V3 poleDir = Norm(V3{side * bend, -1.f, back});
    if (!g_haveHinge[s]) {  // not measured yet: the bend plane of the pole, as the animation's elbow would
        const V3 n0 = Norm(Cross(Norm(E0 - S), poleDir));
        g_hingeU[s] = XformDir(n0, RigidInverse(RotPart(Ur)));
        g_hingeL[s] = XformDir(n0, RigidInverse(RotPart(Lr)));
    }
    V3 T = Pos(handChar);
    V3 st = T - S;
    float d = Len(st);
    const float dmax = a + b - 0.005f, dmin = fabsf(a - b) + 0.01f;  // GoW 2018 arms.cpp
    const V3 dir = Norm(st, Norm(W0 - S));
    if (d > dmax) { w.short_ = d - dmax; d = dmax; T = S + dir * d; }
    if (d < dmin) { d = dmin; T = S + dir * d; }
    V3 perp = poleDir - dir * Dot(poleDir, dir);
    if (Len(perp) < 1e-3f) perp = Norm(Cross(dir, V3{side, 0, 0}));
    perp = Norm(perp);
    const float x = (a * a - b * b + d * d) / (2.f * d);
    const float hgt = sqrtf(fmaxf(a * a - x * x, 0.f));
    const V3 E1 = S + dir * x + perp * hgt;
    const V3 n1 = Norm(Cross(perp, dir));  // the hinge (same sense as (E-S) x (W-E))
    auto frameMap = [](V3 boneLocal, V3 hingeLocal, V3 boneChar, V3 hingeChar) {
        const V3 bl = Norm(boneLocal), hl = Norm(hingeLocal - bl * Dot(hingeLocal, bl), {0, 0, 1});
        const V3 bc = Norm(boneChar), hc = Norm(hingeChar - bc * Dot(hingeChar, bc), {0, 0, 1});
        Mat4 A = Identity(), B = Identity();
        SetRow(A, 0, bl); SetRow(A, 1, hl); SetRow(A, 2, Cross(bl, hl));
        SetRow(B, 0, bc); SetRow(B, 1, hc); SetRow(B, 2, Cross(bc, hc));
        Mat4 At = Identity();  // A^-1 = A^T
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) At.m[i][j] = A.m[j][i];
        return Mul(At, B);
    };
    // upper arm
    const V3 boneU = XformDir(Norm(E0 - S), RigidInverse(RotPart(Ur)));
    Mat4 Rnu = frameMap(boneU, g_hingeU[s], E1 - S, n1);
    // lower arm (before its share of the wrist twist)
    const V3 boneL = XformDir(Norm(W0 - E0), RigidInverse(RotPart(Lr)));
    const V3 dirL = Norm(T - E1);
    Mat4 Rnl = frameMap(boneL, g_hingeL[s], dirL, n1);
    // the wrist as the controller has it: O x hand frame (rig constant O from the bind pose)
    Mat4 Wt = Mul(r.wristFromHand[s], handChar);
    SetPos(Wt, T);
    // the twist between the wrist carried by the new forearm and the target, about the forearm: arm_twist_share of it
    // goes into the forearm (2018 D-159: the elbow / forearm takes part of it, no candy-wrapper wrist)
    {
        Mat4 Lnew = WithScaleOf(Rnl, L);
        SetPos(Lnew, E1);
        const Mat4 Wc = Mul(Mul(W, AffineInverse(L)), Lnew);  // wrist carried rigidly by the new forearm
        int k = 0;
        float best = 2.f;
        for (int i = 0; i < 3; ++i) {
            const float dd = fabsf(Dot(Norm(Row(Wc, i)), dirL));
            if (dd < best) { best = dd; k = i; }
        }
        V3 vc = Norm(Row(Wc, k)), vt = Norm(Row(Wt, k));
        vc = Norm(vc - dirL * Dot(vc, dirL));
        vt = Norm(vt - dirL * Dot(vt, dirL));
        // GoW 2018 arms.cpp: unwrapped against the last solve and held within a human range (+-2.6 rad); g_rollShare
        // 0.6 of it on the forearm, the rest at the wrist
        float tw = atan2f(Dot(Cross(vc, vt), dirL), Dot(vc, vt));
        static float lastTw[2] = {0.f, 0.f};
        float dr = tw - lastTw[s];
        while (dr > 3.14159265f) dr -= 6.2831853f;
        while (dr < -3.14159265f) dr += 6.2831853f;
        tw = fmaxf(-2.6f, fminf(2.6f, lastTw[s] + dr));
        lastTw[s] = tw;
        static const float share = config::GetFloat("arm_twist_share", 0.6f);
        Rnl = Mul(Rnl, AxisAngle(dirL, tw * share));
        w.wristTwist = tw * (1.f - share);
        w.axis = dirL;
    }
    w.newUpper = WithScaleOf(Rnu, U);
    SetPos(w.newUpper, S);
    w.newLower = WithScaleOf(Rnl, L);
    SetPos(w.newLower, E1);
    w.newWrist = WithScaleOf(Unscaled(Wt), W);
    SetPos(w.newWrist, T);
    w.done = Finite(w.newUpper) && Finite(w.newLower) && Finite(w.newWrist);
    return w;
}

// ---- the hero -------------------------------------------------------------------------------------------------------
Mat4 g_D[kMaxJ];          // per joint: orig^-1 x drawn (valid where g_dirty)
Mat4 g_calm[kMaxJ];       // D-232: the last calm pose (character space), for the hit-reaction freeze
int g_calmCount = 0;
Mat4 g_stand[kMaxJ], g_seat[kMaxJ];  // GoW 2018 D-307 / D-308: the standing pose (climbing by hand), the seated one (rowing)
int g_standCount = 0, g_seatCount = 0;
// GoW 2018 D-181 / D-219c (GoWR 2026-12-10): the seated pose's eye midpoint (root space) for the boat's view (fp_gowr)
std::atomic<bool> g_seatEyeOk{false};
std::atomic<float> g_seatEye[3] = {0.f, 0.f, 0.f};
// GoW 2018 D-308b .. D-308e (GoWR owner 2026-12-10 "the stick paddle in hands"): this frame's paddle hold - set by the pose
// copy when it put both wrists on the paddle's grips (fp/paddlerules.h); Correct puts the paddle object (rig paddle00 on
// JOMeleeWeapon2) in the DRAWN top fist from it (under g_pubLock)
struct PaddleUse { uint32_t epoch = 0; int side = 1; bool on = false; };
PaddleUse g_paddleUse;
std::atomic<uint64_t> g_paddlePlaced{0}, g_paddleFrames{0};
std::atomic<int> g_paddleLowOffMm{0};  // the lower wrist's distance from its controller's place (mm, max over 10 s)
uint64_t g_calmFrames = 0, g_frozenFrames = 0;
uint8_t g_dirty[kMaxJ];

// neckSave (optional): the neck list's matrices before they were shrunk (items on those joints keep the real ones);
// false: nothing hidden
bool HeadHide(float* m, Mat4* neckSave = nullptr) {
    const Rig& r = g_rig;
    if (r.nHide == 0 || r.neck < 0 || r.chest < 0) return false;
    const float* nk = m + (size_t)r.neck * 16 + 12;
    const float* ch = m + (size_t)r.chest * 16 + 12;
    // GoW 2018 D-228b: the neck list onto the neck base first, then the head - every drawn frame the same hidden head and
    // neck (the neck base keeps its spot: the midpoint below is unchanged)
    const float nb[3] = {nk[0], nk[1], nk[2]};
    for (int i = 0; i < r.nNeckHide; ++i) {
        float* j = m + (size_t)r.neckHide[i] * 16;
        if (neckSave) memcpy(&neckSave[i], j, sizeof(Mat4));
        for (int a = 0; a < 3; ++a)
            for (int c = 0; c < 3; ++c) j[a * 4 + c] *= 0.001f;
        j[12] = nb[0]; j[13] = nb[1]; j[14] = nb[2];
    }
    float p[3] = {0.5f * (nk[0] + ch[0]), 0.5f * (nk[1] + ch[1]), 0.5f * (nk[2] + ch[2])};
    // D-120 / D-119: finite and >= 1 cm from the neck base (never a zero-length bone), else the neck base's own spot
    const float gx = p[0] - nb[0], gy = p[1] - nb[1], gz = p[2] - nb[2];
    if (!(std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) && gx * gx + gy * gy + gz * gz > 1e-4f))
        memcpy(p, nb, sizeof(p));
    for (int i = 0; i < r.nHide; ++i) {
        float* j = m + (size_t)r.hide[i] * 16;
        for (int a = 0; a < 3; ++a)
            for (int c = 0; c < 3; ++c) j[a * 4 + c] *= 0.001f;
        j[12] = p[0]; j[13] = p[1]; j[14] = p[2];
    }
    ++g_hidden;
    return true;
}

void Correct(int64_t* inst, uint8_t* obj, int joint, bool* moved);
void BladeObjLog();  // (below, with BladeObjectFix: the Blade objects' 10 s line)
bool CwFollowOn();  // inst[6] is local (below)

// the culling watch's objects (below): Kratos, his axe, his shield
std::atomic<uint8_t*> g_cullObj[3] = {nullptr, nullptr, nullptr};

// 2018 D-080 ShieldFold (owner 2018: "fist hits always activate the shield - nothing sends L1, it's part of the punch
// animation"; GoWR owner: "read how gowvr does the fist attacks - hiding the shield"). GoWR's bare-handed light attack
// is the shield combo too (attShieldComboLightL02a). While no weapon is in the hand and an attack plays without block
// (the game's L1) held, the shield object keeps its folded state: its joints in its root's frame (GoWR's copy holds
// them in character space = the root's frame), joints parked over 1 m from its root at their remembered world spot
// (remembered after 1 s of neither attacking nor blocking); faded back over 150 ms after the attack. Blocking opens it
// as always. GoWR's shield: 415 joints, root hash fb7442b70b32c8bf (flat itemdiag). gowrvr.ini shield_fold_punch 0 = off.
// GoWR owner 2026-10-22 ("still the shield is opening during every attack for like 2 seconds"; owner log: every attack
// of that session was attAxeLightCombo01 with the axe in the hand, and no fold was logged): Ragnarok's axe combos open
// the shield too, so the fold holds through every attack without block, whatever is in the hand. gowrvr.ini
// shield_fold_attacks 0 = bare-handed attacks only (2018's rule)
constexpr uint64_t kHashShieldRoot = 0xfb7442b70b32c8bfull;
constexpr int kFoldMax = 512;
// one render piece of the shield object: its folded joints (each piece has its own skeleton / pose copy)
struct FoldPose {
    Mat4 rel[kFoldMax], abs[kFoldMax];
    bool parked[kFoldMax];
    uint8_t flags[kFoldMax];  // the joints' visibility flags (inst[4]) in the folded state
    uint8_t* skel = nullptr;
    int n = 0;
    bool have = false;
};
constexpr int kFoldPieces = 4;
FoldPose g_foldPose[kFoldPieces];  // under g_pubLock (exclusive)
struct FoldState {
    bool have = false;
    Mat4 rootD{};          // the main piece's drawn root (the link reads of its joints)
    uint8_t* obj = nullptr;  // the shield object
    uint8_t* skel = nullptr;  // the main piece's skeleton
    ULONGLONG lastActive = 0, lastPunch = 0, peakLog = 0, holdUntil = 0, holdFrom = 0, lastBusy = 0;
    float peak = 0.f;
    int logs = 0, holdLogs = 0, foldedFrames = 0;
    bool sawOpen = false;  // the game's shield seen open during this hold
    ULONGLONG rememberedAt = 0, wAt = 0;  // the folded state last remembered; this frame's fold weight (for Kratos' bracer)
    float wNow = 0.f;
    ULONGLONG lastBlock = 0;  // block (L1) last held - an opening without it is folded at once
    int openLogs = 0;
    Mat4 rootRel{};           // the main piece's root on Kratos' drawn left forearm, remembered with the folded state
    bool haveRootRel = false;
    float rootSwing = 0.f;    // how far the game's root swung off it while held (deg, per attack, logged)
    bool bareHold = false;    // bare-handed: held folded all the time, only block opens it (ShieldFold)
    float wShield = 0.f;      // this frame's weight for the shield object (wNow stays the attack's, for Kratos' bracer)
    bool bareLogged = false;
    ULONGLONG closedSince = 0;  // the game's open switch (joint 16) at 0 since then, no block
};
// (ShieldFold -> the blend shape job and the sound hook, on other threads)
std::atomic<float> g_shieldHoldW{0.f};
std::atomic<ULONGLONG> g_shieldHoldAt{0}, g_shieldLastBlock{0}, g_shieldBlockStart{0}, g_shieldHeldBlockAt{0};
std::atomic<bool> g_shieldBlocking{false};
std::atomic<bool> g_shieldClosedSteady{false};
constexpr int kPsdSlots = 4;
std::atomic<uint8_t*> g_shieldPsd[kPsdSlots];  // the shield's blend shape blocks (seen at its palette builds)
// (the opening rule's gate, shared with Kratos' bracer: F1 with motion controls, shield_fold_punch on, read every second)
bool ShieldFoldActive() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        onA = config::GetFloat("shield_fold_punch", 1.f) > 0.5f;
    }
    return onA.load() && FpMode() == 1 && CombatMotionControls();
}
constexpr ULONGLONG kBlockGraceMs = 600;  // after block (L1) the game's own close plays out
FoldState g_fold;  // under g_pubLock (exclusive)
std::atomic<uint8_t*> g_shieldObjA{nullptr};  // the shield object (ShieldFold), for the palette build's check
struct ShieldLinkSnap { uint8_t* obj = nullptr; uint8_t* skel = nullptr; int n = 0; Mat4 rootD{}; float w = 0.f; ULONGLONG at = 0; };
ShieldLinkSnap g_shieldSnap;
SRWLOCK g_shieldSnapLock = SRWLOCK_INIT;
bool IsShield(int64_t* inst) {
    uint8_t* sk = (uint8_t*)inst[2];
    if (!sk) return false;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    return h && *(short*)(sk + 0xba) > 1 && h[0] == kHashShieldRoot;
}
// the shield object's render pieces (GoWR owner 2026-10-26, after the fold of the 415-joint piece: "the shield still opens
// a little - you made the inner bit disappear but its outer bit is still there"): every pose copy of the shield OBJECT
// is folded, each piece from its own remembered folded joints; the main piece (root hash fb7442b70b32c8bf) decides when
FoldPose* FoldPoseFor(uint8_t* sk, int n) {
    FoldPose* freeP = nullptr;
    for (FoldPose& p : g_foldPose) {
        if (p.skel == sk && p.n == n) return &p;
        if (!p.skel && !freeP) freeP = &p;
    }
    if (freeP) { freeP->skel = sk; freeP->n = n; freeP->have = false; }
    return freeP;
}
void ShieldFold(int64_t* inst) {
    // (read again every second: `set shield_fold_punch 0|1` A/Bs it while the game runs)
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true}, anyA{true}, bareA{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        onA = config::GetFloat("shield_fold_punch", 1.f) > 0.5f;
        anyA = config::GetFloat("shield_fold_attacks", 1.f) > 0.5f;
        bareA = config::GetFloat("shield_fold_bare_always", 1.f) > 0.5f;
    }
    // GoWR owner 2026-10-23 ("in first person without motion controls the shield disappears during light fist attacks"):
    // with motion controls off the attacks are the game's own animations (D-244) - the shield combo's opening is part of
    // them, so the fold is a motion-control rule only (2018 D-080: the punch is the player's own fist)
    if (!onA.load() || FpMode() != 1 || !CombatMotionControls()) return;
    uint8_t* obj = (uint8_t*)inst[0];
    const bool main = IsShield(inst);
    FoldState& f = g_fold;
    if (!main && (!obj || obj != f.obj)) return;  // (another piece of the same shield object)
    uint8_t* sk = (uint8_t*)inst[2];
    float* m = (float*)inst[3];
    const int n = sk ? *(short*)(sk + 0xba) : 0;
    if (!m || n < 2 || n > kFoldMax) return;
    // (an area load makes a new shield object and skeletons; the 4 slots were never freed, so after 3 loads FoldPoseFor
    // found no slot and the fold silently stopped for the rest of the session)
    if (main && obj != f.obj)
        for (FoldPose& p : g_foldPose) { p.skel = nullptr; p.n = 0; p.have = false; }
    FoldPose* fp = FoldPoseFor(sk, n);
    if (!fp) return;
    {
        static uint8_t* seen[8] = {};
        bool known = false;
        for (uint8_t* x : seen) known |= x == sk;
        if (!known)
            for (uint8_t*& x : seen)
                if (!x) {
                    x = sk;
                    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
                    Log("fp: shield piece - object %p, skeleton %p, %d joints, root hash %016llx%s", (void*)obj, (void*)sk, n,
                        (unsigned long long)(h ? h[0] : 0), main ? " (the main piece)" : " (folded with the main piece)");
                    break;
                }
    }
    const ULONGLONG now = GetTickCount64();
    const bool block = input::GameBlockHeld();
    const bool busy = CombatBusy();
    Mat4 R = Load(m);  // the piece's root (world), as placed on the drawn arm (Correct)
    // GoWR owner 2026-10-28 (the shield "opens and closes during the whole" fist attack; owner log: at the skinning
    // palette every shield joint was already folded - 900 of 900 builds): the shield hangs on joint 1178, a child of the
    // left FOREARM TWIST joint 1067 (player rig dump: 1065 .. 1068 lie along the forearm). A twist joint keeps the game's
    // twist on the drawn forearm - the shield combo rolls it to present the shield, so the folded shield swung about the
    // drawn arm. While the fold holds, the root is kept where it sat on the drawn left forearm when the folded state was
    // last remembered (blended with the fold's weight); the swing it removed is logged per attack. gowrvr.ini
    // shield_root_pin 0 = off
    Mat4 F{};
    bool haveF = false;
    if (main && g_pub.valid && g_rig.lower[0] > 0 && g_rig.lower[0] < g_pub.count) {
        F = Mul(g_pub.drawn[g_rig.lower[0]], g_pub.rootD);
        haveF = Finite(F);
    }
    float open = 0.f;
    if (fp->have) {
        const Mat4 Rinv0 = AffineInverse(R);
        for (int j = 1; j < n; ++j) {
            const Mat4 want = fp->parked[j] ? Mul(fp->abs[j], Rinv0) : fp->rel[j];
            open = fmaxf(open, Len(Pos(Load(m + (size_t)j * 16)) - Pos(want)));
        }
    }
    if (main) {
        g_cullObj[2] = obj;
        g_shieldObjA = obj;  // (the palette build's fold, ShieldPaletteFoldSeh)
        f.obj = obj;
        f.skel = sk;
        f.rootD = R;
        const bool bare = anyA.load() || (!AxeInHand() && CurrentWeapon() != 2);  // (any attack, see above)
        if (block || busy) f.lastActive = now;
        if (busy && bare && !block) f.lastPunch = now;
        // GoWR owner 2026-10-26 ("the shield's outer bit still opens - at the attack's start"): the fold above starts
        // once the attack is known (CombatBusy: its animation seen in the mover update), a frame or more after the game's
        // shield has begun to open. Now the opening itself: the game's shield more than 4 cm off its folded state while
        // block (L1) is not held, nor was in the last 0.6 s (the game's own close after a block), is held folded that
        // same frame - whatever started it. Logged with whether the attack was known yet (the first 12)
        if (block) f.lastBlock = now;
        // (owner log 2026-10-28: the idle shield sits 0.05 m off its remembered folded state - at 4 cm this rule held a
        // stale fold for good, the folded state never remembered again; an opening moves the plates 0.6 - 1 m: 10 cm)
        if (fp->have && bare && !block && now - f.lastBlock > kBlockGraceMs && open > 0.10f) {
            if (now - f.lastPunch > 400 && f.openLogs++ < 12)
                Log("fp: the shield began opening without block (%.2f m off folded, the attack %s) - held folded at once",
                    open, busy ? "already known" : "not known yet");
            f.lastPunch = now;
            f.lastActive = now;
        }
        // GoWR owner: "when doing fist attacks I can see the shield still opening for like one second and then it closes
        // (there is no close animation, it closes instantly)" - GoWR's shield plays its own open pose on past the punch.
        // GoWR owner 2026-10-23 ("it still quietly opens up for one second and then instantly switches to closed"; owner
        // log: released 375 .. 438 ms after the attack began, "folded again"): the game opens its shield AFTER the punch's
        // own animation. The fold holds until the game's shield has been seen open and is folded again (5 frames in a
        // row), or 1.5 s after the attack without any opening, or 3 s after it at most - block (L1) opens it at once
        if (block) {
            f.holdUntil = 0;
        } else if (busy && bare) {
            if (!f.holdUntil) { f.holdFrom = now; f.sawOpen = false; f.foldedFrames = 0; }
            f.holdUntil = now + 3000;
            f.lastBusy = now;
        }
        if (f.holdUntil && open > 0.06f) f.sawOpen = true;
        f.foldedFrames = open <= 0.03f ? f.foldedFrames + 1 : 0;
        const bool foldedAgain = f.sawOpen && f.foldedFrames >= 5;
        const bool neverOpened = !f.sawOpen && now - f.lastBusy > 1500;
        if (!busy && f.holdUntil && (foldedAgain || neverOpened || now >= f.holdUntil)) {
            if (f.holdLogs++ < 20)
                Log("fp: shield fold after an attack released %llu ms after the attack began (%s)",
                    (unsigned long long)(now - f.holdFrom), foldedAgain ? "the game's shield opened and folded again"
                                                            : neverOpened ? "it never opened" : "3 s cap");
            f.holdUntil = 0;
        }
        if (!busy && f.holdUntil) {
            f.lastPunch = now;
            f.lastActive = now;
        }
        const ULONGLONG since = f.lastPunch ? now - f.lastPunch : 1000000ull;
        f.wNow = block ? 0.f : since <= 100 ? 1.f : since >= 250 ? 0.f : 1.f - (float)(since - 100) / 150.f;
        // GoWR owner 2026-10-30 ("fix the shield opening during fist attacks"; owner log + shots/punchmid_* of the 20:27
        // build: 0.3 s into a punch the drawn shield IS folded, but the game's plates are still turned ~43 deg (rows 0.74
        // off, 0.01 m) when the fold lets go - its "folded again" test reads positions only - and each release shows them,
        // 12 open skinning builds per 10 s): any timed release shows the game's shield. Bare-handed there is no release
        // now: the shield object stays folded all the time, only block (L1) opens it, and after block the game's own close
        // plays out (0.6 s). Not while the arms come from the animation (a finisher's shield is the game's).
        // Kratos' bracer keeps the attack's weight wNow: its twist joints must follow the wrist outside attacks.
        // gowrvr.ini shield_fold_bare_always 0 = the attack's timing only
        f.bareHold = bareA.load() && fp->have && !AxeInHand() && CurrentWeapon() != 2 && !block &&
                     now - f.lastBlock > kBlockGraceMs && !CombatArmsFromAnimation();
        if (f.bareHold && !f.bareLogged) {
            f.bareLogged = true;
            Log("fp: bare-handed - the shield stays folded all the time, only block opens it (shield_fold_bare_always)");
        }
        f.wShield = f.bareHold ? 1.f : f.wNow;
        f.wAt = now;
        // (m is still the game's here: the fold below writes it)
        if (n <= 16 || block || fabsf(Pos(Load(m + 16 * 16)).y) >= 0.01f) f.closedSince = 0;
        else if (!f.closedSince) f.closedSince = now;
        g_shieldClosedSteady = f.closedSince && now - f.closedSince > 500;
        g_shieldHoldW = f.wShield;
        g_shieldHoldAt = now;
        if (block && !g_shieldBlocking.exchange(true)) g_shieldBlockStart = now;
        if (!block) g_shieldBlocking = false;
        if (block) g_shieldLastBlock = now;
        if (block && now - g_shieldBlockStart.load() >= 200) g_shieldHeldBlockAt = now;  // (a stance-cancel tap is shorter)
        AcquireSRWLockExclusive(&g_shieldSnapLock);
        g_shieldSnap = {obj, sk, n, R, f.wShield, now};
        ReleaseSRWLockExclusive(&g_shieldSnapLock);
        // (the hold no longer reaches the remember below: its plates stay, but Kratos' bracer locals and the root on the
        // forearm are refreshed as before, or they go stale with the wrist)
        if (f.bareHold && f.wNow <= 0.f && !busy && now - f.lastActive > 1000) {
            f.rememberedAt = now;
            if (haveF) {
                f.rootRel = Mul(R, AffineInverse(F));
                f.haveRootRel = Finite(f.rootRel);
            }
        }
    }
    const float w = f.wAt && now - f.wAt < 150 ? f.wShield : 0.f;
    if (w <= 0.f) {
        // (owner's live game 2026-11-02: joint 16 of the main piece is the game's open switch, y 0 closed .. 1 open, and it
        // reads 0 about 0.67 s after a punch began; an attack frozen for 28 s kept it at 1 - an open shield is never
        // remembered as the folded one)
        const bool gameClosed = !main || n <= 16 || fabsf(Pos(Load(m + 16 * 16)).y) < 0.01f;
        if (!block && !busy && gameClosed && now - f.lastActive > 1000) {  // folded and settled: remember it
            for (int j = 1; j < n; ++j) {
                fp->rel[j] = Load(m + (size_t)j * 16);
                fp->abs[j] = Mul(fp->rel[j], R);
                const V3 t = Pos(fp->rel[j]);
                fp->parked[j] = t.x * t.x + t.y * t.y + t.z * t.z > 1.f;
            }
            if (const uint8_t* fl = (const uint8_t*)inst[4]) memcpy(fp->flags, fl, (size_t)n);
            if (main) f.rememberedAt = now;
            if (main && haveF) {
                f.rootRel = Mul(R, AffineInverse(F));
                f.haveRootRel = Finite(f.rootRel);
            }
            if (!fp->have && f.logs++ < 8) {
                int np = 0;
                for (int j = 1; j < n; ++j) np += fp->parked[j] ? 1 : 0;
                Log("fp: shield folded state remembered (%d joints, %d plates parked away from the arm)", n, np);
            }
            fp->have = true;
            if (main) f.have = true;
        }
        return;
    }
    if (!fp->have) return;
    // GoWR owner 2026-11-02 ("just decompile the attacks and the animation"; shots/punchstart_* and punchmid_* of the
    // 2026-10-30 build: the drawn shield changes shape as the game's opens and a curved rim piece stands off the wrist,
    // with every joint logged folded). STATIC: each mesh part names one joint and the draw (FUN_140489570, also
    // FUN_14049b1e0) skips the part unless FUN_1405428f0(inst, joint) says (inst[4][joint] & 0x23) == 0x23. inst[4] is the
    // skeleton's per-joint flag bytes (skeleton +0x98, set by the animation's visibility tracks / ShowJoint - anmVisible),
    // copied by the pose copy FUN_140542920 next to the matrices. The fold held only the matrices, so parts the game shows
    // for the open shield could still be drawn, on the folded joints. Now the flags are held with them. Not when the game
    // hides every joint (it hid the shield itself). gowrvr.ini shield_fold_flags 0 = off
    int flagDiff = 0;
    if (uint8_t* fl = (uint8_t*)inst[4]) {
        static std::atomic<ULONGLONG> flReadAt{0};
        static std::atomic<bool> flOn{true};
        if (now - flReadAt.load() > 1000) {
            flReadAt = now;
            flOn = config::GetFloat("shield_fold_flags", 1.f) > 0.5f;
        }
        int gameVis = 0, show = 0, hide = 0;
        for (int j = 0; j < n; ++j) {
            const bool gv = (fl[j] & 0x23) == 0x23, fv = (fp->flags[j] & 0x23) == 0x23;
            gameVis += gv ? 1 : 0;
            if (fl[j] != fp->flags[j]) ++flagDiff;
            if (gv && !fv) ++show;
            if (!gv && fv) ++hide;
        }
        static int lastDiff = -1, flagLogs = 0;
        if (main && flagDiff != lastDiff && flagLogs < 5) {
            lastDiff = flagDiff;
            ++flagLogs;
            char list[420];
            int len = 0, listed = 0;
            list[0] = 0;
            for (int j = 0; j < n && listed < 24 && len < (int)sizeof(list) - 16; ++j)
                if (fl[j] != fp->flags[j]) {
                    len += sprintf_s(list + len, sizeof(list) - len, " %d:%02x>%02x", j, fp->flags[j], fl[j]);
                    ++listed;
                }
            Log("fp: shield visibility flags - %d joints off the folded state (the game shows %d, hides %d, %d of %d visible; "
                "game's shield %.2f m off, attack %d, anim '%s') folded>game:%s", flagDiff, show, hide, gameVis, n, open,
                busy ? 1 : 0, FpAnimName(), list);
        }
        if (flOn.load() && flagDiff && gameVis > 0) memcpy(fl, fp->flags, (size_t)n);
    }
    {
        static std::atomic<ULONGLONG> pinReadAt{0};
        static std::atomic<bool> pinOn{true};
        if (now - pinReadAt.load() > 1000) {
            pinReadAt = now;
            pinOn = config::GetFloat("shield_root_pin", 1.f) > 0.5f;
        }
        if (main && pinOn.load() && f.haveRootRel && haveF) {
            Mat4 Rw = Mul(f.rootRel, F);
            const V3 a = Norm(Row(R, 0)), b = Norm(Row(Rw, 0)), c = Norm(Row(R, 2)), d = Norm(Row(Rw, 2));
            const float swing = acosf(fminf(1.f, fminf(Dot(a, b), Dot(c, d)))) * 57.2958f;
            if (w < 1.f) Rw = BlendPose(R, Rw, w);  // (core/blend.h: rotation slerped, no shrink)
            if (Finite(Rw) && Len(Pos(Rw) - Pos(R)) < 0.5f) {
                f.rootSwing = fmaxf(f.rootSwing, swing);
                R = Rw;
                Store(m, R);
                f.rootD = R;
            }
        }
    }
    const Mat4 Rinv = AffineInverse(R);
    float worst = 0.f;
    static bool dumped = false;
    struct Mover { int j; float d; V3 cur, want; float sc, sw; };
    Mover top[12] = {};
    for (int j = 1; j < n; ++j) {
        float* W = m + (size_t)j * 16;
        const Mat4 cur = Load(W);
        const Mat4 want = fp->parked[j] ? Mul(fp->abs[j], Rinv) : fp->rel[j];
        const float d = Len(Pos(cur) - Pos(want));
        worst = fmaxf(worst, d);
        if (main && busy && !dumped && w >= 1.f && d > top[11].d) {  // (the joints that move most, once: what still opens)
            int k = 11;
            top[k] = {j, d, Pos(cur), Pos(want), Len(Row(cur, 0)), Len(Row(want, 0))};
            while (k > 0 && top[k].d > top[k - 1].d) { std::swap(top[k], top[k - 1]); --k; }
        }
        if (w >= 1.f || fp->parked[j]) { Store(W, want); continue; }  // (a parked plate never blends in from far away)
        Store(W, BlendPose(cur, want, w));  // D-090: no shear from the blend (core/blend.h: rotation slerped, no shrink)
    }
    if (main && busy && !dumped && w >= 1.f && top[0].d > 0.05f) {
        dumped = true;
        for (const Mover& t : top)
            if (t.d > 0.f)
                Log("fp: shield joint %d moved %.2f m from its folded place (now %.2f %.2f %.2f scale %.2f, folded %.2f %.2f "
                    "%.2f scale %.2f) - held folded", t.j, t.d, t.cur.x, t.cur.y, t.cur.z, t.sc, t.want.x, t.want.y, t.want.z,
                    t.sw);
    }
    if (main && (busy || !f.bareHold)) {  // (the all-time bare hold is not "during an attack")
        f.peak = fmaxf(f.peak, worst);
        if (f.peak > 0.02f && now - f.peakLog > 1500 && f.logs++ < 40) {
            Log("fp: shield kept folded during an attack (its plates were moving in up to %.2f m; its root held on the "
                "drawn forearm, the game's swung up to %.0f deg)", f.peak, f.rootSwing);
            f.rootSwing = 0.f;
            f.peakLog = now;
            f.peak = 0.f;
        }
    }
}

// GoWR owner 2026-10-26 ("light attacks with fists: the shield opens and closes during the whole animation - decompile
// and find out what it is"; owner pictures shots/punchstart_*: the drawn shield's plates fanning out 30 - 60 ms into a
// held fist attack while the log said every joint was held folded). STATIC: the render pose copy FUN_140542920 runs as
// parallel jobs (FUN_140541f40 walks a range of instances, any order), and the skinning palette is built per render
// object later (FUN_1404878f0 -> FUN_140542190: palette[j] = inverse bind[j] x inst+0x18 matrix j x root) from the same
// instance (+0x00 object, +0x10 skeleton, +0x18 matrices). A shield copy made before Kratos' waits for his (PENDING) -
// the fold landed after the game had skinned the shield. Now the palette build (stereo/skinprev hk_Palette) checks the
// shield object's pieces first: joints off the fold's folded place (more than 2 cm) while the fold holds are folded
// there, right before the game reads them. 10 s log line; gowrvr.ini shield_fold_palette 0 = off
std::atomic<uint32_t> g_palChecks{0}, g_palFolds{0};
// GoWR owner 2026-11-02 ("better but still the middle part opened"; the hook was gone, every joint and flag held). STATIC +
// the asset (r_heroa00.wad, MDL_kratosshield00 / ANM_kratosshield00: rig nodes topCircleBodyPSD, topCircleOuter2PSD, driver
// banks AN_topCircleBodyPSDDriverBank, AN_topCircleOuter2PSDDriverBank): the shield's round middle is reshaped on the GPU by
// blend shapes (compute shaders blendshape0 .. 7.hlsl), not by its joints. The job FUN_140398a60 ("PsdUpdate") copies each
// block's driver values from the animation (psd +0x38 -> +0xc0, through psd +0x18) into psd +0x08 (per bank, count at psd
// +0x58 + bank x 0x24 + 0x22; psd +0x44 banks), FUN_140397560 solves them into weights (RBF), FUN_140397ab0 hands those to
// the GPU. A render object holds its block at +0x1f8. While the fold holds, the shield's driver values are put back to their
// closed ones right before the solve (hk_PsdSolve, stereo/skinprev), so the weights stay closed. Closed = the game's open
// switch (joint 16) steady at 0 for 0.5 s. gowrvr.ini shield_fold_psd 0 = off
constexpr int kPsdBanks = 16, kPsdInputs = 128;
struct PsdSnap {
    uint8_t* psd = nullptr;
    bool have = false;
    uint16_t n[kPsdBanks] = {};
    float v[kPsdBanks][kPsdInputs] = {};
    float pend[kPsdBanks][kPsdInputs] = {};  // a candidate for v, taken at pendAt (0 = none)
    ULONGLONG pendAt = 0;
    float peak = 0.f;
    int peakBank = 0, logs = 0;
    ULONGLONG logAt = 0;
};
PsdSnap g_psdSnap[kPsdSlots];  // the job's only (it runs on one thread at a time)
void ShieldPsdNote(uint8_t* ro) {
    uint8_t* psd = *(uint8_t**)(ro + 0x1f8);
    static uint8_t* lastRo = nullptr;
    if (!psd) {
        if (lastRo != ro) {
            lastRo = ro;
            Log("fp: shield render object %p has no blend shape block", (void*)ro);
        }
        return;
    }
    int free = -1;
    for (int i = 0; i < kPsdSlots; ++i) {
        uint8_t* p = g_shieldPsd[i].load(std::memory_order_relaxed);
        if (p == psd) return;
        if (!p && free < 0) free = i;
    }
    if (free < 0) {  // (a new area's shield: the old blocks are gone)
        for (std::atomic<uint8_t*>& p : g_shieldPsd) p = nullptr;
        free = 0;
    }
    g_shieldPsd[free] = psd;
    const int banks = *(uint16_t*)(psd + 0x44);
    const uint8_t* info = *(uint8_t**)(psd + 0x58);
    char list[120];
    int len = 0;
    list[0] = 0;
    for (int b = 0; info && b < banks && b < 12 && len < (int)sizeof(list) - 8; ++b)
        len += sprintf_s(list + len, sizeof(list) - len, " %d", (int)*(const uint16_t*)(info + (size_t)b * 0x24 + 0x22));
    Log("fp: the shield's blend shapes - block %p of render object %p, %d driver banks (driver values:%s)", (void*)psd, (void*)ro,
        banks, list);
}
void ShieldPsdHoldSeh(uint8_t* psd) {
    __try {
        int slot = -1;
        for (int i = 0; i < kPsdSlots; ++i)
            if (g_shieldPsd[i].load(std::memory_order_relaxed) == psd) slot = i;
        if (slot < 0) return;
        static std::atomic<ULONGLONG> readAt{0};
        static std::atomic<bool> onA{true};
        const ULONGLONG now = GetTickCount64();
        if (now - readAt.load() > 1000) {
            readAt = now;
            onA = config::GetFloat("shield_fold_psd", 1.f) > 0.5f;
        }
        PsdSnap& s = g_psdSnap[slot];
        if (s.psd != psd) {
            s.psd = psd;
            s.have = false;
            s.pendAt = 0;
            s.logs = 0;
            memset(s.n, 0, sizeof(s.n));
        }
        const int banks = *(uint16_t*)(psd + 0x44);
        uint8_t** in = *(uint8_t***)(psd + 0x08);
        const uint8_t* info = *(uint8_t**)(psd + 0x58);
        if (!in || !info || banks <= 0 || banks > kPsdBanks) return;
        const bool closed = g_shieldClosedSteady.load();
        const bool hold = onA.load() && g_shieldHoldW.load() > 0.f && now - g_shieldHoldAt.load() < 150;
        // GoWR owner 2026-11-02 ("the middle opens, stays held, then goes into the old pose"; shots/punchmid_*: the middle
        // standing off the arm as a dome): "closed" is read from the pose copy, up to a frame behind this job, and joint 16
        // jumps 0 -> 1 in one game frame. These values were taken as the closed ones in that gap and then held until the
        // attack ended. Now a candidate becomes the closed values only after 300 ms in which the shield stayed closed
        // (dropped otherwise), and the hold applies on every frame, also in the gap
        static bool wasClosed = false;
        if (wasClosed && !closed && s.pendAt && s.have) {
            float off = 0.f;
            for (int b = 0; b < banks; ++b)
                for (int k = 0; k < s.n[b] && k < kPsdInputs; ++k) off = fmaxf(off, fabsf(s.pend[b][k] - s.v[b][k]));
            static int dropLogs = 0;
            if (off > 0.001f && dropLogs++ < 12)
                Log("fp: shield blend shapes - the candidate from %llu ms before the opening was already %.3f off closed - dropped",
                    (unsigned long long)(now - s.pendAt), off);
        }
        wasClosed = closed;
        bool promote = false, take = false;
        if (!closed) s.pendAt = 0;
        else if (!s.pendAt) take = true;
        else if (now - s.pendAt > 300) take = promote = true;
        for (int b = 0; b < banks; ++b) {
            const int n = *(const uint16_t*)(info + (size_t)b * 0x24 + 0x22);
            float* x = (float*)in[b];
            if (!x || n <= 0 || n > kPsdInputs) continue;
            if (promote && s.n[b] == n) memcpy(s.v[b], s.pend[b], (size_t)n * 4);
            if (take) {
                memcpy(s.pend[b], x, (size_t)n * 4);
                s.n[b] = (uint16_t)n;
            }
            if (hold && s.have && s.n[b] == n) {
                for (int k = 0; k < n; ++k)
                    if (const float d = fabsf(x[k] - s.v[b][k]); d > s.peak) { s.peak = d; s.peakBank = b; }
                memcpy(x, s.v[b], (size_t)n * 4);
            }
        }
        if (take) s.pendAt = now;
        if (promote) s.have = true;
        if (s.peak > 0.001f && now - s.logAt > 1000 && s.logs < 24) {
            ++s.logs;
            s.logAt = now;
            Log("fp: shield blend shapes - the game's driver values moved up to %.3f off closed (bank %d of %d) - held closed",
                s.peak, s.peakBank, banks);
            s.peak = 0.f;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void ShieldPaletteFoldSeh(int64_t* inst, uint8_t* ro) {
    __try {
        uint8_t* obj = (uint8_t*)inst[0];
        if (!obj || obj != g_shieldObjA.load(std::memory_order_relaxed)) return;
        if (ro) ShieldPsdNote(ro);
        uint8_t* sk = (uint8_t*)inst[2];
        float* m = (float*)inst[3];
        const int n = sk ? *(short*)(sk + 0xba) : 0;
        if (!m || n < 2 || n > kFoldMax) return;
        AcquireSRWLockExclusive(&g_pubLock);
        __try {
            const FoldState& f = g_fold;
            const ULONGLONG now = GetTickCount64();
            const float w = f.wAt && now - f.wAt < 150 ? f.wShield : 0.f;
            FoldPose* fp = nullptr;
            for (FoldPose& p : g_foldPose)
                if (p.skel == sk && p.n == n && p.have) { fp = &p; break; }
            if (w > 0.f && fp) {
                ++g_palChecks;
                const Mat4 R = Load(m), Rinv = AffineInverse(R);
                float off = 0.f, rot = 0.f;  // position (m) and the basis rows (rotation / scale) off the folded place
                for (int j = 1; j < n; ++j) {
                    const Mat4 want = fp->parked[j] ? Mul(fp->abs[j], Rinv) : fp->rel[j];
                    const Mat4 cur = Load(m + (size_t)j * 16);
                    off = fmaxf(off, Len(Pos(cur) - Pos(want)));
                    for (int r3 = 0; r3 < 3; ++r3) rot = fmaxf(rot, Len(Row(cur, r3) - Row(want, r3)));
                }
                // (owner 2026-10-28: plates fanning on their hinges is mostly ROTATION - the hinge joints barely move;
                // the full matrix is compared now, not only the position)
                if (off > 0.02f || rot > 0.02f) {
                    static int rotLogs = 0;
                    if (off <= 0.02f && rotLogs++ < 6)
                        Log("fp: the shield reached the skinning palette with its plates TURNED (rows %.2f off, positions only "
                            "%.3f m) - folded there", rot, off);
                    for (int j = 1; j < n; ++j) {
                        float* W = m + (size_t)j * 16;
                        const Mat4 want = fp->parked[j] ? Mul(fp->abs[j], Rinv) : fp->rel[j];
                        if (w >= 1.f || fp->parked[j]) { Store(W, want); continue; }
                        Store(W, BlendPose(Load(W), want, w));  // (core/blend.h: rotation slerped, no shrink)
                    }
                    static int palLogs = 0;
                    ++g_palFolds;
                    if (palLogs++ < 6)
                        Log("fp: the shield reached the skinning palette open (%.2f m off folded, fold weight %.2f) - folded "
                            "there (its pose copy's fold had not landed yet)", off, w);
                }
            }
            static ULONGLONG tLog = 0;
            if (now - tLog > 10000 && g_palChecks.load()) {
                tLog = now;
                Log("fp: shield at the skinning palette, 10 s - %u builds while the fold holds, %u of them still open (folded "
                    "there)", g_palChecks.exchange(0), g_palFolds.exchange(0));
            }
        } __finally {
            ReleaseSRWLockExclusive(&g_pubLock);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// GoW 2018 D-153 / D-154 / D-185 (body.cpp AxeHitSegment, BladeSegRead): the weapons as DRAWN for the melee hit re-test
// (combat_gowr hk_VolTest): an object's root -> its farthest joint within 1.5 m, at least 0.2 m (the unused joints sit at the
// origin), this frame's and the last. Slot 0 the axe, 1 / 2 what the left / right hand holds (the Blades, the spear). Taken
// after the object's placement on the drawn hand. GoWR's copy holds the joints in the root's frame
struct WeaponSeg { uint8_t* obj = nullptr; uint32_t epoch = 0; float cur[2][3] = {}, prev[2][3] = {}; bool havePrev = false; Mat4 root{}; };
// GoWR owner 2026-11-28 (Atreus as Kratos, B1: "hit re-test on the drawn bow"): slot 3 = Atreus' bow, its whole length -
// one limb tip -> the other (the root -> farthest joint would be one limb only), whichever hand draws it (bow_hand)
WeaponSeg g_weaponSeg[4];
std::atomic<uint8_t*> g_weaponSkel[4];  // the object's skeleton (+0x1b0), as the joint getters are asked
SRWLOCK g_weaponSegLock = SRWLOCK_INIT;
int HandOfJoint(int joint);
extern std::atomic<uint8_t*> g_bowObj;  // (below, BowWatch)
extern std::atomic<uint8_t*> g_booObj;  // (below, BooWatch)
bool IsBladeCopySeh(int64_t* inst);  // (below: a Blades object's copy - explosive00, 74 joints)
int BladeObjSideOf(uint8_t* obj);   // (below: its hand in BladeObjectFix's record, -1 none)
void WeaponSegNote(int64_t* inst, uint8_t* obj, int joint) {
    if (FpMode() != 1) return;
    int slot = obj == g_cullObj[1].load() ? 0 : obj && obj == g_bowObj.load() && !PlayerIsKratos() ? 3 : -1;
    // GoWR owner 2026-12-09 ("the weapon hit is actually where weapon is hit in space"): the Blade of Olympus = the right
    // hand's weapon (slot 2) whatever joint it hangs on, its head the sword's own tip hitSurfaceJoint (fp/boorules.h: 2.40 m -
    // the farthest joint within 1.5 m below would end the segment at joint 14, 1.43 m from the grip)
    const bool booSword = slot < 0 && obj && obj == g_booObj.load() && PlayerIsKratos();
    if (booSword) slot = 2;
    // GoWR 2026-11-29: a Blades object by its hand in BladeObjectFix's record - on the Blade point (110 / 111, not under a
    // wrist) or on no joint it had no hit segment; its head the blade's own tip (explosive00 joint 15, 0.58 m - the
    // farthest joint could be the physics helper's 43 / 45, which hang wherever the game's physics has them)
    const bool blade = slot < 0 && IsBladeCopySeh(inst);
    if (blade) {
        const int bs = BladeObjSideOf(obj);
        if (bs != 0 && bs != 1) return;
        slot = 1 + bs;
    }
    if (slot < 0) {
        if (joint < 1 || IsShield(inst) || obj == g_shieldObjA.load()) return;
        const int hj = HandOfJoint(joint);
        if (hj != 0 && hj != 1) return;
        slot = 1 + hj;
    }
    uint8_t* sk = (uint8_t*)inst[2];
    const float* m = (const float*)inst[3];
    const int n = sk ? *(short*)(sk + 0xba) : 0;
    if (!m || n < 2 || n > 256) return;
    const Mat4 W = Load(m);
    const V3 r = Pos(W);
    float best = 0.04f;
    V3 tip{};
    int bi = -1;
    if (blade && n > 15) {
        tip = XformPoint(Pos(Load(m + (size_t)15 * 16)), W);
        best = Dot(tip - r, tip - r);
        bi = best > 0.04f && best < 2.25f ? 15 : -1;
        if (bi < 0) best = 0.04f;
    }
    // GoWR owner 2026-12-09 (fp/hitreach.h): the spear and the Blade of Olympus end their segment at their own hit surface
    // point - the joint named hitSurfaceJoint (the spear's 1.556 m, the sword's 2.401 m; within 4 m) - not at the farthest
    // joint within 1.5 m (the spear's joint 39, 1.426 m; the sword's joint 14, 1.432 m)
    bool byName = false;
    {
        const uint64_t* hh = *(const uint64_t**)(sk + 0x70);
        if (hh && hitreach::TipByName(n, hh[0])) {
            static uint8_t* lastSk = nullptr;
            static int lastTip = -1;
            if (lastSk != sk) {  // (the skeleton's joint name hashes: found once per skeleton)
                lastSk = sk;
                lastTip = -1;
                for (int j = 1; j < n; ++j)
                    if (hh[j] == hitreach::kHitSurfaceHash) { lastTip = j; break; }
            }
            if (lastTip > 0) {
                const V3 p = XformPoint(Pos(Load(m + (size_t)lastTip * 16)), W);
                const float d2 = Dot(p - r, p - r);
                if (d2 > 0.04f && d2 < 16.f) {
                    tip = p;
                    best = d2;
                    bi = lastTip;
                    byName = true;
                }
            }
        }
    }
    // (the bow: its drawn string - bowrules - is not the bow's length; the spear: neither is its pennant - spearcloth)
    auto skip = [&](int j) {
        return (slot == 3 && n == bowrules::kJoints && bowrules::IsStringJoint(j)) ||
               (n == spearcloth::kJoints && spearcloth::IsClothJoint(j));
    };
    for (int j = 1; j < n && !(blade && bi == 15) && !byName; ++j) {
        if (skip(j)) continue;
        const V3 p = XformPoint(Pos(Load(m + (size_t)j * 16)), W);
        const float d2 = (p.x - r.x) * (p.x - r.x) + (p.y - r.y) * (p.y - r.y) + (p.z - r.z) * (p.z - r.z);
        if (d2 < 2.25f && d2 > best) { best = d2; bi = j; tip = p; }
    }
    if (bi < 0) return;
    V3 base = r;
    if (slot == 3) {  // the bow: from the far limb tip (the farthest joint from the first tip, within 1.8 m)
        float b2 = 0.04f;
        for (int j = 1; j < n; ++j) {
            if (skip(j)) continue;
            const V3 p = XformPoint(Pos(Load(m + (size_t)j * 16)), W);
            const float d2 = (p.x - tip.x) * (p.x - tip.x) + (p.y - tip.y) * (p.y - tip.y) + (p.z - tip.z) * (p.z - tip.z);
            if (d2 < 3.24f && d2 > b2) { b2 = d2; base = p; }
        }
    }
    const uint32_t ep = Epoch();
    AcquireSRWLockExclusive(&g_weaponSegLock);
    WeaponSeg& s = g_weaponSeg[slot];
    const bool same = s.obj == obj;
    if (!same) {
        static int logs = 0;
        if (logs++ < 16)
            Log("fp: %s head for hits = joint %d of %d (%.2f m from the grip%s)",
                booSword ? "the Blade of Olympus'" : slot == 0 ? "the axe's" : slot == 1 ? "the left hand's weapon's"
                                                 : slot == 2 ? "the right hand's weapon's" : "Atreus' bow's",
                bi, n, sqrtf(best), slot == 3 ? "; the segment runs limb tip to limb tip" : "");
    }
    if (same && ep != s.epoch) {
        memcpy(s.prev, s.cur, sizeof(s.cur));
        s.havePrev = ep - s.epoch <= 3;
    } else if (!same) {
        s.havePrev = false;
    }
    s.obj = obj;
    s.epoch = ep;
    const float seg[2][3] = {{base.x, base.y, base.z}, {tip.x, tip.y, tip.z}};
    memcpy(s.cur, seg, sizeof(seg));
    s.root = W;
    ReleaseSRWLockExclusive(&g_weaponSegLock);
    g_weaponSkel[slot].store(*(uint8_t**)(obj + 0x1b0), std::memory_order_relaxed);
}
void CorrectSeh(int64_t* inst, uint8_t* obj, int joint) {
    bool moved = false;
    __try {
        Correct(inst, obj, joint, &moved);
        ShieldFold(inst);
        WeaponSegNote(inst, obj, joint);
        // GoWR owner 2026-12-01 ("just the motion controlled axe has ghosting"): the item's root as it will be drawn - each eye's DLSS
        // vectors of its pixels are made from it (stereo/mvfixshader.h, the held items)
        if (const float* w = (const float*)inst[3]) stereo::MvFixItemPlaced(obj, Load(w), Epoch(), obj == g_cullObj[1].load());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static std::atomic<int> logs{0};
        if (logs++ < 5) Log("drawbody: exception placing an item on Kratos - skipped");
    }
}

void CensusLog();  // (below) the F1 items-on-Kratos line every 10 s

// GoW 2018 arms.cpp shoulders: the clavicle is held at a fixed pose relative to the chest (no animation shrug / bob under
// the player's arms) and slides toward a target beyond the arm's reach (shoulder_slide_max 0.25 m; reach = upper +
// lower - 0.018 m), so the hand reaches the controller now that the body no longer leans. The pose is the animation's
// own (character space: clavicle x chest^-1), sampled while the arms are not motion controlled (after 60 such frames)
// and the very first time at the start of control, averaged over ~a second of frames (0.005 a frame: breathing / walk
// cycles average out). gowrvr.ini shoulder_pin 0 = off.
struct Pin { bool valid = false; Mat4 local{}; uint64_t samples = 0; };
Pin g_pin[2];
int g_authoredFrames[2] = {1000, 1000};  // frames since that arm was last motion controlled
void CapturePin(int s, const float* m) {
    const Rig& r = g_rig;
    if (r.clav[s] <= 0 || r.clavChest[s] <= 0) return;
    const Mat4 C = Load(m + (size_t)r.clav[s] * 16), P = Load(m + (size_t)r.clavChest[s] * 16);
    if (Len(Row(C, 0)) < 0.5f || Len(Row(P, 0)) < 0.5f) return;
    const Mat4 L = Mul(C, AffineInverse(P));
    if (Len(Pos(L)) > 1.f) return;  // a clavicle sits well within a metre of the chest
    Pin& p = g_pin[s];
    if (!p.valid) {
        p.local = L;
        p.valid = true;
        p.samples = 1;
    } else {
        // GoWR 2026-11-28: an entry-wise running average of a turning clavicle shortened its rows (1 .. 3 % in the owner's
        // trace) and the drawn arm, hand and held Blades rode it - now slerped, the clavicle's own scale kept
        p.local = BlendPose(p.local, L, 0.005f);
        ++p.samples;
    }
}

// GoW 2018 arms.cpp D-088 v2 (owner: "the axe and Blades leave my hands a few mm / cm - only after an attack when I start
// moving; that start-moving animation displaces them"): while a hand holds the axe / the Blades, the hand's joints keep
// the hand pose learned in a plain idle with that weapon (Kratos idle, no hold, not moving) - whatever the animation does.
// GoWR: the hand's joints under the wrist other than the curled finger segments (palms, helpers), as their local to the
// parent; the fingers themselves are curled from the inputs (a held weapon = a closed fist, 2018).
struct HandPose { int weapon = 0; int n = 0; int j[96]; Mat4 loc[96]; bool have = false; };
HandPose g_handPose[2];
int HandWeapon(int s) {
    return CurrentWeapon() == 2 ? 2 : s == 1 && AxeInHand() ? 1 : s == 1 && CurrentWeapon() == 3 ? 3   // 3 the spear
         : s == 1 && CurrentWeapon() == boo::kWeapon ? boo::kWeapon : 0;  // 4 the Blade of Olympus (2026-12-09)
}
bool g_heroMoving = false;  // the game root moved > 5 mm since the last copy (2018 HeroMoving, D-072)
// ---- GoW 2018 arms.cpp ArmsApply: the attach joints held by the hands (the Blades, their forearm chains) ------------
// D-034 / D-035 / D-041 / D-044: Kratos' held weapons ride on attach joints that are leaf children of zeroJoint (2018
// "joint 4", the same hash in GoWR: joint 5), not of the hands - the forearm chains (two hash families, 10 joints each)
// and the weapon points JOMeleeWeapon1 / 2, JORightBladeWeapon1, JOLeftBladeWeapon1, JOshieldWeapon1. Decided on the
// ANIMATED pose: a chain joint follows the nearer animated wrist within 0.35 m (full at <= 0.12 m, fading to the game's
// placement at 0.30 m); a weapon point (Blades mode only) the hand it sits in (<= 0.18 m).
// D-045 / D-050 / D-071 / D-078: in Blades mode a FIXED grip per joint (its offset to the animated wrist), learned only in a
// plain idle (Kratos idle, no stance, not aiming - the game's L2 < 0.15 -, no hold, not moving), with the joint at the hand
// (< 0.32 m): quickly for 2.5 s of such time (k 0.1), then only from poses that agree (spot < 12 cm, axes > ~25 deg ->
// mean cosine 0.9) very slowly (k 0.005); a grip that disagrees for 1 s of idle settles again.
// D-077: the Blades are "free" (the game's own pose, no grip) from the input (BladesFreeRaw: the aimed moves, the throw,
// L2 + R2 held) until the game's Blade points are back at its animated wrists (< 0.2 m for 80 ms after > 0.35 m for
// 60 ms), 700 ms after the input when they never left, or 4 s; the forearm chains stay on the forearms meanwhile.
// D-074: the game's attack pose for the Blades stays OFF by default (blade_attack_pose 1 = follow it on the hand).
// D-087 v3 / D-258 / D-276: the Blade flip - per hand an angle animated 0 -> 180 deg (upside down) and back the same way
// (blade_flip_ms 320, smoothstep), about the axis through the hole of the fist (the circle through each long finger's
// three knuckles) perpendicular to the handle and the wrist -> fist direction; the axis is kept in the wrist's frame for
// a whole round trip (D-258), the left hand turns the other way round (D-276, blade_flip_dir_left 1 = as before).
constexpr uint64_t kHashZeroJoint = 0x169277bfd5da3f44ull;
constexpr uint64_t kChainFamR = 0xb6bb38650c362623ull >> 16, kChainFamL = 0x2af813186d6c1e78ull >> 16;
constexpr uint64_t kChainEndR = 0xa112bfa7b2a4c278ull, kChainEndL = 0x0b69651d25912452ull;
constexpr uint64_t kBladePoints[5] = {0xb41408d8ad410271ull, 0xb41408d8ad411e00ull, 0x08eae59373302b22ull,
                                      0x6fc442db7837895aull, 0x64d3729a5b874c38ull};
constexpr uint64_t kHashBladeR = 0x08eae59373302b22ull, kHashBladeL = 0x6fc442db7837895aull;
int g_attach[64];
int g_nAttach = 0;
uint8_t* g_attachSkel = nullptr;
struct BladeGrip {
    int j = -1, hand = 0;
    float w = 1.f;
    Mat4 grip{};
    float settleMs = 0.f, missMs = 0.f;
    ULONGLONG lastLearn = 0;
};
BladeGrip g_bladeGrip[64];
int g_nBladeGrip = 0;
bool g_bladesFreeEff = false;
std::atomic<float> g_flipFrom[2] = {0.f, 0.f}, g_flipTo[2] = {0.f, 0.f};
std::atomic<long long> g_flipT0[2] = {0, 0};
V3 g_flipAxisLocal[2];
std::atomic<bool> g_flipAxisHave[2] = {false, false};
// ---- GoWR owner 2026-11-28 ("fix blades combat"): the Blades rules v2 (fp/bladerules.h, the same code as the offline test
// tools/bladetest). gowrvr.ini blades_rule 2 (default) = v2, 1 = GoW 2018's learned grips (D-045 .. D-078, below)
constexpr uint64_t kHashAttachR = 0xbf6fbc76612f3dd1ull, kHashAttachL = 0x31f2a6395d9f04c4ull;  // 1212 / 1166 (wrist children)
int g_bAttach[2] = {-1, -1}, g_bPoint[2] = {-1, -1}, g_bChain[2][blades::kChain];
Mat4 g_bChainRest[2][blades::kChain];  // each chain joint's bind place relative to its wrist
Mat4 g_bAttachBind[2];                  // v3: the hand attach's bind place relative to its wrist (the held Blade's grip)
// GoWR 2026-11-28 evening: where the Blades' chain sim (tChainedWeapon, below) was pinned in its last update, per hand
// [0 left, 1 right] - the rope's start (the holder's hand-pin joint) and its end (the chained weapon's joint), WORLD, as the
// mod answered them. The Blades trace records them (format version 3), so the pictures show the real rope ends
struct ChainPinRec {
    ULONGLONG at = 0;
    bool havePin = false, haveEnd = false;
    Mat4 pin, end;
    bool havePommel = false;  // GoWR 2026-11-29: the rope's real end (the Blade's joint this+0xa202 = 44, the pommel ring)
    Mat4 pommel;
};
ChainPinRec g_chainPin[2];
SRWLOCK g_chainPinLock = SRWLOCK_INIT;
bool g_bOk[2] = {false, false};
blades::State g_bs;
std::atomic<bool> g_bFollowing{false}, g_bThrown{false};
std::atomic<bool> g_bLeftOut{false};  // GoWR 2026-12-23: the LEFT Blade is out too (bladerules.h Out - a rule 2 spin)
// gowrvr.ini blades_rule: 3 (default, GoWR owner 2026-11-29 "start over the whole code for blades ... like the spear") the
// learned grips (bladerules.h rule 3), only throws / L2 moves take the Blades out, the Y spin is the right arm's animation;
// 2 the 2026-11-28 rules (the bind grip, spins followed from the drawn hands); 1 GoW 2018's learned grips
int BladesRule() {
    static const int v = (int)config::GetFloat("blades_rule", 3.f);
    return v;
}
// GoWR owner 2026-11-29 ("you didnt check resting blades and chains on it"): with the Blades put away the chain joints
// run from the hand to the Blade at rest on the back (bladerules.h RestChain, RestChainApply below). gowrvr.ini
// blades_chain_rest 0 = GoW 2018's forearm-chain rule for them (rules 2 / 3 only; rule 1 keeps 2018's)
bool RestChainOn() {
    static const bool on = config::GetFloat("blades_chain_rest", 1.f) > 0.5f;
    return on;
}
constexpr uint64_t kHashBladeStatic1 = 0xc84fd2d7d0e5a8e8ull, kHashBladeStatic2 = 0xc84fd2d7d0e55719ull;  // 1241 / 1242
int g_bStatic[2] = {-1, -1};  // JOBladeStatic1 / 2 - the Blades at rest hang on them (owner log, the items line)
// rule 3: each hand's grip learned from the game's still idle hold (bladerules.h LearnGrip), saved in gowrvr.ini
// (grip_blade_l_* / grip_blade_r_*, row-major 4 x 3, + _valid)
blades::Grip g_bGrip3[2];
bool g_bGrip3Loaded = false, g_bGrip3IniHad[2] = {false, false}, g_bGrip3Saved[2] = {false, false};
std::atomic<bool> g_bGrip3Dirty[2] = {false, false};
SRWLOCK g_bGrip3Lock = SRWLOCK_INIT;  // (the hero copy writes, the game thread saves)
void BladeGrip3Load() {
    if (g_bGrip3Loaded) return;
    g_bGrip3Loaded = true;
    for (int s = 0; s < 2; ++s) {
        char k[40];
        sprintf_s(k, "grip_blade_%s_valid", s ? "r" : "l");
        if (config::GetFloat(k, 0.f) <= 0.5f) continue;
        Mat4 m = Identity();
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 3; ++c) {
                sprintf_s(k, "grip_blade_%s_%d%d", s ? "r" : "l", r, c);
                m.m[r][c] = config::GetFloat(k, 0.f);
            }
        if (Finite(m) && Len(Pos(m)) < 0.15f && fabsf(blades::ScaleOf(m) - 1.f) < 0.05f) {
            g_bGrip3[s].rel = m;
            g_bGrip3[s].have = g_bGrip3IniHad[s] = true;
        }
        Log("arms: the %s Blade's grip %s gowrvr.ini (%.3f %.3f %.3f from the wrist)", s ? "right" : "left",
            g_bGrip3[s].have ? "loaded from" : "NOT usable in", m.m[3][0], m.m[3][1], m.m[3][2]);
    }
}
void BladeGrip3Save() {  // game thread (PublishPlan)
    for (int s = 0; s < 2; ++s) {
        if (!g_bGrip3Dirty[s].exchange(false)) continue;
        AcquireSRWLockShared(&g_bGrip3Lock);
        const Mat4 m = g_bGrip3[s].rel;
        ReleaseSRWLockShared(&g_bGrip3Lock);
        static char keys[2][13][40];
        std::vector<std::pair<const char*, float>> kv;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 3; ++c) {
                char* key = keys[s][r * 3 + c];
                sprintf_s(key, 40, "grip_blade_%s_%d%d", s ? "r" : "l", r, c);
                kv.push_back({key, m.m[r][c]});
            }
        sprintf_s(keys[s][12], 40, "grip_blade_%s_valid", s ? "r" : "l");
        kv.push_back({keys[s][12], 1.f});
        config::SetFloats(kv);
        Log("arms: the %s Blade's grip learned from the game's idle hold and saved (%.3f %.3f %.3f from the wrist)",
            s ? "right" : "left", m.m[3][0], m.m[3][1], m.m[3][2]);
    }
}
const blades::Params& BladeParams() {
    static const blades::Params p = [] {
        blades::Params q;
        q.holdR = config::GetFloat("blades_hold_r", q.holdR);
        q.followFull = config::GetFloat("blades_follow_full", q.followFull);
        q.followZero = config::GetFloat("blades_follow_zero", q.followZero);
        q.blendMs = config::GetFloat("blades_blend_ms", q.blendMs);
        q.spinReach = config::GetFloat("blades_spin_reach", q.spinReach);  // v3: a spin's whirl round the hand (m)
        // GoWR owner 2026-12-23 ("the left blade stays in hand and right hand still goes out of my hand"): 0 = both, as before
        q.leftStays = config::GetFloat("blades_throw_left_stays", 1.f) > 0.5f;
        return q;
    }();
    return p;
}
double QpcMs() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
// ---- GoW 2018 D-054 BladeObjectFix, GoWR (owner 2026-11-29 02:08: "when doing light attacks the blade gets out of my
// head maybe because the attack makes it go too far maybe look how axe does it"; the rules: bladerules.h ObjGrip /
// PlaceObj). The Blade the player sees is its own object (explosive00, 74 joints, root ef450b59487cb7af - the items line
// has it on 1212 / 1166 in the hands, 110 after attacks and twirls, 1241 / 1242 at rest; the chain sim's weapon). It was
// carried by the joint it hangs on (Correct: game joint^-1 x drawn joint), so it went where the game's attack takes it -
// out on the chain in light attacks, the flight of a throw from the GAME's hand. Now every pass of a Blade object in F1
// with the Blades, its hand on the controller, is placed by its hand: on the drawn hand attach x the offset learned from
// the game's good passes, or (throw / L2 move) its own flight moved by the hand offset. One record per object (several
// passes a frame, the chain sim reads them on the game thread): its side, the learned offset, its last game / drawn root
constexpr uint64_t kHashBladeObj = 0xef450b59487cb7afull;
constexpr int kBladeObjJoints = 74;
constexpr int kBladeUnlinked = -3;  // (ItemCopy -> Correct: a Blade object hung on no Kratos joint - the fix only)
struct BladeObj {
    uint8_t* obj = nullptr;
    uint8_t* skel = nullptr;      // its own skeleton (object + 0x1b0 - the one the chain sim reads)
    uint8_t* copySkel = nullptr;  // its pose copy's (inst[2])
    int side = -1;                // 0 left, 1 right (-1 not known yet)
    int sideBy = 0;               // 1 its joint, 2 its chain's hand pin, 3 the nearest game hand
    int joint = -2;               // the Kratos joint it hung on at its last pass (kBladeUnlinked: none)
    blades::ObjGrip grip;
    bool placed = false;          // its last pass was placed by the fix (else the game's / Correct's carry)
    bool atRest = false;          // ... it hung on a rest joint (the Blades put away)
    Mat4 Wg{}, Wd{};              // its root at the last pass, game / drawn (world)
    float fw = 0.f;               // the follow weight used (smoothed)
    float gameOut = 0.f;          // its game root's distance from its GAME hand attach (m): a throw's out / back
    double atMs = 0;              // QpcMs of the last pass
    uint32_t epoch = 0;
    bool told = false;
};
constexpr int kBladeObjs = 6;
BladeObj g_bObj[kBladeObjs];
SRWLOCK g_bObjLock = SRWLOCK_INIT;
std::atomic<uint32_t> g_boHeld{0}, g_boFollow{0}, g_boGame{0}, g_boRest{0}, g_boUnlinked{0}, g_boLearn{0};
std::atomic<int> g_boMaxOutCm{0};  // (the farthest the game took a held object from its hand attach, 10 s)
bool BladeObjFixOn() {
    static const bool on = config::GetFloat("blades_object_fix", 1.f) > 0.5f;
    return on;
}
// under g_bObjLock exclusive: obj's record (a new one replaces the oldest)
BladeObj* BladeObjSlot(uint8_t* obj) {
    BladeObj* old = &g_bObj[0];
    for (BladeObj& b : g_bObj) {
        if (b.obj == obj) return &b;
        if (b.atMs < old->atMs) old = &b;
    }
    for (BladeObj& b : g_bObj)
        if (!b.obj) { b = BladeObj{}; b.obj = obj; return &b; }
    *old = BladeObj{};
    old->obj = obj;
    return old;
}
// the chain sim (game thread): the chain holding obj starts at that hand's thumb (its pin joint under that wrist)
void BladeObjNoteChain(uint8_t* obj, int side) {
    if (!obj || side < 0) return;
    AcquireSRWLockExclusive(&g_bObjLock);
    BladeObj* b = BladeObjSlot(obj);
    if (b->side != side && (b->sideBy == 0 || b->sideBy >= 2)) {
        b->side = side;
        b->sideBy = 2;
    }
    ReleaseSRWLockExclusive(&g_bObjLock);
}
// a copy of the drawn Blade of hand `side` (the chain sim's answers): preferably obj's own record, else that hand's
// latest placed one (anyPass: any pass of it - the trace); within maxAgeMs
bool BladeObjDrawn(uint8_t* obj, int side, double maxAgeMs, BladeObj* out, bool* same, bool anyPass = false) {
    const double now = QpcMs();
    AcquireSRWLockShared(&g_bObjLock);
    const BladeObj* best = nullptr;
    for (const BladeObj& b : g_bObj) {
        if (!b.obj || now - b.atMs > maxAgeMs) continue;
        if (obj && b.obj == obj && (b.placed || b.atRest || anyPass)) { best = &b; break; }
        if (side >= 0 && b.side == side && (b.placed || anyPass) && (!best || b.atMs > best->atMs)) best = &b;
    }
    if (best) {
        *out = *best;
        *same = best->obj == obj;
    }
    ReleaseSRWLockShared(&g_bObjLock);
    return best != nullptr;
}
// the farthest a Blade object of the hands is from its game hand attach now (a throw's flight: out / back), -1 none
// GoWR owner 2026-11-29 15:04 ("when doing the holding L2 and then throwing, when the blade comes back at the end of the
// animaiton -> the blades dont get animated with my motion controls, only after like 3-5 seconds after"): every throw of
// that session ended "back in the hands (timeout)" 4.5 s after it ("the game's Blade 890 m from its hand"). The trace: per
// hand the Blade object records alternate between the Blade that really flies (2 .. 10 m out, back on the hand in ~1.2 s)
// and another Blades model's, unlinked, ALWAYS 880 .. 891 m from the hand - a second HeroA00 object of its own scene (its
// chains hang on a skeleton 0x780 below the player's, e.g. the equipment menu's Kratos). Its distance kept the out / back
// rule (bladerules.h Step: back = under backDist for backMs) from ever seeing the Blades back, so only the 4 s timeout
// ended the follow. A record farther than blades_throw_max_m (40 m - the owner's throws went 2 .. 13 m) is not a throw and
// not counted. fromSide 1 (2026-12-23): the right hand's Blade only - the one a throw takes out
float BladeObjGameOut(int fromSide) {
    static const float maxOut = fmaxf(config::GetFloat("blades_throw_max_m", 40.f), 5.f);
    const double now = QpcMs();
    float d = -1.f, farOut = -1.f;
    AcquireSRWLockShared(&g_bObjLock);
    for (const BladeObj& b : g_bObj)
        if (b.obj && !b.atRest && b.side >= fromSide && now - b.atMs < 100.0) {
            if (b.gameOut > maxOut) { farOut = fmaxf(farOut, b.gameOut); continue; }
            d = fmaxf(d, b.gameOut);
        }
    ReleaseSRWLockShared(&g_bObjLock);
    static std::atomic<int> told{0};
    if (farOut > 0.f && told.fetch_add(1) == 0)
        Log("arms: a Blades object %.0f m from the player's hand (another model's - not a throw) is not counted for the "
            "Blades' out / back (blades_throw_max_m %.0f)", farOut, maxOut);
    return d;
}
// a Blades object's hand in its record (-1 none / at rest) - the hit segment (WeaponSegNote)
int BladeObjSideOf(uint8_t* obj) {
    int s = -1;
    AcquireSRWLockShared(&g_bObjLock);
    for (const BladeObj& b : g_bObj)
        if (b.obj == obj) { s = b.atRest ? -1 : b.side; break; }
    ReleaseSRWLockShared(&g_bObjLock);
    return s;
}
bool IsBladeSkelSeh(const uint8_t* sk) {
    __try {
        if (!sk || *(const short*)(sk + 0xba) != kBladeObjJoints) return false;
        const uint64_t* h = *(const uint64_t* const*)(sk + 0x70);
        return h && h[0] == kHashBladeObj;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint8_t* ObjSkelSeh(uint8_t* obj) {
    __try { return obj ? *(uint8_t**)(obj + 0x1b0) : nullptr; } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// ---- the Y twirl (bladerules.h TwirlStep; owner: "the y mashing is not motion controls off on right arm you know where
// the blade spins") - found from the game's right Blade point in the hero's copy (AttachBlades2); combat_gowr's context
// gives the right arm to the game's animation while it is on. gowrvr.ini blades_twirl_detect 0 = off
std::atomic<bool> g_bTwirl{false};
blades::TwirlState g_twirl;
float FlipAngleDeg(int h) {
    static const float dur = config::GetFloat("blade_flip_ms", 320.f);
    const float from = g_flipFrom[h].load(), to = g_flipTo[h].load();
    if (from == to) return to;
    const float t = dur > 1.f ? (float)((QpcMs() - (double)g_flipT0[h].load()) / dur) : 1.f;
    if (t >= 1.f) return to;
    const float s = t <= 0.f ? 0.f : t * t * (3.f - 2.f * t);
    return from + (to - from) * s;
}
// row-vector rotation by `deg` about `axis` (unit) through `pivot`: p' = p x M
Mat4 RotAbout(V3 axis, float deg, V3 pivot) {
    const float a = deg * 0.0174533f, c = cosf(a), s = sinf(a), t = 1.f - c;
    const float x = axis.x, y = axis.y, z = axis.z;
    const float R[3][3] = {{t * x * x + c, t * x * y - s * z, t * x * z + s * y},
                           {t * x * y + s * z, t * y * y + c, t * y * z - s * x},
                           {t * x * z - s * y, t * y * z + s * x, t * z * z + c}};  // column convention
    Mat4 M = Identity();
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) M.m[i][j] = R[j][i];
    const V3 pr{pivot.x * M.m[0][0] + pivot.y * M.m[1][0] + pivot.z * M.m[2][0],
                pivot.x * M.m[0][1] + pivot.y * M.m[1][1] + pivot.z * M.m[2][1],
                pivot.x * M.m[0][2] + pivot.y * M.m[1][2] + pivot.z * M.m[2][2]};
    M.m[3][0] = pivot.x - pr.x; M.m[3][1] = pivot.y - pr.y; M.m[3][2] = pivot.z - pr.z; M.m[3][3] = 1.f;
    return M;
}
void BuildAttach(const uint64_t* hashes) {
    const Rig& r = g_rig;
    g_nAttach = 0;
    int zero = -1;
    for (int j = 0; j < r.count; ++j)
        if (hashes[j] == kHashZeroJoint) { zero = j; break; }
    static uint8_t hasKids[kMaxJ];
    memset(hasKids, 0, (size_t)r.count);
    for (int j = 1; j < r.count; ++j)
        if (r.parent[j] >= 0) hasKids[r.parent[j]] = 1;
    for (int j = 1; j < r.count && zero >= 0 && g_nAttach < 64; ++j)
        if (r.parent[j] == zero && !hasKids[j]) g_attach[g_nAttach++] = j;
    g_attachSkel = r.skel;
    g_nBladeGrip = 0;  // (a new rig: the grips are learned again)
    Log("arms: %d attach joints under joint %d follow the motion-controlled hands when held", g_nAttach, zero);
    // the Blades v2 joints (bladerules.h): per hand [0 left, 1 right] the hand attach, the Blade point, the 10 chain joints
    // (the family in joint order, then the end at the handle)
    for (int s = 0; s < 2; ++s) {
        g_bAttach[s] = g_bPoint[s] = -1;
        for (int& c : g_bChain[s]) c = -1;
        int nc = 0, end = -1;
        const uint64_t fam = s ? kChainFamR : kChainFamL;
        for (int j = 1; j < r.count; ++j) {
            const uint64_t x = hashes[j];
            if (x == (s ? kHashAttachR : kHashAttachL)) g_bAttach[s] = j;
            if (x == (s ? kHashBladeR : kHashBladeL)) g_bPoint[s] = j;
            if (x == (s ? kChainEndR : kChainEndL)) end = j;
            else if ((x >> 16) == fam && nc < blades::kChain - 1) g_bChain[s][nc++] = j;
        }
        if (end > 0) g_bChain[s][blades::kChain - 1] = end;
        const int w = r.wrist[s];
        g_bOk[s] = w > 0 && g_bAttach[s] > 0 && g_bPoint[s] > 0 && r.parent[g_bAttach[s]] == w;
        // v3 (bladerules.h): the held Blade's grip = the hand attach's bind place on the wrist (the game keeps it there
        // in the hand, 0 cm / 0 deg median, but flings it with the Blade in attacks and throws).
        // GoWR 2026-11-29 (the owner's 02:08 log: "the right Blade's grip learned ... 0.109 m from the wrist, 137.8 cm /
        // 65 deg from the bind place"): that bind was the skeleton's RUNTIME inverse binds - wrong for these unskinned joints
        // (memory: runtime binds lie for holsters) - and rule 3 used it until the grip was learned, rule 2 always: the
        // Blades 1.4 m off the hand in the first second after a draw. Now the rig file's (bladebinds.h - the game's own idle
        // hold to 0.3 mm), also for the chain joints' rest places; the runtime table only for a rig without these joints
        static const bool rigBinds = config::GetFloat("blades_rig_binds", 1.f) > 0.5f;
        if (g_bOk[s]) {
            const Mat4 runtimeA = r.invBind ? Mul(AffineInverse(Load(r.invBind + (size_t)g_bAttach[s] * 16)), Load(r.invBind + (size_t)w * 16))
                                            : bladebinds::AttachRel(s);
            g_bAttachBind[s] = rigBinds || !r.invBind ? bladebinds::AttachRel(s) : runtimeA;
            const Mat4 d = Mul(runtimeA, AffineInverse(bladebinds::AttachRel(s)));
            Log("arms: the %s hand attach's bind place: the rig file's (%.3f m from the wrist)%s - the game's runtime binds put it "
                "%.1f cm / %.0f deg from there", s ? "right" : "left", Len(Pos(bladebinds::AttachRel(s))),
                rigBinds ? "" : " NOT used (blades_rig_binds 0)", Len(Pos(runtimeA) - Pos(bladebinds::AttachRel(s))) * 100.f,
                acosf(fminf(fmaxf((Dot(Norm(Row(d, 0)), V3{1, 0, 0}) + Dot(Norm(Row(d, 1)), V3{0, 1, 0}) +
                                   Dot(Norm(Row(d, 2)), V3{0, 0, 1}) - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f);
        }
        for (int k = 0; k < blades::kChain && g_bOk[s]; ++k) {
            const int j = g_bChain[s][k];
            // (bind world = invBind^-1: rest relative to the wrist = bind(j) x bind(wrist)^-1 = invBind[j]^-1 x invBind[wrist])
            if (j <= 0) g_bChainRest[s][k] = Identity();
            else if (rigBinds || !r.invBind) g_bChainRest[s][k] = bladebinds::ChainRel(s, k);
            else g_bChainRest[s][k] = Mul(AffineInverse(Load(r.invBind + (size_t)j * 16)), Load(r.invBind + (size_t)w * 16));
        }
        g_bs.hand[s] = blades::HandState{};
    }
    g_bStatic[0] = g_bStatic[1] = -1;
    for (int j = 1; j < r.count; ++j) {
        if (hashes[j] == kHashBladeStatic1) g_bStatic[0] = j;
        if (hashes[j] == kHashBladeStatic2) g_bStatic[1] = j;
    }
    Log("arms: the Blades at rest hang on joints %d / %d (JOBladeStatic1 / 2) - their chains run there from the drawn "
        "hands while the Blades are put away (blades_chain_rest %d)", g_bStatic[0], g_bStatic[1], RestChainOn() ? 1 : 0);
    Log("arms: Blades v2 joints - left: hand attach %d, Blade point %d, chain %d .. %d (%s) | right: hand attach %d, Blade "
        "point %d, chain %d .. %d (%s) | rule %d (gowrvr.ini blades_rule; 1 = GoW 2018's learned grips)", g_bAttach[0],
        g_bPoint[0], g_bChain[0][0], g_bChain[0][blades::kChain - 1], g_bOk[0] ? "ok" : "MISSING", g_bAttach[1], g_bPoint[1],
        g_bChain[1][0], g_bChain[1][blades::kChain - 1], g_bOk[1] ? "ok" : "MISSING", BladesRule());
}
bool IsBladePointHash(uint64_t x) {
    for (uint64_t b : kBladePoints)
        if (x == b) return true;
    return false;
}
// the fist hole and the handle axis from the drawn long fingers (D-087 v3): their three knuckles lie on a circle round
// the handle
bool FistHole(int s, const float* m, V3* hole, V3* axis) {
    const Rig& r = g_rig;
    V3 hc{0, 0, 0}, hn{0, 0, 0};
    int hk = 0;
    for (int f = 1; f < 5; ++f) {
        const int a = r.finger[s][f][0], b = r.finger[s][f][1], c = r.finger[s][f][2];
        if (a <= 0 || b <= 0 || c <= 0) continue;
        const V3 A = Pos(Load(m + (size_t)a * 16)), B = Pos(Load(m + (size_t)b * 16)), C = Pos(Load(m + (size_t)c * 16));
        const V3 u = A - C, v = B - C, n = Cross(u, v);
        const float n2 = Dot(n, n);
        if (n2 < 1e-10f) continue;
        const V3 cc = C + Cross(v * Dot(u, u) - u * Dot(v, v), n) * (1.f / (2.f * n2));
        if (Len(cc - B) > 0.08f) continue;  // nearly straight finger: no fist circle
        const V3 nn = Norm(n);
        hn = hn + (hk > 0 && Dot(nn, hn) < 0.f ? nn * -1.f : nn);
        hc = hc + cc;
        ++hk;
    }
    if (hk < 3 || Len(hn) < 0.5f) return false;
    *hole = hc * (1.f / (float)hk);
    *axis = Norm(hn);
    return true;
}
// D-087 / D-258 / D-276 for the Blades v2: this hand's Blade flip as a matrix about the fist hole. The hole is measured on
// the GAME's hand and carried onto the drawn wrist (AttachApply runs before the fingers are drawn: the old rule measured
// the game's hand where it stood, a pivot off the drawn hand by the hand's offset). pm = the held Blade as drawn (the
// fallback pivot / axis)
bool BladeFlipV2(int h, const HeroPub& pub, const Mat4& Wg, const Mat4& Wd, const Mat4& pm, Mat4* flipM) {
    const float flipDeg = fmodf(FlipAngleDeg(h), 360.f);
    if (fabsf(flipDeg) <= 0.01f) return false;
    const Mat4 g2d = Mul(AffineInverse(Wg), Wd);  // the game's hand -> the drawn hand
    V3 hole{0, 0, 0}, hAx{0, 0, 0};
    const bool haveHole = FistHole(h, (const float*)pub.orig, &hole, &hAx);
    if (haveHole) {
        hole = XformPoint(hole, g2d);
        hAx = Norm(XformDir(hAx, g2d));
    } else {  // no fist hole: the Blade's axis most along the hand's up
        const V3 up = Norm(Row(Wd, 2));
        float bd = 0.f;
        for (int q = 0; q < 3; ++q) {
            const float d = fabsf(Dot(Norm(Row(pm, q)), up));
            if (d > bd) { bd = d; hAx = Norm(Row(pm, q)); }
        }
    }
    const V3 pivot = haveHole ? hole : Pos(pm);
    V3 axis{0, 0, 0};
    if (haveHole) axis = Norm(Cross(hAx, Norm(hole - Pos(Wd))));
    if (Len(axis) < 0.5f) {
        axis = Norm(Row(Wd, 0));
        axis = Norm(axis - hAx * Dot(axis, hAx));
    }
    if (Len(axis) < 0.5f) axis = Norm(Cross(hAx, Row(Wd, 1)));
    if (Len(axis) < 0.5f) return false;
    // D-258: the same axis (in the wrist's frame) for the whole flip and its way back
    const V3 w0 = Norm(Row(Wd, 0)), w1 = Norm(Row(Wd, 1)), w2 = Norm(Row(Wd, 2));
    if (!g_flipAxisHave[h].load()) {
        g_flipAxisLocal[h] = V3{Dot(axis, w0), Dot(axis, w1), Dot(axis, w2)};
        g_flipAxisHave[h] = true;
    } else {
        const V3& l = g_flipAxisLocal[h];
        const V3 kept = Norm(w0 * l.x + w1 * l.y + w2 * l.z);
        if (Len(kept) > 0.5f) axis = kept;
    }
    static const float leftDir = config::GetFloat("blade_flip_dir_left", -1.f) < 0.f ? -1.f : 1.f;  // D-276
    *flipM = RotAbout(axis, h == 0 ? leftDir * flipDeg : flipDeg, pivot);
    return true;
}

// ---- diagnostic `bladetrace` (gowrvr.ini blade_trace 1 = on; off by default): while the Blades are the weapon in F1,
// each hero copy's game and drawn WORLD frames of both hands' wrist, hand attach, Blade point and 10 chain joints go to
// gowrvr_logs\bladetrace.bin (at most 45 a second, 64 MB) - tools/re/bladeviz_gowr.py draws them (the game's move next
// to what the headset shows). Format: "BTRC" u32 3, u32 26 joints, i32 joint ids; per frame u32 'FRM1', f64 ms, u32
// flags (1 follow, 2 thrown, 4 held attack, 8 left arm on the controller, 16 right), f32 followW L R, char anim[48],
// 26 x (12 game + 12 drawn) f32 (rows 0..3, xyz); v3: per hand [left, right] u32 pin flags (1 start, 2 end) + the chain
// sim's rope start and end (12 f32 each, WORLD, as the mod answered them; version 1 traces end before this).
// v4 (GoWR 2026-11-29: the Blade objects, the rope's real end): flags 32 = the Y twirl; per hand u32 flags (1 the rope's
// pommel end answered, 2 a Blade object known, 4 it was placed by the fix, 8 it hangs on no Kratos joint), the rope's
// pommel end (12 f32, world), the hand's Blade object root game / drawn (12 + 12 f32, world). ("end" of v3 is the hit
// cast's tip, joint this+0x580 = 43; the rope ends at this+0xa202 = 44.)
constexpr int kTraceJ = 6 + 2 * blades::kChain;
struct BladeTraceFrame {
    int ids[kTraceJ];
    Mat4 game[kTraceJ], drawn[kTraceJ];
    uint32_t flags;
    float fw[2];
    uint32_t pinFlags[2] = {0, 0};  // v3: 1 the rope's start, 2 its end (this frame's chain sim, as answered)
    Mat4 pin[2], end[2];
    uint32_t objFlags[2] = {0, 0};  // v4 (above)
    Mat4 pommel[2], objG[2], objD[2];
};
void BladeTraceWrite(const BladeTraceFrame& fr) {
    static const bool on = config::GetFloat("blade_trace", 0.f) > 0.5f;
    static FILE* f = nullptr;
    static bool failed = false;
    static uint64_t bytes = 0;
    static double lastMs = 0, flushMs = 0;
    if (!on || failed) return;
    const double now = QpcMs();
    if (now - lastMs < 22.0) return;  // ~45 a second
    lastMs = now;
    if (!f) {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        *wcsrchr(path, L'\\') = 0;
        wcscat_s(path, L"\\gowrvr_logs\\bladetrace.bin");
        if (_wfopen_s(&f, path, L"wb") || !f) { failed = true; return; }
        setvbuf(f, nullptr, _IOFBF, 1 << 20);
        const uint32_t hdr[3] = {0x43525442u /* "BTRC" */, 4u, (uint32_t)kTraceJ};  // (v4: + the Blade objects, the pommel end)
        fwrite(hdr, sizeof(hdr), 1, f);
        fwrite(fr.ids, sizeof(fr.ids), 1, f);
        bytes = sizeof(hdr) + sizeof(fr.ids);
        Log("arms: Blades trace -> gowrvr_logs\\bladetrace.bin (the game's and the drawn Blades / chain / hands while the "
            "Blades are the weapon in first person; gowrvr.ini blade_trace 0 = off)");
    }
    if (bytes > (64ull << 20)) {
        fclose(f);
        f = nullptr;
        failed = true;
        Log("arms: Blades trace full (64 MB) - closed");
        return;
    }
    const uint32_t magic = 0x314d5246u;  // "FRM1"
    char anim[48] = {};
    if (const char* a = FpAnimName()) strncpy_s(anim, a, _TRUNCATE);
    fwrite(&magic, 4, 1, f);
    fwrite(&now, 8, 1, f);
    fwrite(&fr.flags, 4, 1, f);
    fwrite(fr.fw, 8, 1, f);
    fwrite(anim, sizeof(anim), 1, f);
    for (int i = 0; i < kTraceJ; ++i)
        for (const Mat4* M : {&fr.game[i], &fr.drawn[i]})
            for (int rr = 0; rr < 4; ++rr) fwrite(M->m[rr], 12, 1, f);
    for (int s = 0; s < 2; ++s) {  // v3: per hand u32 flags, the rope's start, its end (12 f32 each)
        fwrite(&fr.pinFlags[s], 4, 1, f);
        for (const Mat4* M : {&fr.pin[s], &fr.end[s]})
            for (int rr = 0; rr < 4; ++rr) fwrite(M->m[rr], 12, 1, f);
    }
    for (int s = 0; s < 2; ++s) {  // v4: per hand u32 flags, the rope's pommel end, the Blade object game / drawn
        fwrite(&fr.objFlags[s], 4, 1, f);
        for (const Mat4* M : {&fr.pommel[s], &fr.objG[s], &fr.objD[s]})
            for (int rr = 0; rr < 4; ++rr) fwrite(M->m[rr], 12, 1, f);
    }
    bytes += 4 + 8 + 4 + 8 + sizeof(anim) + (size_t)kTraceJ * 96 + 2 * 100 + 2 * 148;
    if (now - flushMs > 2000.0) { fflush(f); flushMs = now; }
}

// Blades v2 (bladerules.h) - under g_heroLock, after the arms (m: the drawing so far, character space of rootD; pub.orig:
// the game's live pose, of root; base: the pose the drawing starts from - frozen while a move is held)
std::atomic<uint32_t> g_b2Held{0}, g_b2Follow{0}, g_b2Kept{0};
std::atomic<int> g_b2MinScale{100000}, g_b2MaxScale{0};  // the held Blade's scale x 1000 (it never shrinks)
bool HasI(const char* s, const char* sub);  // (below)
void AttachBlades2(float* m, const HeroPub& pub, const Mat4* base, const Mat4& root, const Mat4& rootD, float holdW) {
    const Rig& r = g_rig;
    const blades::Params& P = BladeParams();
    const double now = QpcMs();
    const bool rule3 = BladesRule() >= 3, spinRaw = !rule3 && CombatBladesSpin();
    float dOut = -1.f;
    // (GoWR owner 2026-12-23: a throw takes only the right Blade out of the hand - the left one, held, does not count)
    const int fromSide = g_bs.both || spinRaw || !P.leftStays ? 0 : 1;
    for (int s = fromSide; s < 2; ++s) {
        const int w = r.wrist[s], b = g_bPoint[s];
        if (w > 0 && b > 0) dOut = fmaxf(dOut, Len(Pos(pub.orig[b]) - Pos(pub.orig[w])));
    }
    // GoWR 2026-11-29 (the owner's 02:08 trace: in all 30 throws Kratos' Blade points stayed at his hand, 0.3 m, while the
    // thrown Blade OBJECT flew 8 .. 13 m and back - the out / back state ended "never left" 1.2 s after the throw, often
    // before the Blade was back): the Blade objects' own distance from their game hand attach counts too
    if (BladeObjFixOn()) dOut = fmaxf(dOut, BladeObjGameOut(fromSide));
    // out: a throw / L2 move (D-077's BladesFreeRaw, the L2 + R2 hold too) or (rule 2) a spin; the fists open only for a
    // throw. Rule 3: never for a spin - the Y spin is the right arm's own animation (combat_gowr context)
    const bool thrownRaw = BladesThrowRaw(), raw = BladesFreeRaw() || spinRaw;
    const int ev = blades::Step(g_bs, raw, thrownRaw, dOut, now, P, spinRaw);
    {   // the Y twirl (bladerules.h TwirlStep): the GAME's right Blade point circling its wrist outside an attack / throw
        static const bool twirlOn = config::GetFloat("blades_twirl_detect", 1.f) > 0.5f;
        const int w = r.wrist[1], b = g_bPoint[1];
        const char* an = FpAnimName();
        const bool busy = FpMode() != 1 || BladesFreeRaw() || g_bs.follow ||
                          (an && (_strnicmp(an, "att", 3) == 0 || HasI(an, "sheath") || HasI(an, "equip")));
        if (twirlOn && rule3 && w > 0 && b > 0) {
            const int tev = blades::TwirlStep(g_twirl, Mul(pub.orig[w], root), Pos(Mul(pub.orig[b], root)), busy, now,
                                              blades::TwirlParams{});
            static double since = 0;
            static float peakR = 0.f, sumW = 0.f;
            static int nW = 0, logs = 0;
            if (g_twirl.on) { peakR = fmaxf(peakR, g_twirl.r); sumW += g_twirl.w; ++nW; }
            if (tev == 1) {
                since = now;
                peakR = g_twirl.r; sumW = 0.f; nW = 0;
                if (logs++ < 200)
                    Log("arms: the Blades' twirl (Y) - the game's right Blade circles the hand %.2f m out at %.0f deg/s ('%s'): "
                        "the right arm from the game's animation", g_twirl.r, g_twirl.w, an ? an : "");
            } else if (tev == 2 && logs++ < 200) {
                Log("arms: the Blades' twirl over after %.1f s (up to %.2f m out, %.0f deg/s on average; now '%s')",
                    (now - since) / 1000.0, peakR, nW ? sumW / nW : 0.f, an ? an : "");
            }
            g_bTwirl = g_twirl.on;
        } else {
            g_twirl = blades::TwirlState{};
            g_bTwirl = false;
        }
    }
    if (rule3) {  // the grips: learned from the game's still idle hold, both hands, whatever the arms do
        BladeGrip3Load();
        const char* an = FpAnimName();
        const bool idle = FpMode() == 1 && !CombatBusy() && !BladesFreeRaw() && !CombatBladesSpin() && !g_bs.follow &&
                          !SceneAnimating() && holdW < 0.5f && !(input::VrAiming() || input::PlayerAimInput()) && an &&
                          HasI(an, "idle");
        for (int s = 0; s < 2; ++s) {
            const int w = r.wrist[s], a = g_bAttach[s];
            if (w <= 0 || a <= 0 || !g_bOk[s]) continue;
            AcquireSRWLockExclusive(&g_bGrip3Lock);
            const int e = blades::LearnGrip(g_bGrip3[s], Mul(pub.orig[a], AffineInverse(pub.orig[w])), Mul(pub.orig[w], root), idle);
            const Mat4 rel = g_bGrip3[s].rel;
            ReleaseSRWLockExclusive(&g_bGrip3Lock);
            if (e == 1) {
                const Mat4 d = Mul(rel, AffineInverse(g_bAttachBind[s]));
                Log("arms: the %s Blade's grip learned from the game's idle hold ('%s'): %.3f m from the wrist, %.1f cm / %.0f deg "
                    "from the bind place", s ? "right" : "left", an ? an : "", Len(Pos(rel)), Len(Pos(rel) - Pos(g_bAttachBind[s])) * 100.f,
                    acosf(fminf(fmaxf((Dot(Norm(Row(d, 0)), V3{1, 0, 0}) + Dot(Norm(Row(d, 1)), V3{0, 1, 0}) +
                                       Dot(Norm(Row(d, 2)), V3{0, 0, 1}) - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f);
                if (!g_bGrip3IniHad[s] && !g_bGrip3Saved[s]) {
                    g_bGrip3Saved[s] = true;
                    g_bGrip3Dirty[s] = true;
                }
            }
        }
    }
    if (ev) {
        static int logs = 0;
        static const char* kEv[5] = {"", "out of the hands - they follow the game's move from the drawn hands",
                                     "back in the hands (returned)", "back in the hands (never left)", "back in the hands (timeout)"};
        if (logs++ < 200)
            Log("arms: Blades %s (%s, '%s', the game's Blade %.2f m from its hand)", kEv[ev],
                ev == 1 ? (!thrownRaw ? "a spin" : g_bs.both ? "a throw / L2 move: the fists open"
                                                             : "a throw / L2 move: the RIGHT one only - its fist opens, the left Blade "
                                                               "stays in the hand") : "v2", FpAnimName(), dOut);
    }
    g_bFollowing = g_bs.follow;
    g_bThrown = g_bs.thrown;
    g_bLeftOut = blades::Out(g_bs, 0);
    const Mat4 rootDInv = AffineInverse(rootD);
    BladeTraceFrame tr;
    tr.flags = (g_bs.follow ? 1u : 0u) | (g_bs.thrown ? 2u : 0u) | (holdW > 0.5f ? 4u : 0u);
    for (int s = 0; s < 2; ++s) {
        const int w = r.wrist[s], a = g_bAttach[s], b = g_bPoint[s];
        const int ids[3] = {w, a, b};
        for (int q = 0; q < 3; ++q) tr.ids[q * 2 + s] = ids[q];
        for (int k = 0; k < blades::kChain; ++k) tr.ids[6 + s * blades::kChain + k] = g_bChain[s][k];
        tr.fw[s] = g_bs.hand[s].followW;
    }
    Mat4 attachDrawn[2];
    bool attachSet[2] = {false, false};
    for (int s = 0; s < 2; ++s) {
        const int w = r.wrist[s];
        if (w <= 0 || !g_dirty[w] || !g_bOk[s]) continue;  // that arm is not on the controller: the game's Blades
        tr.flags |= s ? 16u : 8u;
        const int a = g_bAttach[s], b = g_bPoint[s];
        const Mat4 Wd = Load(m + (size_t)w * 16), Wg = pub.orig[w];
        // the shared solve (bladerules.h SolveHand), in world frames
        blades::HandIn in;
        in.gameWrist = Mul(Wg, root);
        in.drawnWrist = Mul(Wd, rootD);
        // v3: the attach's bind place (never the game's animated / the frozen pose's local - flung up to 10.8 m); rule 3:
        // the grip learned from the game's idle hold (the bind place until then)
        in.attachBind = rule3 ? blades::GripRel(g_bGrip3[s], g_bAttachBind[s]) : g_bAttachBind[s];
        in.gameAttach = Mul(pub.orig[a], root);
        in.gameBlade = Mul(pub.orig[b], root);
        // (no held attack: the chain learns its in-hand place; 2026-12-23: nor while the other hand's Blade is thrown)
        in.learnChain = holdW < 0.5f && !g_bs.follow;
        in.spin = !rule3 && g_bs.follow && !g_bs.thrown;
        for (int k = 0; k < blades::kChain; ++k) {
            const int j = g_bChain[s][k];
            in.haveChain[k] = j > 0;
            if (j > 0) in.gameChain[k] = Mul(pub.orig[j], root);
            in.chainRest[k] = g_bChainRest[s][k];
        }
        Mat4 flipM;
        in.flipOn = g_bs.hand[s].followW < 0.999f &&
                    BladeFlipV2(s, pub, Wg, Wd, Mul(in.attachBind, Wd), &flipM);
        if (in.flipOn) in.flipW = Mul(Mul(rootDInv, flipM), rootD);  // (the drawn-space flip as a world transform)
        blades::HandOut o;
        blades::SolveHand(g_bs.hand[s], in, P, &o);
        auto put = [&](int j, const Mat4& worldM) {
            const Mat4 nm = Mul(worldM, rootDInv);
            if (j <= 0 || !Finite(nm)) return;
            Store(m + (size_t)j * 16, nm);
            g_D[j] = Mul(AffineInverse(pub.orig[j]), nm);
            g_dirty[j] = 1;
        };
        put(b, o.blade);
        attachDrawn[s] = Mul(o.attach, rootDInv);
        attachSet[s] = true;
        put(a, o.attach);  // v3: always - the Blade object hangs on the hand attach too (items line: 1212 / 1166)
        for (int k = 0; k < blades::kChain; ++k) put(g_bChain[s][k], o.chain[k]);
        g_b2Kept += (uint32_t)o.kept;
        if (o.followW < 0.001f) {
            ++g_b2Held;
            const int sc = (int)lrintf(blades::ScaleOf(o.blade) * 1000.f);
            if (sc < g_b2MinScale.load()) g_b2MinScale = sc;
            if (sc > g_b2MaxScale.load()) g_b2MaxScale = sc;
        } else {
            ++g_b2Follow;
        }
    }
    {   // the 10 s line
        static double tLog = 0;
        if (!tLog) tLog = now;
        else if (now - tLog >= 10000.0) {
            tLog = now;
            const uint32_t h = g_b2Held.exchange(0), fo = g_b2Follow.exchange(0), kp = g_b2Kept.exchange(0);
            const int mn = g_b2MinScale.exchange(100000), mx = g_b2MaxScale.exchange(0);
            if (h || fo)
                Log("arms: Blades v2, 10 s - hand frames held %u (the Blade on the hand attach, scale %.3f .. %.3f), following "
                    "%u; chain joints flung out by the game kept in the hand %u", h, mn / 1000.f, mx / 1000.f, fo, kp);
        }
    }
    for (int i = 0; i < kTraceJ; ++i) {
        const int j = tr.ids[i];
        if (j <= 0 || j >= pub.count) { tr.game[i] = Identity(); tr.drawn[i] = Identity(); continue; }
        tr.game[i] = Mul(pub.orig[j], root);
        const int side = i < 6 ? (i & 1) : (i - 6) / blades::kChain;
        const bool isAttach = i == 2 || i == 3;
        tr.drawn[i] = Mul(isAttach && attachSet[side] ? attachDrawn[side] : Load(m + (size_t)j * 16), rootD);
    }
    {   // v3: this frame's chain sim pins (the last update within 100 ms)
        AcquireSRWLockShared(&g_chainPinLock);
        const ULONGLONG t = GetTickCount64();
        for (int s = 0; s < 2; ++s) {
            const ChainPinRec& c = g_chainPin[s];
            if (!c.at || t - c.at > 100) continue;
            tr.pinFlags[s] = (c.havePin ? 1u : 0u) | (c.haveEnd ? 2u : 0u);
            tr.pin[s] = c.pin;
            tr.end[s] = c.end;
            if (c.havePommel) { tr.objFlags[s] |= 1u; tr.pommel[s] = c.pommel; }
        }
        ReleaseSRWLockShared(&g_chainPinLock);
    }
    {   // v4: each hand's Blade object (its last pass) and the twirl
        if (g_bTwirl.load()) tr.flags |= 32u;
        for (int s = 0; s < 2; ++s) {
            BladeObj b;
            bool same = false;
            if (!BladeObjDrawn(nullptr, s, 100.0, &b, &same, true)) continue;
            tr.objFlags[s] |= 2u | (b.placed ? 4u : 0u) | (b.joint == kBladeUnlinked ? 8u : 0u);
            tr.objG[s] = b.Wg;
            tr.objD[s] = b.Wd;
        }
    }
    BladeTraceWrite(tr);
}

// under g_heroLock: the attach joints of this copy (after the arms; D = the drawn wrist's change, character space)
// base: the pose the drawing starts from - the game's (pub.orig), or during a hold the frozen one (2018 FreezeLocal)
void AttachApply(const float* mIn, float* m, const HeroPub& pub, const Mat4* base, float holdW, bool moving,
                 const Mat4& root, const Mat4& rootD) {
    const Rig& r = g_rig;
    const uint64_t* hashes = *(const uint64_t**)(r.skel + 0x70);
    if (!hashes) return;
    if (g_attachSkel != r.skel) BuildAttach(hashes);
    if (CurrentWeapon() == 2 && BladesRule() >= 2 && (g_bOk[0] || g_bOk[1])) {
        AttachBlades2(m, pub, base, root, rootD, holdW);  // (the other weapon points: step 4, carried by their hand)
        return;
    }
    if (g_bs.follow || g_bs.thrown) {  // (the Blades put away / switched while out)
        g_bs = blades::State{};
        g_bFollowing = false;
        g_bThrown = false;
        g_bLeftOut = false;
    }
    if (g_bTwirl.load()) {  // (the Y twirl only with the Blades out)
        g_bTwirl = false;
        g_twirl = blades::TwirlState{};
    }
    bool haveWrist[2] = {false, false};
    Mat4 wristAnim[2], D[2];
    for (int h = 0; h < 2; ++h) {
        const int w = r.wrist[h];
        if (w > 0 && g_dirty[w]) {
            wristAnim[h] = base[w];
            D[h] = base == pub.orig ? g_D[w] : Mul(AffineInverse(base[w]), Load(m + (size_t)w * 16));
            haveWrist[h] = true;
        }
    }
    if (!haveWrist[0] && !haveWrist[1]) return;
    (void)mIn;
    const bool bladesMode = CurrentWeapon() == 2;
    const ULONGLONG nowMs = GetTickCount64();
    {   // D-077: the Blades free on the game's L2 moves until they are back in its hands
        static bool sawOut = false;
        static ULONGLONG rawEnd = 0, winT = 0, backSince = 0, outSince = 0;
        static float winMin = 1e9f;
        static int jp[2] = {-2, -2};
        if (jp[0] == -2) {
            jp[0] = jp[1] = -1;
            for (int j = 0; j < r.count; ++j) {
                if (hashes[j] == kHashBladeR) jp[0] = j;
                if (hashes[j] == kHashBladeL) jp[1] = j;
            }
        }
        const bool raw = bladesMode && BladesFreeRaw();
        if (raw) {
            if (!g_bladesFreeEff) { g_bladesFreeEff = true; sawOut = false; outSince = 0; Log("arms: Blades free (the game's L2 move)"); }
            rawEnd = 0;
            backSince = 0;
        }
        if (g_bladesFreeEff) {
            float dOut = 0.f;
            for (int b = 0; b < 2; ++b) {
                if (jp[b] < 0) continue;
                float best = 1e9f;
                for (int h = 0; h < 2; ++h)
                    if (haveWrist[h]) best = fminf(best, Len(Pos(base[jp[b]]) - Pos(wristAnim[h])));
                if (best < 1e8f) dOut = fmaxf(dOut, best);
            }
            winMin = fminf(winMin, dOut);
            if (nowMs - winT >= 30) {
                if (winMin > 0.35f) { if (!outSince) outSince = nowMs; if (nowMs - outSince >= 60) sawOut = true; }
                else outSince = 0;
                if (!raw) {
                    if (!rawEnd) rawEnd = nowMs;
                    if (winMin < 0.2f) { if (!backSince) backSince = nowMs; }
                    else backSince = 0;
                    const bool back = backSince && nowMs - backSince >= 80;
                    if ((sawOut && back) || (!sawOut && nowMs - rawEnd > 700) || nowMs - rawEnd > 4000) {
                        g_bladesFreeEff = false;
                        Log("arms: Blades back in the fists (%s, %llu ms after the move)", sawOut && back ? "returned" :
                            nowMs - rawEnd > 4000 ? "timeout" : "never left", (unsigned long long)(nowMs - rawEnd));
                    }
                }
                winT = nowMs;
                winMin = 1e9f;
            }
        }
    }
    const bool bladesFree = g_bladesFreeEff;
    static const bool attackPose = config::GetFloat("blade_attack_pose", 0.f) > 0.5f;  // D-074: off
    const bool attacking = holdW >= 0.999f && attackPose;
    const bool learnOk = holdW <= 0.001f && !bladesFree;
    struct HeldJ { int j; Mat4 anim; float w; };
    HeldJ heldBy[2][24];
    int nHeldBy[2] = {0, 0};
    // (the Blades put away, rules 2 / 3: their chain joints are RestChainApply's - after the chest pins, which hold the
    // Blades at rest - not GoW 2018's forearm-chain rule: that tore the chain from the hand to the back)
    const bool restChain = !bladesMode && RestChainOn() && BladesRule() >= 2;
    for (int a = 0; a < g_nAttach; ++a) {
        const int j = g_attach[a];
        const uint64_t hs = hashes[j], fam = hs >> 16;
        const bool forearm = fam == kChainFamR || fam == kChainFamL;
        if (restChain && (forearm || hs == kChainEndR || hs == kChainEndL)) continue;
        if (bladesMode && bladesFree && !forearm) continue;  // the Blade points / hanging chain: the game's pose stays
        const Mat4& A = base[j];
        bool handled = false;
        if (bladesMode) {
            for (int gi = 0; gi < g_nBladeGrip && !handled; ++gi) {
                BladeGrip& g = g_bladeGrip[gi];
                if (g.j != j) continue;
                handled = true;
                if (!haveWrist[g.hand]) break;
                const Mat4 cur = Mul(A, AffineInverse(wristAnim[g.hand]));
                if (attacking) {  // D-053: the game's attack pose on our hand (off by default, D-074)
                    if (nHeldBy[g.hand] < 24) heldBy[g.hand][nHeldBy[g.hand]++] = {j, A, 1.f};
                    break;
                }
                if (learnOk && !moving) {
                    const float rotDot = (Dot(Norm(Row(cur, 0)), Norm(Row(g.grip, 0))) + Dot(Norm(Row(cur, 1)), Norm(Row(g.grip, 1)))) * 0.5f;
                    const float dPos = Len(Pos(cur) - Pos(g.grip));
                    const float step = g.lastLearn && nowMs > g.lastLearn ? (float)std::min<ULONGLONG>(nowMs - g.lastLearn, 50) : 0.f;
                    g.lastLearn = nowMs;
                    const bool idle = CombatHeroIdle() && input::GameLeftTrigger() < 0.15f;
                    if (idle && Len(Pos(cur)) < 0.32f) {
                        const bool settling = g.settleMs < 2500.f;
                        g.settleMs += step;
                        const bool agree = dPos < 0.12f && rotDot > 0.9f;
                        if (!settling && !agree) {
                            g.missMs += step;
                            if (g.missMs >= 1000.f) {
                                g.settleMs = 0.f;
                                g.missMs = 0.f;
                                Log("arms: Blades joint %d grip re-settling (%.2f m / %.0f deg off for 1 s of idle)", g.j, dPos,
                                    acosf(fminf(fmaxf(rotDot, -1.f), 1.f)) * 57.2958f);
                            }
                        } else if (agree) {
                            g.missMs = 0.f;
                        }
                        if (settling || agree) {
                            const float k = settling ? 0.1f : 0.005f;
                            g.grip = BlendPose(g.grip, cur, k);  // (core/blend.h: rotation slerped, no shrink)
                        }
                    }
                } else {
                    g.lastLearn = 0;  // D-078: walking / attacking time does not count as settling
                }
                if (nHeldBy[g.hand] < 24) heldBy[g.hand][nHeldBy[g.hand]++] = {j, Mul(g.grip, wristAnim[g.hand]), g.w};
            }
        }
        if (handled) continue;
        const bool chain = forearm || hs == kChainEndR || hs == kChainEndL;
        const bool bladePoint = bladesMode && IsBladePointHash(hs);
        if (!chain && !bladePoint) continue;
        float best = 0.35f;
        int hb = -1;
        for (int h = 0; h < 2; ++h) {
            if (!haveWrist[h]) continue;
            const float d = Len(Pos(A) - Pos(wristAnim[h]));
            if (d < best) { best = d; hb = h; }
        }
        if (bladePoint && (hb < 0 || best > 0.18f)) continue;  // a weapon point: only when in a hand
        // chains run from the wrist up the forearm: full follow at the wrist, fading to the game's placement 0.30 m away
        const float wgt = bladePoint ? 1.f : fminf(fmaxf((0.30f - best) / (0.30f - 0.12f), 0.f), 1.f);
        if (hb >= 0 && wgt > 0.f && nHeldBy[hb] < 24) heldBy[hb][nHeldBy[hb]++] = {j, A, wgt};
        if (bladesMode && hb >= 0 && wgt > 0.f && g_nBladeGrip < 64) {  // start this joint's fixed grip
            BladeGrip g;
            g.j = j;
            g.hand = hb;
            g.w = wgt;
            g.grip = Mul(A, AffineInverse(wristAnim[hb]));
            g_bladeGrip[g_nBladeGrip++] = g;
            static int logs = 0;
            if (logs++ < 4) Log("arms: Blades grip: %d joints held with a fixed grip", g_nBladeGrip);
        }
    }
    for (int h = 0; h < 2; ++h) {
        const int nHeld = nHeldBy[h];
        if (!nHeld || !haveWrist[h]) continue;
        const Mat4 Wd = Load(m + (size_t)r.wrist[h] * 16);  // the drawn wrist
        // D-087: this hand's Blade flip
        const float flipDeg = bladesMode ? fmodf(FlipAngleDeg(h), 360.f) : 0.f;
        Mat4 flipM = Identity();
        bool flipOn = false;
        if (fabsf(flipDeg) > 0.01f) {
            int pk = -1;  // the pivot: the handle point (JOMeleeWeapon1 / 2) in this hand, else any Blade point
            for (int k = 0; k < nHeld && pk < 0; ++k) {
                const uint64_t x = hashes[heldBy[h][k].j];
                if (x == kBladePoints[0] || x == kBladePoints[1]) pk = k;
            }
            for (int k = 0; k < nHeld && pk < 0; ++k)
                if (IsBladePointHash(hashes[heldBy[h][k].j])) pk = k;
            if (pk >= 0) {
                const Mat4 pm = Mul(heldBy[h][pk].anim, D[h]);
                V3 hole{0, 0, 0}, hAx{0, 0, 0};
                const bool haveHole = FistHole(h, m, &hole, &hAx);
                if (!haveHole) {  // no fist hole this frame: the point's axis most along the hand's up
                    const V3 up = Norm(Row(Wd, 2));
                    float bd = 0.f;
                    for (int q = 0; q < 3; ++q) {
                        const float d = fabsf(Dot(Norm(Row(pm, q)), up));
                        if (d > bd) { bd = d; hAx = Norm(Row(pm, q)); }
                    }
                }
                const V3 pivot = haveHole ? hole : Pos(pm);
                V3 axis{0, 0, 0};
                if (haveHole) axis = Norm(Cross(hAx, Norm(hole - Pos(Wd))));
                if (Len(axis) < 0.5f) {
                    axis = Norm(Row(Wd, 0));
                    axis = Norm(axis - hAx * Dot(axis, hAx));
                }
                if (Len(axis) < 0.5f) axis = Norm(Cross(hAx, Row(Wd, 1)));
                if (Len(axis) > 0.5f) {
                    // D-258: the same axis (in the wrist's frame) for the whole flip and its way back
                    const V3 w0 = Norm(Row(Wd, 0)), w1 = Norm(Row(Wd, 1)), w2 = Norm(Row(Wd, 2));
                    if (!g_flipAxisHave[h].load()) {
                        g_flipAxisLocal[h] = V3{Dot(axis, w0), Dot(axis, w1), Dot(axis, w2)};
                        g_flipAxisHave[h] = true;
                    } else {
                        const V3& l = g_flipAxisLocal[h];
                        const V3 kept = Norm(w0 * l.x + w1 * l.y + w2 * l.z);
                        if (Len(kept) > 0.5f) axis = kept;
                    }
                    // D-276: the left hand turns the other way round (gowrvr.ini blade_flip_dir_left 1 = as before)
                    static const float leftDir = config::GetFloat("blade_flip_dir_left", -1.f) < 0.f ? -1.f : 1.f;
                    flipM = RotAbout(axis, h == 0 ? leftDir * flipDeg : flipDeg, pivot);
                    flipOn = true;
                }
            }
        }
        for (int k = 0; k < nHeld; ++k) {
            const HeldJ& hj = heldBy[h][k];
            Mat4 nm = Mul(hj.anim, D[h]);
            if (flipOn && IsBladePointHash(hashes[hj.j])) nm = Mul(nm, flipM);
            if (hj.w < 0.999f) {  // partial: blended with the game's placement, no shear (D-090)
                nm = BlendPose(base[hj.j], nm, hj.w);  // (core/blend.h: rotation slerped, no shrink)
            }
            if (!Finite(nm)) continue;
            Store(m + (size_t)hj.j * 16, nm);
            g_D[hj.j] = Mul(AffineInverse(pub.orig[hj.j]), nm);
            g_dirty[hj.j] = 1;
        }
    }
}

// GoWR owner 2026-11-29 ("you didnt check resting blades and chains on it"): the Blades' chain joints with the Blades put
// away (bladerules.h RestChain) - called after the chest pins (the Blades rest on JOBladeStatic1 / 2 under BladesHolster1,
// pinned on the chest with the right clavicle's other branches). Per motion-controlled hand its 10 joints are carried
// between the drawn hand and the joint their far end is at: the nearest of the Blades' rest joints / the hand attaches
// within 0.2 m of the chain's end (none: the game's place). The game's rope (tChainedWeapon) is pinned on the drawn
// joints in every weapon mode (hk_ChainUpdate), so the chain seen at rest and these joints run the same way
std::atomic<uint32_t> g_rcApplied{0};
void RestChainApply(float* m, const HeroPub& pub, const Mat4* base) {
    if (!RestChainOn() || BladesRule() < 2 || CurrentWeapon() == 2) return;
    const Rig& r = g_rig;
    const int cand[4] = {g_bStatic[0], g_bStatic[1], g_bAttach[0], g_bAttach[1]};
    for (int s = 0; s < 2; ++s) {
        const int w = r.wrist[s], end = g_bChain[s][blades::kChain - 1];
        if (!g_bOk[s] || w <= 0 || !g_dirty[w] || end <= 0) continue;  // (an arm not on the controller: the game's chain)
        int farJ = -1;  // (not "far": a Windows header macro)
        float best = 0.2f;
        for (int c : cand) {
            if (c <= 0 || c >= r.count) continue;
            const float d = Len(Pos(base[c]) - Pos(base[end]));
            if (d < best) { best = d; farJ = c; }
        }
        blades::RestIn in;
        in.handD = Mul(AffineInverse(base[w]), Load(m + (size_t)w * 16));
        in.farD = farJ > 0 ? Mul(AffineInverse(base[farJ]), Load(m + (size_t)farJ * 16)) : Identity();
        for (int k = 0; k < blades::kChain; ++k) {
            const int j = g_bChain[s][k];
            in.have[k] = j > 0;
            if (j > 0) in.game[k] = base[j];
        }
        Mat4 out[blades::kChain];
        blades::RestChain(in, out);
        for (int k = 0; k < blades::kChain; ++k) {
            const int j = g_bChain[s][k];
            if (j <= 0 || !in.have[k] || !Finite(out[k])) continue;
            Store(m + (size_t)j * 16, out[k]);
            g_D[j] = Mul(AffineInverse(pub.orig[j]), out[k]);
            g_dirty[j] = 1;
        }
        ++g_rcApplied;
        static bool told[2] = {false, false};
        if (!told[s]) {
            told[s] = true;
            float len = 0.f;
            for (int k = 1; k < blades::kChain; ++k)
                if (in.have[k] && in.have[k - 1]) len += Len(Pos(in.game[k]) - Pos(in.game[k - 1]));
            const char* to = farJ < 0                                            ? "the game's place (no rest joint near its end)"
                             : farJ == g_bStatic[0] || farJ == g_bStatic[1] ? "the Blade at rest on the back"
                                                                            : "a hand attach";
            Log("arms: the Blades put away - the %s hand's chain (joints %d .. %d) runs from the drawn hand to %s (joint %d, "
                "%.2f m from the chain's end), %.2f m of chain in the game's pose", s ? "right" : "left", g_bChain[s][0], end,
                to, farJ, farJ > 0 ? best : -1.f, len);
        }
    }
}

void NoOcclusion(int64_t* inst);  // (below) first person: skip the game's occlusion culling

// under g_heroLock + g_pubLock (HeroCopy); every fault is caught by HeroCopySeh so the locks are always released
const char* ObjNameSeh(uint8_t* obj);  // (below)
// the player's axe (AxeWatch) hanging on this Kratos: its game root (world, from its skeleton's cache - the copy's layout,
// joint 0 at n x 64) and the Kratos joint it hangs on
bool AxeOnKratosSeh(uint8_t* hero, Mat4* G, int* joint) {
    __try {
        uint8_t* ax = g_cullObj[1].load();
        if (!ax || !hero || *(uint8_t**)(ax + 0x140) != hero) return false;
        uint8_t* sk = *(uint8_t**)(ax + 0x1b0);
        const uint8_t* cache = sk ? *(const uint8_t**)(sk + 0x90) : nullptr;
        const int n = sk ? *(short*)(sk + 0xba) : 0;
        if (!cache || n != 81) return false;
        *G = Load((const float*)(cache + (size_t)n * 0x40));
        *joint = *(short*)(ax + 0x14c);
        return Finite(*G);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct AxeDrawnRec { Mat4 G{}, D{}, Dprev{}; ULONGLONG at = 0, atPrev = 0; uint32_t epoch = 0, epochPrev = 0; };
AxeDrawnRec g_axeDrawn;
SRWLOCK g_axeDrawnLock = SRWLOCK_INIT;
void NoteAxeDrawn(const Mat4& G, const Mat4& D, uint32_t epoch) {
    AcquireSRWLockExclusive(&g_axeDrawnLock);
    if (epoch != g_axeDrawn.epoch && g_axeDrawn.at) {  // (the previous frame's, for AxeDrawnAhead)
        g_axeDrawn.Dprev = g_axeDrawn.D;
        g_axeDrawn.epochPrev = g_axeDrawn.epoch;
        g_axeDrawn.atPrev = g_axeDrawn.at;
    }
    g_axeDrawn.G = G;
    g_axeDrawn.D = D;
    g_axeDrawn.at = GetTickCount64();
    g_axeDrawn.epoch = epoch;
    ReleaseSRWLockExclusive(&g_axeDrawnLock);
}
// GoW 2018 D-069 for GoWR (owner 2026-10-26: "the effects on the axe don't follow the axe during attacks - look how gow
// 2018 does it"): the axe's effect pieces ask for their world on demand (FUN_1405f2df0 = local x the link's world; ~700
// callers) - in the GAME update, before this frame's hero copy has drawn the axe, so the link answer was LAST frame's
// drawn axe: a frame of the swing behind (2018 D-069 LIVE: 3 .. 34 cm). 2018 re-placed them at their draw (D-096 -
// satellite skeletons with their own world pass; GoWR's pieces have no render pose copy of their own, the port never
// ran: no "axe effects at their draw" in any owner log). A read in the game update (outside the render kick) gets the
// drawn axe one frame ahead: last frame's carried on by its own last step, D x Dprev^-1 x D (steady motion - the
// controller's swing - is exact; scale kept, no shear). gowrvr.ini axe_fx_predict 0 = last frame's as before
bool AxeFxPredictOn() {
    static const bool on = config::GetFloat("axe_fx_predict", 1.f) > 0.5f;
    return on;
}
// (owner log 2026-10-26: "one frame ahead 0" in every 10 s line - the reads are not in the game update's phase 0 but
// inside the render kick, before the hero copy has drawn this frame's axe. Now by frame: a read in a later frame than
// the drawn axe's (*gap = frames, at most 2) gets it carried on by its own last step that many times)
bool AxeDrawnAhead(Mat4* D, uint32_t epochNow, int* gap) {
    AcquireSRWLockShared(&g_axeDrawnLock);
    const AxeDrawnRec r = g_axeDrawn;
    ReleaseSRWLockShared(&g_axeDrawnLock);
    *gap = 0;
    if (!r.at || GetTickCount64() - r.at >= 150) return false;
    *D = r.D;
    const uint32_t g = epochNow - r.epoch;
    *gap = g > 9 ? 9 : (int)g;
    if (g >= 1 && g <= 2 && r.atPrev && r.epoch - r.epochPrev == 1 && r.at - r.atPrev < 80) {
        const Mat4 T = Mul(AffineInverse(r.Dprev), r.D);  // (the last frame's step, in world)
        Mat4 P = Mul(r.D, T);
        if (g == 2) P = Mul(P, T);
        OrthonormalizeKeepScale(P);
        if (Finite(P) && Len(Pos(P) - Pos(r.D)) < 0.5f) *D = P;
    }
    return true;
}
std::atomic<uint32_t> g_axeReadGap[3];  // the effect reads per frame gap to the drawn axe: same frame / 1 / 2+
bool AxeDrawnNow(Mat4* D, uint32_t* epoch = nullptr, Mat4* G = nullptr) {
    AcquireSRWLockShared(&g_axeDrawnLock);
    const bool ok = g_axeDrawn.at && GetTickCount64() - g_axeDrawn.at < 150;
    if (ok) {
        *D = g_axeDrawn.D;
        if (epoch) *epoch = g_axeDrawn.epoch;
        if (G) *G = g_axeDrawn.G;
    }
    ReleaseSRWLockShared(&g_axeDrawnLock);
    return ok;
}

// ---- GoW 2018 D-069 / D-094 / D-096: the effects on the axe re-placed at their draw ---------------------------------
// (GoWR owner 2026-10-22: "the axe effects don't follow the axe in first person motion controls like they do in gow
// 2018") The objects hung on the axe (its frost / glow pieces: their links read the axe's joints, `fxcensus`) build their
// world in the game update, BEFORE this frame's hero copy - the link hook answers them on the drawn axe as it was LAST
// frame (AxeDrawnNow), so in a swing every piece trailed the axe by a frame of the controller's motion (2018 D-069 LIVE:
// 3-34 cm behind). As 2018 D-096: each such read records the drawn axe it was given (A0); at the object's render copy
// its root is moved by A0^-1 x the axe as drawn THIS frame (A1) - or, a pass the game built on its own axe (nearer the
// game's axe G than A0), by G^-1 x A1. A copy made before this frame's hero copy waits for it (put on the axe when the
// hero copy publishes A1). Only objects that read the axe through a link in the last frames; gowrvr.ini
// axe_fx_draw_replace 0 = off
struct FxOwner { uint8_t* owner = nullptr; Mat4 A0{}; uint32_t epoch = 0; };
constexpr int kFxOwners = 64;
FxOwner g_fxOwn[kFxOwners];
SRWLOCK g_fxOwnLock = SRWLOCK_INIT;
std::atomic<uint32_t> g_fxDrawNow{0}, g_fxDrawGame{0}, g_fxDrawPend{0}, g_fxDrawSkip{0};
bool AxeFxDrawOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        onA = config::GetFloat("axe_fx_draw_replace", 1.f) > 0.5f;
    }
    return onA.load();
}
void FxOwnerNote(uint8_t* owner, const Mat4& A0, uint32_t epoch) {
    const unsigned slot = (unsigned)(((uintptr_t)owner >> 4) % kFxOwners);
    AcquireSRWLockExclusive(&g_fxOwnLock);
    g_fxOwn[slot] = {owner, A0, epoch};
    ReleaseSRWLockExclusive(&g_fxOwnLock);
}
bool FxOwnerGet(uint8_t* owner, Mat4* A0, uint32_t epochNow) {
    const unsigned slot = (unsigned)(((uintptr_t)owner >> 4) % kFxOwners);
    AcquireSRWLockShared(&g_fxOwnLock);
    const FxOwner f = g_fxOwn[slot];
    ReleaseSRWLockShared(&g_fxOwnLock);
    if (f.owner != owner || epochNow - f.epoch > 3) return false;
    *A0 = f.A0;
    return true;
}
// the copy's root (joint 0, world) onto this frame's drawn axe A1; G1 = the game's axe of this frame
void AxeFxPlace(int64_t* inst, const Mat4& A0, const Mat4& A1, const Mat4& G1) {
    float* w = (float*)inst[3];
    if (!w) return;
    const Mat4 W = Load(w);
    const float dA = Len(Pos(W) - Pos(A0)), dG = Len(Pos(W) - Pos(G1));
    Mat4 M;
    if (dA + 0.02f < dG && dA < 2.f) { M = Mul(Mul(W, AffineInverse(A0)), A1); ++g_fxDrawNow; }
    else if (dG < 1.5f) { M = Mul(Mul(W, AffineInverse(G1)), A1); ++g_fxDrawGame; }
    else { ++g_fxDrawSkip; return; }
    if (Finite(M)) Store(w, M);
}
struct FxPending { int64_t* inst; Mat4 A0; uint32_t epoch; };
constexpr int kFxPending = 32;
FxPending g_fxPend[kFxPending];
int g_nFxPend = 0;  // under g_pubLock (exclusive)
void AxeFxCopySeh(int64_t* inst) {
    __try {
        uint8_t* obj = (uint8_t*)inst[0];
        uint8_t* ax = g_cullObj[1].load(std::memory_order_relaxed);
        if (!obj || !ax || obj == ax || AxeThrown()) return;
        const uint32_t ep = Epoch();
        Mat4 A0;
        if (!FxOwnerGet(obj, &A0, ep)) return;
        Mat4 A1, G1;
        uint32_t ae = 0;
        if (AxeDrawnNow(&A1, &ae, &G1) && ae == ep) { AxeFxPlace(inst, A0, A1, G1); return; }
        AcquireSRWLockExclusive(&g_pubLock);  // the hero copy publishes A1 under it (HeroCopyBody)
        __try {
            if (AxeDrawnNow(&A1, &ae, &G1) && ae == ep) AxeFxPlace(inst, A0, A1, G1);
            else if (g_nFxPend < kFxPending) { g_fxPend[g_nFxPend++] = {inst, A0, ep}; ++g_fxDrawPend; }
        } __finally {
            ReleaseSRWLockExclusive(&g_pubLock);  // (never left held by a fault)
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// HeroCopyBody (g_pubLock held): this frame's drawn axe is known - the copies that came first
void AxeFxFlush(const Mat4& G1, const Mat4& A1, uint32_t epoch) {
    for (int i = 0; i < g_nFxPend; ++i)
        if (g_fxPend[i].epoch == epoch) AxeFxPlace(g_fxPend[i].inst, g_fxPend[i].A0, A1, G1);
    g_nFxPend = 0;
    static std::atomic<ULONGLONG> tLog{0};
    const ULONGLONG now = GetTickCount64();
    if (now - tLog.load() > 10000) {
        tLog = now;
        const uint32_t a = g_fxDrawNow.exchange(0), b = g_fxDrawGame.exchange(0), c = g_fxDrawPend.exchange(0),
                       d = g_fxDrawSkip.exchange(0);
        if (a + b + d)
            Log("fp: axe effects at their draw, 10 s - moved from last frame's drawn axe %u, from the game's axe %u, "
                "waited for the hero copy %u, on neither %u (2018 D-096)", a, b, c, d);
    }
}

// GoW 2018 FixAttached (D-025 / D-088 / D-150 / D-213 / D-249; owner 2018: "the axe trails the hand and corrects
// itself"; GoWR owner 2026-10-22: "the axe misaligns itself from time to time and then corrects itself - look how gow
// 2018 does it to make it stable and always remember the pose"; later "you didn't fix the axe handling (read fully the
// gow 2018 vr mod how it does it)" / "the axe attack was still animated"): as in 2018 the axe in the motion-controlled
// right hand is placed rigidly on the WRIST: drawn axe = GRIP x drawn wrist (2018's anchor, JORightWrist1 - the same
// hash 3626a7d4c72e93ae in GoWR, joint 1103). GoWR hangs the axe on JOMeleeHolster1_JORightWrist1_0 (1210, a child of
// the wrist whose local the attack animations move): placed on that joint the axe swung with every attack while the
// drawn body held its pose. The grip (the axe root in the wrist's frame) is learned from the game's own placement while
// the wrist is still (2018 Still: 3 mm) and the axe full size - from an arm the animation authors (no attack / scene)
// it is authoritative and saved in gowrvr.ini (grip_axe_00 .. grip_axe_32, grip_axe_valid 1, grip_axe_anchor 1 = the
// wrist), until then a provisional one from a motion-controlled frame (2018: not saved; saved once here when gowrvr.ini
// has none - "always remember the pose"). Once calibrated the normal grip stays (D-249). Only the GAME's placement is a
// sample (2018 `fresh` / D-256: a pass that holds OUR placement fed back - nearer the drawn holster joint than the
// game's - is not; owner log 2026-10-22: 1783 "learned" saves alternating 0.000 / 0.043 0.069 between the two). The
// placement blends with the arm's motion-control weight (D-213; no shear - D-090) and carries 2018's axe_grip_x / _y /
// _z in the hand's frame (D-088: 1.5 cm back toward the wrist). gowrvr.ini axe_fixed_grip 0 = the game's offset carried
struct AxeGrip {
    Mat4 offset{}, prevJg{};
    bool have = false, calibrated = false, loaded = false, dirty = false, iniHad = false, savedOnce = false;
    uint32_t prevEpoch = 0;
};
AxeGrip g_axeGrip;  // under g_pubLock (exclusive)
struct AxeGripUse { uint32_t epoch = 0; float w = 0.f; int joint = -1; Mat4 fixed{}; };
AxeGripUse g_axeGripUse;  // this frame's placement (world), read by Correct (under g_pubLock)
bool AxeFixedGripOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        onA = config::GetFloat("axe_fixed_grip", 1.f) > 0.5f;
    }
    return onA.load();
}
// GoW 2018's shipped normal grip (its release gowvr.ini grip_axe_*, on JORightWrist1; owner 2026-10-23: "the axe still
// misaligns a lot - how does gow 2018 never forget it and always work"): 2018 never learned the normal grip in the
// player's session - the release's gowvr.ini carried a calibrated one, so the learner only ever confirmed it (D-249).
// GoWR's axe on the same wrist (hash 3626a7d4c72e93ae) is that axe: the grip GoWR learned from the game's own placement
// (owner gowrvr.ini 2026-10-22: 0.0319 0.0733 0.0466, rows -1 / -0.956 -0.292 / -0.292 0.956) is 2018's to 1e-4.
// Without a calibrated wrist grip in gowrvr.ini this one is the normal grip (saved there once); the session's
// provisional learning (it followed every stance's hold - 2018's D-249 bug) is gone. gowrvr.ini axe_grip_builtin 0 = off
constexpr float kAxeGrip2018[4][3] = {{-0.999991f, -0.0000000447035f, 0.000000238419f},
                                      {0.0000000968575f, -0.956325f, -0.292382f},
                                      {0.000000119209f, -0.292395f, 0.956283f},
                                      {0.0320435f, 0.0734253f, 0.0465088f}};
void AxeGripBuiltin(AxeGrip& g, const char* why) {
    g.offset = Identity();
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) g.offset.m[r][c] = kAxeGrip2018[r][c];
    g.have = g.calibrated = true;
    g.dirty = true;  // (remembered in gowrvr.ini, valid 1, anchor 1)
    Log("fp: axe grip = GoW 2018's calibrated grip on the wrist (offset 0.032 0.073 0.047) - %s", why);
}
void AxeGripLoad() {
    AxeGrip& g = g_axeGrip;
    if (g.loaded) return;
    g.loaded = true;
    static const bool builtin = config::GetFloat("axe_grip_builtin", 1.f) > 0.5f;
    const float valid = config::GetFloat("grip_axe_valid", 0.f);
    if (valid <= 0.5f) {
        if (builtin) AxeGripBuiltin(g, "none in gowrvr.ini");
        return;
    }
    if (config::GetFloat("grip_axe_anchor", 0.f) < 0.5f) {  // (the builds before 2026-10-22 stored it on the holster joint)
        if (builtin) AxeGripBuiltin(g, "gowrvr.ini's was on the holster joint (an older build)");
        else Log("fp: the axe grip in gowrvr.ini is on the holster joint (an older build) - learned again on the wrist (2018)");
        return;
    }
    char k[32];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) { sprintf_s(k, "grip_axe_%d%d", r, c); g.offset.m[r][c] = config::GetFloat(k, 0.f); }
    g.offset.m[0][3] = g.offset.m[1][3] = g.offset.m[2][3] = 0.f;
    g.offset.m[3][3] = 1.f;
    g.have = Finite(g.offset) && Len(Row(g.offset, 0)) > 0.5f && Len(Pos(g.offset)) < 0.35f;
    g.calibrated = g.have && valid < 1.5f;  // 1 = from the animation (kept), 2 = provisional (refined when still)
    g.iniHad = g.have;
    Log("fp: axe grip %s gowrvr.ini (on the wrist, offset %.3f %.3f %.3f, scale %.2f%s)", g.have ? "loaded from" : "NOT usable in",
        g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2], Len(Row(g.offset, 0)), g.calibrated ? "" : ", provisional");
    if (builtin && !g.calibrated) AxeGripBuiltin(g, "gowrvr.ini's was only provisional");
}
// game thread (PublishPlan): a grip learned in a pose copy (a worker thread) is written to gowrvr.ini here
void AxeGripSave() {
    AcquireSRWLockExclusive(&g_pubLock);
    const bool dirty = g_axeGrip.dirty;
    const Mat4 o = g_axeGrip.offset;
    const bool calibrated = g_axeGrip.calibrated;
    g_axeGrip.dirty = false;
    ReleaseSRWLockExclusive(&g_pubLock);
    if (!dirty) return;
    static char keys[14][32];
    std::vector<std::pair<const char*, float>> kv;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            char* key = keys[r * 3 + c];
            sprintf_s(key, 32, "grip_axe_%d%d", r, c);
            kv.push_back({key, o.m[r][c]});
        }
    sprintf_s(keys[12], 32, "grip_axe_valid");
    kv.push_back({keys[12], calibrated ? 1.f : 2.f});
    sprintf_s(keys[13], 32, "grip_axe_anchor");
    kv.push_back({keys[13], 1.f});
    config::SetFloats(kv);
    Log("fp: axe grip learned from the game's own placement and saved%s (on the wrist, offset %.3f %.3f %.3f, scale %.2f)",
        calibrated ? "" : " (provisional: from a motion-controlled frame)", o.m[3][0], o.m[3][1], o.m[3][2], Len(Row(o, 0)));
}
int HandOfJoint(int j);  // (below)
// the hero's copy (under g_pubLock): learn from the game's axe G (world) on the game's wrist Jgw, decide this frame's
// placement on the drawn wrist Jdw. Jga / Jda: the joint the axe hangs on, game / drawn (the `fresh` test); gripOff:
// D-088's offset (world, metres)
void AxeGripFrame(const Mat4& G, const Mat4& Jgw, const Mat4& Jdw, const Mat4& Jga, const Mat4& Jda, int joint,
                  uint32_t epoch, bool controlled, float armW, V3 gripOff) {
    AxeGrip& g = g_axeGrip;
    AxeGripLoad();
    const Mat4 O = Mul(G, AffineInverse(Jgw));
    const float sc = Len(Row(G, 0));
    const float rd = Dot(Norm(Row(Jgw, 0)), Norm(Row(g.prevJg, 0))) + Dot(Norm(Row(Jgw, 1)), Norm(Row(g.prevJg, 1)));
    const bool still = g.prevEpoch && epoch - g.prevEpoch == 1 && Len(Pos(Jgw) - Pos(g.prevJg)) < 0.003f && rd > 2.f * 0.9998f;
    g.prevJg = Jgw;
    g.prevEpoch = epoch;
    // 2018 `fresh` / D-256: the game's placement has the axe on the GAME's holster joint (2 cm margin); a pass that already
    // holds our placement has it on the drawn one. Bodies within 2 cm of each other: either is the game's
    const float dGame = Len(Pos(G) - Pos(Jga)), dDrawn = Len(Pos(G) - Pos(Jda));
    const bool fresh = dGame * dGame + 0.0004f < dDrawn * dDrawn || Len(Pos(Jga) - Pos(Jda)) < 0.02f;
    const bool full = sc > 0.95f && sc < 1.05f && Len(Pos(O)) < 0.35f && Finite(O);
    // (2018 D-150 / D-208 / D-212: attacks, full-animation moves, scenes and a hand on an interaction hold the axe their
    // own way - never the normal grip; F3 = a scene)
    const bool special = CombatBusy() || CombatArmsFromAnimation() || FpMode() != 1 || SceneAnimating() ||
                         ContextHandAuthored(1);
    static uint32_t notFresh = 0;
    if (full && still && !fresh && notFresh++ < 3)
        Log("fp: an axe pass holds the mod's own placement (%.3f m from the game's holster joint, %.3f from the drawn one) - "
            "not learned from (2018 fresh / D-256)", dGame, dDrawn);
    if (full && still && fresh && !controlled && !special) {
        if (!g.calibrated) {
            g.offset = O;
            g.have = g.calibrated = true;
            g.dirty = true;
        } else {
            static int differ = 0;
            if (Len(Pos(O) - Pos(g.offset)) > 0.03f && differ++ < 10)
                Log("fp: the axe held differently by the animation (offset %.3f %.3f %.3f) - the normal grip kept (%.3f %.3f "
                    "%.3f) (D-249)", O.m[3][0], O.m[3][1], O.m[3][2], g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2]);
        }
    } else if (full && fresh && controlled && !g.calibrated && !special && (still || !g.have)) {
        if (!g.have)
            Log("fp: axe grip provisional from a motion-controlled frame (on the wrist, offset %.3f %.3f %.3f, scale %.2f) - "
                "kept until the animation holds the axe still", O.m[3][0], O.m[3][1], O.m[3][2], sc);
        g.offset = O;
        g.have = true;
        if (still && !g.iniHad && !g.savedOnce) {  // nothing in gowrvr.ini yet: the first still one is remembered (once)
            g.savedOnce = true;
            g.dirty = true;
        }
    }
    Mat4 fixed = Mul(g.offset, Jdw);
    fixed.m[3][0] += gripOff.x;
    fixed.m[3][1] += gripOff.y;
    fixed.m[3][2] += gripOff.z;
    const bool use = controlled && g.have && AxeFixedGripOn() && Finite(fixed);
    g_axeGripUse = {epoch, use ? fminf(fmaxf(armW, 0.f), 1.f) : 0.f, joint, fixed};
    static int told = 0;
    if (g_axeGripUse.w > 0.f && told++ == 0)
        Log("fp: the axe in the motion-controlled hand is placed with the fixed grip on the wrist (offset %.3f %.3f %.3f) - "
            "GoW 2018 FixAttached", g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2]);
    {   // owner 2026-10-23 ("the axe still misaligns a lot from the hand"): which rule placed the axe in the right hand -
        // each change (40 at most) and every 10 s the frames per rule
        static uint32_t nFixed = 0, nBlend = 0, nGame = 0, nNoArm = 0;
        static ULONGLONG tSum = 0;
        static int lastRule = -1, ruleLogs = 0;
        const float w = g_axeGripUse.w;
        const int rule = w >= 0.999f ? 0 : w > 0.f ? 1 : 2;
        ++(rule == 0 ? nFixed : rule == 1 ? nBlend : nGame);
        if (!controlled) ++nNoArm;
        if (rule != lastRule && ruleLogs < 40) {
            ++ruleLogs;
            Log("fp: the axe in the right hand is placed %s", rule == 0 ? "with the fixed grip"
                : rule == 1 ? "blending the game's hold into the fixed grip (the arm's motion-control weight)"
                : !controlled ? "the game's way - the arm follows the animation (interaction / full-animation move / no tracking)"
                : !g.have ? "the game's way - no grip yet" : "the game's way (axe_fixed_grip 0)");
        }
        lastRule = rule;
        const ULONGLONG now = GetTickCount64();
        if (!tSum) tSum = now;
        if (now - tSum >= 10000) {
            Log("fp: the axe in the right hand, 10 s - fixed grip %u frames, blended %u, the game's hold %u (arm from the "
                "animation %u)", nFixed, nBlend, nGame, nNoArm);
            nFixed = nBlend = nGame = nNoArm = 0;
            tSum = now;
        }
    }
}
// the drawn axe root: the game's offset carried (W x Jg^-1 x Jd) blended toward GRIP x drawn wrist by this frame's weight
Mat4 AxeGripPlace(const Mat4& carried, uint32_t epoch, int joint) {
    const AxeGripUse& u = g_axeGripUse;
    if (u.epoch != epoch || u.joint != joint || u.w <= 0.f) return carried;
    if (u.w >= 0.999f) return u.fixed;
    return BlendPose(carried, u.fixed, u.w);  // D-090: no shear from the blend (core/blend.h: rotation slerped, no shrink)
}

// ---- GoWR owner 2026-11-28 ("lets implement now the spear: it should work pretty much as like the axe ... stays in hand
// cuz mod learns the position ... the effects during attacks stay on spear yk they follow spear just like axe effects
// fix"). STATIC (r_heroa00.wad rigs, tools/re/rigcheck_gowr.py load_rig): the held Draupnir Spear is its own object,
// KratosSpear00 (130 joints, root hash 452decab7e3b6d57; the shaft along its local Z, the grip at the root); the thrown
// ones are KratosSpear00_thrown (123 joints, 9f0dc79eb84b00b6 - projectiles, left as the game has them). As the axe
// (GoW 2018 FixAttached): in the motion-controlled right hand the spear is placed rigidly on the WRIST, drawn spear =
// GRIP x drawn wrist, the grip being the spear root in the wrist's frame learned from the game's own placement while the
// wrist is still, the spear full size and the arm authored by the animation (no attack / scene) - saved in gowrvr.ini
// (grip_spear_00 .. 32, grip_spear_valid 1); until then a provisional one from a motion-controlled still frame (saved once
// when gowrvr.ini has none). Its effects and trails read the drawn spear (LinkFixSeh / TrailFixSeh / AttackJointFixSeh,
// below). gowrvr.ini spear_fixed_grip 0 = the game's offset carried by the joint it hangs on
constexpr uint64_t kHashSpearRoot = 0x452decab7e3b6d57ull;
constexpr int kSpearJoints = 130;
std::atomic<uint8_t*> g_spearObj{nullptr};
void SpearWatch(int64_t* inst, uint8_t* hero) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    if (!sk || !obj || !hero || *(short*)(sk + 0xba) != kSpearJoints) return;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    if (!h || h[0] != kHashSpearRoot || *(uint8_t**)(obj + 0x140) != hero) return;
    if (g_spearObj.exchange(obj) != obj) {
        static int logs = 0;
        if (logs++ < 6) Log("fp: the Draupnir Spear object %p hangs on Kratos joint %d", (void*)obj, *(short*)(obj + 0x14c));
    }
}
bool SpearOnKratosSeh(uint8_t* hero, Mat4* G, int* joint) {
    __try {
        uint8_t* sp = g_spearObj.load();
        if (!sp || !hero || *(uint8_t**)(sp + 0x140) != hero) return false;
        uint8_t* sk = *(uint8_t**)(sp + 0x1b0);
        const uint8_t* cache = sk ? *(const uint8_t**)(sk + 0x90) : nullptr;
        const int n = sk ? *(short*)(sk + 0xba) : 0;
        if (!cache || n != kSpearJoints) return false;
        *G = Load((const float*)(cache + (size_t)n * 0x40));
        *joint = *(short*)(sp + 0x14c);
        return Finite(*G);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
AxeDrawnRec g_spearDrawn;  // the drawn spear root (effects / trails / hit reads), as g_axeDrawn
SRWLOCK g_spearDrawnLock = SRWLOCK_INIT;
void NoteSpearDrawn(const Mat4& G, const Mat4& D, uint32_t epoch) {
    AcquireSRWLockExclusive(&g_spearDrawnLock);
    if (epoch != g_spearDrawn.epoch && g_spearDrawn.at) {
        g_spearDrawn.Dprev = g_spearDrawn.D;
        g_spearDrawn.epochPrev = g_spearDrawn.epoch;
        g_spearDrawn.atPrev = g_spearDrawn.at;
    }
    g_spearDrawn.G = G;
    g_spearDrawn.D = D;
    g_spearDrawn.at = GetTickCount64();
    g_spearDrawn.epoch = epoch;
    ReleaseSRWLockExclusive(&g_spearDrawnLock);
}
// the drawn spear carried on to the reading frame by its own last step (AxeDrawnAhead's rule)
bool SpearDrawnAhead(Mat4* D, uint32_t epochNow) {
    AcquireSRWLockShared(&g_spearDrawnLock);
    const AxeDrawnRec r = g_spearDrawn;
    ReleaseSRWLockShared(&g_spearDrawnLock);
    if (!r.at || GetTickCount64() - r.at >= 150) return false;
    *D = r.D;
    const uint32_t g = epochNow - r.epoch;
    if (g >= 1 && g <= 2 && r.atPrev && r.epoch - r.epochPrev == 1 && r.at - r.atPrev < 80) {
        const Mat4 T = Mul(AffineInverse(r.Dprev), r.D);
        Mat4 P = Mul(r.D, T);
        if (g == 2) P = Mul(P, T);
        OrthonormalizeKeepScale(P);
        if (Finite(P) && Len(Pos(P) - Pos(r.D)) < 0.5f) *D = P;
    }
    return true;
}
AxeGrip g_spearGrip;          // under g_pubLock (exclusive)
AxeGripUse g_spearGripUse;    // this frame's placement (world), read by Correct
void SpearGripLoad() {
    AxeGrip& g = g_spearGrip;
    if (g.loaded) return;
    g.loaded = true;
    const float valid = config::GetFloat("grip_spear_valid", 0.f);
    if (valid <= 0.5f) {
        Log("fp: no spear grip in gowrvr.ini yet - learned from the game's own placement (the right arm authored, still)");
        return;
    }
    char k[32];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) { sprintf_s(k, "grip_spear_%d%d", r, c); g.offset.m[r][c] = config::GetFloat(k, 0.f); }
    g.offset.m[0][3] = g.offset.m[1][3] = g.offset.m[2][3] = 0.f;
    g.offset.m[3][3] = 1.f;
    g.have = Finite(g.offset) && Len(Row(g.offset, 0)) > 0.5f && Len(Pos(g.offset)) < 0.35f;
    g.calibrated = g.have && valid < 1.5f;
    g.iniHad = g.have;
    Log("fp: spear grip %s gowrvr.ini (on the wrist, offset %.3f %.3f %.3f, scale %.2f%s)", g.have ? "loaded from" : "NOT usable in",
        g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2], Len(Row(g.offset, 0)), g.calibrated ? "" : ", provisional");
}
void SpearGripSave() {  // game thread (PublishPlan)
    AcquireSRWLockExclusive(&g_pubLock);
    const bool dirty = g_spearGrip.dirty;
    const Mat4 o = g_spearGrip.offset;
    const bool calibrated = g_spearGrip.calibrated;
    g_spearGrip.dirty = false;
    ReleaseSRWLockExclusive(&g_pubLock);
    if (!dirty) return;
    static char keys[13][32];
    std::vector<std::pair<const char*, float>> kv;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            char* key = keys[r * 3 + c];
            sprintf_s(key, 32, "grip_spear_%d%d", r, c);
            kv.push_back({key, o.m[r][c]});
        }
    sprintf_s(keys[12], 32, "grip_spear_valid");
    kv.push_back({keys[12], calibrated ? 1.f : 2.f});
    config::SetFloats(kv);
    Log("fp: spear grip learned from the game's own placement and saved%s (on the wrist, offset %.3f %.3f %.3f, scale %.2f)",
        calibrated ? "" : " (provisional: from a motion-controlled frame)", o.m[3][0], o.m[3][1], o.m[3][2], Len(Row(o, 0)));
}
// GoWR owner 2026-11-29 ("when im aiming the whole spear flips 180 you know? but sometimes it seems like the mod forgets to
// flip it back when i stop aiming"): the game's aim pose holds the spear turned over (the overhand throw). The grip above
// was provisional in the owner's gowrvr.ini (grip_spear_valid 2: in first person the arm is always motion-controlled, so
// the "calibrated" rule - the arm authored - never ran), and a provisional grip was re-learned on EVERY still frame of the
// game's wrist: a still moment while aiming learned the turned-over hold (the flip), and only a later still idle frame
// learned the normal one back (the "forgets"). Now two grips: the normal hold, learned only away from aiming; the aim
// hold, learned only from the game's still aim pose that holds the spear differently (> 60 deg). Each frame the drawn
// spear takes the hold the game's hand uses now - the aim one only while the aim is held - blended over 120 ms both ways;
// letting go of the aim always brings the normal hold back. gowrvr.ini grip_spear_aim_* (learned), spear_aim_flip 0 =
// the normal hold also while aiming
AxeGrip g_spearAimGrip;  // under g_pubLock (exclusive)
float RotDeg(const Mat4& a, const Mat4& b) {  // the turn between two frames' rotations (deg)
    const Mat4 ua = Unscaled(a), ub = Unscaled(b);
    float tr = 0.f;
    for (int i = 0; i < 3; ++i) tr += Dot(Row(ua, i), Row(ub, i));
    return acosf(fminf(fmaxf((tr - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f;
}
void SpearAimGripLoad() {
    AxeGrip& g = g_spearAimGrip;
    if (g.loaded) return;
    g.loaded = true;
    if (config::GetFloat("grip_spear_aim_valid", 0.f) <= 0.5f) return;
    char k[40];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) { sprintf_s(k, "grip_spear_aim_%d%d", r, c); g.offset.m[r][c] = config::GetFloat(k, 0.f); }
    g.offset.m[0][3] = g.offset.m[1][3] = g.offset.m[2][3] = 0.f;
    g.offset.m[3][3] = 1.f;
    g.have = g.iniHad = Finite(g.offset) && Len(Row(g.offset, 0)) > 0.5f && Len(Pos(g.offset)) < 0.35f;
    Log("fp: the spear's aim hold %s gowrvr.ini (offset %.3f %.3f %.3f)", g.have ? "loaded from" : "NOT usable in",
        g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2]);
}
void SpearAimGripSave() {  // game thread (PublishPlan)
    AcquireSRWLockExclusive(&g_pubLock);
    const bool dirty = g_spearAimGrip.dirty;
    const Mat4 o = g_spearAimGrip.offset;
    g_spearAimGrip.dirty = false;
    ReleaseSRWLockExclusive(&g_pubLock);
    if (!dirty) return;
    static char keys[13][40];
    std::vector<std::pair<const char*, float>> kv;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            char* key = keys[r * 3 + c];
            sprintf_s(key, 40, "grip_spear_aim_%d%d", r, c);
            kv.push_back({key, o.m[r][c]});
        }
    sprintf_s(keys[12], 40, "grip_spear_aim_valid");
    kv.push_back({keys[12], 1.f});
    config::SetFloats(kv);
    Log("fp: the spear's aim hold learned from the game's aim pose and saved (offset %.3f %.3f %.3f)", o.m[3][0], o.m[3][1], o.m[3][2]);
}
float g_spearAimW = 0.f;      // the aim hold's share of the drawn grip now (0 .. 1), under g_pubLock
speargrip::St g_spearHoldSt;  // under g_pubLock
// the hero's copy (under g_pubLock): learn from the game's spear G (world) on the game's right wrist Jgw, decide this
// frame's placement on the drawn wrist Jdw (AxeGripFrame's rules)
void SpearGripFrame(const Mat4& G, const Mat4& Jgw, const Mat4& Jdw, int joint, uint32_t epoch, bool controlled, float armW) {
    AxeGrip& g = g_spearGrip;
    SpearGripLoad();
    const Mat4 O = Mul(G, AffineInverse(Jgw));
    const float sc = Len(Row(G, 0));
    const float rd = Dot(Norm(Row(Jgw, 0)), Norm(Row(g.prevJg, 0))) + Dot(Norm(Row(Jgw, 1)), Norm(Row(g.prevJg, 1)));
    const bool still = g.prevEpoch && epoch - g.prevEpoch == 1 && Len(Pos(Jgw) - Pos(g.prevJg)) < 0.003f && rd > 2.f * 0.9998f;
    g.prevJg = Jgw;
    g.prevEpoch = epoch;
    const bool full = sc > 0.95f && sc < 1.05f && Len(Pos(O)) < 0.35f && Finite(O);
    const bool special = CombatBusy() || CombatArmsFromAnimation() || FpMode() != 1 || SceneAnimating() || ContextHandAuthored(1);
    // the two grips and which one the game's hand uses now (fp/speargrip.h - the rule tools/speartest checks)
    AxeGrip& ga = g_spearAimGrip;
    SpearAimGripLoad();
    static const bool aimFlip = config::GetFloat("spear_aim_flip", 1.f) > 0.5f;
    speargrip::In si;
    si.ms = QpcMs();
    si.aimIn = input::VrAiming() || input::PlayerAimInput();  // (the aim rule's own inputs: left trigger / the pad's L2)
    si.full = full;
    si.still = still;
    si.controlled = controlled;
    si.special = special;
    si.aimSpecial = CombatArmsFromAnimation() || FpMode() != 1 || SceneAnimating();
    si.haveBase = g.have;
    si.baseCalibrated = g.calibrated;
    si.haveAim = ga.have;
    si.dBase = g.have ? RotDeg(O, g.offset) : 999.f;
    si.dAim = ga.have ? RotDeg(O, ga.offset) : 999.f;
    si.flipOn = aimFlip;
    speargrip::Out so;
    speargrip::Step(g_spearHoldSt, si, &so);
    if (so.learnBaseCalibrated) {
        g.offset = O;
        g.have = g.calibrated = true;
        g.dirty = true;
    } else if (so.learnBaseProvisional) {
        if (!g.have)
            Log("fp: spear grip provisional from a motion-controlled frame (on the wrist, offset %.3f %.3f %.3f, scale %.2f) - "
                "kept until the animation holds the spear still", O.m[3][0], O.m[3][1], O.m[3][2], sc);
        g.offset = O;
        g.have = true;
        if (still && !g.iniHad && !g.savedOnce) {
            g.savedOnce = true;
            g.dirty = true;
        }
    }
    if (so.learnAim) {
        if (!ga.have) {
            Log("fp: the spear's aim hold learned from the game's aim pose (%.0f deg from the normal hold, offset %.3f %.3f %.3f)",
                si.dBase, O.m[3][0], O.m[3][1], O.m[3][2]);
            if (!ga.iniHad && !ga.savedOnce) { ga.savedOnce = true; ga.dirty = true; }
        }
        ga.offset = O;
        ga.have = true;
    }
    if (so.event) {
        static int logs = 0;
        if (logs++ < 60)
            Log("fp: the spear %s (the game's hold %.0f deg from the normal hold, %.0f from the aim hold)",
                so.event == 1 ? "turned to the game's aim hold" : "back in the normal hold", si.dBase, si.dAim);
    }
    g_spearAimW = so.w;
    const Mat4 grip = ga.have && so.w > 0.f ? BlendPose(g.offset, ga.offset, so.w) : g.offset;
    const Mat4 fixed = Mul(grip, Jdw);
    static const bool fixedOn = config::GetFloat("spear_fixed_grip", 1.f) > 0.5f;
    const bool use = controlled && g.have && fixedOn && Finite(fixed);
    g_spearGripUse = {epoch, use ? fminf(fmaxf(armW, 0.f), 1.f) : 0.f, joint, fixed};
    static int lastRule = -1, ruleLogs = 0;
    const int rule = g_spearGripUse.w >= 0.999f ? 0 : g_spearGripUse.w > 0.f ? 1 : 2;
    if (rule != lastRule && ruleLogs < 40) {
        ++ruleLogs;
        Log("fp: the spear in the right hand is placed %s", rule == 0 ? "with the fixed grip on the wrist"
            : rule == 1 ? "blending the game's hold into the fixed grip (the arm's motion-control weight)"
            : !controlled ? "the game's way - the arm follows the animation" : !g.have ? "the game's way - no grip yet"
            : "the game's way (spear_fixed_grip 0)");
    }
    lastRule = rule;
}
Mat4 SpearGripPlace(const Mat4& carried, uint32_t epoch, int joint) {
    const AxeGripUse& u = g_spearGripUse;
    if (u.epoch != epoch || u.joint != joint || u.w <= 0.f) return carried;
    if (u.w >= 0.999f) return u.fixed;
    return BlendPose(carried, u.fixed, u.w);  // (core/blend.h: rotation slerped, no shrink)
}

// ---- GoWR owner 2026-12-09 ("Blade of Olympus ... make it work for first person motion controls just like the axe? No
// combos, effects caused by weapon stay on weapon, the weapon hit is actually where weapon is hit in space, no heavy attacks
// ... visualisations that it stays correctly in hand. No holster, no language pack."). STATIC (fp/boorules.h,
// docs/BLADE_OF_OLYMPUS.md): the sword of the Rage of Olympus is its own object, olympusBlade00 (16 joints, root hash
// 88285cc3f22e45c8; the grip at the root, the blade along its local -Z to hitSurfaceJoint, 2.401 m), on Kratos while the
// game's weapon is "BOO" (combat_gowr weapon 4). As the spear (the axe's GoW 2018 FixAttached): in the motion-controlled
// right hand it is placed rigidly on the WRIST, drawn sword = GRIP x drawn wrist, the grip being the sword's root in the
// wrist's frame learned from the game's own still hold (fp/speargrip.h's rule without the aim hold: the sword is never
// thrown) - saved in gowrvr.ini grip_boo_00 .. 32 / grip_boo_valid (1 learned with the arm authored, 2 provisional from a
// motion-controlled still frame). Its effects, trail samples and hit reads are answered on the drawn sword (LinkFixSeh /
// TrailFixSeh / AttackJointFixSeh), its hit segment runs grip -> hitSurfaceJoint (WeaponSegNote), and an item that hangs on
// its joint with it (a piece of it) is carried with it (Correct). It hangs on whatever joint the game gives it - read at
// runtime (object + 0x14c); none of the owner's logs has the sword yet - or on none (Kratos' root), then by its root at the
// right game hand. No holster (the owner): the game puts it away itself when the Rage ends. gowrvr.ini boo_fixed_grip 0 =
// the game's offset carried by the joint it hangs on
std::atomic<uint8_t*> g_booObj{nullptr};
void BooWatch(int64_t* inst, uint8_t* hero) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    if (!sk || !obj || !hero || *(short*)(sk + 0xba) != boo::kJoints) return;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    if (!h || !boo::IsBooSkeleton(boo::kJoints, h[0])) return;
    uint8_t* par = *(uint8_t**)(obj + 0x140);
    if (par != hero) {
        static uint8_t* told = nullptr;
        if (told != obj) {
            told = obj;
            Log("fp: a Blade of Olympus object %p whose parent is %p, not the player Kratos (%p) - left as the game has it", (void*)obj,
                (void*)par, (void*)hero);
        }
        return;
    }
    if (g_booObj.exchange(obj) != obj) {
        static int logs = 0;
        if (logs++ < 6) Log("fp: the Blade of Olympus object %p hangs on Kratos joint %d", (void*)obj, *(short*)(obj + 0x14c));
    }
}
bool BooOnKratosSeh(uint8_t* hero, Mat4* G, int* joint) {
    __try {
        uint8_t* bo = g_booObj.load();
        if (!bo || !hero || *(uint8_t**)(bo + 0x140) != hero) return false;
        uint8_t* sk = *(uint8_t**)(bo + 0x1b0);
        const uint8_t* cache = sk ? *(const uint8_t**)(sk + 0x90) : nullptr;
        const int n = sk ? *(short*)(sk + 0xba) : 0;
        if (!cache || n != boo::kJoints) return false;
        *G = Load((const float*)(cache + (size_t)n * 0x40));
        *joint = *(short*)(bo + 0x14c);
        return Finite(*G);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
AxeDrawnRec g_booDrawn;  // the drawn sword's root (effects / trails / hit reads), as g_spearDrawn
SRWLOCK g_booDrawnLock = SRWLOCK_INIT;
void NoteBooDrawn(const Mat4& G, const Mat4& D, uint32_t epoch) {
    AcquireSRWLockExclusive(&g_booDrawnLock);
    if (epoch != g_booDrawn.epoch && g_booDrawn.at) {
        g_booDrawn.Dprev = g_booDrawn.D;
        g_booDrawn.epochPrev = g_booDrawn.epoch;
        g_booDrawn.atPrev = g_booDrawn.at;
    }
    g_booDrawn.G = G;
    g_booDrawn.D = D;
    g_booDrawn.at = GetTickCount64();
    g_booDrawn.epoch = epoch;
    ReleaseSRWLockExclusive(&g_booDrawnLock);
}
// the drawn sword carried on to the reading frame by its own last step (AxeDrawnAhead's rule)
bool BooDrawnAhead(Mat4* D, uint32_t epochNow) {
    AcquireSRWLockShared(&g_booDrawnLock);
    const AxeDrawnRec r = g_booDrawn;
    ReleaseSRWLockShared(&g_booDrawnLock);
    if (!r.at || GetTickCount64() - r.at >= 150) return false;
    *D = r.D;
    const uint32_t g = epochNow - r.epoch;
    if (g >= 1 && g <= 2 && r.atPrev && r.epoch - r.epochPrev == 1 && r.at - r.atPrev < 80) {
        const Mat4 T = Mul(AffineInverse(r.Dprev), r.D);
        Mat4 P = Mul(r.D, T);
        if (g == 2) P = Mul(P, T);
        OrthonormalizeKeepScale(P);
        if (Finite(P) && Len(Pos(P) - Pos(r.D)) < 0.5f) *D = P;
    }
    return true;
}
// this frame's game / drawn sword roots (Correct: the pieces on its joint), false when not of this epoch
bool BooDrawnOfEpoch(uint32_t epoch, Mat4* G, Mat4* D) {
    AcquireSRWLockShared(&g_booDrawnLock);
    const bool ok = g_booDrawn.at && g_booDrawn.epoch == epoch;
    if (ok) { *G = g_booDrawn.G; *D = g_booDrawn.D; }
    ReleaseSRWLockShared(&g_booDrawnLock);
    return ok;
}
// GoWR owner 2026-12-10 ("the blade of olympus not satying in my hand during the light attacks swinging my motion arms ... it
// just gets out of my hand and displays at one position in air and stays there"): fp/boorules.h GripStep (the code
// tools/bootest G runs) - the grip without the sword's size (the game draws it at 0.70 of its model: the 12-09 rule waited
// for 0.95 .. 1.05 and never learned one), learned only where it hangs in the right hand, and in the light attacks' hand-off
// to the LEFT wrist holster (1163) kept in the right VR hand
boo::Grip g_booGrip;  // under g_pubLock (exclusive)
bool g_booGripLoaded = false;
// this frame's placement (world), read by Correct: the grip's share, the joint the sword hangs on, the drawn root by the grip,
// and in a hand-off its hold on the game's right wrist put on the drawn one (the game's way there)
struct BooGripUse { uint32_t epoch = 0; float w = 0.f; int joint = -1; Mat4 fixed{}; Mat4 right{}; bool handoff = false; };
BooGripUse g_booGripUse;
std::atomic<uint32_t> g_booHandoffFrames{0}, g_booHandoffDefault{0};  // (the 10 s line)
std::atomic<float> g_booSize{0.f};                                    // the game's size of the sword (the 10 s line)
void BooGripLoad() {
    boo::Grip& g = g_booGrip;
    if (g_booGripLoaded) return;
    g_booGripLoaded = true;
    const float valid = config::GetFloat("grip_boo_valid", 0.f);
    if (valid <= 0.5f) {
        Log("fp: no Blade of Olympus grip in gowrvr.ini yet - learned from the game's own hold once its size holds steady (until "
            "then a hand-off to the left holster uses the rig's right holster JOMeleeHolster1_JORightWrist1_0)");
        return;
    }
    Mat4 o = Identity();
    char k[32];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) { sprintf_s(k, "grip_boo_%d%d", r, c); o.m[r][c] = config::GetFloat(k, 0.f); }
    o.m[0][3] = o.m[1][3] = o.m[2][3] = 0.f;
    o.m[3][3] = 1.f;
    g.have = Finite(o) && Len(Row(o, 0)) > 0.05f && Len(Pos(o)) < 0.35f;
    if (g.have) g.offset = Unscaled(o);  // (the grip carries no size: the game's own of each frame is put on it)
    g.calibrated = g.have && valid < 1.5f;
    g.iniHad = g.have;
    Log("fp: Blade of Olympus grip %s gowrvr.ini (on the wrist, offset %.3f %.3f %.3f%s; the sword drawn at the game's own size)",
        g.have ? "loaded from" : "NOT usable in", o.m[3][0], o.m[3][1], o.m[3][2], g.calibrated ? "" : ", provisional");
}
void BooGripSave() {  // game thread (PublishPlan)
    AcquireSRWLockExclusive(&g_pubLock);
    const bool dirty = g_booGrip.dirty;
    const Mat4 o = g_booGrip.offset;
    const bool calibrated = g_booGrip.calibrated;
    g_booGrip.dirty = false;
    ReleaseSRWLockExclusive(&g_pubLock);
    if (!dirty) return;
    static char keys[13][32];
    std::vector<std::pair<const char*, float>> kv;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            char* key = keys[r * 3 + c];
            sprintf_s(key, 32, "grip_boo_%d%d", r, c);
            kv.push_back({key, o.m[r][c]});
        }
    sprintf_s(keys[12], 32, "grip_boo_valid");
    kv.push_back({keys[12], calibrated ? 1.f : 2.f});
    config::SetFloats(kv);
    Log("fp: Blade of Olympus grip learned from the game's own hold and saved%s (on the wrist, offset %.3f %.3f %.3f; no size - "
        "the game's own is put on it)", calibrated ? "" : " (provisional: from a motion-controlled frame)", o.m[3][0], o.m[3][1],
        o.m[3][2]);
}
// GoWR owner 2026-12-10: the sword on a joint of the game's LEFT hand (the light attacks' JOMeleeHolster1_JOLeftWrist1_0,
// 1163) is kept in the right VR hand while the right arm is on its controller in gameplay first person (fp/boorules.h
// KeepInRightHand). gowrvr.ini boo_handoff_stays_right 0 = carried by that joint (the left holster's animated place on the
// drawn LEFT wrist - the sword "in the air")
bool BooKeptInRight(int handOfJoint, bool rightArmControlled) {
    static const bool on = config::GetFloat("boo_handoff_stays_right", 1.f) > 0.5f;
    return on && CurrentWeapon() == boo::kWeapon && PlayerIsKratos() &&
           boo::KeepInRightHand(handOfJoint, rightArmControlled, FpMode() == 1);
}
// the hero's copy (under g_pubLock): learn from the game's sword G (world) on the game's right wrist Jgw, decide this frame's
// placement on the drawn wrist Jdw - fp/boorules.h GripStep (SpearGripFrame's rules: speargrip::Step with no aim hold - the
// sword is never thrown, so no hold of the game's aim pose is learned or used; the aim input still keeps its pose out of the
// normal hold). learnable: it hangs in the right hand (boo::Learnable); handoff: kept in the right hand off the left holster
void BooGripFrame(const Mat4& G, const Mat4& Jgw, const Mat4& Jdw, int joint, uint32_t epoch, bool controlled, float armW,
                  bool learnable, bool handoff) {
    boo::Grip& g = g_booGrip;
    BooGripLoad();
    boo::GripIn in;
    in.G = G;
    in.Jgw = Jgw;
    in.Jdw = Jdw;
    in.epoch = epoch;
    in.ms = QpcMs();
    in.controlled = controlled;
    in.armW = armW;
    in.special = CombatBusy() || CombatArmsFromAnimation() || FpMode() != 1 || SceneAnimating() || ContextHandAuthored(1);
    in.aimIn = input::VrAiming() || input::PlayerAimInput();
    in.learnable = learnable;
    in.handoff = handoff;
    static const bool fixedOn = config::GetFloat("boo_fixed_grip", 1.f) > 0.5f;
    in.fixedOn = fixedOn;
    const boo::GripOut o = boo::GripStep(g, in);
    g_booSize.store(o.size, std::memory_order_relaxed);
    if (o.learned == 1)
        Log("fp: Blade of Olympus grip learned from the game's own still hold (the arm authored; offset %.3f %.3f %.3f; the game "
            "draws the sword at %.2f of its model's size)", g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2], o.size);
    else if (o.learned == 2)
        Log("fp: Blade of Olympus grip provisional from a motion-controlled frame (on the wrist, offset %.3f %.3f %.3f; the game "
            "draws the sword at %.2f of its model's size - its blade %.2f m) - kept until the animation holds the sword still",
            g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2], o.size, o.size * -boo::kTipZ);
    g_booGripUse = {epoch, o.w, joint, o.fixed, o.right, o.handoff};
    if (o.handoff) {
        g_booHandoffFrames.fetch_add(1, std::memory_order_relaxed);
        if (o.usedDefault) g_booHandoffDefault.fetch_add(1, std::memory_order_relaxed);
    }
    static int lastRule = -1, ruleLogs = 0;
    const int rule = (o.w >= 0.999f ? 0 : o.w > 0.f ? 1 : 2) + (o.handoff ? 3 : 0);
    if (rule != lastRule && ruleLogs < 40) {
        ++ruleLogs;
        const int r3 = rule % 3;
        Log("fp: the Blade of Olympus in the right hand is placed %s%s (it hangs on Kratos joint %d)",
            r3 == 0 ? "with the fixed grip on the wrist"
            : r3 == 1 ? "blending the game's hold into the fixed grip (the arm's motion-control weight)"
            : !controlled ? "the game's way - the arm follows the animation" : !g.have && !o.handoff ? "the game's way - no grip yet"
            : "the game's way (boo_fixed_grip 0)",
            !o.handoff ? ""
            : o.usedDefault ? " - the game passed it to the LEFT wrist holster: kept in the right hand on the rig's right holster "
                              "(no grip learned yet)"
                            : " - the game passed it to the LEFT wrist holster: kept in the right hand",
            joint);
    }
    lastRule = rule;
}
Mat4 BooGripPlace(const Mat4& carried, uint32_t epoch, int joint) {
    const BooGripUse& u = g_booGripUse;
    if (u.epoch != epoch || u.joint != joint) return carried;
    boo::GripOut o;
    o.w = u.w;
    o.fixed = u.fixed;
    o.right = u.right;
    o.handoff = u.handoff;
    return boo::GripPlace(o, carried);
}
// the 10 s counters (hk_LinkWorld's line): effect reads put on the drawn sword / none drawn, its own place (type 3), trail
// samples, hit reads, the pieces carried with it
std::atomic<uint32_t> g_booLinkMoved{0}, g_booLinkNone{0}, g_booRootMoved{0}, g_booTrail{0}, g_booHitReads{0}, g_booPieces{0};

// ---- GoWR owner 2026-11-29 ("make the cloth on spear actually work for motion controls like it will work even when i
// roll it"): the spear's pennant simulated on the DRAWN spear while it is in the VR hand (fp/spearcloth.h - the code
// tools/speartest runs), written into the spear's copy (joints 70 .. 99, character space of the drawn root). The game's
// own cloth keeps running on its spear underneath; its shape is where the mod's starts from. gowrvr.ini spear_cloth 0 =
// the game's cloth carried rigidly as before
spearcloth::State g_spearCloth;          // under g_pubLock
uint32_t g_spearClothEpoch = 0;
Mat4 g_spearClothOut[spearcloth::kN];   // this epoch's character-space joints (several copies of the spear per frame)
bool g_spearClothOutOk = false;
// the game skins the pennant with ITS inverse binds: right only if they are the rig file's - checked once per skeleton
bool SpearClothBindsMatchSeh(uint8_t* sk, float* worst) {
    __try {
        const uint8_t* def = *(const uint8_t**)(sk + 0x60);
        if (!def || *(const int*)(def + 4) == 0) return false;
        const float* ib = (const float*)(def + *(const uint32_t*)(def + 8));
        float w = 0.f;
        for (int i = 0; i < spearcloth::kN; ++i) {
            const Mat4 bind = AffineInverse(Load(ib + (size_t)(spearcloth::kFirst + i) * 16));
            const Mat4 want = spearcloth::BindFrame(i);
            w = fmaxf(w, Len(Pos(bind) - Pos(want)));
            for (int r = 0; r < 3; ++r) w = fmaxf(w, Len(Row(bind, r) - Row(want, r)));
        }
        *worst = w;
        return w < 0.01f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// GoWR owner 2026-11-29 ("make it so that i can interact with my left motion control arm with the cloth of spear"): the
// drawn LEFT arm as the cloth's hand - the forearm, the palm and the fingers push it (capsules from the drawn joints of
// this frame), and the left grip (vrmap's GripHeld, the gestures' 0.55 / 0.40) closing at it takes hold of it. While the
// hand is at the cloth or holds it, the left grip is no shield (vrmap LeftShieldActive asks SpearClothHandBusy)
std::atomic<bool> g_clothHandNear{false}, g_clothHandHeld{false};
std::atomic<ULONGLONG> g_clothHandAt{0};
void SpearClothHand(spearcloth::Hand* h, uint32_t epoch) {
    h->valid = false;
    const Rig& r = g_rig;
    const HeroPub& pub = g_pub;
    static const bool on = config::GetFloat("spear_cloth_hand", 1.f) > 0.5f;
    if (!on || !pub.valid || pub.epoch != epoch || !r.armOk[0]) return;
    const int w = r.wrist[0], lo = r.lower[0], kA = r.finger[0][2][0], kC = r.finger[0][2][2];
    if (w <= 0 || w >= pub.count || lo <= 0 || lo >= pub.count || kA <= 0 || kA >= pub.count || kC <= 0 || kC >= pub.count)
        return;
    auto P = [&](int j) { return Pos(Mul(pub.drawn[j], pub.rootD)); };
    const V3 wr = P(w), el = P(lo), kn = P(kA), tip = P(kC);
    const V3 palm = (wr + kn) * 0.5f;
    // the forearm and the palm push the cloth; the fingers do not (open fingers slide round cloth - speartest: pushing
    // with them shoved the whole sheet 8 .. 10 cm past the fingertips, out of the closing grip's reach)
    h->cols[0] = spearcloth::Capsule{el + (wr - el) * 0.2f, wr, 0.045f};  // the forearm
    h->cols[1] = spearcloth::Capsule{palm, palm, 0.05f};                   // the palm
    h->nCols = 2;
    Mat4 F = Unscaled(Mul(pub.drawn[w], pub.rootD));
    SetPos(F, palm + (kn - wr) * 0.25f);  // (the grab point: in the closing fist)
    h->frame = F;
    h->spanA = palm;  // (what the closing fingers touch: palm -> fingertips)
    h->spanB = tip;
    h->grip = input::GripHeld(0);
    h->valid = Finite(F);
}
// Correct(), the spear in the VR hand: `placed` = its drawn root (world), already stored in the copy
void SpearClothApply(int64_t* inst, const Mat4& placed, uint32_t epoch) {
    static const bool on = config::GetFloat("spear_cloth", 1.f) > 0.5f;
    uint8_t* sk = (uint8_t*)inst[2];
    float* m = (float*)inst[3];
    if (!on || !sk || !m || *(short*)(sk + 0xba) != spearcloth::kJoints) return;
    static uint8_t* checkedSk = nullptr;
    static bool bindsOk = false;
    if (sk != checkedSk) {
        checkedSk = sk;
        float worst = -1.f;
        bindsOk = SpearClothBindsMatchSeh(sk, &worst);
        Log("fp: the spear's pennant (skeleton %p): the game's inverse binds of its 30 cloth joints %s the rig file's (worst "
            "%.4f)%s", (void*)sk, bindsOk ? "match" : "do NOT match", worst,
            bindsOk ? " - simulated on the drawn spear" : " - left the game's (carried with the spear)");
    }
    if (!bindsOk) return;
    if (epoch != g_spearClothEpoch) {  // the step, once per frame
        g_spearClothEpoch = epoch;
        g_spearClothOutOk = false;
        static spearcloth::Params P = [] {
            spearcloth::Params p;
            p.gravity = config::GetFloat("spear_cloth_gravity", p.gravity);
            p.damping = config::GetFloat("spear_cloth_damping", p.damping);
            p.bend = config::GetFloat("spear_cloth_bend", p.bend);
            return p;
        }();
        spearcloth::State& s = g_spearCloth;
        const double now = QpcMs();
        V3 pins[spearcloth::kRows];
        for (int r = 0; r < spearcloth::kRows; ++r) {
            pins[r] = Pos(Load(m + (size_t)(spearcloth::kFirst + spearcloth::Idx(r, 0)) * 16));
            if (!(Len(pins[r] - spearcloth::BindPos(spearcloth::Idx(r, 0))) < 0.05f)) pins[r] = spearcloth::BindPos(spearcloth::Idx(r, 0));
        }
        const bool gap = !s.ok || now - s.tMs > P.restartGapS * 1000.0 || Len(Pos(placed) - Pos(s.lastSpear)) > P.restartJumpM;
        if (gap) {  // from the game's own cloth shape, carried onto the drawn spear
            V3 world[spearcloth::kN];
            for (int i = 0; i < spearcloth::kN; ++i)
                world[i] = XformPoint(Pos(Load(m + (size_t)(spearcloth::kFirst + i) * 16)), placed);
            spearcloth::Start(s, P, world, placed, now);
            static int logs = 0;
            if (logs++ < 20) Log("fp: the spear's pennant starts on the drawn spear from the game's cloth (start #%d)", s.restarts);
        }
        spearcloth::Hand hand;
        SpearClothHand(&hand, epoch);
        spearcloth::Step(s, P, placed, pins, now, hand.valid ? &hand : nullptr);
        {   // the hand at / holding the cloth (vrmap: the left grip is no shield then), a tick on taking hold / letting go
            float nd = 1e9f;
            if (hand.valid)
                for (int i = 0; i < spearcloth::kN; ++i) nd = fminf(nd, Len(s.p[i] - Pos(hand.frame)));
            g_clothHandNear = hand.valid && nd < P.grabReach + 0.04f;
            g_clothHandHeld = s.nHeld > 0;
            g_clothHandAt = GetTickCount64();
            if (s.event == 1) vr::XrHaptic(0, 0.35f, 0.03f);
            if (s.event == 3) vr::XrHaptic(0, 0.5f, 0.05f);
            static int logs = 0;
            if (s.event && logs++ < 40)
                Log("fp: the spear's pennant - the left hand %s", s.event == 1 ? "took hold of it" : s.event == 2 ? "let it go"
                                                                : "lost it (pulled too far - it slipped out)");
        }
        float stretch = 0.f;
        if (!spearcloth::Healthy(s, P, Len(Row(placed, 2)), &stretch)) {
            s.ok = false;  // (restarts next frame from the game's shape)
            static int logs = 0;
            if (logs++ < 10) Log("fp: the spear's pennant broke (stretch %.2f) - started again from the game's cloth", stretch);
            return;
        }
        const Mat4 inv = AffineInverse(placed);
        for (int i = 0; i < spearcloth::kN; ++i) g_spearClothOut[i] = Mul(spearcloth::JointWorld(s, i), inv);
        g_spearClothOutOk = true;
        static ULONGLONG noteAt = 0;
        if (const ULONGLONG t = GetTickCount64(); t - noteAt > 30000) {
            noteAt = t;
            Log("fp: the spear's pennant on the drawn spear: %llu steps, %d starts, worst stretch %.3f", s.steps, s.restarts, stretch);
        }
    }
    if (!g_spearClothOutOk) return;
    for (int i = 0; i < spearcloth::kN; ++i)
        if (Finite(g_spearClothOut[i])) Store(m + (size_t)(spearcloth::kFirst + i) * 16, g_spearClothOut[i]);
}

// ---- GoWR owner 2026-11-28 (Atreus' bow, Longbow-like): "when he equips bow he can punch with it ... the effects during
// attacks stay on bow yk, the hand with bow visualisation". STATIC (r_atreus00.wad, rigcheck_gowr load_rig): the bow is its
// own object Bow00 (77 joints, root hash 010da1e7253dbb39; the limbs along its local Z, -0.54 .. +0.46 m, the grip at the
// root), in Atreus' LEFT hand on JOBowHolster1_JOLeftWrist1_0 (Atreus00 joint 1089 = JOBowWeapon1's place), on his back on
// JOBowHolster1_JOBack3_0 (1255). As the axe / spear: in the motion-controlled left hand the bow is placed rigidly on the
// left WRIST with a grip learned from the game's still idle hold (gowrvr.ini grip_bow_*; bow_fixed_grip), and its
// effects / trail / hit reads take the drawn bow. AtreusBowInHand: the bow on a left-hand joint (or at the left hand)
constexpr uint64_t kHashBowRoot = 0x010da1e7253dbb39ull;
constexpr int kBowJoints = 77;
std::atomic<uint8_t*> g_bowObj{nullptr};
std::atomic<ULONGLONG> g_bowInHandAt{0};  // the last hero copy that had the bow in Atreus' hand (the game's, or the VR bow)
std::atomic<ULONGLONG> g_bowGameInHandAt{0};  // ... the GAME's bow in his left hand (GoWR 2026-11-29)
std::atomic<uint32_t> g_bowPutAways{0};       // GoWR 2026-12-23: his put-aways over the shoulder (bowrules.h WhereStep)
// his bow's aim / charge / shot plays (his primary animation - input/vrmap_gowr ArcheryTick's test) / a block does (the game
// takes the bow into his hand for it)
bool AtreusAimPlays() {
    const char* a = FpAnimName();
    return a && (_strnicmp(a, "BowAim", 6) == 0 || _strnicmp(a, "BowCharge", 9) == 0);
}
bool AtreusBlockPlays() {
    const char* a = FpAnimName();
    return a && (_strnicmp(a, "navCombatBlock", 14) == 0 || _strnicmp(a, "CombatBlock", 11) == 0 || _strnicmp(a, "defBlock", 8) == 0);
}
void BowWatch(int64_t* inst, uint8_t* hero) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    if (!sk || !obj || !hero || *(short*)(sk + 0xba) != kBowJoints) return;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    if (!h || h[0] != kHashBowRoot || *(uint8_t**)(obj + 0x140) != hero) return;
    if (g_bowObj.exchange(obj) != obj) {
        static int logs = 0;
        if (logs++ < 6) Log("fp: Atreus' bow object %p hangs on his joint %d", (void*)obj, *(short*)(obj + 0x14c));
    }
}
// GoWR owner 2026-11-28 late ("the arrow isnt even inside the bow while aiming"): Atreus' arrow, its own object Arrow00 (15
// joints, root hash 595fe921587b6675; the root at the nock, the shaft on -Z). The owner's items lines: it hangs on his
// quiver holster JOArrowHolster1_JOPelvis1_0 and moves to his left-hand arrow holster JOArrowHolster1_JOLeftWrist1_0 while
// the game aims. The one on him (more than one: the one on the hand holster first, else the newest) is the arrow the mod
// puts in the VR hand / on the drawn string (Correct, bowrules VisStep)
constexpr uint64_t kHashArrowRoot = 0x595fe921587b6675ull;
constexpr int kArrowJoints = 15;
constexpr uint64_t kHashQuiverHolster = 0x7c6e3e9475fc6718ull;   // JOArrowHolster1_JOPelvis1_0 (Atreus00 91)
constexpr uint64_t kHashArrowHolsterL = 0xc6179afd5f2172d9ull;   // JOArrowHolster1_JOLeftWrist1_0 (Atreus00 1091)
std::atomic<uint8_t*> g_arrowObj{nullptr};
std::atomic<ULONGLONG> g_arrowSeenAt{0};
std::atomic<int> g_arrowHandJ{-1}, g_quiverJ{-1};  // the player rig's holster joints (the hero copy finds them)
// GoWR 2026-11-30 14:45: his arrow weapon point JOArrowWeapon1 (Atreus00 66) and right-wrist arrow holster (1109) - in the
// game's aim / charge clips both lie on the nocked arrow (decoded: 0.000 .. 0.002 m)
std::atomic<int> g_arrowWeaponJ{-1}, g_arrowHandRJ{-1};
// the arrow the mod draws in the VR hand / on the drawn string (BowVisFrame, kArrowSet): its root (world, unit scale), when
struct ArrowDrawnRec { Mat4 D{}; ULONGLONG at = 0; bool valid = false; };
ArrowDrawnRec g_arrowDrawn;
SRWLOCK g_arrowDrawnLock = SRWLOCK_INIT;
void NoteArrowDrawn(const Mat4* D) {
    AcquireSRWLockExclusive(&g_arrowDrawnLock);
    if (D) { g_arrowDrawn.D = *D; g_arrowDrawn.at = GetTickCount64(); g_arrowDrawn.valid = true; }
    else g_arrowDrawn.valid = false;
    ReleaseSRWLockExclusive(&g_arrowDrawnLock);
}
bool ArrowDrawnNow(Mat4* D) {
    AcquireSRWLockShared(&g_arrowDrawnLock);
    const bool ok = g_arrowDrawn.valid && GetTickCount64() - g_arrowDrawn.at <= 150;
    if (ok) *D = g_arrowDrawn.D;
    ReleaseSRWLockShared(&g_arrowDrawnLock);
    return ok;
}
// GoWR 2026-11-30 12:41 (PORT_STATUS handoff item 5: the shot arrow did not fly where the game sends it): fp/arrowflight.h -
// an arrow is the mod's to track / place / carry only while the game has it ON its joint. gowrvr.ini bow_shot_arrow_game 0 =
// every arrow on him as before
bool ArrowFlightOn() {
    static const bool on = config::GetFloat("bow_shot_arrow_game", 1.f) > 0.5f;
    return on;
}
bool IsArrowCopySeh(const int64_t* inst) {
    __try {
        const uint8_t* sk = (const uint8_t*)inst[2];
        if (!sk || *(const short*)(sk + 0xba) != kArrowJoints) return false;
        const uint64_t* h = *(const uint64_t**)(sk + 0x70);
        return h && h[0] == kHashArrowRoot;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
float ArrowOffJoint(const int64_t* inst, int joint);  // (below, after LinkK: the arrow's root from its joint's game world)
void ArrowShotDiag(const int64_t* inst, uint8_t* obj, bool linked, int joint, float off, int decision);  // (below)
std::atomic<uint32_t> g_arrowHeldN{0}, g_arrowAwayN{0}, g_arrowFreeN{0}, g_arrowUnknownN{0}, g_arrowHiddenN{0};
void ArrowCount(int d) {
    (d == arrowflight::kHeld ? g_arrowHeldN : d == arrowflight::kAway ? g_arrowAwayN : d == arrowflight::kFree ? g_arrowFreeN
                                                                                                             : g_arrowUnknownN)
        .fetch_add(1, std::memory_order_relaxed);
    static std::atomic<ULONGLONG> at{0};
    const ULONGLONG t = GetTickCount64();
    ULONGLONG last = at.load(std::memory_order_relaxed);
    if (t - last > 10000 && at.compare_exchange_strong(last, t)) {
        const uint32_t h = g_arrowHeldN.exchange(0), a = g_arrowAwayN.exchange(0), r = g_arrowFreeN.exchange(0),
                       u = g_arrowUnknownN.exchange(0), hid = g_arrowHiddenN.exchange(0);
        if (a || hid)
            Log("fp: Atreus' arrows, 10 s - copies on his joints %u, of them away from the joint (the game carrying it) %u, "
                "free %u (the game's: the shot, stuck ones - never carried), joint place not known %u | the mod's arrow hidden "
                "(no arrow in the VR hands, not resting in the quiver) %u", h + a, a, r, u, hid);
    }
}
void ArrowWatch(int64_t* inst, uint8_t* hero) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    if (!sk || !obj || !hero || *(short*)(sk + 0xba) != kArrowJoints) return;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    if (!h || h[0] != kHashArrowRoot) return;
    const bool linked = *(uint8_t**)(obj + 0x140) == hero;
    const int j = linked ? *(short*)(obj + 0x14c) : -1;
    if (ArrowFlightOn() && !PlayerIsKratos()) {  // (playing Kratos: the companion's arrows are not on him - as before)
        // (GoWR 2026-11-30 14:00: evidence only - every arrow on his joints stays the mod's, near its joint or not: the 13:57
        // log has the shot as an arrow of its own on no joint of his; the one on his joints never flies, the game carries it)
        const float off = linked ? ArrowOffJoint(inst, j) : -1.f;
        const int d = arrowflight::Decide(linked, off);
        ArrowShotDiag(inst, obj, linked, j, off, d);
        ArrowCount(d);
    }
    if (!linked) return;
    const ULONGLONG now = GetTickCount64();
    uint8_t* cur = g_arrowObj.load();
    const bool curFresh = cur && now - g_arrowSeenAt.load() < 500;
    const bool onHand = j == g_arrowHandJ.load();
    if (cur == obj || !curFresh || onHand) {
        if (cur != obj) {
            static int logs = 0;
            if (logs++ < 12)
                Log("fp: Atreus' arrow object %p on his joint %d (%s)", (void*)obj, j,
                    onHand ? "the left-hand arrow holster" : j == g_quiverJ.load() ? "the quiver" : "another joint");
        }
        g_arrowObj = obj;
        g_arrowSeenAt = now;
    }
}
bool BowOnPlayerSeh(uint8_t* hero, Mat4* G, int* joint) {
    __try {
        uint8_t* b = g_bowObj.load();
        if (!b || !hero || *(uint8_t**)(b + 0x140) != hero) return false;
        uint8_t* sk = *(uint8_t**)(b + 0x1b0);
        const uint8_t* cache = sk ? *(const uint8_t**)(sk + 0x90) : nullptr;
        const int n = sk ? *(short*)(sk + 0xba) : 0;
        if (!cache || n != kBowJoints) return false;
        *G = Load((const float*)(cache + (size_t)n * 0x40));
        *joint = *(short*)(b + 0x14c);
        return Finite(*G);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
AxeDrawnRec g_bowDrawn;
SRWLOCK g_bowDrawnLock = SRWLOCK_INIT;
void NoteBowDrawn(const Mat4& G, const Mat4& D, uint32_t epoch) {
    AcquireSRWLockExclusive(&g_bowDrawnLock);
    if (epoch != g_bowDrawn.epoch && g_bowDrawn.at) {
        g_bowDrawn.Dprev = g_bowDrawn.D;
        g_bowDrawn.epochPrev = g_bowDrawn.epoch;
        g_bowDrawn.atPrev = g_bowDrawn.at;
    }
    g_bowDrawn.G = G;
    g_bowDrawn.D = D;
    g_bowDrawn.at = GetTickCount64();
    g_bowDrawn.epoch = epoch;
    ReleaseSRWLockExclusive(&g_bowDrawnLock);
}
bool BowDrawnAhead(Mat4* D, uint32_t epochNow) {
    AcquireSRWLockShared(&g_bowDrawnLock);
    const AxeDrawnRec r = g_bowDrawn;
    ReleaseSRWLockShared(&g_bowDrawnLock);
    if (!r.at || GetTickCount64() - r.at >= 150) return false;
    *D = r.D;
    const uint32_t g = epochNow - r.epoch;
    if (g >= 1 && g <= 2 && r.atPrev && r.epoch - r.epochPrev == 1 && r.at - r.atPrev < 80) {
        const Mat4 T = Mul(AffineInverse(r.Dprev), r.D);
        Mat4 P = Mul(r.D, T);
        if (g == 2) P = Mul(P, T);
        OrthonormalizeKeepScale(P);
        if (Finite(P) && Len(Pos(P) - Pos(r.D)) < 0.5f) *D = P;
    }
    return true;
}
AxeGrip g_bowGrip;          // under g_pubLock (exclusive)
AxeGripUse g_bowGripUse;    // this frame's placement (world), read by Correct
void BowGripLoad() {
    AxeGrip& g = g_bowGrip;
    if (g.loaded) return;
    g.loaded = true;
    const float valid = config::GetFloat("grip_bow_valid", 0.f);
    if (valid <= 0.5f) {
        Log("fp: no bow grip in gowrvr.ini yet - learned from the game's own placement (Atreus' left arm authored, still)");
        return;
    }
    char k[32];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) { sprintf_s(k, "grip_bow_%d%d", r, c); g.offset.m[r][c] = config::GetFloat(k, 0.f); }
    g.offset.m[0][3] = g.offset.m[1][3] = g.offset.m[2][3] = 0.f;
    g.offset.m[3][3] = 1.f;
    g.have = Finite(g.offset) && Len(Row(g.offset, 0)) > 0.5f && Len(Pos(g.offset)) < 0.35f;
    g.calibrated = g.have && valid < 1.5f;
    g.iniHad = g.have;
    Log("fp: bow grip %s gowrvr.ini (on the left wrist, offset %.3f %.3f %.3f%s)", g.have ? "loaded from" : "NOT usable in",
        g.offset.m[3][0], g.offset.m[3][1], g.offset.m[3][2], g.calibrated ? "" : ", provisional");
}
void BowGripSave() {  // game thread (PublishPlan)
    AcquireSRWLockExclusive(&g_pubLock);
    const bool dirty = g_bowGrip.dirty;
    const Mat4 o = g_bowGrip.offset;
    const bool calibrated = g_bowGrip.calibrated;
    g_bowGrip.dirty = false;
    ReleaseSRWLockExclusive(&g_pubLock);
    if (!dirty) return;
    static char keys[13][32];
    std::vector<std::pair<const char*, float>> kv;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            char* key = keys[r * 3 + c];
            sprintf_s(key, 32, "grip_bow_%d%d", r, c);
            kv.push_back({key, o.m[r][c]});
        }
    sprintf_s(keys[12], 32, "grip_bow_valid");
    kv.push_back({keys[12], calibrated ? 1.f : 2.f});
    config::SetFloats(kv);
    Log("fp: bow grip learned from the game's own placement and saved%s (on the left wrist, offset %.3f %.3f %.3f)",
        calibrated ? "" : " (provisional)", o.m[3][0], o.m[3][1], o.m[3][2]);
}
void BowGripFrame(const Mat4& G, const Mat4& Jgw, const Mat4& Jdw, int joint, uint32_t epoch, bool controlled, float armW) {
    AxeGrip& g = g_bowGrip;
    BowGripLoad();
    const Mat4 O = Mul(G, AffineInverse(Jgw));
    const float sc = Len(Row(G, 0));
    const float rd = Dot(Norm(Row(Jgw, 0)), Norm(Row(g.prevJg, 0))) + Dot(Norm(Row(Jgw, 1)), Norm(Row(g.prevJg, 1)));
    const bool still = g.prevEpoch && epoch - g.prevEpoch == 1 && Len(Pos(Jgw) - Pos(g.prevJg)) < 0.003f && rd > 2.f * 0.9998f;
    g.prevJg = Jgw;
    g.prevEpoch = epoch;
    const bool full = sc > 0.95f && sc < 1.05f && Len(Pos(O)) < 0.35f && Finite(O);
    const bool special = CombatBusy() || CombatArmsFromAnimation() || FpMode() != 1 || SceneAnimating() || ContextHandAuthored(0);
    if (full && still && !controlled && !special) {
        if (!g.calibrated) {
            g.offset = O;
            g.have = g.calibrated = true;
            g.dirty = true;
        }
    } else if (full && controlled && !g.calibrated && !special && (still || !g.have)) {
        if (!g.have)
            Log("fp: bow grip provisional from a motion-controlled frame (on the left wrist, offset %.3f %.3f %.3f) - kept "
                "until the animation holds the bow still", O.m[3][0], O.m[3][1], O.m[3][2]);
        g.offset = O;
        g.have = true;
        if (still && !g.iniHad && !g.savedOnce) {
            g.savedOnce = true;
            g.dirty = true;
        }
    }
    const Mat4 fixed = Mul(g.offset, Jdw);
    static const bool fixedOn = config::GetFloat("bow_fixed_grip", 1.f) > 0.5f;
    const bool use = controlled && g.have && fixedOn && Finite(fixed);
    g_bowGripUse = {epoch, use ? fminf(fmaxf(armW, 0.f), 1.f) : 0.f, joint, fixed};
    static int lastRule = -1, ruleLogs = 0;
    const int rule = g_bowGripUse.w >= 0.999f ? 0 : g_bowGripUse.w > 0.f ? 1 : 2;
    if (rule != lastRule && ruleLogs < 40) {
        ++ruleLogs;
        Log("fp: Atreus' bow in the left hand is placed %s", rule == 0 ? "with the fixed grip on the wrist"
            : rule == 1 ? "blending the game's hold into the fixed grip" : !controlled ? "the game's way - the arm follows the animation"
            : !g.have ? "the game's way - no grip yet" : "the game's way (bow_fixed_grip 0)");
    }
    lastRule = rule;
}
Mat4 BowGripPlace(const Mat4& carried, uint32_t epoch, int joint) {
    const AxeGripUse& u = g_bowGripUse;
    if (u.epoch != epoch || u.joint != joint || u.w <= 0.f) return carried;
    if (u.w >= 0.999f) return u.fixed;
    return BlendPose(carried, u.fixed, u.w);  // (core/blend.h: rotation slerped, no shrink)
}

// ---- GoWR owner 2026-11-28 late ("the arrow isnt even inside the bow while aiming or the string doesnt get pulled at all";
// "make sure the string of the bow feels very good"): the drawn bow's string / limbs / Longbow aim and the arrow, every
// hero copy while the bow is in the VR hand (fp/bowrules.h VisStep - the code tools/bowtest runs): the archery state from
// input/vrmap_gowr (ArcheryVisual), the arrow hand's hold = the rig's left-hand arrow holster on the drawn left wrist
// (bow_hand 1; mirrored onto the right wrist for bow_hand 0). Correct() writes it into the bow's and the arrow's copies:
// the bow's root (aimed), its string and limb joints (character space, under the bow's body joint 47), the arrow's root.
// gowrvr.ini bow_string 0 = the game's string / arrow as before
struct BowVisPub {
    uint32_t epoch = 0;
    bool on = false;
    bowrules::VisOut o;
    Mat4 D{};                          // the bow's placement the solve started from (Correct re-bases on its own)
    Mat4 string[bowrules::kJoints];    // bow space
    bool stringSet[bowrules::kJoints] = {};
    Mat4 quiver{};                     // the drawn quiver holster (world) - kArrowQuiver
    bool quiverOk = false;
};
BowVisPub g_bowVis;          // under g_pubLock (the hero copy writes, Correct reads)
bowrules::VisSt g_bowVisSt;  // under g_pubLock
// GoWR 2026-11-29: the drawn string's pull for the archery rules (the pad thread): AtreusBowVisualPull; 2026-11-30 the drawn
// arrow's nock / the drawn hand -> the string (AtreusBowVisualNock / _String: nocked / the string taken by them)
std::atomic<float> g_bowVisPull{-1.f}, g_bowVisNock{-1.f}, g_bowVisString{-1.f};
std::atomic<ULONGLONG> g_bowVisPullAt{0};
// GoWR 2026-11-30 12:41: BowArmTargets' GrabStep draw of this copy (the hand put on the string's middle - BowVisFrame uses it),
// < 0 none; the copy's epoch it belongs to
std::atomic<float> g_bowGrabPull{-1.f};
std::atomic<uint32_t> g_bowGrabEpoch{0};
// the bow's place on the drawn RIGHT wrist (bow_hand 1): the rig file's right-hand bow holster (bowrules::BowHolsterR), turned
// by gowrvr.ini bow_turn (deg about the bow's vertical) / bow_flip_y (deg about its Y) for a hand that differs
// GoWR owner 2026-11-30 12:41 ("the arrow ... is suppose to be just laying on the pointer finger"): bow_flip_y defaults to
// bowrules Params flipDeg (180): the bow's top limb up for a fist held thumb-up (fp/bowrules.h, the measurement)
const Mat4& BowRelR() {
    static const Mat4 rel = [] {
        const float turnZ = config::GetFloat("bow_turn", 0.f) * 0.0174533f;
        const float flipY = config::GetFloat("bow_flip_y", bowrules::Params{}.flipDeg) * 0.0174533f;
        // (= bowrules::BowHoldR(flip) with bow_turn 0, the default - tools/bowtest's hold. GoWR 2026-11-30 14:00 ("the whole bow
        // now had like few centimeters offset to the left of my hand"): turned about the HANDLE's middle, not the bow's root -
        // the root is 1.4 cm off it, so the 13:44 turn carried the handle 2.8 cm out of the fist; fp/bowrules.h kHandleX)
        return Mul(bowrules::AboutHandle(Mul(AxisAngle({0, 1, 0}, flipY), AxisAngle({0, 0, 1}, turnZ))), bowrules::BowHolsterR());
    }();
    return rel;
}
// the last hero copy that drew the bow in the VR right hand by that holster rule (BowArmTargets: the turn only then)
std::atomic<uint32_t> g_bowVrHandEpoch{0};
std::atomic<bool> g_bowVrHandHave{false};
std::atomic<float> g_bowTurnDeg{0.f};  // (the log) how far BowArmTargets turned the bow with the draw this copy
const bowrules::Params& BowParams() {
    static const bowrules::Params p = [] {
        bowrules::Params q;
        q.maxPull = config::GetFloat("bow_max_pull", q.maxPull);
        q.flexDeg = config::GetFloat("bow_limb_flex", q.flexDeg);
        q.twangAmp = config::GetFloat("bow_twang", q.twangAmp);
        return q;
    }();
    return p;
}
void BowVisFrame(const Mat4& D, const Rig& r, const float* m, const Mat4& rootD, uint32_t epoch, bool inVrHand, int bowHand) {
    BowVisPub& v = g_bowVis;
    v.epoch = epoch;
    v.on = false;
    static const bool enabled = config::GetFloat("bow_string", 1.f) > 0.5f;
    if (!enabled || !inVrHand) {
        g_bowVisSt = bowrules::VisSt{};
        return;
    }
    const bowrules::Params& P = BowParams();
    bowrules::VisIn in;
    in.ms = QpcMs();
    int st = 0;
    double sinceRel = 0.0;
    float relPull = 0.f;
    input::ArcheryVisual(&st, &sinceRel, &relPull);
    in.state = CombatMotionControls() && FpMode() == 1 ? st : 0;
    // (GoWR 2026-11-30: the bow as drawn - its hand already turned with the draw by BowArmTargets before the arms were solved,
    // so the bow on the drawn wrist IS the turned bow, and the string goes to the drawn fingers in three dimensions)
    in.bow = D;
    const int wa = r.wrist[bowHand == 1 ? 0 : 1];
    if (wa > 0 && wa < r.count) {
        const Mat4 rel = bowHand == 1 ? bowrules::ArrowHolsterL() : bowrules::MirrorWrist(bowrules::ArrowHolsterL());
        const Mat4 wristW = Mul(Load(m + (size_t)wa * 16), rootD);
        in.hold = Mul(rel, Unscaled(wristW));
        in.wrist = Pos(wristW);
        in.holdValid = Finite(in.hold) && Finite(wristW);
    }
    // (GoWR 2026-11-30 12:41: the hand put on the string's middle by BowArmTargets this copy - its draw)
    if (g_bowGrabEpoch.load(std::memory_order_relaxed) == epoch) in.grabPull = g_bowGrabPull.load(std::memory_order_relaxed);
    bowrules::VisStep(g_bowVisSt, bowrules::RigBind(), P, in, &v.o);
    bowrules::SolveString(bowrules::RigBind(), P, v.o.nock, v.o.pull, v.string, v.stringSet);
    {   // (GoWR 2026-11-30 14:45: the drawn arrow for the effects on the game's arrow - ArrowFxLinkSeh)
        const Mat4 a = Unscaled(v.o.arrow);
        NoteArrowDrawn(v.o.arrowMode == bowrules::kArrowSet && Finite(a) ? &a : nullptr);
    }
    {   // (the string in the arrow hand - nocked / drawn / aiming / held dry: its pull for the archery's aim point; the drawn
        // distances for taking the arrow onto the string / the bare string - tools/bowtest Sim does the same)
        const bool inHand = in.holdValid && (in.state == 2 || in.state == 3 || in.state == 5 || in.state == 6);
        g_bowVisPull = inHand ? fmaxf(v.o.pull, 0.f) : -1.f;
        g_bowVisNock = in.holdValid ? v.o.handDist : -1.f;
        g_bowVisString = in.holdValid ? v.o.stringDist : -1.f;
        g_bowVisPullAt = GetTickCount64();
    }
    const int qj = g_quiverJ.load();
    v.quiverOk = qj > 0 && qj < r.count;
    if (v.quiverOk) v.quiver = Mul(Load(m + (size_t)qj * 16), rootD);
    v.D = D;
    v.on = Finite(v.o.aimed) && (v.o.arrowMode != bowrules::kArrowSet || Finite(v.o.arrow));
    // the log: every change of the archery state, the arrow on the string, the shot
    static int lastSt = -1, logs = 0;
    if ((st != lastSt || v.o.event) && logs < 300) {
        ++logs;
        static const char* kSt[8] = {"no arrow", "an arrow in the hand", "nocked (the string at rest)", "drawing (no aim)",
                                     "released", "AIMING (drawn past the aim point)", "the string held WITHOUT an arrow",
                                     "the string let go without an arrow"};
        Log("fp: Atreus' bow drawn - %s%s: string %+.3f m (%.0f%% of %.2f), the bow turned %.1f deg with the draw, the held "
            "arrow %.2f m from the string's nock, the hand %.2f m from the string, the string %.1f mm from the fingers, the arrow %s",
            st >= 0 && st < 8 ? kSt[st] : "?",
            v.o.event == 1 ? " (the arrow on the string)" : v.o.event == 2 ? " (SHOT - the string snaps back and twangs)"
            : v.o.event == 3 ? " (no arrow - the string snaps back and twangs, nothing shot)" : "",
            v.o.pull, 100.f * fmaxf(v.o.pull, 0.f) / P.maxPull, P.maxPull, g_bowTurnDeg.load(std::memory_order_relaxed),
            v.o.handDist, v.o.stringDist, 1000.f * v.o.fingersOff,
            v.o.arrowMode == bowrules::kArrowSet ? "placed by the mod" : v.o.arrowMode == bowrules::kArrowQuiver ? "in the quiver"
                                                                                                                 : "the game's");
    }
    lastSt = st;
}
// GoWR owner 2026-11-30 ("the bow starts shaking and there is an offset once i start pulling the string, like just touching
// the string not even pulling"): the arm targets of Atreus' two hands while his bow is in the VR right hand (bow_hand 1) -
// run BEFORE the arms are solved, so the drawn hand and the bow on it are one (tools/bowtest Sim runs the same steps on the
// owner's hands: bowpath.h). The 23:50 .. 10:28 builds turned the BOW to look at the string hand about a point 11 cm above
// its grip the moment the string was taken (bowrules' Longbow rule) and left the hand where it was: the grip left the fist
// by 4.7 .. 8.6 cm and the hand's 0.4 mm of tracking noise shook the limb tips 2.3 .. 4.7 mm. Now (fp/bowrules.h TurnStep):
// only touched, the bow is where the hand has it; with the DRAW it turns about its GRIP into line with the string hand, slowly
// (against the hand's tremor), and the bow hand's target turns with it (the grip stays in the fist); past a full draw the
// string hand's target stops with the string (StopShift). Only with both arms on the controllers (armW 1), as Atreus, F1, the
// bow drawn in the VR hand in the copies just before. handT: the two hand targets (world), changed in place. gowrvr.ini
// bow_turn_rule 0 = the hands as the controllers have them (the bow still not turned when only touched: VisStep)
bowrules::TurnSt g_bowTurn;  // (the hero copy thread)
bowrules::GrabSt g_bowGrabSt;  // (the hero copy thread; its draw -> g_bowGrabPull / g_bowGrabEpoch above)
void BowArmTargets(const Rig& r, const DrawPlan& plan, Mat4 handT[2], uint32_t epoch) {
    static const bool on = config::GetFloat("bow_turn_rule", 1.f) > 0.5f;
    static const int bowHand = config::GetFloat("bow_hand", 1.f) > 0.5f ? 1 : 0;
    const uint32_t last = g_bowVrHandEpoch.load(std::memory_order_relaxed);
    const bool use = on && bowHand == 1 && !PlayerIsKratos() && FpMode() == 1 && CombatMotionControls() && plan.arm[0] &&
                     plan.arm[1] && r.armOk[0] && r.armOk[1] && plan.armW >= 0.999f &&
                     g_bowVrHandHave.load(std::memory_order_relaxed) && epoch - last <= 3;
    g_bowTurnDeg.store(0.f, std::memory_order_relaxed);
    g_bowGrabPull.store(-1.f, std::memory_order_relaxed);
    if (!use) {
        g_bowTurn = bowrules::TurnSt{};
        g_bowGrabSt = bowrules::GrabSt{};
        return;
    }
    int st = 0;
    double sinceRel = 0.0;
    float relPull = 0.f;
    input::ArcheryVisual(&st, &sinceRel, &relPull);
    const bool stringInHand = st == 2 || st == 3 || st == 5 || st == 6;
    const Mat4 wT1 = Mul(r.wristFromHand[1], handT[1]), wT0 = Mul(r.wristFromHand[0], handT[0]);
    const Mat4& rel = BowRelR();
    const Mat4 held = Mul(rel, Unscaled(wT1));
    const Mat4 hold = Mul(bowrules::ArrowHolsterL(), Unscaled(wT0));
    if (!Finite(held) || !Finite(hold)) return;
    const bowrules::Bind& B = bowrules::RigBind();
    const bowrules::Params& P = BowParams();
    float deg = 0.f;
    const Mat4 turned = bowrules::TurnStep(g_bowTurn, B, P, held, Pos(hold), stringInHand, QpcMs(), &deg);
    if (deg != 0.f) {
        // the hand that holds the bow, turned with it: hand = wristFromHand^-1 x rel^-1 x the turned bow (its grip where it was)
        const Mat4 h1 = Mul(Mul(AffineInverse(r.wristFromHand[1]), AffineInverse(rel)), turned);
        if (Finite(h1)) {
            handT[1] = Unscaled(h1);
            g_bowTurnDeg.store(deg, std::memory_order_relaxed);
        }
    }
    float over = 0.f;
    // GoWR owner 2026-11-30 12:41 ("make it so that you can only grab the middle part of the string ... teleport to middle
    // part and allow you to only move on the x axis"): the drawn string hand on the string's middle, drawn straight back
    // (bowrules GrabStep - the controller's height / side off the string move nothing); its draw goes to BowVisFrame
    // (g_bowGrab). gowrvr.ini bow_grab_middle 0 = the string to the fingers in 3D, the hand stopped at a full draw as before
    static const bool grabMiddle = config::GetFloat("bow_grab_middle", 1.f) > 0.5f;
    float grabPull = -1.f;
    if (stringInHand && grabMiddle) {
        const V3 to = bowrules::GrabStep(g_bowGrabSt, B, P, turned, Pos(hold), true, QpcMs(), &grabPull);
        const V3 sh = to - Pos(hold);
        over = Len(sh);
        if (std::isfinite(over)) SetPos(handT[0], Pos(handT[0]) + sh);
        else grabPull = -1.f;
    } else {
        bowrules::GrabStep(g_bowGrabSt, B, P, turned, Pos(hold), false, QpcMs(), nullptr);
        if (stringInHand) {
            const V3 sh = bowrules::StopShift(B, P, turned, Pos(hold));
            over = Len(sh);
            if (over > 0.f && std::isfinite(over)) SetPos(handT[0], Pos(handT[0]) + sh);
        }
    }
    g_bowGrabPull.store(grabPull, std::memory_order_relaxed);
    g_bowGrabEpoch.store(epoch, std::memory_order_relaxed);
    {   // the 10 s line: how far the bow turned with the draw and how far the string hand was held back at a full draw
        static float maxDeg = 0.f, maxOver = 0.f;
        static uint32_t frames = 0;
        static ULONGLONG at = 0;
        maxDeg = fmaxf(maxDeg, deg);
        maxOver = fmaxf(maxOver, over);
        ++frames;
        if (const ULONGLONG t = GetTickCount64(); t - at > 10000) {
            at = t;
            Log("fp: Atreus' bow hands, 10 s - %u copies with the bow in the VR hand, the bow turned with the draw up to %.1f deg "
                "(about its grip, the bow hand with it), the string hand moved onto the string's middle up to %.1f cm "
                "(bow_grab_middle)", frames, maxDeg, maxOver * 100.f);
            maxDeg = maxOver = 0.f;
            frames = 0;
        }
    }
}
// The skeleton's runtime inverse-bind table of the bow, against the rig file's bind (evidence only, once per skeleton):
// 0 matches, 1 identity (not filled for this rig - as Atreus' own, fp/rigbinds.h), 2 differs; *worst the worst row /
// position difference
static const int kBowCheck[] = {47, 48, 49, 50, 53, 54, 55, 56, 61, 62, 63, 64, 75, 76};
int BowRuntimeTableSeh(uint8_t* sk, float* worst) {
    __try {
        const uint8_t* def = *(const uint8_t**)(sk + 0x60);
        if (!def || *(const int*)(def + 4) == 0) return -1;
        const float* ib = (const float*)(def + *(const uint32_t*)(def + 8));
        const bowrules::Bind& B = bowrules::RigBind();
        float w = 0.f;
        bool ident = true;
        for (int j : kBowCheck) {
            const Mat4 rt = Load(ib + (size_t)j * 16);
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c) ident &= fabsf(rt.m[r][c] - (r == c ? 1.f : 0.f)) < 1e-5f;
            const Mat4 bind = AffineInverse(rt);
            w = fmaxf(w, Len(Pos(bind) - Pos(B.W[j])));
            for (int r = 0; r < 3; ++r) w = fmaxf(w, Len(Row(bind, r) - Row(B.W[j], r)));
        }
        *worst = w;
        return w < 0.01f ? 0 : ident ? 1 : 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// GoWR owner 2026-11-29 ("when he starts aiming he already has his string fully pulled"): the 23:50 build drew the string
// only if the skeleton's runtime inverse-bind table was the rig file's - the owner's 00:50 log: "the game's inverse binds of
// its string / limbs do NOT match the rig file's (worst 1.4142) - the string is left the game's", so the game's own aim
// animation (the string at its full draw from the first frame) stayed. That table is not what the game skins with: the
// bow's string mesh (MESH_bow00_0 71) lies at the string's bind height (y 0.17 .. 0.18 = the rig file's 0.175) in the
// rig file's model space, and Atreus' own table is identity although his hands are drawn right (fp/rigbinds.h) - the
// skinning binds are the rig file's. The check that matters: the GAME's own pose of the string / limb joints at rest IS
// the rig file's bind (then the skin's binds must be it too - the bow draws right at rest - and writing the rig file's
// frames bends the real string the way bowrules solves it). Taken on this copy before it is written: the joints relative
// to the body joint 47 against the rig's; the worst position (m) / row difference in *worst
bool BowStringAtRestSeh(const float* m, float* worst) {
    __try {
        const bowrules::Bind& B = bowrules::RigBind();
        const Mat4 body = Load(m + (size_t)bowrules::kBodyScale * 16);
        const Mat4 bodyInv = AffineInverse(body);
        float w = 0.f;
        for (int j : kBowCheck) {
            const Mat4 rel = Mul(Load(m + (size_t)j * 16), bodyInv);
            w = fmaxf(w, Len(Pos(rel) - Pos(B.W[j])));
            for (int r = 0; r < 3; ++r) w = fmaxf(w, Len(Norm(Row(rel, r)) - Row(B.W[j], r)));
        }
        *worst = w;
        return Finite(body) && w < 0.015f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { *worst = -1.f; return false; }
}
// Correct(): the drawn bow's root (Longbow's aim, re-based on this copy's own placement) and its string / limb joints
Mat4 BowVisApply(int64_t* inst, const Mat4& placed, uint32_t epoch) {
    const BowVisPub& v = g_bowVis;
    if (!v.on || v.epoch != epoch) return placed;
    uint8_t* sk = (uint8_t*)inst[2];
    float* m = (float*)inst[3];
    if (!sk || !m || *(short*)(sk + 0xba) != bowrules::kJoints) return placed;
    // per bow skeleton: the string drawn by the mod once the game's string has been seen at the rig's bind (3 copies in a
    // row; the bow in the hand at rest - while the game's own aim animation pulls it, not yet). gowrvr.ini
    // bow_string_rest_check 0 = drawn at once
    static uint8_t* checkedSk = nullptr;  // (under g_pubLock)
    static int stringOk = 0, restRun = 0, waits = 0;
    static float bestSeen = 1e9f;
    static ULONGLONG waitLog = 0;
    if (sk != checkedSk) {
        checkedSk = sk;
        restRun = waits = 0;
        bestSeen = 1e9f;
        static const bool restCheck = config::GetFloat("bow_string_rest_check", 1.f) > 0.5f;
        stringOk = restCheck ? 0 : 1;
        float worst = -1.f;
        const int t = BowRuntimeTableSeh(sk, &worst);
        Log("fp: Atreus' bow skeleton %p - its runtime inverse-bind table %s (worst %.4f from the rig file's; evidence only - "
            "the skin binds are the rig file's)%s", (void*)sk, t == 0 ? "matches the rig file's" : t == 1 ? "is IDENTITY"
            : t == 2 ? "differs from the rig file's" : "is not readable", worst,
            stringOk ? " - the mod draws the string (bow_string_rest_check 0)" : " - the string is drawn by the mod once the game's "
            "string is seen at rest");
    }
    if (stringOk == 0) {
        float w = -1.f;
        const bool rest = BowStringAtRestSeh(m, &w);
        if (w >= 0.f) bestSeen = fminf(bestSeen, w);
        restRun = rest ? restRun + 1 : 0;
        if (restRun >= 3) {
            stringOk = 1;
            Log("fp: Atreus' bow - the game's string / limbs at rest are the rig file's bind (worst %.4f, 3 copies in a row) - "
                "the mod draws the string from now on (the game's aim animation no longer pulls it)", w);
        } else if (GetTickCount64() - waitLog > 10000 && waits++ < 6) {
            waitLog = GetTickCount64();
            Log("fp: Atreus' bow - the game's string not seen at rest yet (this copy %.4f, best %.4f from the rig file's bind) - "
                "the string stays the game's meanwhile", w, bestSeen);
        }
    }
    const Mat4 aimed = Mul(Mul(v.o.aimed, AffineInverse(v.D)), placed);
    if (stringOk != 1) return Finite(aimed) ? aimed : placed;
    // the string / limb joints hang under the body joint 47 (bind identity): the solve is in its frame
    const Mat4 body = Load(m + (size_t)bowrules::kBodyScale * 16);
    {
        static bool told = false;
        const V3 bp = Pos(body);
        if (!told && (Len(bp) > 0.01f || fabsf(Len(Row(body, 0)) - 1.f) > 0.02f)) {
            told = true;
            Log("fp: Atreus' bow - its body joint is animated (%.3f %.3f %.3f, scale %.3f): the string is drawn in its frame",
                bp.x, bp.y, bp.z, Len(Row(body, 0)));
        }
    }
    for (int j = 0; j < bowrules::kJoints; ++j)
        if (v.stringSet[j]) {
            const Mat4 s = Mul(v.string[j], body);
            if (Finite(s)) Store(m + (size_t)j * 16, s);
        }
    return Finite(aimed) ? aimed : placed;
}
// GoWR owner 2026-11-29 15:04 ("i still cant see arrow when i reach over my left shouilder and get it i cant see it in my
// hand and i cant see it when its inside the bow, i can only see it when the bow is 90 pulled string then i see the
// arrow"; the log: every arrow taken "-> arrow in hand", "nocked", "the arrow placed by the mod" - the placement ran and
// nothing showed until the game's own aim, from ~90 % of the draw, when the game itself puts its Arrow00 on the left-hand
// arrow holster). Before its aim the game keeps that arrow in the quiver HIDDEN - the render instance's alpha (+0x4a, a
// half float: the draw submission returns before its view loop at 0, the culling watch's "ALPHA 0") or a collapsed scale.
// The mod placed the hidden arrow. Now while the mod places it in the hand / on the string it is drawn: alpha 1, unit scale;
// what the game had is logged once (and the culling watch has the arrow: its 10 s line). gowrvr.ini bow_arrow_show 0 = as
// the game has it
bool ArrowShowSeh(int64_t* inst, float* alphaWas) {
    __try {
        uint16_t* h = (uint16_t*)((uint8_t*)inst + 0x4a);
        const uint16_t b = *h;
        const int e = (b >> 10) & 0x1f;
        *alphaWas = e == 0 ? 0.f : ldexpf(1.f + (float)(b & 0x3ff) / 1024.f, e - 15);
        if (*alphaWas < 0.999f) *h = 0x3c00;  // (half 1.0)
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// GoWR owner 2026-11-30 ("the arrow still doesnt show in my hand when i take it out of left shoulder and it still doesnt show
// up in the bow when i pull the string, only shows up when i pull the string 90 percent"). The 16:30 fix (alpha / scale) was
// the wrong gate: the owner's 30 Nov log has the game's arrow at alpha 1.00 and "859 of 859 submissions returned early"
// except exactly the aiming frames. STATIC (decompile): the game hides its arrow while it does not aim - goWeaponBehavior
// FUN_140b5d400 / FUN_140b5f930 (the weapon definition's +0xd4 "hide when stowed") -> SetJointVis FUN_140602140(the arrow's
// skeleton, joint 0, off, bit 0x01), which re-derives the INHERITED bit 0x02 of the joint's subtree (FUN_140656190: a joint
// shows when its parent's flags hold all of 0x23, the root always). The render's pose copy (FUN_140542920, hooked as
// hk_PoseCopy) copies those flag bytes into its own array (inst[4], memcpy from skeleton +0x98), and every sub-mesh's draw
// submission (FUN_140489570) returns at once unless its visibility joint's copied flags hold 0x23 (FUN_1405428f0) - the
// arrow's sub-meshes (MG_arrow00_0: 7 records on joints 6 6 5 5 4 4 3) are on arrow00_stream (4, shown by default) and two
// other arrow kinds (5 / 6, rig flag 0x08: hidden). And the game's pose update FUN_140601570 skips the hidden joints, so the
// copy's joints 1 .. 14 are stale. Now while the mod places the arrow (in the hand / on the string) - on the COPY only, the
// game's own skeleton keeps its state:
//  - its root's own + "vis" bits set (0x21), the inherited bit re-derived over the whole arrow as FUN_140656190 does; if no
//    arrow kind shows then arrow00_stream (4);
//  - when the game had it hidden: joints 1 .. 14 written from the rig file's bind (r_atreus00 Arrow00: identity frames, the
//    fletching joints 1 7 8 9 10 13 14 at z -0.011, the head 11 at -0.386, the tip 12 at -0.651, joint 3 at (0.0287 0 0.0846));
//  - its full size (the game has it at 0.60 in the quiver);
//  - the "parent joint shown" bit (+0x51 & 4) the submission also needs.
// gowrvr.ini bow_arrow_show 0 = as the game has it
struct ArrowShowRes { bool ok = false, wasShown = false, kindForced = false, parentBit = false; uint8_t flags0 = 0; };
ArrowShowRes ArrowJointsShowSeh(int64_t* inst) {
    ArrowShowRes res;
    __try {
        uint8_t* sk = (uint8_t*)inst[2];
        uint8_t* fl = (uint8_t*)inst[4];
        float* m = (float*)inst[3];
        if (!sk || !fl || !m || *(short*)(sk + 0xba) != arrowshow::kJoints) return res;
        const uint64_t* tab = *(const uint64_t**)(sk + 0x58);
        if (!tab) return res;
        int16_t parent[arrowshow::kJoints];
        for (int j = 0; j < arrowshow::kJoints; ++j) parent[j] = (int16_t)(tab[j] >> 48);
        const arrowshow::Res r = arrowshow::Show(fl, parent, arrowshow::kJoints);  // (fp/arrowshow.h: the copy's bytes only)
        res.flags0 = r.root;
        res.wasShown = r.wasShown;
        res.kindForced = r.kindForced;
        if (!res.wasShown)  // (its joints were not updated while hidden: the rig file's bind)
            for (int j = 1; j < arrowshow::kJoints; ++j) Store(m + (size_t)j * 16, arrowshow::BindJoint(j));
        uint8_t* f51 = (uint8_t*)inst + 0x51;
        res.parentBit = (*f51 & 4) != 0;
        *f51 |= 4;
        res.ok = true;
        return res;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return res; }
}
// GoWR 2026-11-30 14:00 (fp/arrowflight.h): the arrow the mod draws hidden on this copy as the game hides it (arrowshow Hide);
// false = not this arrow's copy
bool ArrowJointsHideSeh(int64_t* inst, bool* wasShown) {
    __try {
        uint8_t* sk = (uint8_t*)inst[2];
        uint8_t* fl = (uint8_t*)inst[4];
        if (!sk || !fl || *(short*)(sk + 0xba) != arrowshow::kJoints) return false;
        const uint64_t* tab = *(const uint64_t**)(sk + 0x58);
        if (!tab) return false;
        int16_t parent[arrowshow::kJoints];
        for (int j = 0; j < arrowshow::kJoints; ++j) parent[j] = (int16_t)(tab[j] >> 48);
        *wasShown = arrowshow::Hide(fl, parent, arrowshow::kJoints);
        return !arrowshow::AnyShown(fl, arrowshow::kJoints);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// the player's quiver holster joint (JOArrowHolster1_JOPelvis1_0): learned with his bow (g_quiverJ), else by the joint's hash
bool IsQuiverJointSeh(int joint) {
    const int qj = g_quiverJ.load(std::memory_order_relaxed);
    if (qj > 0) return joint == qj;
    __try {
        const Rig& r = g_rig;
        const uint64_t* hh = r.skel ? *(const uint64_t**)(r.skel + 0x70) : nullptr;
        return hh && joint > 0 && joint < r.count && hh[joint] == kHashQuiverHolster;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Correct(): the arrow object's root this frame (true = placed / hidden here). decision: fp/arrowflight.h, by its place
bool ArrowVisApply(int64_t* inst, int joint, uint32_t epoch, int decision) {
    const BowVisPub& v = g_bowVis;
    if (!v.on || v.epoch != epoch) return false;
    float* w = (float*)inst[3];
    if (!w) return false;
    Mat4 A;
    if (v.o.arrowMode == bowrules::kArrowSet) {
        A = v.o.arrow;
    } else {
        // GoWR owner 2026-11-30 14:00 ("when i shoot from the bow, the arrow gets stuck on the left off me ... make it dissapear
        // the fake motion controlled arrow after shooting"): no arrow in the VR hands - this arrow only where it rests in the
        // quiver; on his hand holsters (the game's own nock / aim: 1091 is under the drawn LEFT wrist) or being carried by the
        // game's re-nock it is hidden on the drawn copy (fp/arrowflight.h). gowrvr.ini bow_arrow_hide_empty 0 = put back in the
        // drawn quiver as before
        static const bool hideEmpty = config::GetFloat("bow_arrow_hide_empty", 1.f) > 0.5f;
        if (hideEmpty) {
            const int qj = IsQuiverJointSeh(joint) ? joint : -1;
            if (!arrowflight::HideWhenEmpty(joint, qj, decision)) return false;  // resting in the quiver: the game's place
            bool wasShown = false;
            const bool hidden = ArrowJointsHideSeh(inst, &wasShown);
            g_arrowHiddenN.fetch_add(1, std::memory_order_relaxed);
            static bool lastHidden = false;
            static int logs = 0;
            if (hidden != lastHidden && logs < 24) {
                ++logs;
                Log("fp: Atreus' arrow (the mod's) %s on the drawn copy - no arrow in the VR hands; the game has it on his joint %d "
                    "(%s), %s", hidden ? "HIDDEN" : "could not be hidden", joint, arrowflight::Name(decision),
                    wasShown ? "shown by the game" : "already hidden by the game");
            }
            lastHidden = hidden;
            return hidden;
        }
        if (v.o.arrowMode == bowrules::kArrowQuiver && v.quiverOk && joint != g_quiverJ.load()) A = v.quiver;
        else return false;  // the game's place (in the quiver already: carried with the body as any item)
    }
    const Mat4 W = Load(w);
    static const bool show = config::GetFloat("bow_arrow_show", 1.f) > 0.5f;
    const float scW = (Len(Row(W, 0)) + Len(Row(W, 1)) + Len(Row(W, 2))) / 3.f;
    const bool set = v.o.arrowMode == bowrules::kArrowSet;
    // (in the hand / on the string: the arrow's own size - the game keeps it at 0.60 in the quiver; back in the quiver: the
    // game's scale)
    const Mat4 placed = set && show ? Unscaled(A) : WithScaleOf(Unscaled(A), W);
    if (!Finite(placed)) return false;
    if (set && show) {
        float alphaWas = 1.f;
        const bool okA = ArrowShowSeh(inst, &alphaWas);
        const ArrowShowRes rs = ArrowJointsShowSeh(inst);
        // the log: what the game had (hidden by its joint flags / alpha / scale / the parent joint) - on every change
        static int lastKey = -1, logs = 0;
        const int key = (rs.ok ? 1 : 0) | (rs.wasShown ? 2 : 0) | (rs.kindForced ? 4 : 0) | (rs.parentBit ? 8 : 0) |
                        (okA && alphaWas < 0.999f ? 16 : 0) | (scW < 0.95f ? 32 : 0);
        if (key != lastKey && logs < 60) {
            ++logs;
            Log("fp: Atreus' arrow placed by the mod (in the hand / on the string): the game had it %s (root flags 0x%02x, "
                "alpha %.2f, scale %.2f, parent joint %s)%s - drawn on this copy at full size", !rs.ok ? "UNREADABLE"
                : rs.wasShown ? "SHOWN" : "HIDDEN by its joint flags", rs.flags0, alphaWas, scW, rs.parentBit ? "shown" : "hidden",
                rs.kindForced ? ", no arrow kind shown - arrow00_stream forced" : "");
        }
        lastKey = key;
    }
    Store(w, placed);
    if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W), placed)));
    return true;
}

// GoW 2018 D-229j (owner 2018: "the cave light is fixed now, one light" - the Bifrost lights, Glow_Torso, Glow_waist and
// SNDKratos hung on Kratos' joints fought between his drawn and his game body): an owner WITHOUT a skeleton - lights,
// emitters, sounds - that reads a Kratos joint through its link gets the drawn joint: answer x K_j, K_j = the joint's game
// world^-1 x its drawn world of the last hero copy (GoWR draws the arms too at draw time only, so every changed joint
// counts, not 2018's root alone; a hidden head / neck joint takes the body's turn only - never the collapse). A skinned
// owner (the axe, the shield, Mimir, the Blades, carried items) keeps the game's answer: its drawing is Correct()'s job.
// Double-buffered (2018 D-229i: a read that missed the newest pass blinked a light for a frame). gowrvr.ini
// drawn_joint_links 0 = off
struct LinkK {
    Mat4 K[kMaxJ];
    // GoWR 2026-11-29 (the Blades' chain): the drawn joint itself (world) and whether the mod drew it elsewhere than the
    // game - the chain sim's pins on the drawn hand are answered with it (game now x K would carry the game's own move since
    // that copy: in the owner's light attacks the rope's start sat 0.41 m (median) from the drawn hand)
    Mat4 D[kMaxJ];
    uint8_t changed[kMaxJ];
    int n = 0;
    ULONGLONG at = 0;
    int bladeJ[2] = {};        // GoW 2018 D-074: the Blade points (JORightBladeWeapon1, JOLeftBladeWeapon1; 0 = none) ...
    V3 bladeG[2] = {};         // ... where the GAME has them (the fire pieces are placed from those)
    V3 wristG[2] = {};         // the GAME's wrists [0 left, 1 right] (the Blades' chain: which hand a rope starts at)
    bool haveWrist[2] = {};
    // GoWR 2026-11-30 (Atreus' block shield, fp/atreusshield.h): each arm's motion-control weight this copy, the wrists /
    // lower arms, and his right-arm frames the shield's rings hang on (Atreus00 1116 / 1112; -1 none)
    float armW[2] = {};
    int wristJ[2] = {-1, -1}, lowerJ[2] = {-1, -1}, ringJ[2] = {-1, -1};
};
LinkK g_linkK[2];
std::atomic<int> g_linkKCur{0};
void PublishLinkK(const HeroPub& pub, const Rig& r, const DrawPlan& plan) {
    const int idx = 1 - g_linkKCur.load();
    LinkK& L = g_linkK[idx];
    const int n = pub.count;
    for (int j = 0; j < n; ++j) {
        const Mat4 G = Mul(pub.orig[j], pub.root);
        const Mat4 D = Mul(j > 0 && r.headJ[j] ? pub.orig[j] : pub.drawn[j], pub.rootD);
        L.K[j] = Mul(AffineInverse(G), D);
        L.D[j] = D;
        L.changed[j] = pub.changed[j];
    }
    for (int b = 0; b < 2; ++b) {
        const int j = r.weapon[2 + b];
        L.bladeJ[b] = j > 0 && j < n ? j : 0;
        if (L.bladeJ[b] > 0) L.bladeG[b] = Pos(Mul(pub.orig[j], pub.root));
    }
    for (int s = 0; s < 2; ++s) {
        const int w = r.wrist[s];
        L.haveWrist[s] = w > 0 && w < n;
        if (L.haveWrist[s]) L.wristG[s] = Pos(Mul(pub.orig[w], pub.root));
        L.wristJ[s] = L.haveWrist[s] ? w : -1;
        L.lowerJ[s] = r.lower[s] > 0 && r.lower[s] < n ? r.lower[s] : -1;
        L.armW[s] = plan.arm[s] && r.armOk[s] ? fminf(fmaxf(plan.armW, 0.f), 1.f) : 0.f;
    }
    {   // (the rings' right-arm frames, by their hashes - once per rig)
        static uint8_t* sk = nullptr;
        static int ring[2] = {-1, -1};
        if (sk != r.skel) {
            sk = r.skel;
            ring[0] = ring[1] = -1;
            const uint64_t* hh = r.skel ? *(const uint64_t**)(r.skel + 0x70) : nullptr;
            for (int j = 1; hh && j < n; ++j) {
                if (hh[j] == atreusshield::kRightArmFrame) ring[0] = j;
                if (hh[j] == atreusshield::kRightWristFrame) ring[1] = j;
            }
        }
        L.ringJ[0] = ring[0];
        L.ringJ[1] = ring[1];
    }
    L.n = n;
    L.at = GetTickCount64();
    g_linkKCur = idx;
}
// GoWR 2026-11-30 12:41 (fp/arrowflight.h): an arrow's root (the game's world, its copy's joint 0) from the game's world of
// the joint it hangs on (the last hero copy's: D x K^-1; joint < 0 = his root joint); < 0 = not known
float ArrowOffJoint(const int64_t* inst, int joint) {
    const LinkK& L = g_linkK[g_linkKCur.load()];
    const int jj = joint < 0 ? 0 : joint;
    if (!L.at || GetTickCount64() - L.at > 150 || jj >= L.n) return -1.f;
    const Mat4 Jg = Mul(L.D[jj], AffineInverse(L.K[jj]));
    float off = -1.f;
    __try {
        const float* w = (const float*)inst[3];
        if (w) off = Len(Pos(Load(w)) - Pos(Jg));
    } __except (EXCEPTION_EXECUTE_HANDLER) { off = -1.f; }
    return std::isfinite(off) ? off : -1.f;
}
// the shot diagnostic (PORT_STATUS handoff item 5: does the flying arrow stay on his joint?): every Arrow00 copy in the 1.5 s
// after each of the session's first 8 releases (input/archery.h: the shot or the arrow let go), at most 12 lines a release -
// on him or not, its joint, how far from it and from the drawn right (bow) wrist, the mod's arrow or not, the decision
SRWLOCK g_shotDiagLock = SRWLOCK_INIT;
void ArrowShotDiag(const int64_t* inst, uint8_t* obj, bool linked, int joint, float off, int decision) {
    int st = 0;
    double since = -1.0;
    float relPull = 0.f;
    input::ArcheryVisual(&st, &since, &relPull);
    if (since < 0.0 || since > 1500.0) return;
    const double relAt = (double)GetTickCount64() - since;  // (= the release's own tick: one id per release)
    static double shotAt = -1.0;
    static int shots = 0, lines = 0;
    static bool dry = false;
    AcquireSRWLockExclusive(&g_shotDiagLock);
    if (relAt != shotAt) {
        shotAt = relAt;
        // (GoWR 2026-11-30 14:00: the owner's 13:57 log spent all 8 on bare-string releases - only real shots count now)
        dry = st == 7;
        if (!dry) ++shots;
        lines = 0;
    }
    const bool log = !dry && shots <= 8 && lines < 12;
    if (log) ++lines;
    const int n = shots;
    ReleaseSRWLockExclusive(&g_shotDiagLock);
    if (!log) return;
    const LinkK& L = g_linkK[g_linkKCur.load()];
    float toBow = -1.f;
    __try {
        const float* w = (const float*)inst[3];
        const int rw = L.wristJ[1];
        if (w && rw > 0 && rw < L.n && L.at && GetTickCount64() - L.at < 150) toBow = Len(Pos(Load(w)) - Pos(L.D[rw]));
    } __except (EXCEPTION_EXECUTE_HANDLER) { toBow = -1.f; }
    Log("fp: shot diag - release %d +%.0f ms (archery state %d, let go at %.0f %% of a full draw): arrow %p %s, joint %d, %.2f m "
        "from it (the game's), %.2f m from the drawn right wrist, %s - %s", n, since, st,
        100.f * relPull / fmaxf(BowParams().maxPull, 0.05f), (void*)obj, linked ? "on him" : "NOT on him", joint, off, toBow,
        obj == g_arrowObj.load() ? "the mod's arrow" : "not the mod's arrow", arrowflight::Name(decision));
}
// GoWR owner 2026-11-30 ("the 'magic force' shield isnt tracked based off his left hand motion controlled ... two parts of
// that shield magic force and they both like are orineted wrong"): where a part of Atreus' block shield is drawn - fp/
// atreusshield.h has the rules and the evidence. obj: the part's object (its skeleton root hash rootHash), hanging on his
// joint `joint`; G: its place as the game has it (world). False = not a shield part / not now. Any thread (the pose copies,
// the effects' link reads). gowrvr.ini atreus_shield_hand 0 = off, shield_tilt / shield_fwd
const atreusshield::Params& ShieldParams() {
    static const atreusshield::Params p = [] {
        atreusshield::Params q;
        q.tiltDeg = config::GetFloat("shield_tilt", q.tiltDeg);
        q.fwd = config::GetFloat("shield_fwd", q.fwd);
        return q;
    }();
    return p;
}
std::atomic<uint32_t> g_shPart{0}, g_shRing{0}, g_shBody{0}, g_shLinks{0};
bool AtreusShieldPlace(uint64_t rootHash, int joint, const Mat4& G, Mat4* D, bool* onHand = nullptr) {
    static const bool on = config::GetFloat("atreus_shield_hand", 1.f) > 0.5f;
    const int kind = atreusshield::KindOf(rootHash);
    if (!on || kind == atreusshield::kNone || PlayerIsKratos() || !Finite(G)) return false;
    const LinkK& L = g_linkK[g_linkKCur.load()];
    if (!L.at || GetTickCount64() - L.at > 150 || joint < 0 || joint >= L.n) return false;
    const bool controlled = L.armW[0] >= 0.999f;
    if (onHand) *onHand = false;
    if (controlled && kind == atreusshield::kRing) {
        const int side = joint == L.ringJ[0] ? 0 : joint == L.ringJ[1] ? 1 : -1;
        const int jl = side == 0 ? L.lowerJ[0] : side == 1 ? L.wristJ[0] : -1;
        if (jl > 0 && jl < L.n) {
            const Mat4 Jg = Mul(L.D[joint], AffineInverse(L.K[joint]));
            *D = atreusshield::PlaceRing(G, Jg, L.D[jl]);
            if (Finite(*D)) {
                ++g_shRing;
                if (onHand) *onHand = true;
                return true;
            }
        }
    } else if (controlled && kind == atreusshield::kShieldPart && L.wristJ[0] > 0) {
        const Mat4 Jg = Mul(L.D[joint], AffineInverse(L.K[joint]));
        *D = atreusshield::PlacePart(G, Jg, L.D[L.wristJ[0]], ShieldParams());
        if (Finite(*D)) {
            ++g_shPart;
            if (onHand) *onHand = true;
            return true;
        }
    }
    // the arm not on the controller (or no frame): the game's place x the drawn body - the mesh and its effects together
    *D = Mul(G, L.K[joint]);
    ++g_shBody;
    return Finite(*D);
}
// GoWR owner 2026-11-30 14:00 ("the shield part thats on my hand is missing particles of magic around it and the pulse inside
// it, those are not motion controlled and they just stay put where my body is, make them be on the motion controlled left hand
// as well"). STATIC (add_atreusshared00.wad): the disc's own prototype goProtoatreus_shield carries its particle emitters -
// PEM_emit_atreus_shield_dots / _dots_linger / _dots_inner / _ring_distortion / _ring_burst (the dots round it, the ring pulse
// in it). They take the disc's GAME world, which the mod left the game's: the disc has a skeleton, and HeroLinkFix leaves an
// owner with a skeleton as the game has it (its drawn copy is moved by Correct instead). The owner's 13:57 log: no other effect
// read his shield joints 2 / 73 during the blocks. Now the disc's OWN link read - FUN_14060e870 for its link to his zeroJoint
// (FUN_1405f2df0(obj + 0x60): its world = its SCR local x that answer) - is answered with the drawn shield frame
// (AtreusShieldPlace on the parent joint's world): the game itself has the disc on the drawn left hand, with everything that
// takes its world - the emitters, the pulse - one frame behind the drawn hand (the last hero copy's wrist, carried by the
// body's own motion since). Then (ShieldRedirected): effects hung on the disc's joints need no carrying (AtreusShieldLinkSeh),
// and Correct places the drawn copy from the disc's GAME place (its local x the joint's game world, not the answered one) on
// this frame's drawn hand. gowrvr.ini atreus_shield_game 0 = the disc's game place as before
struct ShRedir { std::atomic<uint8_t*> obj{nullptr}; std::atomic<ULONGLONG> at{0}; };
ShRedir g_shRedir[8];
std::atomic<uint32_t> g_shOwn{0};
void ShieldRedirNote(uint8_t* obj) {
    const ULONGLONG now = GetTickCount64();
    for (ShRedir& r : g_shRedir)
        if (r.obj.load(std::memory_order_relaxed) == obj) { r.at.store(now, std::memory_order_relaxed); return; }
    int oldest = 0;
    for (int i = 1; i < 8; ++i)
        if (g_shRedir[i].at.load(std::memory_order_relaxed) < g_shRedir[oldest].at.load(std::memory_order_relaxed)) oldest = i;
    g_shRedir[oldest].obj.store(obj, std::memory_order_relaxed);
    g_shRedir[oldest].at.store(now, std::memory_order_relaxed);
}
bool ShieldRedirected(const uint8_t* obj) {
    const ULONGLONG now = GetTickCount64();
    for (const ShRedir& r : g_shRedir)
        if (r.obj.load(std::memory_order_relaxed) == obj) return now - r.at.load(std::memory_order_relaxed) < 200;
    return false;
}
// LinkFixSeh: an effect hung on a joint of a shield part (its link's parent): the read carried with that part (answer x the
// part's game root^-1 x its drawn root). The part's game root by the same joint getter the read used (flag)
bool PtrReadable(const void* p, size_t n);  // (below)
bool AtreusShieldLinkSeh(uint8_t* parent, uint8_t* psk, float* out, char flag) {
    using PFN_JointWorld = float*(__fastcall*)(uint8_t* skel, float* out, short joint);
    // (every effect read in the world comes here: first one compare - the part hangs on the player object of the last hero
    // copy - so only the player's own items pay for the checks below)
    uint8_t* heroObj = g_cullObj[0].load(std::memory_order_relaxed);
    if (PlayerIsKratos() || !parent || !psk || !heroObj || *(uint8_t**)(parent + 0x140) != heroObj) return false;
    if (!PtrReadable(psk + 0x70, 0x50)) return false;
    const short n = *(short*)(psk + 0xba);
    if (n <= 0 || n > 64) return false;
    const uint64_t* hh = *(const uint64_t**)(psk + 0x70);
    if (!hh || !PtrReadable(hh, 8)) return false;
    const uint64_t h = hh[0];
    if (atreusshield::KindOf(h) == atreusshield::kNone) return false;
    // (GoWR 2026-11-30 14:00: the part's game world is already the drawn place - its own link read answered so: the effect
    // reads it there)
    if (ShieldRedirected(parent)) { ++g_shLinks; return true; }
    const int hj = *(short*)(parent + 0x14c);
    alignas(16) float g0[16];
    ((PFN_JointWorld)GameVa(flag ? 0x140601220ull : 0x140601bc0ull))(psk, g0, 0);
    const Mat4 G = Load(g0);
    Mat4 D;
    if (!AtreusShieldPlace(h, hj, G, &D)) return false;
    const Mat4 M = Mul(Mul(Load(out), AffineInverse(G)), D);
    if (!Finite(M)) return false;
    Store(out, M);
    ++g_shLinks;
    return true;
}
// (above, 14:00) a shield part's OWN link read - the owner a shield part (its skeleton's root hash), its parent the player's
// joint j: the answer (that joint's world) replaced by the part's drawn place relative to it - AtreusShieldPlace with the
// joint's world as G (the part's world = its local x the answer = its drawn place: PlacePart's G x GameFrame^-1 x the drawn
// shield frame carries the local through)
bool AtreusShieldOwnLinkSeh(uint8_t* link, float* out, int j) {
    static const bool on = config::GetFloat("atreus_shield_game", 1.f) > 0.5f;
    if (!on || j < 0 || PlayerIsKratos()) return false;
    uint8_t* owner = link - 0xa0;
    uint8_t* osk = *(uint8_t**)(owner + 0x1b0);
    if (!osk || (uintptr_t)osk < 0x10000 || (uintptr_t)osk >= 0x800000000000ull || !PtrReadable(osk + 0x70, 0x50)) return false;
    const short n = *(short*)(osk + 0xba);
    if (n <= 0 || n > 64) return false;
    const uint64_t* hh = *(const uint64_t**)(osk + 0x70);
    if (!hh || !PtrReadable(hh, 8) || atreusshield::KindOf(hh[0]) != atreusshield::kShieldPart) return false;
    Mat4 D;
    bool onHand = false;
    if (!AtreusShieldPlace(hh[0], j, Load(out), &D, &onHand) || !Finite(D)) return false;
    Store(out, D);
    ShieldRedirNote(owner);
    static std::atomic<uint64_t> told[4];
    for (auto& t : told) {
        uint64_t v = t.load(std::memory_order_relaxed);
        if (v == hh[0]) break;
        if (!v && t.compare_exchange_strong(v, hh[0])) {
            Log("fp: Atreus' block shield part %016llx - its OWN place answered %s (its emitters / pulse go with it; "
                "atreus_shield_game)", (unsigned long long)hh[0], onHand ? "on the drawn left hand" : "with the drawn body");
            break;
        }
    }
    ++g_shOwn;
    return true;
}
// GoWR owner 2026-11-30 12:41 ("fire / magic shaders coming out of Atreus" while he blocks - hide them in first person, keep
// the disc): the block's magic (the wisps, the arm / hand rings, the parry, the break, the end) is not spawned while Atreus is
// played in first person; the disc (goatreus_shield) is. The spawner FUN_140d05150 returns as it does itself for an effect
// it cannot find (fp/atreusshield.h HiddenFx: the decompile, the names and their hashes). Each hidden effect logged once, a
// line every 10 s while any is hidden. gowrvr.ini atreus_shield_fx 1 = the game's effects as before
constexpr HookSite kEffectSpawn{"EffectSpawn", 0x140d05150, 5,
                                {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0xac}};
// (h = {effect record, owner, out: the spawned effect}; the record's other arguments passed through as they came)
using PFN_EffectSpawn = void(__fastcall*)(int64_t* h, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                                          uint64_t a7);
PFN_EffectSpawn o_EffectSpawn = nullptr;
std::atomic<uint32_t> g_fxHidden[atreusshield::kFxHiddenCount];
std::atomic<uint32_t> g_fxHiddenSince{0}, g_fxDiscSince{0};
std::atomic<ULONGLONG> g_fxLineAt{0};
uint64_t EffectNameSeh(const int64_t* h) {
    __try {
        const uint8_t* rec = h ? (const uint8_t*)h[0] : nullptr;
        return rec ? *(const uint64_t*)(rec + 0x28) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void __fastcall hk_EffectSpawn(int64_t* h, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7) {
    static const bool show = config::GetFloat("atreus_shield_fx", 0.f) > 0.5f;
    if (!show && FpMode() == 1 && !PlayerIsKratos()) {
        const uint64_t nh = EffectNameSeh(h);
        const int k = atreusshield::HiddenFx(nh);
        if (nh == atreusshield::kFxDisc) g_fxDiscSince.fetch_add(1, std::memory_order_relaxed);
        if (k >= 0) {
            if (g_fxHidden[k].fetch_add(1, std::memory_order_relaxed) == 0)
                Log("drawbody: Atreus' block effect %s (%016llx) NOT spawned - first person (atreus_shield_fx 0; the disc "
                    "goatreus_shield stays)", atreusshield::kFxHiddenName[k], (unsigned long long)nh);
            g_fxHiddenSince.fetch_add(1, std::memory_order_relaxed);
            const ULONGLONG t = GetTickCount64();
            ULONGLONG last = g_fxLineAt.load(std::memory_order_relaxed);
            if (t - last > 10000 && g_fxLineAt.compare_exchange_strong(last, t)) {  // (one thread writes the line)
                Log("drawbody: Atreus' block effects not spawned in first person, since the last line: %u (the disc spawned %u "
                    "times); this session: wisps %u, arm ring %u, hand ring %u, parry %u, break %u, end %u",
                    g_fxHiddenSince.exchange(0), g_fxDiscSince.exchange(0), g_fxHidden[0].load(), g_fxHidden[1].load(),
                    g_fxHidden[2].load(), g_fxHidden[3].load(), g_fxHidden[4].load(), g_fxHidden[5].load());
            }
            return;
        }
    }
    o_EffectSpawn(h, a2, a3, a4, a5, a6, a7);
}
// GoWR owner 2026-10-26 (the shield's "outer bit" still opening while its skinned piece is folded): what hangs on the
// shield's joints through a link - a rigid piece, an effect, a light: owners without a skeleton, as the axe's effect
// links (D-165) - read the GAME's shield: its joints open in the fist attacks, and away from the drawn shield whenever the
// left arm is motion controlled. Such a read is carried onto the drawn shield (answer x game root^-1 x drawn root) and,
// while the fold holds the shield, given the joint's folded place. Each owner moved is logged once; the 10 s link line
// counts them. gowrvr.ini shield_links 0 = off
// GoWR 2026-11-29 (the owner's 02:08 log: 4 "CRASH (first-chance)" lines at mod+0x98c55 - the crash logger's budget for
// the mod - and 4 at mod+0x95a65 in the 00:50 one; dumpbin: HeroLinkFix's read of *(short*)(osk + 0xba), osk = a link
// owner's +0x1b0 - for owners of another layout a non-pointer, e.g. 0x10220c1c0 / 0x8a20c5c0, inside the range check;
// LinkFixSeh's __try caught them): a read guard that faults never - the page holding [p, p + n) committed and readable
// (VirtualQuery, cached per 4 KB page for ~1 s: 256 entries, one atomic word each = page | readable | valid | time)
std::atomic<uint64_t> g_pageOk[256];
std::atomic<uint32_t> g_pageMiss{0}, g_pageBad{0};
bool PageReadable(uintptr_t page) {
    const uint64_t now = GetTickCount64() >> 10;  // (~1 s ticks)
    std::atomic<uint64_t>& e = g_pageOk[(page >> 12) & 255];
    const uint64_t v = e.load(std::memory_order_relaxed);
    if ((v & 2) && (v >> 12) == (page >> 12) && ((v >> 2) & 1023) == (now & 1023)) return (v & 1) != 0;
    ++g_pageMiss;
    MEMORY_BASIC_INFORMATION mi{};
    bool ok = VirtualQuery((const void*)page, &mi, sizeof(mi)) == sizeof(mi) && mi.State == MEM_COMMIT &&
              !(mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
              (mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                             PAGE_EXECUTE_WRITECOPY)) != 0;
    if (!ok) ++g_pageBad;
    e.store((page & ~(uintptr_t)0xfff) | ((now & 1023) << 2) | 2 | (ok ? 1 : 0), std::memory_order_relaxed);
    return ok;
}
bool PtrReadable(const void* p, size_t n) {
    const uintptr_t a = (uintptr_t)p;
    if (a < 0x10000 || a >= 0x7fffffff0000ull || n == 0) return false;
    const uintptr_t first = a & ~(uintptr_t)0xfff, last = (a + n - 1) & ~(uintptr_t)0xfff;
    return PageReadable(first) && (last == first || PageReadable(last));
}
std::atomic<uint32_t> g_slMoved{0}, g_slFolded{0};
bool ShieldLinkFix(uint8_t* link, uint8_t* parent, uint8_t* psk, float* out, int j, char flag) {
    static const bool on = config::GetFloat("shield_links", 1.f) > 0.5f;
    if (!on || j < 0) return false;
    AcquireSRWLockShared(&g_shieldSnapLock);
    const ShieldLinkSnap sn = g_shieldSnap;
    ReleaseSRWLockShared(&g_shieldSnapLock);
    if (!sn.obj || (parent != sn.obj && (!psk || psk != sn.skel)) || j >= sn.n || GetTickCount64() - sn.at > 150) return false;
    uint8_t* owner = link - 0xa0;
    uint8_t* osk = *(uint8_t**)(owner + 0x1b0);
    if (osk && ((uintptr_t)osk < 0x10000 || (uintptr_t)osk >= 0x800000000000ull)) return true;  // (another layout: left)
    if (osk && !PtrReadable(osk + 0xba, 2)) return true;  // (GoWR 2026-11-29: a non-pointer in range - left, no fault)
    if (osk && *(short*)(osk + 0xba) > 0) return true;  // a skinned owner: its own placement (Correct) - left
    alignas(16) float g0[16];
    using PFN_JointWorldS = float*(__fastcall*)(uint8_t* skel, float* out, short joint);
    ((PFN_JointWorldS)GameVa(flag ? 0x140601220ull : 0x140601bc0ull))(sn.skel, g0, 0);
    const Mat4 G = Load(g0), W = Load(out);
    if (Len(Pos(W) - Pos(G)) > 3.f) return true;
    Mat4 M = Mul(Mul(W, AffineInverse(G)), sn.rootD);
    bool folded = false;
    if (sn.w > 0.f && j > 0) {
        for (const FoldPose& p : g_foldPose) {
            if (p.skel != sn.skel || p.n != sn.n || !p.have) continue;
            const Mat4 F = p.parked[j] ? p.abs[j] : Mul(p.rel[j], sn.rootD);
            if (sn.w >= 0.999f) {
                M = F;
            } else {
                M = BlendPose(M, F, sn.w);  // (core/blend.h: rotation slerped, no shrink)
            }
            folded = true;
            break;
        }
    }
    if (!Finite(M)) return true;
    Store(out, M);
    ++(folded ? g_slFolded : g_slMoved);
    static std::atomic<uint8_t*> named[8];
    for (int i = 0; i < 8; ++i) {
        uint8_t* o = named[i].load(std::memory_order_relaxed);
        if (o == owner) break;
        if (!o) {
            uint8_t* expect = nullptr;
            if (named[i].compare_exchange_strong(expect, owner))
                Log("fp: '%s' (%p) reads shield joint %d through its link - put on the drawn %s shield", ObjNameSeh(owner),
                    (void*)owner, j, folded ? "(folded)" : "");
            break;
        }
    }
    return true;
}
std::atomic<uint32_t> g_hlMoved{0}, g_hlSkinned{0}, g_hlStale{0}, g_hlBadPtr{0};
bool BowCarrierAnswer(float* out, int joint, int kind);  // (below: Atreus' bow joints on his body -> the drawn bow)
void HeroLinkFix(uint8_t* link, float* out, int j) {
    static const bool on = config::GetFloat("drawn_joint_links", 1.f) > 0.5f;
    if (!on || j < 0) return;
    if (BowCarrierAnswer(out, j, 0)) return;  // GoWR 2026-11-29: an effect on the joint his bow hangs on: the drawn bow
    uint8_t* owner = link - 0xa0;
    // (an owner of another layout: its +0x1b0 is no pointer - owner log 2026-10-23: first-chance faults reading
    // 0xffffffffffffffff here, caught by LinkFixSeh - left as the game has it)
    uint8_t* osk = *(uint8_t**)(owner + 0x1b0);
    if (osk && ((uintptr_t)osk < 0x10000 || (uintptr_t)osk >= 0x800000000000ull)) return;
    // GoWR 2026-11-29: owners of another layout whose +0x1b0 is a number inside the range above (owner logs: 0x10220c1c0,
    // 0x8a20c5c0) - the read below faulted (caught, but one first-chance exception each); now checked first
    if (osk && !PtrReadable(osk + 0xba, 2)) { ++g_hlBadPtr; return; }
    if (osk && *(short*)(osk + 0xba) > 0) { ++g_hlSkinned; return; }
    const LinkK& L = g_linkK[g_linkKCur.load()];
    if (!L.at || GetTickCount64() - L.at > 150 || j >= L.n) { ++g_hlStale; return; }
    const Mat4 M = Mul(Load(out), L.K[j]);
    if (!Finite(M)) return;
    Store(out, M);
    ++g_hlMoved;
    static std::atomic<uint8_t*> named[12];  // each reader once (2018 D-229c)
    for (int i = 0; i < 12; ++i) {
        uint8_t* o = named[i].load(std::memory_order_relaxed);
        if (o == owner) return;
        if (!o) {
            uint8_t* expect = nullptr;
            if (named[i].compare_exchange_strong(expect, owner))
                Log("fp: '%s' (%p) read Kratos joint %d on the game's body - given the drawn joint (2018 D-229j)",
                    ObjNameSeh(owner), (void*)owner, j);
            return;
        }
    }
}

// ---- diagnostic `fxcensus [s]` (GoWR owner VR: "effects are not on the axe while attacking"; the link hook below saw no
// read of the axe / Kratos in F1): for s seconds every read of a joint of Kratos' or the axe's skeleton - through the
// link function FUN_14060e870 (by link type) or straight through the joint getters FUN_140601bc0 / FUN_140601220
// (skeleton, out, joint) - counted by caller and logged at the end, with the reading object's name for links. Any
// mode (third person too). Read-only. The skeletons are taken from the pose copies (the player Kratos; the 81-joint axe)
std::atomic<uint8_t*> g_heroSkelC{nullptr}, g_axeSkelC{nullptr};
std::atomic<ULONGLONG> g_fxCensusUntil{0};
struct FxCall { uintptr_t caller; uint8_t* owner; int kind, type, joint; uint32_t n; };
constexpr int kFxCalls = 96;
FxCall g_fxCalls[kFxCalls];
int g_nFxCalls = 0;
SRWLOCK g_fxLock = SRWLOCK_INIT;
bool FxCensusOn() {
    const ULONGLONG u = g_fxCensusUntil.load(std::memory_order_relaxed);
    return u && GetTickCount64() < u;
}
// kind: 0 Kratos, 1 the axe; type: 2 / 3 / 4 = a link of that type, 10 = FUN_140601bc0, 11 = FUN_140601220
void FxNote(uintptr_t caller, uint8_t* owner, int kind, int type, int joint) {
    const uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
    caller = caller - base + 0x140000000ull;
    AcquireSRWLockExclusive(&g_fxLock);
    int i = 0;
    for (; i < g_nFxCalls; ++i)
        if (g_fxCalls[i].caller == caller && g_fxCalls[i].kind == kind && g_fxCalls[i].type == type) break;
    if (i == g_nFxCalls && g_nFxCalls < kFxCalls) g_fxCalls[g_nFxCalls++] = {caller, owner, kind, type, joint, 0};
    if (i < g_nFxCalls) ++g_fxCalls[i].n;
    ReleaseSRWLockExclusive(&g_fxLock);
}
void FxCensusReport() {
    AcquireSRWLockExclusive(&g_fxLock);
    FxCall c[kFxCalls];
    const int n = g_nFxCalls;
    memcpy(c, g_fxCalls, sizeof(FxCall) * (size_t)n);
    g_nFxCalls = 0;
    ReleaseSRWLockExclusive(&g_fxLock);
    for (int a = 0; a < n; ++a)  // by count
        for (int b = a + 1; b < n; ++b)
            if (c[b].n > c[a].n) std::swap(c[a], c[b]);
    Log("fxcensus: %d callers read a joint of Kratos / the axe (link type 2-4 = FUN_14060e870, 10 = FUN_140601bc0, 11 = "
        "FUN_140601220):", n);
    for (int i = 0; i < n && i < 48; ++i)
        Log("fxcensus:   %s type %d caller %llx - %u reads (e.g. joint %d%s%s)", c[i].kind ? "axe" : "Kratos", c[i].type,
            (unsigned long long)c[i].caller, c[i].n, c[i].joint, c[i].owner ? ", object " : "",
            c[i].owner ? ObjNameSeh(c[i].owner) : "");
}
// the joint getters (skeleton, out, joint): census only
using PFN_JointWorld = float*(__fastcall*)(uint8_t* skel, float* out, short joint);
PFN_JointWorld o_JointWorldA = nullptr, o_JointWorldB = nullptr;
constexpr HookSite kJointWorldA{"JointWorld", 0x140601bc0, 11,
    {0x40, 0x53, 0x56, 0x57, 0x48, 0x81, 0xec, 0x40, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x05, 0x66, 0x7c}};
constexpr HookSite kJointWorldB{"JointWorldB", 0x140601220, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x20, 0x55, 0x56, 0x57, 0x48, 0x83, 0xec, 0x70, 0x41, 0x0f, 0xb7, 0xe8}};
// GoW 2018 D-229j (readers of Kratos' joints get the DRAWN joint) for the joint getters (GoWR owner 2026-10-22: "the
// axe effects don't follow the axe in first person motion controls like they do in gow 2018"): `fxcensus` during F1
// attacks (2026-10-22) - nothing reads the axe's own joints but its links (already moved, below) and physics; the one
// steady reader of the hand's weapon points is the game's object joint getter FUN_14058b490 (0x14058b4c1, attachment
// code: ~4 reads a frame of JOMeleeWeapon1 / joint 108 through FUN_140601220), which got the weapon point of the GAME's
// animated hand, not the motion-controlled one. In F1 a read of one of Kratos' weapon points (the rig's JOMeleeWeapon
// joints) from that caller is answered on the drawn hand: answer x K_j (K_j = the joint's game world^-1 x drawn world,
// the table the effect links use). gowrvr.ini drawn_weapon_points 0 = the game's answer
std::atomic<uint32_t> g_wpMoved{0};
// GoWR owner 2026-11-29 ("the effects on bow while doing light attacks dont follow the motion controlled bow, yk like axe,
// and im not sure if the light attacks actually attack where i hit (you know like spear and axe)"): the game keeps
// Atreus' bow in his LEFT hand - the items line "77 joints 010da1e7253dbb39 on joint 1089 (left hand)" =
// JOBowHolster1_JOLeftWrist1_0, beside his weapon point JOBowWeapon1 (67: "the game's weapon point reads (joint 67, caller
// 14058b4c1) are answered on the drawn hand") - and the mod draws it in the VR RIGHT hand (bow_hand 1). Whatever read those
// joints - an effect hung on them (HeroLinkFix), the weapon trail's samples (TrailFixSeh) or the attachment code's weapon
// point read (WeaponPointFixSeh) - got the drawn LEFT hand: the arrow hand, not the bow. Now answered on the drawn BOW:
// answer x the game's bow root^-1 x the drawn bow root (the bow's own joints' rule, LinkFixSeh) - for bow_hand 0 too (the
// drawn bow is placed by its learned grip, not by the drawn joint). Counted in the 10 s effect line
std::atomic<int> g_bowCarrierJ{-1}, g_bowWeaponPtJ{-1};
std::atomic<uint32_t> g_bowCarrierMoved[3];  // [0 effect links, 1 trail samples, 2 weapon point reads]
void SetBowWeaponPoint(int j) { g_bowWeaponPtJ = j; }
// GoWR 2026-11-29 crash loading in as Atreus (WER dump GoWR.exe.5968.dmp: main thread stack exhausted, ~13 frames game /
// mod repeated ~980 times): the bow's root hangs on the very joint this rule watches (1089), so the read of the game's bow
// root below went getter -> link FUN_14060e870 -> hk_LinkWorld -> HeroLinkFix -> BowCarrierAnswer -> here again, without
// end. While the mod reads the game's own answer here, its joint / link hooks pass the game's answer through (thread_local)
thread_local int t_modGameRead = 0;
// GoWR owner 2026-11-30 (the bow's charge glow / sparks stayed on the body - fp/bowroot.h): G is the game's bow root
// transform computed FRESH - FUN_14058b590(bow), the very recipe the skeleton's root cache FUN_140600930 uses when dirty, with
// the bow's own link read passed through as the game's (t_modGameRead). The joint getter FUN_140601220(skel, 0) used before
// returns that cache, which the game's own reads refill while this fix runs - then it held the DRAWN root and this move
// was W x D^-1 x D = W (nothing moved: the type-3 reads of the bow's place gave the game's bow)
using PFN_ObjRoot = float*(__fastcall*)(uint8_t* obj, float* out);
constexpr uint64_t kObjRootVa = 0x14058b590;  // FUN_14058b590: an object's root transform (type-3 link / skeleton root)
std::atomic<uint32_t> g_bowRootFresh{0}, g_bowRootCacheDrawn{0};  // (10 s: fresh root reads / the cache held the drawn bow)
bool BowCarrierMoveSeh(float* out, const Mat4& D) {
    __try {
        uint8_t* bowObj = g_bowObj.load(std::memory_order_relaxed);
        uint8_t* bowSk = bowObj ? *(uint8_t**)(bowObj + 0x1b0) : nullptr;
        if (!bowSk) return false;
        alignas(16) float g0[16];
        ++t_modGameRead;
        __try {
            ((PFN_ObjRoot)GameVa(kObjRootVa))(bowObj, g0);
        } __finally { --t_modGameRead; }
        const Mat4 G = Load(g0), W = Load(out);
        if (!Finite(G) || Len(Pos(W) - Pos(G)) > 1.5f) return false;  // (the bow is not on this joint now)
        const Mat4 M = bowroot::Carry(W, G, D);
        if (!Finite(M)) return false;
        Store(out, M);
        ++g_bowRootFresh;
        // (the evidence: the root cache's slot holding the drawn bow - the case the old read turned into no move)
        if (const float* cache = *(const float**)(bowSk + 0x90)) {
            const int n = *(short*)(bowSk + 0xba);
            if (n == kBowJoints && Len(Pos(Load(cache + (size_t)n * 16)) - Pos(D)) < 0.01f &&
                Len(Pos(D) - Pos(G)) > 0.05f)
                ++g_bowRootCacheDrawn;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool BowCarrierAnswer(float* out, int joint, int kind) {
    if (t_modGameRead || joint < 1 || PlayerIsKratos() || FpMode() != 1) return false;
    if (joint != g_bowCarrierJ.load(std::memory_order_relaxed) && joint != g_bowWeaponPtJ.load(std::memory_order_relaxed))
        return false;
    static const bool on = config::GetFloat("bow_carrier_on_bow", 1.f) > 0.5f;
    Mat4 D;
    if (!on || !BowDrawnAhead(&D, Epoch()) || !BowCarrierMoveSeh(out, D)) return false;
    if (g_bowCarrierMoved[kind].fetch_add(1) == 0) {
        static const char* kKind[3] = {"an effect hung on", "the weapon trail's samples of", "the weapon point read of"};
        Log("fp: %s Atreus' joint %d (his bow's place in the game's left hand) - put on the drawn bow in the VR hand",
            kKind[kind], joint);
    }
    return true;
}
void WeaponPointFixSeh(float* out, int joint) {
    if (BowCarrierAnswer(out, joint, 2)) return;
    __try {
        const LinkK& L = g_linkK[g_linkKCur.load()];
        if (!L.at || GetTickCount64() - L.at > 150 || joint >= L.n) return;
        const Mat4 M = Mul(Load(out), L.K[joint]);
        if (!Finite(M)) return;
        Store(out, M);
        if (g_wpMoved.fetch_add(1) == 0)
            Log("fp: the game's weapon point reads (joint %d, caller 14058b4c1) are answered on the drawn hand (2018 D-229j)",
                joint);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void WeaponPointFix(uint8_t* skel, float* out, int joint, uintptr_t caller) {
    static const bool on = config::GetFloat("drawn_weapon_points", 1.f) > 0.5f;
    static const uintptr_t reader = (uintptr_t)GameVa(0x14058b4c1);
    if (!on || caller != reader || !out || skel != g_heroSkelC.load() || FpMode() != 1 || !IsWeaponPoint(joint)) return;
    WeaponPointFixSeh(out, joint);
}
// GoWR owner 2026-10-26 ("not all effects stay on the axe, while some stay - decompile more"): STATIC - the swing trail
// is not an effect hung on the axe (those read through the links, below, and follow it): SCR_WeaponTrail (vftable
// 0x141e274d0, update slot FUN_140e31830), pickup::PlayWeaponTrailFeature (FUN_140e7eda0) and the fading trails
// (FUN_140a782c0, 8 slots) run FUN_140a788b0 every frame - it reads each trail joint of the WEAPON's skeleton (the weapon
// object +0x1b0, joints found by hash, FUN_140a785f0) through FUN_140601220 (call 0x140a78a9b) and pushes the world
// positions into the trail history (FUN_140bec660: 16 trails x 60 samples; the ribbon is drawn from them). So every
// sample was the GAME's swing. In F1 a read from the trail (0x140a78aa0; its sample callback FUN_140a78d90, 0x140a78df3)
// of a joint of the player's axe is answered on the drawn axe as the effect links are (answer x game axe root^-1 x the
// drawn axe carried to this frame, AxeDrawnAhead); of Kratos' joints (a fist trail) on the drawn joint (K_j). Logged
// once per kind and every 10 s while trails play. gowrvr.ini weapon_trail_drawn 0 = the game's swing
std::atomic<uint32_t> g_trMoved[2], g_trNoAxe{0}, g_trOther{0};
void TrailFixSeh(uint8_t* skel, float* out, int joint) {
    __try {
        int kind = -1;  // 0 Kratos, 1 the axe
        if (skel == g_heroSkelC.load(std::memory_order_relaxed)) {
            kind = 0;
            if (BowCarrierAnswer(out, joint, 1)) return;  // GoWR 2026-11-29: Atreus' bow joints -> the drawn bow
            const LinkK& L = g_linkK[g_linkKCur.load()];
            if (!L.at || GetTickCount64() - L.at > 150 || joint < 0 || joint >= L.n) return;
            const Mat4 M = Mul(Load(out), L.K[joint]);
            if (!Finite(M)) return;
            Store(out, M);
        } else {
            uint8_t* axObj = g_cullObj[1].load(std::memory_order_relaxed);
            uint8_t* axSk = axObj ? *(uint8_t**)(axObj + 0x1b0) : nullptr;
            // GoWR owner 2026-12-09 ("effects caused by weapon stay on weapon"): the Blade of Olympus' trail (its joints 8 ..
            // 15 along the blade) on the drawn sword, as the spear's
            if (CurrentWeapon() == boo::kWeapon && PlayerIsKratos()) {
                uint8_t* bo = g_booObj.load(std::memory_order_relaxed);
                if (skel && bo && skel == *(uint8_t**)(bo + 0x1b0)) {
                    Mat4 D;
                    if (!BooDrawnAhead(&D, Epoch())) { ++g_trNoAxe; return; }
                    alignas(16) float g0[16];
                    o_JointWorldB(skel, g0, 0);
                    const Mat4 G = Load(g0), W = Load(out);
                    if (Len(Pos(W) - Pos(G)) > 3.5f) return;  // (the blade's joints reach 2.4 m from its root)
                    const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
                    if (!Finite(M)) return;
                    Store(out, M);
                    ++g_booTrail;
                    static std::atomic<bool> told{false};
                    if (!told.exchange(true))
                        Log("fp: the Blade of Olympus' trail samples (joint %d) are taken on the drawn sword (SCR_WeaponTrail)", joint);
                    return;
                }
            }
            // GoWR owner 2026-11-28: the spear's trail on the drawn spear (as the axe's, below)
            const bool spearNow = CurrentWeapon() == 3, bowNow = !PlayerIsKratos();  // (the spear / Atreus' bow)
            uint8_t* spObj = (spearNow ? g_spearObj : bowNow ? g_bowObj : g_spearObj).load(std::memory_order_relaxed);
            if (skel && spObj && skel == *(uint8_t**)(spObj + 0x1b0) && (spearNow || bowNow)) {
                Mat4 D;
                if (!(spearNow ? SpearDrawnAhead(&D, Epoch()) : BowDrawnAhead(&D, Epoch()))) { ++g_trNoAxe; return; }
                alignas(16) float g0[16];
                o_JointWorldB(skel, g0, 0);
                const Mat4 G = Load(g0), W = Load(out);
                if (Len(Pos(W) - Pos(G)) > 3.f) return;
                const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
                if (!Finite(M)) return;
                Store(out, M);
                if (g_trMoved[1].fetch_add(1) == 0)
                    Log("fp: the %s's trail samples (joint %d) are taken on the drawn %s (SCR_WeaponTrail)", spearNow ? "spear" : "bow",
                        joint, spearNow ? "spear" : "bow");
                return;
            }
            if (!skel || (skel != g_axeSkelC.load(std::memory_order_relaxed) && skel != axSk)) { ++g_trOther; return; }
            kind = 1;
            Mat4 D;
            int gap = 0;
            if (AxeThrown() || !AxeDrawnAhead(&D, Epoch(), &gap)) { ++g_trNoAxe; return; }
            alignas(16) float g0[16];
            o_JointWorldB(skel, g0, 0);
            const Mat4 G = Load(g0), W = Load(out);
            if (Len(Pos(W) - Pos(G)) > 3.f) return;
            const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
            if (!Finite(M)) return;
            Store(out, M);
        }
        if (g_trMoved[kind].fetch_add(1) == 0)
            Log("fp: the weapon trail's samples of %s joint %d are taken on the drawn %s (SCR_WeaponTrail history, "
                "FUN_140a788b0)", kind ? "axe" : "Kratos", joint, kind ? "axe" : "hand");
        static std::atomic<ULONGLONG> tLog{0};
        const ULONGLONG now = GetTickCount64();
        ULONGLONG t0 = tLog.load();
        if (!t0) tLog = now;
        else if (now - t0 >= 10000 && tLog.compare_exchange_strong(t0, now))
            Log("fp: weapon trail samples, 10 s - on the drawn axe %u, on the drawn hand %u, no drawn axe %u, another weapon %u",
                g_trMoved[1].exchange(0), g_trMoved[0].exchange(0), g_trNoAxe.exchange(0), g_trOther.exchange(0));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// (the two return addresses must follow a call of FUN_140601220 in this build: E8 rel32 just before each - else off)
bool TrailSitesOk() {
    const uintptr_t target = (uintptr_t)GameVa(0x140601220);
    for (uint64_t va : {0x140a78aa0ull, 0x140a78df3ull}) {
        const uint8_t* p = (const uint8_t*)GameVa(va) - 5;
        if (p[0] != 0xe8 || (uintptr_t)(p + 5 + *(const int32_t*)(p + 1)) != target) {
            Log("fp: weapon trail fix OFF - no call of the joint getter before %llx in this build", (unsigned long long)va);
            return false;
        }
    }
    Log("fp: weapon trail fix on (its joint reads at 140a78a9b / 140a78dee checked)");
    return true;
}
void TrailFix(uint8_t* skel, float* out, int joint, uintptr_t caller) {
    static const bool on = config::GetFloat("weapon_trail_drawn", 1.f) > 0.5f && TrailSitesOk();
    static const uintptr_t push = (uintptr_t)GameVa(0x140a78aa0), sample = (uintptr_t)GameVa(0x140a78df3);
    if (!on || (caller != push && caller != sample) || !out || !g_planOn || FpMode() != 1) return;
    TrailFixSeh(skel, out, joint);
}
// GoWR owner 2026-11-02 ("I hit in front of me and the hit is wrong by 45 degrees to the left", "it's like all hits"). 2018 edits the pose the game reads, so all its
// readers follow the VR hand (D-229j on the getters, D-165 on the links); GoWR draws only, so whatever reads the weapon's own joints reads the game's invisible swing,
// which the view's yaw turns (D-066). STATIC: FUN_140601bc0 / FUN_140601220 are the game's joint reads (the render pose copy is not among their callers), used by
// the weapon ray FUN_1409bd7b0, the combat collision update FUN_140d11f20 and, through the link function, the sweep FUN_140d10420. During a held attack a read of the
// held weapon's joints is answered on the drawn weapon: answer x game root^-1 x drawn root, as the trail and the effect links (a link's own read then gives the same
// matrix: its root read comes through here too). Kratos' joints are not touched: the shield and the axe hang on them. gowrvr.ini attack_joints_drawn 0 = off
void AttackJointFixSeh(uint8_t* skel, float* out, int joint, PFN_JointWorld get, uintptr_t caller) {
    __try {
        Mat4 D;
        bool have = false;
        const int w = CurrentWeapon();
        uint8_t* bowObj = g_bowObj.load(std::memory_order_relaxed);
        if (!PlayerIsKratos() && bowObj && skel == *(uint8_t**)(bowObj + 0x1b0)) {
            have = BowDrawnAhead(&D, Epoch());  // GoWR owner 2026-11-28: Atreus' bow melee hits on the drawn bow
        } else if (w == 1) {
            uint8_t* axObj = g_cullObj[1].load(std::memory_order_relaxed);
            uint8_t* axSk = axObj ? *(uint8_t**)(axObj + 0x1b0) : nullptr;
            if (skel != axSk && skel != g_axeSkelC.load(std::memory_order_relaxed)) return;
            int gap = 0;
            have = !AxeThrown() && AxeDrawnAhead(&D, Epoch(), &gap);
        } else if (w == 3 && g_spearObj.load(std::memory_order_relaxed) &&
                   skel == *(uint8_t**)(g_spearObj.load(std::memory_order_relaxed) + 0x1b0)) {
            have = SpearDrawnAhead(&D, Epoch());  // GoWR owner 2026-11-28: the spear's hit reads on the drawn spear
        } else if (w == boo::kWeapon) {
            // GoWR owner 2026-12-09 ("the weapon hit is actually where weapon is hit in space"): the Blade of Olympus' hit
            // reads (the weapon ray, the collision update, the sweep) on the drawn sword
            uint8_t* bo = g_booObj.load(std::memory_order_relaxed);
            if (!bo || skel != *(uint8_t**)(bo + 0x1b0)) return;
            have = BooDrawnAhead(&D, Epoch());
            if (have) ++g_booHitReads;
        } else if (w == 2 || w == 3) {
            if (w == 2 && BladesOutRaw()) return;
            const int slot = w == 2 && skel == g_weaponSkel[1].load(std::memory_order_relaxed) ? 1
                             : skel == g_weaponSkel[2].load(std::memory_order_relaxed)          ? 2
                                                                                                : -1;
            if (slot < 0) return;
            AcquireSRWLockShared(&g_weaponSegLock);
            const WeaponSeg& s = g_weaponSeg[slot];
            have = s.obj && Epoch() - s.epoch <= 3;
            D = s.root;
            ReleaseSRWLockShared(&g_weaponSegLock);
        }
        if (!have) return;
        alignas(16) float g0[16];
        get(skel, g0, 0);
        const Mat4 G = Load(g0), W = Load(out);
        if (Len(Pos(W) - Pos(G)) > 3.f) return;
        const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
        if (!Finite(M)) return;
        Store(out, M);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void AttackJointFix(uint8_t* skel, float* out, int joint, PFN_JointWorld get, uintptr_t caller) {
    if (!HeldAttackOn() || !skel || !out || !g_planOn || FpMode() != 1) return;
    static const bool on = config::GetFloat("attack_joints_drawn", 1.f) > 0.5f;
    static const uintptr_t push = (uintptr_t)GameVa(0x140a78aa0), sample = (uintptr_t)GameVa(0x140a78df3);
    if (!on || caller == push || caller == sample) return;  // (the trail has its own, TrailFix)
    AttackJointFixSeh(skel, out, joint, get, caller);
}
// ---- GoWR owner 2026-11-28 ("the chains dont follow the motion controlled blades, they follow normal character and they
// stretch all over the place during attacks"; CURRENT_STATE 2026-11-28 17:00). The loose chain from the hand to a Blade
// is attachment::tChainedWeapon (GoW 2018 D-069 .. D-073: links goChainLink, simulated in its vfunc_11). STATIC (GoWR,
// vftable 0x141dcd9c0): the update [11] FUN_140977840(this) reads its pins through the joint getters - the holder's
// (Kratos, FUN_140d0a480(this) +8 -> +0x1b0) joints this+0xa1fe / 0xa200 / 0xa208 / 0x138, the chained weapon's (this+8,
// the Blade object, +0x1b0) joint this+0x580 - and the Blade object's own place through its link (FUN_1405f2df0(this+8
// +0x60) -> FUN_14060e870). All of them gave the GAME's pose: the chain ran from the game's hand to the game's Blade while
// the headset showed both elsewhere. Now, in F1 with the Blades, while that update runs (thread_local), a read of Kratos'
// joint j is answered on the drawn joint (answer x K[j], the table the effect links use) and a read of the Blade
// object's skeleton - or its link - on the drawn Blade (answer x K[the Kratos joint it hangs on]): the simulated chain
// runs from the drawn hand to the drawn Blade. (GoW 2018 D-072 shifted the links by (drawn hand - sim hand) at the draw;
// GoWR answers the sim's own reads, so its links, sag and swing are the game's, from the drawn pins.) gowrvr.ini
// blades_chain_drawn 0 = off. 10 s log line "fp: Blades chain sim".
thread_local bool t_inChain = false;
thread_local uint8_t* t_chainBladeSkel = nullptr;
thread_local int t_chainBladeJ = -1;
// GoWR 2026-11-28 evening: the chained weapon's object (its link: object + 0xa0), the rope's pin joints of this update
// (the holder's hand pin this+0xa200, the weapon's end joint this+0x580) and where the mod answered them
thread_local uint8_t* t_chainBladeObj = nullptr;
thread_local int t_chainPinJ = -1, t_chainEndJ = -1;
thread_local bool t_chainHavePin = false, t_chainHaveEnd = false;
thread_local Mat4 t_chainPinW, t_chainEndW;
// GoWR 2026-11-29 (owner: the chains "need to show on the bottom part its two end chain and both chain are wrongly
// positioned"): the rope's real end (the Blade's joint this+0xa202 = 44, the pommel ring - bladerules.h AnswerBladeRead)
// and the drawn Blade of the chain's hand this update answers its Blade's reads with (BladeObjectFix's record: its root,
// game / drawn, at its last pass)
thread_local int t_chainPommelJ = -1, t_chainSide = -1;
thread_local bool t_chainHavePommel = false;
thread_local Mat4 t_chainPommelW;
thread_local bool t_bladeOk = false, t_bladeSame = false, t_bladeG0Have = false;
thread_local Mat4 t_bladeWg, t_bladeWd, t_bladeG0;
thread_local float t_bladeFw = 0.f;
std::atomic<uint32_t> g_chUpd{0}, g_chHero{0}, g_chBlade{0}, g_chLink{0}, g_chStale{0}, g_chOther{0}, g_chMatched{0};
std::atomic<uint32_t> g_chObj{0}, g_chObjOther{0}, g_chHeroAlt{0}, g_chAbs{0};
// the hero OBJECT's own skeleton (object + 0x1b0) - the owner's logs: the chain sim also reads Kratos' joints through a
// second HeroA00 skeleton, 0x780 bytes from the pose copy's ("reads another skeleton ...FD20 vs ...F5A0 (1458 joints,
// root fe57caacf699afe4, joint 110) - left as the game's", 4,000 .. 7,000 reads in 10 s): the holder's reads of its Blade
// point (this+0x138) and HandBladeStatic (this+0xa208, the update compares the Blade's place with it). Those are Kratos'
// joints too and are answered on the drawn body now. Set by hk_PoseCopy for the player Kratos
std::atomic<uint8_t*> g_heroObjSkel{nullptr};
bool IsHeroAltSkelSeh(uint8_t* skel, int n) {
    static thread_local uint8_t* yes = nullptr;
    static thread_local uint8_t* yesHero = nullptr;  // (the pose copy's skeleton it was accepted with)
    if (!skel) return false;
    uint8_t* hs = g_heroSkelC.load(std::memory_order_relaxed);
    if (skel == yes && hs == yesHero) return true;
    __try {
        uint8_t* os = g_heroObjSkel.load(std::memory_order_relaxed);
        const uint64_t* h = *(const uint64_t* const*)(skel + 0x70);
        const bool rig = *(const short*)(skel + 0xba) == n && h && h[0] == kHashRoot;
        const intptr_t gap = hs ? (intptr_t)(skel - hs) : (intptr_t)1 << 40;
        const bool ok = rig && (skel == os || (gap > -0x2000 && gap < 0x2000));
        if (ok) { yes = skel; yesHero = hs; }
        return ok;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// a skeleton the chain sim reads that is neither Kratos nor its Blade - named once each (at most 8)
void ChainOtherNote(uint8_t* skel, int joint) {
    static uint8_t* seen[8] = {};
    static std::atomic<int> nSeen{0};
    const int have = nSeen.load() < 8 ? nSeen.load() : 8;
    for (int i = 0; i < have; ++i)
        if (seen[i] == skel) return;
    const int k = nSeen.fetch_add(1);
    if (k >= 8) return;
    seen[k] = skel;
    const int nj = *(const short*)(skel + 0xba);
    const uint64_t* h = *(const uint64_t**)(skel + 0x70);
    Log("fp: Blades chain sim reads another skeleton %p (%d joints, root %016llx, joint %d; the chain's Blade skeleton %p, "
        "on Kratos joint %d) - left as the game's", (void*)skel, nj, h ? (unsigned long long)h[0] : 0ull, joint,
        (void*)t_chainBladeSkel, t_chainBladeJ);
}
bool ChainAbsPinsOn() {
    static const bool on = config::GetFloat("blades_chain_abs_pins", 1.f) > 0.5f;
    return on;
}
// GoWR 2026-11-29 (owner: "make sure that both ends of the chain go trough the bottom of the blade"): the game's place of
// the joint the visible Blade rides (explosive00 12 - bladebinds kBladeMeshJoint), read with the original getter. The
// rope's end (44) and the hit cast's tip (43) hang under the physics helper 13; answered as the rig's pommel / tip on THIS
// joint they stay on the Blade you see in every state (held, a throw's flight, a Blade the mod leaves the game's)
bool ChainVisJoint(uint8_t* skel, PFN_JointWorld get, Mat4* vis) {
    alignas(16) float w[16];
    if (!get || !skel || *(const short*)(skel + 0xba) <= bladebinds::kBladeMeshJoint) return false;
    if (!get(skel, w, (short)bladebinds::kBladeMeshJoint)) return false;
    *vis = Load(w);
    return Finite(*vis);
}
// how far the GAME's own rope end (44) is from the pommel of its visible Blade (the rig's on 12) - the 10 s line
std::atomic<uint32_t> g_chHelperN{0}, g_chHelperMm{0}, g_chHelperMaxMm{0};
void ChainHelperNote(const Mat4& game44, const Mat4& vis) {
    const float d = Len(Pos(game44) - XformPoint(bladebinds::Pommel(), vis));
    if (!(d < 100.f)) return;
    const uint32_t mm = (uint32_t)lrintf(d * 1000.f);
    ++g_chHelperN;
    g_chHelperMm += mm;
    uint32_t cur = g_chHelperMaxMm.load();
    while (mm > cur && !g_chHelperMaxMm.compare_exchange_weak(cur, mm)) {}
}
void ChainReadFixSeh(uint8_t* skel, float* out, int joint, PFN_JointWorld get) {
    const bool absOn = ChainAbsPinsOn();
    __try {
        if (!skel || !out) return;
        const LinkK& L = g_linkK[g_linkKCur.load()];
        // Kratos (the pose copy's skeleton, or his object's own - IsHeroAltSkelSeh): the drawn joint. GoWR 2026-11-29: a
        // joint the mod drew elsewhere (the motion-controlled arms - the rope's start, the thumb pivot) is answered with the
        // drawn joint itself, any other with the game's answer carried by its change (the body's turn)
        const bool heroMain = skel == g_heroSkelC.load(std::memory_order_relaxed);
        const bool hero = heroMain || (L.n > 0 && IsHeroAltSkelSeh(skel, L.n));
        if (hero) {
            if (!L.at || GetTickCount64() - L.at > 150 || joint < 0 || joint >= L.n) { ++g_chStale; return; }
            const bool abs = absOn && L.changed[joint];
            const Mat4 M = abs ? L.D[joint] : Mul(Load(out), L.K[joint]);
            if (!Finite(M)) return;
            Store(out, M);
            ++g_chHero;
            if (!heroMain) ++g_chHeroAlt;
            if (abs) ++g_chAbs;
            if (joint == t_chainPinJ) { t_chainPinW = M; t_chainHavePin = true; }
            return;
        }
        if (skel == t_chainBladeSkel && t_bladeOk) {
            // the chain's Blade on the drawn Blade (bladerules.h AnswerBladeRead): the pommel (the rope's end) and the tip
            // (the hit cast) the rig's places on it while held; any other joint relative to the game's Blade root now
            if (!t_bladeG0Have) {
                alignas(16) float g0[16];
                if (!get || !get(skel, g0, 0)) return;
                t_bladeG0 = Load(g0);
                t_bladeG0Have = Finite(t_bladeG0);
                if (!t_bladeG0Have) return;
            }
            const V3 pommel = bladebinds::Pommel(), tip = bladebinds::Tip();
            const V3* rig = joint == t_chainPommelJ ? &pommel : joint == t_chainEndJ ? &tip : nullptr;
            // (GoWR 2026-11-29: following, the rig place on the visible Blade's joint 12 - AnswerBladeRead's visGame)
            Mat4 vis;
            const bool haveVis = rig && ChainVisJoint(skel, get, &vis);
            if (haveVis && joint == t_chainPommelJ) ChainHelperNote(Load(out), vis);
            const Mat4 M = blades::AnswerBladeRead(Load(out), t_bladeG0, t_bladeWg, t_bladeWd, t_bladeFw, rig,
                                                   haveVis ? &vis : nullptr);
            if (!Finite(M)) return;
            Store(out, M);
            ++g_chBlade;
            ++(t_bladeSame ? g_chObj : g_chObjOther);
            if (joint == t_chainEndJ) { t_chainEndW = M; t_chainHaveEnd = true; }
            if (joint == t_chainPommelJ) { t_chainPommelW = M; t_chainHavePommel = true; }
            return;
        }
        int j = -1;
        if (skel == t_chainBladeSkel && t_chainBladeJ > 0) j = t_chainBladeJ;
        if (j < 0) {
            ++g_chOther;
            ChainOtherNote(skel, joint);
            return;
        }
        if (!L.at || GetTickCount64() - L.at > 150 || j >= L.n) { ++g_chStale; return; }
        Mat4 M = Mul(Load(out), L.K[j]);
        // GoWR 2026-11-29: no Blade record (a Blade the mod leaves the game's - the twirl): the rope's end / the tip still
        // on the visible Blade - the rig's pommel / tip on its joint 12, carried like the rest (not 43 / 44's own place)
        if (joint == t_chainPommelJ || joint == t_chainEndJ) {
            Mat4 vis;
            if (ChainVisJoint(skel, get, &vis)) {
                if (joint == t_chainPommelJ) ChainHelperNote(Load(out), vis);
                SetPos(M, XformPoint(joint == t_chainPommelJ ? bladebinds::Pommel() : bladebinds::Tip(), Mul(vis, L.K[j])));
            }
        }
        if (!Finite(M)) return;
        Store(out, M);
        ++g_chBlade;
        if (joint == t_chainEndJ) { t_chainEndW = M; t_chainHaveEnd = true; }
        if (joint == t_chainPommelJ) { t_chainPommelW = M; t_chainHavePommel = true; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
float* __fastcall hk_JointWorldA(uint8_t* skel, float* out, short joint) {
    float* r = o_JointWorldA(skel, out, joint);
    if (t_modGameRead) return r;  // (the mod reading the game's own answer: BowCarrierMoveSeh)
    GOWVR_PERF(kJointA);
    if (t_inChain) {  // (the Blades' chain sim: only its own rule)
        ChainReadFixSeh(skel, r, joint, o_JointWorldA);
        return r;
    }
    if (skel && FxCensusOn()) {
        const int kind = skel == g_heroSkelC.load() ? 0 : skel == g_axeSkelC.load() ? 1 : -1;
        if (kind >= 0) FxNote((uintptr_t)_ReturnAddress(), nullptr, kind, 10, joint);
    }
    WeaponPointFix(skel, r, joint, (uintptr_t)_ReturnAddress());
    AttackJointFix(skel, r, joint, o_JointWorldA, (uintptr_t)_ReturnAddress());
    return r;
}
float* __fastcall hk_JointWorldB(uint8_t* skel, float* out, short joint) {
    float* r = o_JointWorldB(skel, out, joint);
    if (t_modGameRead) return r;
    GOWVR_PERF(kJointB);
    if (t_inChain) {
        ChainReadFixSeh(skel, r, joint, o_JointWorldB);
        return r;
    }
    if (skel && FxCensusOn()) {
        const int kind = skel == g_heroSkelC.load() ? 0 : skel == g_axeSkelC.load() ? 1 : -1;
        if (kind >= 0) FxNote((uintptr_t)_ReturnAddress(), nullptr, kind, 11, joint);
    }
    WeaponPointFix(skel, r, joint, (uintptr_t)_ReturnAddress());
    TrailFix(skel, r, joint, (uintptr_t)_ReturnAddress());
    AttackJointFix(skel, r, joint, o_JointWorldB, (uintptr_t)_ReturnAddress());
    return r;
}
// the link census: a link whose parent object's skeleton is Kratos' / the axe's (any type)
void FxLinkNoteSeh(uint8_t* link, uintptr_t caller) {
    __try {
        const int type = *(const int*)(link + 0xa8);
        uint8_t* parent = nullptr;
        if (type == 2 || type == 3) parent = *(uint8_t**)(link + 0xa0);
        else if (type == 4) if (uint8_t* c = *(uint8_t**)(link + 0xc0)) parent = *(uint8_t**)(c + 0x28);
        if (!parent) return;
        uint8_t* psk = *(uint8_t**)(parent + 0x1b0);
        const int kind = psk && psk == g_heroSkelC.load() ? 0 : psk && psk == g_axeSkelC.load() ? 1 : -1;
        if (kind >= 0) FxNote(caller, link - 0xa0, kind, type, *(const int16_t*)(link + 0xac));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- GoW 2018 D-165..D-169 hk_LinkWorld: effects on the axe read the DRAWN axe ------------------------------------
// GoWR owner: "with axe attacks ... the particles I saw were not on the axe (they were on the animation)". STATIC: an
// object's / effect's parent world comes through FUN_14060e870(link, out, flag) - 2018's sub_14058c560, the same
// layout: link +0xa0 parent object, +0xa8 type (2 = a joint), +0xac joint, +0x90 spinlock, +0x98 generation (vs
// DAT_142516b88); type 2 reads the parent skeleton (+0x1b0) through FUN_140601bc0 (flag 0) / FUN_140601220 (flag 1)
// (skeleton, out, joint). The mod draws the axe elsewhere than the game has it (draw time only: its skeleton keeps the
// game's axe), so every effect hung on the axe's joints - 2018: the frost trail goaxe_frost_trail_basic_lvl4 on axe
// joint 2 - read the game's swing. Now in F1 a type-2 read of a joint of the player's axe (on Kratos, not thrown), or
// of Kratos' gem joints, is mapped game axe -> drawn axe: answer x game axe root^-1 (the game's own read of joint 0 at
// that instant) x the drawn axe root of the last frame. gowrvr.ini effect_link_hook 0 = off. Log every 10 s.
// tools/re/hookgen.py 0x14060e870: push rbp; push rbx; push rsi; lea rbp, [rsp - 0x1b0] (12 bytes; rcx / rdx / r8b)
constexpr HookSite kLinkWorld{"LinkWorld", 0x14060e870, 12,
    {0x40, 0x55, 0x53, 0x56, 0x48, 0x8d, 0xac, 0x24, 0x50, 0xfe, 0xff, 0xff, 0x48, 0x81, 0xec, 0xb0}};
using PFN_LinkWorld = float*(__fastcall*)(uint8_t* link, float* out, char flag);
PFN_LinkWorld o_LinkWorld = nullptr;
std::atomic<uint32_t> g_glCalls[2], g_glMoved[2], g_glFar[2], g_glNoAxe[2], g_glType4, g_glAhead;
std::atomic<uint32_t> g_spLinkMoved{0}, g_spLinkNone{0};  // effects on the spear: put on the drawn spear / no drawn spear
// GoWR owner 2026-11-30 14:45 ("decompile and find out what effects show up when you hold the r2 and r1 attacks, and then
// make visualisations to make sure those effects will show up on the bow, cuz right now the effects just turn with my body").
// STATIC (r_atreus00 SCR_PlayFX records; the joints by their rigs' hashes): the R1 charge's goenergychargeup00 / 01,
// gochargeup_lv2_hand, gochargeup_lv3_hand and the runic (R2) charge's gochargeupsonic_1, gochargeuphex_1 / 2 / 3 all hang
// on Arrow00 joint 12 (173052a4a18a8729 - the arrow's TIP, 0.651 m down its shaft); gohex_arrow / _fullyhexed and
// goarrow_shoot_notrail on his JOArrowWeapon1 (66); the sonic shot's gosonic_projectile on Bow00 joint 50 (the string's lower
// end - the bow's own rule below already carries it). The game's clips (decoded): through the aim and the charge (29 frames,
// 0.97 s) JOArrowWeapon1 and his arrow holsters lie on the nocked arrow (0.000 .. 0.002 m). Those reads took the GAME's arrow
// - in the game's hand, turned with the drawn body - while the mod draws the arrow on the VR string. Now, while it does
// (BowVisFrame kArrowSet): an effect read of a joint of his arrow object, or of 66 / 1091 / 1109 with the game's arrow on it
// (within 0.15 m), is carried from the game's arrow onto the drawn one (answer x the game's arrow root^-1 x the drawn arrow
// root). gowrvr.ini bow_arrow_fx 0 = off
std::atomic<uint32_t> g_arrowFxMoved{0}, g_arrowFxFar{0};
// the game's own arrow root, read with the mod's joint / link hooks passing the game's answer through (t_modGameRead), as
// BowCarrierMoveSeh reads the bow's: with the arrow's skeleton stale the game's getter first reads the arrow's own link
// (FUN_14060e870 -> hk_LinkWorld) - without the guard that went back into ArrowFxLinkSeh without end (GoWR owner 2026-11-30
// 15:57: "it crashed when i pulled the string with arrow more than 80%"; GoWR.exe.1560.dmp: 1143 rounds, the main thread's
// stack exhausted; tools/atreustest F)
bool ArrowRootReadSeh(uint8_t* ask, char flag, float* g0) {
    __try {
        ++t_modGameRead;
        __try {
            if (flag) {
                if (o_JointWorldB) o_JointWorldB(ask, g0, 0);
                else ((PFN_JointWorld)GameVa(0x140601220ull))(ask, g0, 0);
            } else {
                if (o_JointWorldA) o_JointWorldA(ask, g0, 0);
                else ((PFN_JointWorld)GameVa(0x140601bc0ull))(ask, g0, 0);
            }
        } __finally { --t_modGameRead; }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ArrowFxLinkSeh(uint8_t* parent, uint8_t* psk, bool onHero, int j, float* out, char flag, uint8_t* owner) {
    static const bool on = config::GetFloat("bow_arrow_fx", 1.f) > 0.5f;
    if (!on) return false;
    uint8_t* arrowObj = g_arrowObj.load(std::memory_order_relaxed);
    if (!arrowObj) return false;
    uint8_t* ask = *(uint8_t**)(arrowObj + 0x1b0);
    if (!ask) return false;
    // (fp/arrowfx.h: 1 a joint of his arrow, 2 his arrow weapon point / an arrow holster - never the arrow's own link)
    const int which = arrowfx::Choose(owner, parent, psk, onHero, j, arrowObj, ask, g_arrowWeaponJ.load(std::memory_order_relaxed),
                                      g_arrowHandJ.load(std::memory_order_relaxed), g_arrowHandRJ.load(std::memory_order_relaxed));
    if (which == arrowfx::kNone) return false;
    Mat4 D;
    if (!ArrowDrawnNow(&D)) return false;  // (the mod draws no arrow now: as the game has it)
    alignas(16) float g0[16];
    if (!ArrowRootReadSeh(ask, flag, g0)) return false;
    const Mat4 G = Unscaled(Load(g0)), W = Load(out);
    if (!Finite(G)) return false;
    if (which == 2 && Len(Pos(W) - Pos(G)) > 0.15f) { ++g_arrowFxFar; return false; }  // (the game's arrow not on that joint)
    const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
    if (!Finite(M)) return false;
    Store(out, M);
    ++g_arrowFxMoved;
    static std::atomic<uint8_t*> named[12];
    for (auto& n : named) {
        uint8_t* o = n.load(std::memory_order_relaxed);
        if (o == owner) break;
        if (!o) {
            uint8_t* expect = nullptr;
            if (n.compare_exchange_strong(expect, owner))
                Log("fp: an effect ('%s', %p) on %s joint %d is put on the drawn arrow (%.2f m from where the game has it)",
                    ObjNameSeh(owner), (void*)owner, which == 1 ? "Atreus' arrow's" : "his", j, Len(Pos(M) - Pos(W)));
            break;
        }
    }
    return true;
}
// (fp/bowroot.h) a type-3 link whose parent is Atreus' bow: the drawn bow's root, while the mod draws the bow (BowDrawnAhead:
// the bow as drawn, Longbow's aim included). Counted: how far the game's answer was from it (0 = the bow's own link was
// already re-answered - BowCarrierMoveSeh's fresh root - before; > 0 = the game's bow, the old body-based glow)
std::atomic<uint32_t> g_brMoved{0}, g_brNoBow{0}, g_brWasDrawn{0};
std::atomic<float> g_brFarMax{0.f};
void BowRootLinkFix(uint8_t* link, float* out) {
    static const bool on = config::GetFloat("bow_root_fx", 1.f) > 0.5f;
    if (!on || PlayerIsKratos()) return;
    uint8_t* parent = *(uint8_t**)(link + 0xa0);
    uint8_t* bowObj = g_bowObj.load(std::memory_order_relaxed);
    if (!parent || parent != bowObj) return;
    Mat4 D;
    if (!BowDrawnAhead(&D, Epoch())) { ++g_brNoBow; return; }
    const Mat4 W = Load(out), M = bowroot::RootLink(D);
    if (!Finite(M)) return;
    const float dist = Len(Pos(W) - Pos(M));
    if (dist < 0.01f) ++g_brWasDrawn;
    float mx = g_brFarMax.load(std::memory_order_relaxed);
    while (dist > mx && !g_brFarMax.compare_exchange_weak(mx, dist)) {}
    Store(out, M);
    ++g_brMoved;
    uint8_t* owner = link - 0xa0;
    static std::atomic<uint8_t*> named[12];
    for (auto& nmd : named) {
        uint8_t* o = nmd.load(std::memory_order_relaxed);
        if (o == owner) break;
        if (!o) {
            uint8_t* expect = nullptr;
            if (nmd.compare_exchange_strong(expect, owner))
                Log("fp: an effect ('%s', %p) on Atreus' bow itself (a type-3 link: the charge's glow / sparks) is put on the "
                    "drawn bow's root (%.2f m from where the game has it)", ObjNameSeh(owner), (void*)owner, dist);
            break;
        }
    }
}
void LinkFixSeh(uint8_t* link, float* out, char flag, uintptr_t caller) {
    __try {
        // GoWR 2026-11-28 evening: in the Blades' chain sim, its Blade object's own place (FUN_1405f2df0(object + 0x60) ->
        // the link object + 0xa0) on the drawn Blade - that object hangs on Kratos WITHOUT a joint (owner log: "its Blade
        // on Kratos joint -1"), so the rule below (a joint of Kratos) never took it
        // GoWR 2026-11-29: the drawn Blade's own record (BladeObjectFix) when there is one - held: its drawn root; thrown:
        // the game's place carried by its correction (bladerules.h AnswerBladeRead)
        if (t_inChain && t_chainBladeObj && link == t_chainBladeObj + 0xa0 && t_bladeOk) {
            const Mat4 W = Load(out);
            const Mat4 M = blades::AnswerBladeRead(W, W, t_bladeWg, t_bladeWd, t_bladeFw, nullptr);
            if (Finite(M)) { Store(out, M); ++g_chLink; }
            return;
        }
        if (t_inChain && t_chainBladeObj && link == t_chainBladeObj + 0xa0 && t_chainBladeJ > 0) {
            const LinkK& L = g_linkK[g_linkKCur.load()];
            if (L.at && GetTickCount64() - L.at <= 150 && t_chainBladeJ < L.n) {
                const Mat4 M = Mul(Load(out), L.K[t_chainBladeJ]);
                if (Finite(M)) { Store(out, M); ++g_chLink; }
            }
            return;
        }
        const int type = *(const int*)(link + 0xa8);
        if (type == 4) {  // (counted: the component kind; not moved)
            if (uint8_t* c = *(uint8_t**)(link + 0xc0); c && *(uint8_t**)(c + 0x28) == g_cullObj[1].load(std::memory_order_relaxed))
                ++g_glType4;
            return;
        }
        // GoWR owner 2026-11-30 ("during the charges, its like particles or like magic effects around the bow" - "body based rn
        // and not on the bow"): a type-3 link on Atreus' bow (an effect played with no joint: the charge's gobowtrail_sparks,
        // its PEM_emit_Bow_Sparks / _Glow) is the bow's root transform - on the drawn bow, the drawn root (fp/bowroot.h)
        if (type == 3) {
            // GoWR owner 2026-12-09: an effect played on the Blade of Olympus with no joint (its own place - the glow / the
            // Rage's light on the sword) is the sword's root: the drawn one (bowroot.h's rule for the bow)
            if (uint8_t* bo = g_booObj.load(std::memory_order_relaxed);
                bo && *(uint8_t**)(link + 0xa0) == bo && PlayerIsKratos() && CurrentWeapon() == boo::kWeapon) {
                Mat4 D;
                if (BooDrawnAhead(&D, Epoch()) && Finite(D)) {
                    Store(out, bowroot::RootLink(D));
                    ++g_booRootMoved;
                }
                return;
            }
            BowRootLinkFix(link, out);
            return;
        }
        if (type != 2) return;
        uint8_t* parent = *(uint8_t**)(link + 0xa0);
        if (!parent) return;
        const int j = *(const int16_t*)(link + 0xac);
        // (Kratos' axe only while Kratos is the player - GoWR owner 2026-11-28, the stale axe after a load as Atreus)
        uint8_t* axObj = PlayerIsKratos() ? g_cullObj[1].load(std::memory_order_relaxed) : nullptr;
        // (by skeleton, as 2018 did: the link's parent may be another object of the same body than the pose copy's)
        uint8_t* psk = *(uint8_t**)(parent + 0x1b0);
        uint8_t* axSk = axObj ? *(uint8_t**)(axObj + 0x1b0) : nullptr;
        const bool onHero = psk && psk == g_heroSkelC.load(std::memory_order_relaxed);
        int kind = -1;  // 0 a gem joint on Kratos, 1 a joint of the axe
        if (axObj && (parent == axObj || (psk && psk == axSk)) && j >= 0) kind = 1;
        else if (onHero && IsGemJoint(j)) kind = 0;
        // GoWR owner 2026-12-09 ("effects caused by weapon stay on weapon"): an effect / light hung on a joint of the Blade of
        // Olympus reads the drawn sword (answer x game sword root^-1 x the drawn sword carried to this frame, BooDrawnAhead) -
        // the spear's rule below; the game's root read through the same getter as the link's own (in a held attack both are
        // the drawn sword's already: AttackJointFix)
        if (kind < 0 && j >= 0 && PlayerIsKratos() && CurrentWeapon() == boo::kWeapon) {
            uint8_t* bo = g_booObj.load(std::memory_order_relaxed);
            uint8_t* bsk = bo ? *(uint8_t**)(bo + 0x1b0) : nullptr;
            if (bo && (parent == bo || (psk && psk == bsk))) {
                Mat4 D;
                if (!bsk || !BooDrawnAhead(&D, Epoch())) { ++g_booLinkNone; return; }
                alignas(16) float g0[16];
                ((PFN_JointWorld)GameVa(flag ? 0x140601220ull : 0x140601bc0ull))(bsk, g0, 0);
                const Mat4 G = Load(g0), W = Load(out);
                if (Len(Pos(W) - Pos(G)) > 3.5f) return;
                const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
                if (!Finite(M)) return;
                Store(out, M);
                ++g_booLinkMoved;
                static std::atomic<uint8_t*> named[12];  // (each effect object once)
                uint8_t* owner = link - 0xa0;
                for (auto& nmd : named) {
                    uint8_t* o = nmd.load(std::memory_order_relaxed);
                    if (o == owner) break;
                    if (!o) {
                        uint8_t* expect = nullptr;
                        if (nmd.compare_exchange_strong(expect, owner))
                            Log("fp: an effect on the Blade of Olympus ('%s', joint %d) is put on the drawn sword (%.2f m from where "
                                "the game has it)", ObjNameSeh(owner), j, Len(Pos(M) - Pos(W)));
                        break;
                    }
                }
                return;
            }
        }
        // GoWR owner 2026-11-28 ("the effects during attacks stay on spear yk they follow spear just like axe effects fix"):
        // an effect / light hung on a joint of the player's spear reads the drawn spear (answer x game spear root^-1 x the
        // drawn spear carried to this frame, SpearDrawnAhead) - the axe's rule
        // (GoWR owner 2026-11-28: Atreus' bow too - "the effects during attacks stay on bow")
        const bool spearNow = CurrentWeapon() == 3, bowNow = !PlayerIsKratos();
        if (kind < 0 && j >= 0 && (spearNow || bowNow)) {
            uint8_t* spObj = (spearNow ? g_spearObj : g_bowObj).load(std::memory_order_relaxed);
            uint8_t* spSk = spObj ? *(uint8_t**)(spObj + 0x1b0) : nullptr;
            if (spObj && (parent == spObj || (psk && psk == spSk))) {
                Mat4 D;
                if (!spSk || !(spearNow ? SpearDrawnAhead(&D, Epoch()) : BowDrawnAhead(&D, Epoch()))) { ++g_spLinkNone; return; }
                alignas(16) float g0[16];
                ((PFN_JointWorld)GameVa(flag ? 0x140601220ull : 0x140601bc0ull))(spSk, g0, 0);
                const Mat4 G = Load(g0), W = Load(out);
                if (Len(Pos(W) - Pos(G)) > 3.f) return;
                const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
                if (!Finite(M)) return;
                Store(out, M);
                if (g_spLinkMoved.fetch_add(1) == 0)
                    Log("fp: an effect on the %s ('%s', joint %d) is put on the drawn %s (the axe's rule)",
                        spearNow ? "spear" : "bow", ObjNameSeh(link - 0xa0), j, spearNow ? "spear" : "bow");
                return;
            }
        }
        // GoWR 2026-11-30 14:45: the charge's effects on Atreus' arrow - on the drawn arrow (ArrowFxLinkSeh, above)
        if (kind < 0 && bowNow && ArrowFxLinkSeh(parent, psk, onHero, j, out, flag, link - 0xa0)) return;
        if (kind < 0) {
            // GoWR 2026-11-30: an effect on Atreus' block shield (fp/atreusshield.h) - with the drawn shield part
            if (!onHero && AtreusShieldLinkSeh(parent, psk, out, flag)) return;
            if (!onHero && ShieldLinkFix(link, parent, psk, out, j, flag)) return;
            if (onHero && t_inChain) {  // the Blades' chain sim reads its Blade's place (a skinned owner too): the drawn one
                const LinkK& L = g_linkK[g_linkKCur.load()];
                if (L.at && GetTickCount64() - L.at <= 150 && j >= 0 && j < L.n) {
                    const Mat4 M = Mul(Load(out), L.K[j]);
                    if (Finite(M)) { Store(out, M); ++g_chLink; }
                }
                return;
            }
            // GoWR 2026-11-30 14:00: Atreus' block shield's own place (its emitters / pulse with it) on the drawn left hand
            if (onHero && AtreusShieldOwnLinkSeh(link, out, j)) return;
            if (onHero) HeroLinkFix(link, out, j);
            return;
        }
        ++g_glCalls[kind];
        Mat4 D;
        uint8_t* ask = axObj ? *(uint8_t**)(axObj + 0x1b0) : nullptr;
        int gap = 0;
        if (!ask || AxeThrown() || !(AxeFxPredictOn() ? AxeDrawnAhead(&D, Epoch(), &gap) : AxeDrawnNow(&D, nullptr, nullptr))) {
            ++g_glNoAxe[kind];
            return;
        }
        ++g_axeReadGap[gap <= 0 ? 0 : gap == 1 ? 1 : 2];
        if (gap >= 1) ++g_glAhead;
        alignas(16) float g0[16];
        ((PFN_JointWorld)GameVa(flag ? 0x140601220ull : 0x140601bc0ull))(ask, g0, 0);
        const Mat4 G = Load(g0), W = Load(out);
        if (Len(Pos(W) - Pos(G)) > 3.f) { ++g_glFar[kind]; return; }
        const Mat4 M = Mul(Mul(W, AffineInverse(G)), D);
        if (!Finite(M)) return;
        Store(out, M);
        ++g_glMoved[kind];
        FxOwnerNote(link - 0xa0, D, Epoch());  // (D-096: re-placed at its draw by this frame's drawn axe)
        static std::atomic<int> samples{0};
        if (samples.fetch_add(1) < 16)
            Log("fp: effect read moved onto the drawn axe - %s joint %d ('%s', link of %p), %.2f m from the game's axe root, "
                "moved %.2f m (caller %llx)", kind ? "axe" : "Kratos gem", j, ObjNameSeh(link - 0xa0), (void*)(link - 0xa0),
                Len(Pos(W) - Pos(G)), Len(Pos(M) - Pos(W)),
                (unsigned long long)(caller - (uintptr_t)GetModuleHandleW(nullptr) + 0x140000000ull));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// GoWR 2026-11-30 15:57 (the second crash of its kind after 2026-11-29's): a rule that reads the game inside LinkFixSeh can
// make the game compute another link - through this hook - and a rule that takes that link again loops until the stack is
// gone (GoWR.exe.1560.dmp: 1143 rounds). Whatever rule does it, a link fix nested deeper than any rule needs (they nest 1 ..
// 3 deep) passes the game's answer through, logged once
thread_local int t_linkFixDepth = 0;
constexpr int kLinkFixMaxDepth = 8;
std::atomic<uint32_t> g_linkFixDeep{0};
float* __fastcall hk_LinkWorld(uint8_t* link, float* out, char flag) {
    float* r = o_LinkWorld(link, out, flag);
    if (t_modGameRead) return r;
    GOWVR_PERF(kLink);
    if (link && FxCensusOn()) FxLinkNoteSeh(link, (uintptr_t)_ReturnAddress());
    static const bool on = config::GetFloat("effect_link_hook", 1.f) > 0.5f;
    if (!on || !link || !out || !g_planOn || FpMode() != 1) return r;
    if (t_linkFixDepth >= kLinkFixMaxDepth) {
        if (g_linkFixDeep.fetch_add(1) == 0)
            Log("fp: a link read nested %d deep inside the mod's link fixes (link of %p, '%s') - the game's answer passed through "
                "(a rule re-entered itself; the stack is kept)", t_linkFixDepth, (void*)(link - 0xa0), ObjNameSeh(link - 0xa0));
        return r;
    }
    ++t_linkFixDepth;
    LinkFixSeh(link, out, flag, (uintptr_t)_ReturnAddress());
    --t_linkFixDepth;
    static std::atomic<ULONGLONG> tLog{0};
    const ULONGLONG now = GetTickCount64();
    ULONGLONG t0 = tLog.load();
    if (!t0) tLog = now;
    else if (now - t0 >= 10000 && tLog.compare_exchange_strong(t0, now)) {
        const uint32_t c0 = g_glCalls[0].exchange(0), c1 = g_glCalls[1].exchange(0);
        const uint32_t hm = g_hlMoved.exchange(0), hs = g_hlSkinned.exchange(0), ht = g_hlStale.exchange(0);
        if (c0 || c1 || hm || hs)
            Log("fp: effect link reads, 10 s - axe joints %u (moved onto the drawn axe %u, far %u, no drawn axe %u) | Kratos "
                "gem joints %u (moved %u, far %u, no drawn axe %u) | axe component links (type 4, not moved) %u | other Kratos "
                "joints: given the drawn joint %u, skinned owners left %u, no fresh hero copy %u, another layout (no skeleton - skipped, no fault) %u | axe reads before this frame's "
                "drawn axe (carried ahead) %u - frame gap 0 / 1 / 2+: %u / %u / %u | shield joint reads on the drawn shield "
                "%u, folded %u | Atreus' arrow effects on the drawn arrow %u (on his arrow joints without the game's arrow %u)", c1,
                g_glMoved[1].exchange(0), g_glFar[1].exchange(0), g_glNoAxe[1].exchange(0), c0, g_glMoved[0].exchange(0),
                g_glFar[0].exchange(0), g_glNoAxe[0].exchange(0), g_glType4.exchange(0), hm, hs, ht, g_hlBadPtr.exchange(0),
                g_glAhead.exchange(0),
                g_axeReadGap[0].exchange(0), g_axeReadGap[1].exchange(0), g_axeReadGap[2].exchange(0), g_slMoved.exchange(0),
                g_slFolded.exchange(0), g_arrowFxMoved.exchange(0), g_arrowFxFar.exchange(0));
        // (fp/bowroot.h: the bow's own place - its charge glow / sparks - and the fresh game root of its carrier reads)
        // GoWR 2026-12-09: the Blade of Olympus' reads on the drawn sword
        const uint32_t bl = g_booLinkMoved.exchange(0), bn = g_booLinkNone.exchange(0), bt3 = g_booRootMoved.exchange(0),
                       btr = g_booTrail.exchange(0), bhr = g_booHitReads.exchange(0), bpc = g_booPieces.exchange(0);
        const uint32_t bho = g_booHandoffFrames.exchange(0), bhd = g_booHandoffDefault.exchange(0);
        if (bl || bn || bt3 || btr || bhr || bpc || bho)
            Log("fp: the Blade of Olympus, 10 s - effect reads put on the drawn sword %u (no drawn sword %u), its own place (type-3 "
                "reads) %u, trail samples %u, hit reads in held attacks %u, pieces on its joint carried with it %u | on the left "
                "wrist holster but kept in the right hand %u frames (%u on the rig's holster, no grip yet) | the game's size of it "
                "%.2f (the blade %.2f m)", bl, bn, bt3, btr, bhr, bpc, bho, bhd, g_booSize.load(), g_booSize.load() * -boo::kTipZ);
        const uint32_t brm = g_brMoved.exchange(0), brf = g_bowRootFresh.exchange(0);
        if (brm || brf)
            Log("fp: Atreus' bow's own place, 10 s - type-3 reads (the charge's glow / sparks) put on the drawn bow %u (already "
                "there %u, the game's answer up to %.2f m away), no drawn bow %u | carrier reads with the game's root computed fresh "
                "%u (the root cache held the drawn bow in %u of them - the old read's no-move case)", brm, g_brWasDrawn.exchange(0),
                g_brFarMax.exchange(0.f), g_brNoBow.exchange(0), brf, g_bowRootCacheDrawn.exchange(0));
    }
    return r;
}

// the Blades' chain sim (above): tools/re/hookgen.py 0x140977840 - push rbp; push r15; lea rbp, [rsp - 0x1f8] (12 bytes)
constexpr HookSite kChainedWeaponUpdate{"ChainedWeaponUpdate", 0x140977840, 12,
    {0x40, 0x55, 0x41, 0x57, 0x48, 0x8d, 0xac, 0x24, 0x08, 0xfe, 0xff, 0xff, 0x48, 0x81, 0xec, 0xf8}};
using PFN_ChainUpdate = void(__fastcall*)(uint8_t* self);
PFN_ChainUpdate o_ChainUpdate = nullptr;
// GoWR owner 2026-11-28 evening ("fix the blades chains, theyre not connected to where my vr controllers are"; "MAKE SURE
// THE CHAINS DONT TRIGGER THE ATTACK ANIMATIONS CUZ THEN THEY GO ALL OVER THE PLACE"). The owner's 20:19 log: "its Blade on
// Kratos joint -1", and 12,800 of the chain sim's reads in 10 s on "other skeletons" (= its Blade, left as the game's):
// the Blade object hangs on Kratos WITHOUT a joint (its link joint -1), so the rope's END (the Blade's joint this+0x580),
// the hit test's cast and the Blade's own place stayed the GAME's Blade - the chain ran from the drawn hand to where the
// game's attack animation flings the Blade (in the trace the drawn hands are 0.42 / 0.67 m (median) from the game's).
// Such a Blade is now given the Blade point of ITS hand - the hand the rope starts at (the chain's hand pin, a Kratos joint
// this+0xa200, nearer to which game wrist; within 0.6 m) - and only when that is unknown the nearest of the game's Blade
// points (JORightBladeWeapon1 / JOLeftBladeWeapon1, within 1.5 m; kept per chain unless the other is clearly nearer: in an
// attack the game flings its own Blade point, so the nearest can be the other hand's). Every read of the Blade is then
// answered on that DRAWN Blade: the rope hangs from the drawn hand to the drawn Blade, held in the hand while the game's
// attack flings its own. gowrvr.ini blades_chain_blade_match 0 = off (the old rule: only a Blade hung on a Kratos joint)
struct ChainSide { uint8_t* self = nullptr; int side = -1; };
ChainSide g_chainSide[4];
SRWLOCK g_chainSideLock = SRWLOCK_INIT;
int ChainSideOf(uint8_t* self, uint8_t* bladeSkel, int pinJ, float* dist) {
    const LinkK& L = g_linkK[g_linkKCur.load()];
    if (!L.at || GetTickCount64() - L.at > 150 || !o_JointWorldA || !bladeSkel) return -1;
    alignas(16) float w[16];
    // the rope's hand: its pin joint on Kratos, by the nearer game wrist (s: 0 left, 1 right) -> that hand's Blade point
    uint8_t* heroSkel = g_heroSkelC.load(std::memory_order_relaxed);
    if (heroSkel && pinJ >= 0 && pinJ < L.n && L.haveWrist[0] && L.haveWrist[1] && o_JointWorldA(heroSkel, w, (short)pinJ)) {
        const V3 pp = Pos(Load(w));
        const float dl = Len(pp - L.wristG[0]), dr = Len(pp - L.wristG[1]);
        const int s = dl <= dr ? 0 : 1;
        const int j = g_bPoint[s];
        if (fminf(dl, dr) <= 0.6f && j > 0 && j < L.n) {
            *dist = fminf(dl, dr);
            return j;
        }
    }
    if (!o_JointWorldA(bladeSkel, w, 0)) return -1;  // (the original getter: the game's place of the Blade's root)
    const V3 p = Pos(Load(w));
    float d[2] = {1e9f, 1e9f};
    for (int b = 0; b < 2; ++b)
        if (L.bladeJ[b] > 0 && L.bladeJ[b] < L.n) d[b] = Len(p - L.bladeG[b]);
    const int nearer = d[0] <= d[1] ? 0 : 1;
    AcquireSRWLockExclusive(&g_chainSideLock);
    ChainSide* slot = nullptr;
    for (ChainSide& c : g_chainSide)
        if (c.self == self) { slot = &c; break; }
    if (!slot)
        for (ChainSide& c : g_chainSide)
            if (!c.self) { slot = &c; break; }
    if (!slot) slot = &g_chainSide[0];
    if (slot->self != self) { slot->self = self; slot->side = -1; }
    if (d[nearer] <= 1.5f && (slot->side < 0 || d[nearer] < 0.6f * d[slot->side])) slot->side = nearer;
    const int side = slot->side >= 0 && d[slot->side] <= 1.5f ? slot->side : -1;
    ReleaseSRWLockExclusive(&g_chainSideLock);
    *dist = side >= 0 ? d[side] : -1.f;
    return side >= 0 ? L.bladeJ[side] : -1;
}
// the chained weapon (this+8) hanging on Kratos: its object, its skeleton and the Kratos joint it hangs on (-1: not on
// Kratos - thrown; matched: the joint came from the nearest game Blade point)
// GoWR 2026-11-29: only Kratos' Blades - the chained weapon must be a Blade object (74 joints, root ef450b59487cb7af, the
// items line). The owner's 00:50 log: a fifth chain (its holder a 1491-joint skeleton, its weapon 12 joints d9ef4cb937e9abf8)
// was matched to Kratos' right Blade point ("given the Blade point 110 (0.54 m ...)") and its end answered on his drawn
// Blade: another character's chain pulled onto Kratos' hand. Such a chain is now left wholly as the game's
constexpr uint64_t kBladeObjRoot = 0xef450b59487cb7afull;
std::atomic<uint32_t> g_chForeign{0};
uint8_t* g_chForeignSeen[8] = {};
std::atomic<int> g_chForeignN{0};
bool ChainArmSeh(uint8_t* self, bool matchOn, int pinJ, uint8_t** bladeObj, uint8_t** bladeSkel, int* bladeJ,
                 bool* matched, float* matchDist) {
    __try {
        uint8_t* obj = *(uint8_t**)(self + 8);
        if (!obj) return false;
        *bladeObj = obj;
        *bladeSkel = *(uint8_t**)(obj + 0x1b0);
        {
            uint8_t* sk = *bladeSkel;
            const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
            if (!sk || !h || h[0] != kBladeObjRoot) {
                ++g_chForeign;
                bool seen = false;
                const int have = g_chForeignN.load() < 8 ? g_chForeignN.load() : 8;
                for (int i = 0; i < have; ++i) seen = seen || g_chForeignSeen[i] == self;
                if (!seen) {
                    const int k = g_chForeignN.fetch_add(1);
                    if (k < 8) {
                        g_chForeignSeen[k] = self;
                        Log("fp: a chained weapon that is not one of Kratos' Blades (chain %p, its weapon %d joints, root "
                            "%016llx, the holder's pin joint %d) - left as the game's", (void*)self,
                            sk ? (int)*(const short*)(sk + 0xba) : 0, h ? (unsigned long long)h[0] : 0ull, pinJ);
                    }
                }
                return false;
            }
        }
        *bladeJ = -1;
        *matched = false;
        uint8_t* parent = *(uint8_t**)(obj + 0x140);
        uint8_t* psk = parent ? *(uint8_t**)(parent + 0x1b0) : nullptr;
        if (psk && psk == g_heroSkelC.load(std::memory_order_relaxed)) *bladeJ = *(short*)(obj + 0x14c);
        if (*bladeJ <= 0 && matchOn) {
            const int j = ChainSideOf(self, *bladeSkel, pinJ, matchDist);
            if (j > 0) { *bladeJ = j; *matched = true; }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// the rope's pin joints of a chained weapon: the holder's hand pin this+0xa200, the weapon's end joint this+0x580
void ChainPinJointsSeh(uint8_t* self, int* pinJ, int* endJ) {
    __try {
        *pinJ = *(const short*)(self + 0xa200);
        *endJ = *(const short*)(self + 0x580);
    } __except (EXCEPTION_EXECUTE_HANDLER) { *pinJ = *endJ = -1; }
}
// GoWR owner 2026-11-28 ("is it maybe because youre guessing with the blades ... decompile more blades"). STATIC
// (FUN_140977840 and its helpers, decompiled 2026-11-28): the rope this+0x1780 hangs between the hand pin this+0xa160 -
// the HOLDER's joint this+0xa200 (or the chained weapon's own joint this+0xa1fe, or the holder's link with the point
// holder+0x50) - and the weapon end (FUN_14095fb70 / its joint this+0x580); FUN_14097e6a0 carries every rope particle by
// the holder joint this+0xa20e's move (FUN_140d30200) and pins the rope's start; FUN_14097d900 reads the holder joint
// this+0xa206; FUN_1409770a0 (the chain's hit test) casts from the hand pin toward the weapon joint this+0x580. At the end
// the update WRITES two of the holder's joints (FUN_140600da0): this+0xa20a = the rope's middle particle, this+0xa20c =
// the weapon end. All of the reads come through the joint getters / the link read the mod answers on the drawn pose
// (ChainReadFixSeh, LinkFixSeh). Logged once per chained weapon: which joints of Kratos these are
void ChainFieldsLogSeh(uint8_t* self) {
    // (each chain once - GoWR 2026-11-29: the owner's 00:50 log held 15,300 of these lines, 63 % of it: five chains
    // through a four-slot ring re-logged every chain on every update)
    static uint8_t* seen[16] = {};
    static std::atomic<int> nSeen{0};
    const int have = nSeen.load() < 16 ? nSeen.load() : 16;
    for (int i = 0; i < have; ++i)
        if (seen[i] == self) return;
    const int slot = nSeen.fetch_add(1);
    if (slot >= 16) return;
    seen[slot] = self;
    __try {
        auto J = [&](int off) { return (int)*(const short*)(self + off); };
        Log("fp: Blades chain %p (STATIC FUN_140977840) - holder joints: hand pin 0xa200 = %d (weapon's own 0xa1fe = %d), "
            "carry 0xa20e = %d, 0xa206 = %d, 0xa208 = %d, 0x138 = %d | writes 0xa20a = %d (rope middle), 0xa20c = %d (weapon "
            "end) | weapon joint 0x580 = %d, 0xa202 = %d | ours: wrists %d / %d, hand attach %d / %d, Blade points %d / %d, "
            "chain ends %d / %d", (void*)self, J(0xa200), J(0xa1fe), J(0xa20e), J(0xa206), J(0xa208), J(0x138), J(0xa20a),
            J(0xa20c), J(0x580), J(0xa202), g_rig.wrist[0], g_rig.wrist[1], g_bAttach[0], g_bAttach[1], g_bPoint[0],
            g_bPoint[1], g_bChain[0][blades::kChain - 1], g_bChain[1][blades::kChain - 1]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// GoWR 2026-11-29: the rope's real end - the chained weapon's joint this+0xa202 (explosive00 44, the pommel ring; STATIC
// the init's FUN_140d2fee0(rope, last particle, weapon skeleton, this+0xa202))
void ChainPommelJointSeh(uint8_t* self, int* pommelJ) {
    __try { *pommelJ = *(const short*)(self + 0xa202); } __except (EXCEPTION_EXECUTE_HANDLER) { *pommelJ = -1; }
}
// once per chain: its weapon object, the object's link, the rope's own fields (length this+0xa1a0, particles this+0xa1e0,
// link length this+0x9c84, state this+0xa088, throwable state this+0x1540) - for the next session's facts
void ChainObjLogSeh(uint8_t* self, uint8_t* bobj, int side, int pommelJ, bool onRec, bool same, uint8_t* recObj) {
    __try {
        uint8_t* par = bobj ? *(uint8_t**)(bobj + 0x140) : nullptr;
        uint8_t* psk = par ? *(uint8_t**)(par + 0x1b0) : nullptr;
        const int pj = bobj ? (int)*(const short*)(bobj + 0x14c) : -9;
        Log("fp: Blades chain %p holds object %p ('%s', skeleton %p) on parent %p (skeleton %p%s, joint %d) - the %s hand's "
            "rope, end joint %d | rope length %.2f m, %d particles x %.3f m, state %d, throwable state 0x%x | answered on %s",
            (void*)self, (void*)bobj, ObjNameSeh(bobj), (void*)ObjSkelSeh(bobj), (void*)par, (void*)psk,
            psk == g_heroSkelC.load() ? " = Kratos' copy" : psk == g_heroObjSkel.load() ? " = Kratos' own" : "", pj,
            side == 1 ? "right" : side == 0 ? "left" : "?", pommelJ, *(const float*)(self + 0xa1a0), *(const int*)(self + 0xa1e0),
            *(const float*)(self + 0x9c84), *(const int*)(self + 0xa088), (unsigned)*(const uint16_t*)(self + 0x1540),
            !onRec ? "its Kratos joint (no Blade object record yet)" : same ? "its own drawn Blade object" : "its hand's drawn Blade object");
        if (onRec && !same) Log("fp: (that hand's drawn Blade object is %p)", (void*)recObj);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
std::atomic<uint32_t> g_chUpdRest{0};
// ---- GoW 2018 D-070 .. D-073 "chainsync", ported (GoWR owner 2026-11-29 15:04: "when my body starts movin the chains frm
// blade dont stay put"). 2018 D-070: "the sim had the hand 5-9 cm BEHIND the drawn hand along the movement (0 standing)";
// D-072 v4 (owner: "the second test worked"): at the draw the chain's links / particles near the hand moved by (drawn hand
// now - the sim's hand); D-073: not while the chain is stretched to a thrown Blade. GoWR the same: the chain sim
// (tChainedWeapon FUN_140977840) runs in the game's update, BEFORE this frame's drawing, and the mod answers its pins with
// the LAST draw's joints (LinkK) - the owner's 15:04 trace: the rope's start 14.3 cm from the drawn hand at 4 m/s, 5.5 cm
// from where the hand was drawn one frame earlier (4.7 cm standing). The rope's links are built at render time from its
// particles (STATIC: render begin FUN_14047b5f0 -> FUN_140bec1d0 -> FUN_140bf3760 -> FUN_140bf31b0 reads the rope's
// particles, registered by the update's FUN_140bec660; rope = this + 0x1780: particles + 0x4d40, 0x20 each = position +
// previous position, up to + 0x84cc (the first + 0x84d8); its pinned attachments + 0x4b40, 0x80 each - the world place
// + 0x50, the particle + 0x70, count + 0x84d0: the layout of the game's own carry FUN_140d30200). So right before the
// kick (r1gowr hk_Kick, after FpTick published this frame's hands) each Blades rope updated this frame is moved, start to
// end (linearly along it), by where its ends are drawn THIS frame minus where the sim had them: the start (the thumb
// pivot) carried by its wrist's change since that draw (a motion-controlled arm: this frame's controller hand; an
// animated one: the game's wrist now x the last draw's correction), the end with it for a held Blade, by the drawn move of
// the joint the Blade rests on when the Blades are put away, and not at all while a Blade is out / thrown / twirling
// (D-073). The rope's next update first takes the shift back exactly, so the game simulates its own rope as before - only
// the picture of this frame moves. Offline (the owner's 15:04 trace, held, no attack / twirl): the next update's rope start
// 5.2 / 5.7 cm (left / right) from this one's, the carried start 1.0 / 1.2 cm (the trace skips frames). gowrvr.ini
// blades_chain_carry 0 = off
bool ChainCarryOn() {
    static const bool on = config::GetFloat("blades_chain_carry", 1.f) > 0.5f;
    return on;
}
struct ChainCarry {
    uint8_t* self = nullptr;
    uint64_t updates = 0, shiftedAt = 0;  // its updates seen; the update the last shift belongs to
    ULONGLONG at = 0;                     // its last update (tick)
    int side = -1, kind = 0, restJ = -1;  // kind 1 held, 2 put away (restJ: the joint its Blade rests on), 0 no shift
    int linkIdx = -1;                     // the LinkK the sim was answered with (and its time)
    ULONGLONG linkAt = 0;
    bool havePin = false, haveEnd = false;
    Mat4 pin, end;                        // the rope's start / end as the sim had them (world)
    bool applied = false;                 // a shift to take back at the next update
    V3 d0{}, d1{};
    int i0 = 0, n = 0;
};
ChainCarry g_ropeCarry[8];
SRWLOCK g_ropeCarryLock = SRWLOCK_INIT;
std::atomic<uint32_t> g_carryN{0}, g_carrySkip{0}, g_carryMm{0}, g_carryMaxMm{0}, g_carryUndo{0};
// the rope at self + 0x1780: particles [0, n) moved by lerp(d0, d1) from the first active particle i0 to the last (sign
// +1 / -1), its pinned attachments by their particle's share. check: read n / i0 from the rope (else the recorded ones).
// false = not the expected layout (nothing written)
bool RopeShiftSeh(uint8_t* self, const V3& d0, const V3& d1, int* i0io, int* nio, float sign, bool check) {
    __try {
        uint8_t* rope = self + 0x1780;
        int n = *(const int*)(rope + 0x84cc), i0 = *(const int*)(rope + 0x84d8);
        const int na = *(const int*)(rope + 0x84d0);
        if (!check) {
            if (n != *nio || i0 != *i0io) return false;  // (the rope was rebuilt: nothing of ours left in it)
        }
        if (n <= 1 || n > 400 || i0 < 0 || i0 >= n - 1 || na < 0 || na > 64) return false;
        const float span = (float)(n - 1 - i0);
        auto at = [&](int i) {
            float t = (float)(i - i0) / span;
            t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
            return (d0 + (d1 - d0) * t) * sign;
        };
        for (int i = 0; i < n; ++i) {
            float* p = (float*)(rope + 0x4d40 + (size_t)i * 0x20);
            const V3 d = at(i);
            p[0] += d.x; p[1] += d.y; p[2] += d.z;  // position
            p[4] += d.x; p[5] += d.y; p[6] += d.z;  // previous position (no velocity added)
        }
        for (int k = 0; k < na; ++k) {
            uint8_t* e = rope + 0x4b40 + (size_t)k * 0x80;
            const int pi = *(const int*)(e + 0x70);
            const V3 d = at(pi >= 0 && pi < n ? pi : i0);
            float* w = (float*)(e + 0x50);
            w[0] += d.x; w[1] += d.y; w[2] += d.z;
        }
        *i0io = i0;
        *nio = n;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// the rope's update (main thread): the last shift taken back first
void ChainCarryUndo(uint8_t* self) {
    if (!self) return;
    AcquireSRWLockExclusive(&g_ropeCarryLock);
    const ULONGLONG now = GetTickCount64();
    for (ChainCarry& c : g_ropeCarry)
        if (c.self == self && c.applied) {
            c.applied = false;
            // (a record older than a few frames is not this rope's last frame - e.g. a new rope at a freed one's address
            // after a load: left alone)
            if (now - c.at < 200 && RopeShiftSeh(self, c.d0, c.d1, &c.i0, &c.n, -1.f, false)) ++g_carryUndo;
        }
    ReleaseSRWLockExclusive(&g_ropeCarryLock);
}
// after the rope's update (inside its scope: the pins it read are t_chain*)
void ChainCarryNote(uint8_t* self, int side, int kind, int restJ) {
    AcquireSRWLockExclusive(&g_ropeCarryLock);
    ChainCarry* c = nullptr;
    for (ChainCarry& x : g_ropeCarry)
        if (x.self == self) { c = &x; break; }
    if (!c) {
        ChainCarry* oldest = &g_ropeCarry[0];
        for (ChainCarry& x : g_ropeCarry) {
            if (!x.self) { oldest = &x; break; }
            if (x.at < oldest->at) oldest = &x;
        }
        *oldest = ChainCarry{};
        oldest->self = self;
        c = oldest;
    }
    ++c->updates;
    c->at = GetTickCount64();
    c->side = side;
    c->kind = kind;
    c->restJ = restJ;
    c->linkIdx = g_linkKCur.load();
    c->linkAt = g_linkK[c->linkIdx].at;
    c->havePin = t_chainHavePin;
    c->haveEnd = t_chainHavePommel;
    if (t_chainHavePin) c->pin = t_chainPinW;
    if (t_chainHavePommel) c->end = t_chainPommelW;
    ReleaseSRWLockExclusive(&g_ropeCarryLock);
}
}  // namespace

// r1gowr hk_Kick (main thread), after FpTick published this frame's hands and before the kick: each Blades rope updated this
// frame moved onto this frame's drawn hands (above)
void BladesChainCarryTick() {
    if (!ChainCarryOn() || FpMode() != 1 || !PlayerIsKratos() || !g_planOn || !CombatMotionControls()) return;
    DrawPlan plan;
    const bool havePlan = CurrentPlan(&plan);
    uint8_t* hs = g_heroSkelC.load();
    const ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&g_ropeCarryLock);
    for (ChainCarry& c : g_ropeCarry) {
        if (!c.self || c.applied || c.updates == c.shiftedAt || now - c.at > 100 || c.kind == 0 || c.side < 0 || c.side > 1 ||
            !c.havePin || c.linkIdx < 0)
            continue;
        c.shiftedAt = c.updates;  // (once per update)
        const LinkK& L = g_linkK[c.linkIdx];
        const int s = c.side, w = g_rig.wrist[s];
        if (L.at != c.linkAt || !L.at || now - L.at > 150 || w <= 0 || w >= L.n || !hs || !o_JointWorldA) { ++g_carrySkip; continue; }
        // this frame's drawn wrist: the controller hand (two-bone IK target, SolveArm: wrist = O x hand) or, animated, the
        // game's wrist now carried by the last draw's correction (a blend between the two: no shift that frame)
        Mat4 Wnow;
        const bool controlled = havePlan && plan.arm[s] && g_rig.armOk[s];
        if (controlled && plan.armW >= 0.99f) {
            Wnow = Mul(g_rig.wristFromHand[s], plan.hand[s]);
        } else if (!controlled || plan.armW <= 0.01f) {
            alignas(16) float g[16];
            if (!o_JointWorldA(hs, g, (short)w)) { ++g_carrySkip; continue; }
            Wnow = Mul(Load(g), L.K[w]);
        } else {
            ++g_carrySkip;
            continue;
        }
        const Mat4 R = Mul(AffineInverse(L.D[w]), Wnow);
        if (!Finite(R) || !Finite(c.pin)) { ++g_carrySkip; continue; }
        const V3 d0 = Pos(Mul(c.pin, R)) - Pos(c.pin);
        V3 d1 = d0;
        if (c.kind == 1) {
            if (c.haveEnd && Finite(c.end)) d1 = Pos(Mul(c.end, R)) - Pos(c.end);
        } else {  // put away: the drawn move of the joint its Blade rests on
            const int j = c.restJ;
            alignas(16) float g[16];
            if (j <= 0 || j >= L.n || !o_JointWorldA(hs, g, (short)j)) { ++g_carrySkip; continue; }
            d1 = Pos(Mul(Load(g), L.K[j])) - Pos(L.D[j]);
        }
        if (!(Len(d0) < 0.5f) || !(Len(d1) < 0.5f)) { ++g_carrySkip; continue; }  // a cut / a teleport: the game's
        if (!RopeShiftSeh(c.self, d0, d1, &c.i0, &c.n, 1.f, true)) { ++g_carrySkip; continue; }
        c.applied = true;
        c.d0 = d0;
        c.d1 = d1;
        const uint32_t mm = (uint32_t)lrintf(Len(d0) * 1000.f);
        ++g_carryN;
        g_carryMm += mm;
        uint32_t cur = g_carryMaxMm.load();
        while (mm > cur && !g_carryMaxMm.compare_exchange_weak(cur, mm)) {}
        static std::atomic<int> told{0};
        if (told.fetch_add(1) == 0)
            Log("fp: Blades chain moved onto this frame's drawn hands before the kick (GoW 2018 D-072 chainsync; rope %p, the %s "
                "hand, %s: start %.1f cm, end %.1f cm) - the sim's own rope is restored at its next update (blades_chain_carry)",
                (void*)c.self, s ? "right" : "left", c.kind == 1 ? "held" : "put away", Len(d0) * 100.f, Len(d1) * 100.f);
    }
    ReleaseSRWLockExclusive(&g_ropeCarryLock);
}

namespace {
void __fastcall hk_ChainUpdate(uint8_t* self) {
    ChainCarryUndo(self);  // (GoW 2018 D-072 port above: this frame's picture shift taken back before the game simulates)
    static const bool on = config::GetFloat("blades_chain_drawn", 1.f) > 0.5f;
    // GoWR owner 2026-11-29 ("you didnt check resting blades and chains on it"): with the Blades put away (Axe / Spear /
    // Bare) the game's rope runs from the hand to the Blade at rest on the back (JOBladeStatic1 / 2) - read on the GAME's
    // hand, so in first person it hung from where the game's arm is, not from the VR hand. Now answered on the drawn
    // joints in every weapon mode (the Blade at rest hangs on a Kratos joint: its reads on that joint as drawn - the chest
    // pin's place). gowrvr.ini blades_chain_rest_drawn 0 = only with the Blades out, as before
    static const bool restOn = config::GetFloat("blades_chain_rest_drawn", 1.f) > 0.5f;
    const bool kratos = PlayerIsKratos(), bladesNow = CurrentWeapon() == 2;
    if (self && FpMode() == 1 && kratos) ChainFieldsLogSeh(self);
    uint8_t* bobj = nullptr;
    uint8_t* bsk = nullptr;
    int bj = -1;
    bool matched = false;
    float matchDist = -1.f;
    static const bool matchOn = config::GetFloat("blades_chain_blade_match", 1.f) > 0.5f;
    int pinJ = -1, endJ = -1;
    if (self) ChainPinJointsSeh(self, &pinJ, &endJ);
    // (the Blade-point match only with the Blades out: at rest the Blade hangs on JOBladeStatic1 / 2, a Kratos joint)
    if (!on || !self || !g_planOn || FpMode() != 1 || !kratos || (!bladesNow && !restOn) || !CombatMotionControls() ||
        t_inChain || !ChainArmSeh(self, matchOn && bladesNow, pinJ, &bobj, &bsk, &bj, &matched, &matchDist)) {
        o_ChainUpdate(self);
        return;
    }
    if (!bladesNow) {
        ++g_chUpdRest;
        static std::atomic<bool> told{false};
        if (!told.exchange(true))
            Log("fp: Blades chain sim with the Blades put away - answered on the drawn joints (tChainedWeapon %p, its Blade "
                "on Kratos joint %d, rope start = Kratos joint %d): the chain runs from the VR hand to the Blade at rest",
                (void*)self, bj, pinJ);
    }
    // GoWR 2026-11-29: the rope's hand = the hand its pin joint (the thumb pivot) is under; its Blade's reads on that hand's
    // DRAWN Blade object (BladeObjectFix's record - the chain's own weapon object when it has one, else that hand's placed
    // Blade); the rope's end joint this+0xa202 (the pommel)
    int pommelJ = -1;
    ChainPommelJointSeh(self, &pommelJ);
    const int side = pinJ > 0 && pinJ < g_rig.count ? HandOfJoint(pinJ) : -1;
    const int handSide = side == 0 || side == 1 ? side : -1;
    if (handSide >= 0 && bobj) BladeObjNoteChain(bobj, handSide);
    BladeObj rec;
    bool same = false;
    static const bool objOn = config::GetFloat("blades_chain_on_object", 1.f) > 0.5f;
    const bool haveRec = objOn && BladeObjFixOn() && BladeObjDrawn(bobj, handSide, 150.0, &rec, &same) &&
                         (rec.placed || (rec.atRest && same)) && Finite(rec.Wd) && Finite(rec.Wg);
    struct Scope {  // (cleared again even if the game's update unwinds)
        Scope(uint8_t* o, uint8_t* s, int j, int pj, int ej, int mj, int sd, const BladeObj* rc, bool sm) {
            t_inChain = true; t_chainBladeObj = o; t_chainBladeSkel = s; t_chainBladeJ = j; t_chainPinJ = pj; t_chainEndJ = ej;
            t_chainPommelJ = mj; t_chainSide = sd;
            t_chainHavePin = t_chainHaveEnd = t_chainHavePommel = false;
            t_bladeOk = rc != nullptr;
            t_bladeSame = sm;
            t_bladeG0Have = false;
            if (rc) { t_bladeWg = rc->Wg; t_bladeWd = rc->Wd; t_bladeFw = rc->fw; }
        }
        ~Scope() {
            t_inChain = false; t_chainBladeObj = nullptr; t_chainBladeSkel = nullptr; t_chainBladeJ = -1;
            t_chainPinJ = t_chainEndJ = t_chainPommelJ = t_chainSide = -1;
            t_bladeOk = t_bladeSame = t_bladeG0Have = false;
        }
    } scope(bobj, bsk, bj, pinJ, endJ, pommelJ, handSide, haveRec ? &rec : nullptr, same);
    o_ChainUpdate(self);
    {   // GoW 2018 D-072 port (above): what to carry onto this frame's drawn hands before the kick - a held Blade's rope with
        // the hand, a put-away one between the hand and the joint its Blade rests on; none while a Blade is out / thrown / in
        // the Y twirl (D-073)
        int kind = 0, restJ = -1;
        if (handSide >= 0) {
            if (!bladesNow) {
                kind = 2;
                restJ = bj > 0 ? bj : g_bStatic[handSide];
            } else if ((BladeStaysHeld(handSide) || (!g_bFollowing.load() && !BladesThrownOut() && !BladesFreeRaw())) &&
                       !CombatBladesSpin() && !(handSide == 1 && BladesTwirlNow())) {  // (2026-12-23: the left one's rope in a throw)
                kind = 1;
            }
        }
        ChainCarryNote(self, handSide, kind, restJ);
    }
    ++g_chUpd;
    if (matched) ++g_chMatched;
    static std::atomic<uint32_t> nOnObj{0}, nPinCm{0}, nPin{0}, nEndCm{0}, nEnd{0};
    if (haveRec) ++nOnObj;
    {   // the pins of this update, by hand (the rope's pin joint's hand; else the Blade point / hand attach answered on)
        int sd = handSide;
        for (int s = 0; s < 2 && sd < 0; ++s)
            if (bj > 0 && (bj == g_bPoint[s] || bj == g_bAttach[s])) sd = s;
        if (sd >= 0 && (t_chainHavePin || t_chainHaveEnd || t_chainHavePommel)) {
            AcquireSRWLockExclusive(&g_chainPinLock);
            ChainPinRec& c = g_chainPin[sd];
            c.at = GetTickCount64();
            c.havePin = t_chainHavePin;
            c.haveEnd = t_chainHaveEnd;
            c.havePommel = t_chainHavePommel;
            if (t_chainHavePin) c.pin = t_chainPinW;
            if (t_chainHaveEnd) c.end = t_chainEndW;
            if (t_chainHavePommel) c.pommel = t_chainPommelW;
            ReleaseSRWLockExclusive(&g_chainPinLock);
        }
        // how far the answered pins are from where the drawn hand / Blade has them (the 10 s line): the start from the
        // drawn thumb pivot (the rig's place on the drawn wrist), the end from the drawn Blade's pommel
        const LinkK& L = g_linkK[g_linkKCur.load()];
        if (sd >= 0 && t_chainHavePin && L.at && g_rig.wrist[sd] > 0 && g_rig.wrist[sd] < L.n) {
            const V3 want = Pos(Mul(bladebinds::ThumbRel(sd), L.D[g_rig.wrist[sd]]));
            nPinCm += (uint32_t)lrintf(Len(Pos(t_chainPinW) - want) * 100.f);
            ++nPin;
        }
        if (haveRec && t_chainHavePommel) {
            nEndCm += (uint32_t)lrintf(Len(Pos(t_chainPommelW) - XformPoint(bladebinds::Pommel(), rec.Wd)) * 100.f);
            ++nEnd;
        }
    }
    static std::atomic<ULONGLONG> tLog{0};
    static std::atomic<int> matchLogs{0};
    const ULONGLONG now = GetTickCount64();
    if (matched && matchLogs.fetch_add(1) < 4)
        Log("fp: Blades chain %p - its Blade hangs on Kratos without a joint: given the Blade point %d (%.2f m - from the "
            "rope's hand pin, else the nearest game Blade point), its reads answered on that drawn Blade (rope start = Kratos "
            "joint %d, end = the Blade's joint %d)", (void*)self, bj, matchDist, pinJ, endJ);
    {   // each chain once: what it holds and whose record answers it (once it has one, or the first 8 without)
        static uint8_t* seen[8] = {};
        static uint8_t* seenRec[8] = {};
        static std::atomic<int> nSeen{0}, nSeenRec{0};
        auto once = [&](uint8_t** tab, std::atomic<int>& n) {
            const int have = n.load() < 8 ? n.load() : 8;
            for (int i = 0; i < have; ++i)
                if (tab[i] == self) return false;
            const int k = n.fetch_add(1);
            if (k >= 8) return false;
            tab[k] = self;
            return true;
        };
        if (haveRec ? once(seenRec, nSeenRec) : once(seen, nSeen))
            ChainObjLogSeh(self, bobj, handSide, pommelJ, haveRec, same, haveRec ? rec.obj : nullptr);
    }
    ULONGLONG t0 = tLog.load();
    if (!t0) {
        if (tLog.compare_exchange_strong(t0, now))
            Log("fp: Blades chain sim pinned to the drawn hands (tChainedWeapon %p, its Blade on Kratos joint %d%s) - the "
                "chain runs from the drawn hand to the drawn Blade", (void*)self, bj, matched ? ", matched" : "");
    } else if (now - t0 >= 10000 && tLog.compare_exchange_strong(t0, now)) {
        const uint32_t np = nPin.exchange(0), ne = nEnd.exchange(0), pc = nPinCm.exchange(0), ec = nEndCm.exchange(0);
        const uint32_t hn = g_chHelperN.exchange(0), hmm = g_chHelperMm.exchange(0), hmax = g_chHelperMaxMm.exchange(0);
        {
            const uint32_t cn = g_carryN.exchange(0), cmm = g_carryMm.exchange(0), cmax = g_carryMaxMm.exchange(0);
            Log("fp: Blades chain carried onto this frame's drawn hands (D-072), 10 s - %u ropes, the start moved %.1f cm (mean, "
                "max %.1f), %u skipped, %u taken back at their next update", cn, cn ? (float)cmm / cn / 10.f : 0.f,
                (float)cmax / 10.f, g_carrySkip.exchange(0), g_carryUndo.exchange(0));
        }
        Log("fp: Blades chain sim, 10 s - %u updates (%u with the Blades put away, %u with the Blade matched to a Blade "
            "point, %u on the hand's drawn Blade object): Kratos joint reads on the drawn joints %u (on his object's own "
            "skeleton %u, the drawn joint itself %u), Blade reads on the drawn Blade %u (its own record %u, its hand's other "
            "Blade %u), Blade link reads %u (no fresh hero copy %u, other skeletons %u) | the rope's start %.1f cm from the "
            "drawn thumb (mean), its end %.1f cm from the drawn Blade's pommel | chains of other weapons left as the game's %u "
            "| the game's own rope end (Blade joint 44) %.1f cm from its visible pommel (mean, max %.1f, %u reads)",
            g_chUpd.exchange(0), g_chUpdRest.exchange(0), g_chMatched.exchange(0), nOnObj.exchange(0), g_chHero.exchange(0),
            g_chHeroAlt.exchange(0), g_chAbs.exchange(0), g_chBlade.exchange(0), g_chObj.exchange(0), g_chObjOther.exchange(0),
            g_chLink.exchange(0), g_chStale.exchange(0), g_chOther.exchange(0), np ? (float)pc / np : -1.f,
            ne ? (float)ec / ne : -1.f, g_chForeign.exchange(0), hn ? (float)hmm / hn / 10.f : -1.f, (float)hmax / 10.f, hn);
    }
}

void HeroCopyBody(int64_t* inst, const DrawPlan& plan) {
    uint8_t* skel = (uint8_t*)inst[2];
    float* m = (float*)inst[3];
    if (!m) return;
    if (g_rig.skel != skel || g_rig.count != *(short*)(skel + 0xba)) {
        g_haveHinge[0] = g_haveHinge[1] = false;
        if (g_rig.skel && g_inBoat.exchange(false)) Log("fp: boat state reset (a new hero - level / save load)");
        if (!BuildRig(skel)) { g_rig.skel = nullptr; return; }
    }
    const Rig& r = g_rig;
    const int n = r.count;
    HeroPub& pub = g_pub;
    const uint32_t copyEpoch = Epoch();  // (the axe placement, the effects and the publish below share it)
    pub.valid = false;
    pub.count = n;
    memcpy(pub.orig, m, (size_t)n * sizeof(Mat4));
    // 2018 FreezeLocal (D-062 HOLD, D-028 throw, D-232 / D-233 hits): while the hold weight is 0 the pose is remembered
    // every frame; while it is above 0 the drawn body is that pose, blended back with the weight (each joint's basis made
    // orthonormal again, D-090: no shear). Not the arms - the IK below puts them on the controllers - nor the root: the
    // game still moves him. Only the drawing: pub.orig stays the game's pose (items are corrected from where the game put
    // them)
    const float hcw = fminf(fmaxf(plan.holdW, 0.f), 1.f), hm = fminf(fmaxf(plan.manualW, 0.f), 1.f);
    if (hcw <= 0.f) {
        memcpy(g_calm, m, (size_t)n * sizeof(Mat4));
        g_calmCount = n;
    }
    // GoW 2018 D-307 / D-308 (FreezeLocal's manual source): the standing pose, remembered every 250 ms while Kratos stands
    // still on the ground; the seated pose of the first frame rowing by hand draws
    {
        static ULONGLONG standAt = 0;
        static int lastKind = 0;
        const ULONGLONG t = GetTickCount64();
        if (hcw <= 0.f && hm <= 0.f && plan.standCalm && t - standAt >= 250) {
            standAt = t;
            memcpy(g_stand, m, (size_t)n * sizeof(Mat4));
            g_standCount = n;
        }
        if (plan.manualKind == 2 && hm > 0.f && lastKind != 2) {
            memcpy(g_seat, m, (size_t)n * sizeof(Mat4));
            g_seatCount = n;
            // GoW 2018 D-181 / D-219c: the boat's view at this held pose's eyes (fp_gowr) - not the game's animated ones
            if (r.eyeL > 0 && r.eyeR > 0 && r.eyeL < n && r.eyeR < n) {
                const V3 e = (Pos(g_seat[r.eyeL]) + Pos(g_seat[r.eyeR])) * 0.5f;
                g_seatEye[0] = e.x;
                g_seatEye[1] = e.y;
                g_seatEye[2] = e.z;
                g_seatEyeOk = std::isfinite(e.x) && std::isfinite(e.y) && std::isfinite(e.z);
            }
            Log("manual row: the seated pose taken (%d joints) - its eyes %.2f m up, %.2f m along his root's z (the boat's view "
                "there, D-181)", n, g_seatEye[1].load(), g_seatEye[2].load());
        }
        lastKind = hm > 0.f ? plan.manualKind : 0;
        if (lastKind != 2) g_seatEyeOk = false;
    }
    const Mat4* heldSrc = g_calm;
    int heldCount = g_calmCount;
    float hw = hcw;
    bool manualHeld = false;
    if (hm > hcw) {
        if (plan.manualKind == 1 && g_standCount == n) { heldSrc = g_stand; heldCount = n; hw = hm; manualHeld = true; }
        else if (plan.manualKind == 2 && g_seatCount == n) { heldSrc = g_seat; heldCount = n; hw = hm; manualHeld = true; }
    }
    const bool frozen = hw > 0.f && heldCount == n;
    if (frozen) {
        if (hw >= 1.f) {
            memcpy(m + 16, heldSrc + 1, (size_t)(n - 1) * sizeof(Mat4));
        } else {
            for (int j = 1; j < n; ++j) {
                float* a = m + (size_t)j * 16;
                Store(a, BlendPose(Load(a), heldSrc[j], hw));  // (core/blend.h: rotation slerped, no shrink)
            }
        }
        if (++g_frozenFrames <= 3 || g_frozenFrames % 600 == 0)
            Log("drawbody: the drawn body keeps the pose from before the move (weight %.2f, %llu frames)", hw,
                (unsigned long long)g_frozenFrames);
    }
    // GoWR owner 2026-10-26 ("during light attack punches in first person with motion controls the attack animation isn't
    // frozen; the shield still opens a little"): 2018 FreezeLocal hands the frozen LOCALS to the pose builder, so every
    // joint - the IK'd arms' children too - is the calm pose. Here the copy is worlds: the joints under a moved (IK'd)
    // joint were rebuilt from the GAME's local (pub.orig[j] x g_D[parent]) - under the forearms (the shield's mount 1067 ->
    // 1178, the bracer joints 1065 .. 1073) and the wrists that is the attack's own animation. While held they are rebuilt
    // from the frozen pose's local now (base[j] x base[parent]^-1 x the drawn parent); g_D keeps meaning game -> drawn
    static Mat4 frozenBase[kMaxJ];
    if (frozen) memcpy(frozenBase, m, (size_t)n * sizeof(Mat4));
    const Mat4* base = frozen ? frozenBase : pub.orig;
    const Mat4 root = pub.orig[0];
    Mat4 rootD = root;
    // 2. the facing about the eyes. GoWR owner 2026-10-26 ("during punches or axe attacks sometimes Kratos' body isn't
    // frozen - it shows a few centimetres in front of me, the view doesn't move with it"; owner log: axe attacks while
    // running, each cancelled into Axe_Run_Start#navAxeRunBStartTurn180R - the game's root turning up to 180 deg while
    // the drawn pose is still held): the body was turned about the GAME's animated eyes, which an attack's lunge or a
    // turning run start carries 0.2 m and more away from the held pose's eyes - turned by up to 180 deg about that point,
    // the held body swung off the view. GoW 2018 D-114: the body turns about ITS OWN eye (here the eyes of the pose that
    // is drawn - the held one while frozen) and, while held, is moved horizontally so that eye stays under the view's
    // (at most 0.5 m; gowrvr.ini body_under_view 0 = off; 10 s log line)
    V3 eyeC{0, 0, 0};
    const bool haveEye = r.eyeL > 0 && r.eyeR > 0;
    if (haveEye) eyeC = (Pos(base[r.eyeL]) + Pos(base[r.eyeR])) * 0.5f;
    else if (r.head > 0) eyeC = Pos(base[r.head]);
    if (plan.bodyTurn) {
        const V3 pivot = haveEye || r.head > 0 ? XformPoint(eyeC, root) : Pos(root);
        const float d = WrapPi(plan.bodyYaw - YawOf(root));
        if (fabsf(d) > 1e-4f) rootD = Mul(root, YawAbout(pivot, d));
    }
    const bool shifted = plan.rootShift[0] != 0.f || plan.rootShift[1] != 0.f || plan.rootShift[2] != 0.f;
    if (shifted)
        for (int i = 0; i < 3; ++i) rootD.m[3][i] += plan.rootShift[i];
    {
        static const bool underOn = config::GetFloat("body_under_view", 1.f) > 0.5f;
        static float maxSh = 0.f;
        static uint32_t shN = 0;
        static ULONGLONG shLog = 0;
        if (underOn && frozen && !manualHeld && plan.bodyTurn && plan.viewEyeValid && (haveEye || r.head > 0)) {
            const V3 de = XformPoint(eyeC, rootD);
            float sx = plan.viewEye[0] - de.x, sz = plan.viewEye[2] - de.z;
            const float sl = sqrtf(sx * sx + sz * sz);
            if (sl > 0.5f) { sx *= 0.5f / sl; sz *= 0.5f / sl; }
            if (std::isfinite(sx) && std::isfinite(sz)) {
                rootD.m[3][0] += sx * hw;
                rootD.m[3][2] += sz * hw;
                maxSh = fmaxf(maxSh, sl);
                ++shN;
            }
        }
        if (const ULONGLONG t = GetTickCount64(); shN && t - shLog > 10000) {
            shLog = t;
            Log("drawbody: the held body kept under the view (D-114), 10 s - %u frames, its eye up to %.2f m off the view's "
                "before the shift", shN, maxSh);
            maxSh = 0.f;
            shN = 0;
        }
    }
    // [ROOMSCALE 2026-12-09] Detroit's body under the head (fp/roomscalerules.h; the plan from fp_gowr): the drawn body moved
    // by the headset's lean (after D-114 above, so a held body lands at the view's eye plus the lean) and down by the
    // physical crouch along the root's up, capped where a leg cannot follow (hip-to-ankle 0.42 x the leg, Detroit
    // legCrouchLimit on this pose); the legs are bent back onto the floor before the children pass below. Before the arms:
    // their targets go into the root's frame through rootD. Reverse: docs/reverse_bodyfollow_20261209/README.md
    float rsDrop = 0.f;
    V3 rsFwd{0.f, 0.f, -1.f};
    {
        static uint32_t leanN = 0, dropN = 0, capN = 0;
        static float leanMax = 0.f, dropMax = 0.f, askMax = 0.f;
        static ULONGLONG rsLog = 0;
        const float lx = plan.lean[0], lz = plan.lean[2];
        if ((lx != 0.f || lz != 0.f) && std::isfinite(lx) && std::isfinite(lz)) {
            rootD.m[3][0] += lx;
            rootD.m[3][2] += lz;
            const float ll = sqrtf(lx * lx + lz * lz);
            if (ll > 0.01f) { ++leanN; leanMax = fmaxf(leanMax, ll); }
        }
        if (plan.crouch > 0.f && std::isfinite(plan.crouch) && r.legOk) {
            float limit = roomscale::kCrouchMaxDrop;
            for (int s = 0; s < 2; ++s)
                limit = fminf(limit, roomscale::LegCrouchLimit(Pos(Load(m + (size_t)r.legHip[s] * 16)),
                                                               Pos(Load(m + (size_t)r.legKnee[s] * 16)),
                                                               Pos(Load(m + (size_t)r.legAnkle[s] * 16))));
            V3 fwd;
            if (roomscale::BodyForward(Pos(Load(m + (size_t)r.legHip[0] * 16)), Pos(Load(m + (size_t)r.legHip[1] * 16)), &fwd))
                rsFwd = fwd;
            rsDrop = fminf(plan.crouch, fmaxf(limit, 0.f));
            if (rsDrop > 0.f) {
                const V3 up = Norm(Row(rootD, 1), V3{0.f, 1.f, 0.f});
                rootD.m[3][0] -= up.x * rsDrop;
                rootD.m[3][1] -= up.y * rsDrop;
                rootD.m[3][2] -= up.z * rsDrop;
                ++dropN;
                dropMax = fmaxf(dropMax, rsDrop);
            }
            askMax = fmaxf(askMax, plan.crouch);
            if (rsDrop < plan.crouch - 1e-3f) ++capN;
        }
        if (const ULONGLONG t = GetTickCount64(); (leanN || dropN || capN) && t - rsLog > 10000) {
            rsLog = t;
            Log("drawbody: the body follows the head, 10 s - moved by the lean in %u copies (up to %.2f m); crouched in %u (up to "
                "%.2f m, asked up to %.2f, %u capped by the legs)", leanN, leanMax, dropN, dropMax, askMax, capN);
            leanN = dropN = capN = 0;
            leanMax = dropMax = askMax = 0.f;
        }
    }
    const Mat4 rootDInv = AffineInverse(rootD);
    {   // 2018 HeroMoving (D-072): the game root moved > 5 mm since the last copy
        static V3 lastRoot{0, 0, 0};
        g_heroMoving = Len(Pos(root) - lastRoot) > 0.005f;
        lastRoot = Pos(root);
    }
    // 3. arms
    memset(g_dirty, 0, (size_t)n);
    ArmWork arm[2];
    BodyDrawState st;
    st.valid = true;
    static const bool pinOn = config::GetFloat("shoulder_pin", 1.f) > 0.5f;
    // GoWR owner 2026-10-26 ("fix it so the left arm doesn't move the left chest - make the left chest stable no matter
    // what"): the left clavicle stays pinned on the chest - no slide toward a target beyond the left arm's reach (the
    // arm stops short instead); the right keeps 2018's 0.25 m. gowrvr.ini shoulder_slide_max_left / shoulder_slide_max
    // GoWR owner 2026-11-28 ("the right chest can be moved by right arm motion controlled so fix that"): the right too -
    // its clavicle carries the shoulder pad RightPadOne1..3 and on it the chest strap / buckles (RightChestStrap1..3,
    // RightFrontBuckle1), so the 0.25 m slide dragged the right chest after the hand. Right default 0 (2018's 0.25 m:
    // shoulder_slide_max 0.25)
    static const float slideMaxR = config::GetFloat("shoulder_slide_max", 0.f),
                       slideMaxL = config::GetFloat("shoulder_slide_max_left", 0.f);
    // GoWR owner 2026-11-29 15:04 (Atreus' bow: "when pulling the bow string, the whole bow starts to shake and there is an
    // offset"; the log: his right arm 0.07 .. 0.12 m short of the controller - "arms L 1 R 1 (short 0.02 / 0.11 m)" - his
    // arms are a teenager's, the player's an adult's). The bow rides his drawn right wrist (the rig's holster place), so it
    // sat that far from the VR hand, and with the arm at its full reach the wrist hangs on his shoulder: while aiming the
    // game turns him on the spot (BowAimTurnOnSpotR / L every few hundred ms, BowAimIdle) and the out-of-reach wrist - the
    // bow - swayed with the shoulders. As Atreus his clavicle slides toward a target beyond the arm's reach (GoW 2018's
    // arms.cpp rule, 2018's 0.25 m; the chest pins keep the straps on the chest) up to atreus_shoulder_slide_max (0.15 m):
    // the hand reaches the controller, the bow stays in it. Kratos: unchanged (shoulder_slide_max / _left, 0)
    static const float slideAtreus = fmaxf(config::GetFloat("atreus_shoulder_slide_max", 0.15f), 0.f);
    const bool atreusArms = !PlayerIsKratos();
    const float armW = fminf(fmaxf(plan.armW, 0.f), 1.f);
    // GoWR 2026-11-30: the hand targets - the controllers', but with Atreus' bow in the VR hand the bow hand turned with the
    // draw and the string hand stopped at a full draw (BowArmTargets, fp/bowrules.h)
    Mat4 handT[2] = {plan.hand[0], plan.hand[1]};
    if (atreusArms) BowArmTargets(r, plan, handT, copyEpoch);
    // GoW 2018 D-308b .. D-308e (GoWR owner 2026-12-10: "the stick paddle in hands ... most of the time its not and its stay at
    // the game boat position"): rowing by hand - the paddle placed by the top hand (its wrist where the controller puts it),
    // pointed along the line to the other hand, its blade turned to the bow (fp/paddlerules.h Frame), and BOTH wrists put on it
    // the way the game's own fists hold it (fp/paddlegrips.h, decoded from navBoatIdleR / navBoatIdleLeft; the lower one
    // row_low_in 0.10 m up the shaft, 2018 D-308e). The paddle object rides on the drawn top wrist (Correct)
    g_paddleUse = PaddleUse{};
    if (plan.rowPaddle && !atreusArms && r.armOk[0] && r.armOk[1] && plan.arm[0] && plan.arm[1] && armW > 0.01f) {
        const int side = plan.rowSide ? 1 : 0, top = paddle::TopHand(side), low = 1 - top;
        const Mat4 topWrist = Mul(r.wristFromHand[top], handT[top]);
        const V3 lowCtrl = Pos(Mul(r.wristFromHand[low], handT[low]));
        static const float lowIn = fminf(fmaxf(config::GetFloat("row_low_in", 0.10f), -0.3f), 0.5f);
        Mat4 P;
        if (Finite(topWrist) && paddle::Frame(side, Pos(topWrist), V3{plan.rowDir[0], plan.rowDir[1], plan.rowDir[2]},
                                              V3{plan.rowBow[0], plan.rowBow[1], plan.rowBow[2]}, &P)) {
            for (int s = 0; s < 2; ++s) {
                const Mat4 t = Mul(AffineInverse(r.wristFromHand[s]), paddle::WristOn(side, s, P, lowIn));
                if (Finite(t)) handT[s] = t;
            }
            g_paddleUse.epoch = copyEpoch;
            g_paddleUse.side = side;
            g_paddleUse.on = true;
            ++g_paddleFrames;
            const int off = (int)(Len(Pos(Mul(r.wristFromHand[low], handT[low])) - lowCtrl) * 1000.f);
            if (off > g_paddleLowOffMm.load()) g_paddleLowOffMm = off;
            static ULONGLONG at = 0;
            if (const ULONGLONG t = GetTickCount64(); t - at > 10000) {
                at = t;
                Log("manual row: the paddle in the hands, 10 s - %llu frames with both wrists on its grips (the paddle on his %s, the "
                    "%s hand on the T-grip; the lower wrist up to %.2f m from its controller - the controllers only aim the shaft, "
                    "D-308d), %llu paddle passes put in the drawn top fist", (unsigned long long)g_paddleFrames.exchange(0),
                    side ? "right" : "left", top ? "right" : "left", g_paddleLowOffMm.exchange(0) / 1000.f,
                    (unsigned long long)g_paddlePlaced.exchange(0));
            }
        }
    }
    for (int s = 0; s < 2; ++s) {
        const bool controlled = plan.arm[s] && r.armOk[s] && armW > 0.01f;
        // the pin samples the animation's shoulder while authored for a while; the very first time also at the start
        g_authoredFrames[s] = controlled ? 0 : g_authoredFrames[s] + 1;
        if (pinOn && (g_authoredFrames[s] > 60 || !g_pin[s].valid)) CapturePin(s, m);
        if (!controlled) continue;
        const Mat4 hc = Mul(handT[s], rootDInv);
        // the animated arm, kept for the blend with the animation (armW < 1)
        const int js[3] = {r.upper[s], r.lower[s], r.wrist[s]};
        Mat4 anim[4];
        for (int k = 0; k < 3; ++k) anim[k] = Load(m + (size_t)js[k] * 16);
        // the clavicle: pinned on the current chest, slid toward a target beyond the arm's reach; the arm rides on it
        bool clavMoved = false;
        Mat4 C1{}, Dc{};
        if (pinOn && g_pin[s].valid && r.clav[s] > 0 && r.clavChest[s] > 0) {
            anim[3] = Load(m + (size_t)r.clav[s] * 16);
            C1 = Mul(g_pin[s].local, Load(m + (size_t)r.clavChest[s] * 16));
            Dc = Mul(AffineInverse(anim[3]), C1);  // the drawn clavicle (the held pose while frozen) -> the pinned one
            const V3 S0 = Pos(Mul(anim[0], Dc));
            const float la = Len(Pos(anim[1]) - Pos(anim[0])), lb = Len(Pos(anim[2]) - Pos(anim[1]));
            const V3 toT = Pos(hc) - S0;
            const float dist = Len(toT), reach = la + lb - 0.018f;
            const float slideMax = atreusArms ? fmaxf(s ? slideMaxR : slideMaxL, slideAtreus) : s ? slideMaxR : slideMaxL;
            if (slideMax > 0.f && dist > reach && dist > 1e-4f) {
                const V3 sh = toT * (fminf(dist - reach, slideMax) / dist);
                C1.m[3][0] += sh.x; C1.m[3][1] += sh.y; C1.m[3][2] += sh.z;
                Dc = Mul(AffineInverse(anim[3]), C1);
            }
            if (Finite(C1)) {
                // the animated arm carried by the pinned clavicle, the solve starts from it
                for (int k = 0; k < 3; ++k) Store(m + (size_t)js[k] * 16, Mul(anim[k], Dc));
                clavMoved = true;
            }
        }
        arm[s] = SolveArm(s, m, hc);
        if (!arm[s].done) {
            for (int k = 0; k < 3; ++k) Store(m + (size_t)js[k] * 16, anim[k]);
            continue;
        }
        st.reachShort[s] = arm[s].short_;
        Mat4 nv[4] = {arm[s].newUpper, arm[s].newLower, arm[s].newWrist, C1};
        const int nj = clavMoved ? 4 : 3;
        const int jj[4] = {js[0], js[1], js[2], r.clav[s]};
        for (int k = 0; k < nj; ++k) {
            // partial: mixed with the animated arm (blend in / out of ANIMATE moves), no shear. GoWR 2026-11-28: the
            // animated and the motion-controlled arm can be 150 deg apart - the entry-wise mix shrank the drawn arm and
            // hand to 0.24 for 0.1 .. 0.2 s at run starts / turns / sheathing (owner trace); now slerped
            if (armW < 0.999f) nv[k] = BlendPose(anim[k], nv[k], armW);
            Store(m + (size_t)jj[k] * 16, nv[k]);
            g_D[jj[k]] = Mul(AffineInverse(pub.orig[jj[k]]), nv[k]);
            g_dirty[jj[k]] = 1;
        }
        static bool told[2] = {false, false};
        if (clavMoved && !told[s]) {
            told[s] = true;
            Log("arms: %s clavicle pinned (%llu samples of the animation), slide up to %.2f m", s ? "right" : "left",
                (unsigned long long)g_pin[s].samples, s ? slideMaxR : slideMaxL);
        }
    }
    // 4a. GoW 2018 ArmsApply: the attach joints held by the hands (forearm chains; in Blades mode their fixed grips, the
    // free L2 moves, the flip)
    AttachApply(m, m, pub, base, hw, g_heroMoving, root, rootD);
    // 4. weapon points held by a moved hand (not already placed above)
    for (int w = 0; w < kNumWeaponPts; ++w) {
        const int j = r.weapon[w];
        int carrier = -1;
        if (j > 0) {
            float best = config::GetFloat("hand_carry_dist", 0.25f);
            for (int s = 0; s < 2; ++s) {
                if (r.wrist[s] <= 0) continue;
                const float dd = Len(Pos(pub.orig[j]) - Pos(pub.orig[r.wrist[s]]));
                if (dd < best) { best = dd; carrier = s; }
            }
        }
        if (w == kMaskPt && carrier >= 0 && !MaskMoveNow()) carrier = -1;  // (GoWR 2026-12-07: the stowed Mask stays)
        if (w == kMaskPt && carrier >= 0) {
            static std::atomic<ULONGLONG> maskLogAt{0};
            if (const ULONGLONG t = GetTickCount64(); t - maskLogAt.load() > 10000) {
                maskLogAt = t;
                Log("fp: Atreus' Mask in his %s hand (%s) - carried by the drawn hand with the game's grip (%.3f m from the wrist)",
                    carrier ? "right" : "left", FpAnimName(), Len(Pos(pub.orig[j]) - Pos(pub.orig[r.wrist[carrier]])));
            }
        }
        g_weaponCarrier[w] = carrier;
        if (carrier >= 0 && g_dirty[r.wrist[carrier]] && !g_dirty[j]) {
            const int cw = r.wrist[carrier];
            Mat4 nw = frozen ? Mul(Mul(base[j], AffineInverse(base[cw])), Load(m + (size_t)cw * 16))
                             : Mul(pub.orig[j], g_D[cw]);
            // GoW 2018 D-088 (owner 2018: "move the axe in the hand a tiny bit backwards, it overlaps one of the fingers"):
            // the axe point in a motion-controlled right hand gets an offset in the hand's frame - x the hand's lateral
            // (index -> little finger), y along the fingers (wrist -> middle knuckle), z its palm normal: axe_grip_y -0.015
            // = 1.5 cm back toward the wrist; with the arm's motion-control weight (2018 D-213: the axe blends like the arm)
            if (w == 0 && carrier == 1 && plan.arm[1] && AxeInHand() && r.finger[1][2][0] > 0) {
                static const float gx = config::GetFloat("axe_grip_x", 0.f), gy = config::GetFloat("axe_grip_y", -0.015f),
                                   gz = config::GetFloat("axe_grip_z", 0.f);
                const Mat4 Wd = Load(m + (size_t)r.wrist[1] * 16), hc = Mul(plan.hand[1], rootDInv);
                const V3 along = Norm(Pos(Mul(pub.orig[r.finger[1][2][0]], g_D[r.wrist[1]])) - Pos(Wd));
                const V3 off = (Norm(Row(hc, 0)) * gx + along * gy + Norm(Row(hc, 1)) * gz) * armW;
                nw.m[3][0] += off.x; nw.m[3][1] += off.y; nw.m[3][2] += off.z;
            }
            Store(m + (size_t)j * 16, nw);
            g_D[j] = Mul(AffineInverse(pub.orig[j]), nw);
            g_dirty[j] = 1;
        }
        const bool seen = GetTickCount64() - g_weaponSeen[w].load() < 500;
        if (carrier >= 0 && seen) st.holding[carrier] = true;
        if (w == 0 && carrier == 1 && seen) st.axeInRight = true;
        if (w == 4 && carrier == 0 && seen) st.shieldOnLeft = true;
    }
    {
        const ULONGLONG now = GetTickCount64();
        for (int s = 0; s < 2; ++s) {
            const bool c = now - g_handCarry[s].load() < 500;
            if (c) st.holding[s] = true;
            if (g_carryWas[s] && !c && g_carryLogs.fetch_add(1) < 200)
                Log("drawbody: the %s hand no longer carries '%s'", s ? "right" : "left", g_carryName[s]);
            g_carryWas[s] = c;
        }
        if (now - g_axeCarry.load() < 500) st.axeInRight = true;
        if (now - g_shieldCarry.load() < 500) st.shieldOnLeft = true;
        // the game has the axe point (JOMeleeWeapon1) in the right hand, the VR hand moves it, and no item followed it
        // for 2 s: log once what is on / near the hands (the `itemdiag` lines), so a log shows what the axe hangs on
        if (plan.arm[1] && g_weaponCarrier[0].load() == 1 && !st.holding[1]) {
            if (!g_axePtSince) g_axePtSince = now;
            if (!g_autoDiagDone && now - g_axePtSince > 2000) {
                g_autoDiagDone = true;
                Log("drawbody: the axe point is in the right game hand but no item follows it for 2 s - logging what is "
                    "on / near the hands (once a session)");
                DrawBodyItemDiag(600);
            }
        } else {
            g_axePtSince = 0;
        }
    }
    // 5 + 6. one pass in joint order: fingers explicitly, everything else follows its parent's change
    // (2018: a held weapon is a closed fist from the curl inputs - fp_gowr FingerCurls - not the game's grip pose)
    const bool fingersOn[2] = {plan.fingers[0] && r.fingersOk[0] && g_dirty[r.wrist[0] > 0 ? r.wrist[0] : 0],
                               plan.fingers[1] && r.fingersOk[1] && g_dirty[r.wrist[1] > 0 ? r.wrist[1] : 0]};
    {   // playbook 14.13 point 6: say per hand which path its fingers take, and why (on every change, at most 40 lines)
        static int lastPath[2] = {-1, -1}, lines = 0;
        for (int s = 0; s < 2; ++s) {
            const bool armOn = r.wrist[s] > 0 && g_dirty[r.wrist[s]];
            const int path = fingersOn[s] ? 0 : !armOn ? 1 : !r.fingersOk[s] ? 2 : 3;
            if (path != lastPath[s] && lines < 40) {
                ++lines;
                static const char* kWhy[4] = {"the controller (grip / trigger / finger sensing, own-hinge curl)",
                                              "the animation (the arm is not on the controller)",
                                              "the animation (no finger joints / bind pose on this rig)",
                                              "the game's own grip (the Blades are held, D-049)"};
                Log("arms: %s hand fingers follow %s", s ? "right" : "left", kWhy[path]);
            }
            lastPath[s] = path;
        }
    }
    // D-088 v2: the hand pose with a held weapon - learned in a plain idle, used while the weapon is held
    int handOf[2] = {HandWeapon(0), HandWeapon(1)};
    bool usePose[2] = {false, false};
    {
        static const bool handPoseOn = config::GetFloat("hand_pose_learn", 1.f) > 0.5f;
        const bool learn = CombatHeroIdle() && CombatHoldWeight() <= 0.001f && !g_heroMoving;
        for (int s = 0; s < 2 && handPoseOn; ++s) {
            HandPose& hp = g_handPose[s];
            if (!handOf[s] || !r.ordered || r.wrist[s] <= 0 || !g_dirty[r.wrist[s]]) continue;
            if (learn) {
                int k = 0;
                for (int j = r.wrist[s] + 1; j < n && k < 96; ++j) {
                    int a = r.parent[j], d = 0;
                    while (a > 0 && a != r.wrist[s] && d < 8) { a = r.parent[a]; ++d; }
                    // under this wrist, not a weapon point; the curled finger segments too unless the fingers keep the
                    // game's grip (the Blades, D-049 - then 2018's learned hand pose covers every finger joint)
                    // (the thumb's first joint is a base, like the palm joints - 2018 learned the bases too)
                    if (a != r.wrist[s] || r.role[j] == 2 || (r.role[j] == 1 && fingersOn[s] && j != r.finger[s][0][0])) continue;
                    const Mat4 loc = Mul(pub.orig[j], AffineInverse(pub.orig[r.parent[j]]));
                    if (!hp.have || hp.weapon != handOf[s] || hp.j[k] != j) hp.loc[k] = loc;
                    else {
                        hp.loc[k] = BlendPose(hp.loc[k], loc, 0.05f);  // (core/blend.h: rotation slerped, no shrink)
                    }
                    hp.j[k++] = j;
                }
                if (!hp.have || hp.weapon != handOf[s])
                    Log("arms: %s hand pose with the %s learned (idle) - kept while it holds it", s ? "right" : "left",
                        handOf[s] == 1 ? "axe" : handOf[s] == 3 ? "spear" : handOf[s] == boo::kWeapon ? "Blade of Olympus" : "Blades");
                hp.n = k;
                hp.weapon = handOf[s];
                hp.have = k > 0;
            }
            usePose[s] = hp.have && hp.weapon == handOf[s];
        }
    }
    auto PoseLocal = [&](int j, Mat4* out) {  // the learned local of a hand joint (false: not one)
        for (int s = 0; s < 2; ++s) {
            if (!usePose[s]) continue;
            const HandPose& hp = g_handPose[s];
            for (int k = 0; k < hp.n; ++k)
                if (hp.j[k] == j) { *out = hp.loc[k]; return true; }
        }
        return false;
    };
    // [ROOMSCALE 2026-12-09] the physical crouch's legs (Detroit solveCrouchLegs, fp/roomscalerules.h): each ankle back up by
    // the drop (feet where they were), thigh and shin bent with the knee forward; the children pass below carries the leg's
    // twist / armour / toe joints with them
    if (rsDrop > 0.f && r.legOk) {
        static uint32_t solved = 0;
        static float kneeMin = 1.f;
        for (int s = 0; s < 2; ++s) {
            const int js[3] = {r.legHip[s], r.legKnee[s], r.legAnkle[s]};
            Mat4 th = Load(m + (size_t)js[0] * 16), sh = Load(m + (size_t)js[1] * 16), ft = Load(m + (size_t)js[2] * 16);
            float ahead = 0.f;
            if (!roomscale::SolveCrouchLeg(th, sh, ft, rsDrop, rsFwd, &ahead)) continue;
            const Mat4 nv[3] = {th, sh, ft};
            for (int k = 0; k < 3; ++k) {
                Store(m + (size_t)js[k] * 16, nv[k]);
                g_D[js[k]] = Mul(AffineInverse(pub.orig[js[k]]), nv[k]);
                g_dirty[js[k]] = 1;
            }
            ++solved;
            kneeMin = fminf(kneeMin, ahead);
        }
        static ULONGLONG legLog = 0;
        if (const ULONGLONG t = GetTickCount64(); t - legLog > 10000) {
            legLog = t;
            Log("drawbody: physical crouch - %u legs bent back onto the floor in 10 s (the knee at least %.2f m ahead of the "
                "hip-ankle line)", solved, kneeMin);
            solved = 0;
            kneeMin = 1.f;
        }
    }
    if (r.ordered) {
        for (int j = 1; j < n; ++j) {
            if (g_dirty[j]) continue;  // set above
            const int p = r.parent[j];
            if (r.role[j] == 1) {
                // which finger joint
                int fs = -1, ff = -1, fg = -1;
                for (int s = 0; s < 2 && fs < 0; ++s)
                    for (int f = 0; f < 5 && fs < 0; ++f)
                        for (int g = 0; g < 3; ++g)
                            if (r.finger[s][f][g] == j) { fs = s; ff = f; fg = g; break; }
                // the thumb's first joint is its base: it follows the hand like the palm joints (below)
                if (fs >= 0 && fingersOn[fs] && g_dirty[p] && !(ff == 0 && fg == 0)) {
                    // GoW 2018 arms.cpp SolveArm, 1:1 (GoWR owner: "the hands are badly done" - thumbs closing the wrong
                    // way, middle / ring not curling: the bend was about the controller's axes): absolute from the
                    // hand-carried base (the palm joint / the thumb's first joint, the animation's local on the drawn
                    // wrist): every finger bone runs along its joint's +Y and bending turns Y toward -Z about the joint's
                    // X, same sign on both hands. MEASURED on GoWR's rig as on 2018's (tools/re/handaxis_gowr.py, handdump
                    // idle 2026-10-21: every bone (0 1 0) in its joint's frame, the game's own curl about the joint's
                    // (-1 0 0), both hands). phi = 4 deg (a slight relaxed bend) + (max - 4) x curl; thumb 30 / 45, the
                    // others 80 / 95 / 65
                    static const float maxDeg[5][3] = {{0, 30, 45}, {80, 95, 65}, {80, 95, 65}, {80, 95, 65}, {80, 95, 65}};
                    // Playbook 14.12 / 14.13 (2026-11-28, tools/re/fingercheck_gowr.py, docs/visuals/rigs/fingercheck_14_13.txt):
                    // the game curls every finger joint about its OWN bind X (handaxis_gowr: (-1.00 +-0.12 +-0.10) on
                    // both hands), but the rule above turned each segment about its PARENT's X from the parent's frame -
                    // segment A of a long finger started from the palm joint's frame and lost the rig's rest splay
                    // (index / little A rest 22 .. 32 deg, mostly not about X): against the game's own idle hand the
                    // little fingers' nails stood 17 .. 18 deg sideways (14.13 limit 6). Now each segment is its bind
                    // local on the drawn parent (the rest shape), turned about its own X by phi less the rest's own curl,
                    // so the curl amounts stay 2018's tuning and the hinge is the game's: little 2.7 / 3.7 deg sideways,
                    // worst finger 7.9 (index - the game's own idle is ~9 deg off a pure hinge); lengths, hinges and
                    // nails square on every joint of both hands of Kratos, teen and young Atreus. gowrvr.ini
                    // finger_own_hinge 0 = the rule above
                    static const bool ownHinge = config::GetFloat("finger_own_hinge", 1.f) > 0.5f;
                    const float curl = fminf(fmaxf(plan.curl[fs][ff], 0.f), 1.f);
                    float phiDeg = 4.f + (maxDeg[ff][fg] - 4.f) * curl;
                    // (GoWR 2026-11-30 12:41: a pose by segment - the draw hand round the string, fp_gowr DrawHookPose)
                    if (const float pw = fminf(fmaxf(plan.fingerPoseW[fs], 0.f), 1.f); pw > 0.f)
                        phiDeg += (plan.fingerDeg[fs][ff][fg] - phiDeg) * pw;
                    const Mat4 Pn = Load(m + (size_t)p * 16);  // the previous joint as drawn (already final)
                    const float len = Len(Pos(pub.orig[j]) - Pos(pub.orig[p]));  // the bone length (the animation's)
                    Mat4 nj = Pn;
                    if (ownHinge) {
                        Mat4 base = Pn;
                        SetPos(base, V3{0, 0, 0});
                        nj = Mul(r.fingerRest[fs][ff][fg], base);  // the rest shape on the drawn parent
                        phiDeg -= r.fingerRestCurl[fs][ff][fg];
                    }
                    const float phi = phiDeg * 0.0174533f, c = cosf(phi), sn = sinf(phi);
                    const V3 Y = Row(nj, 1), Z = Row(nj, 2);
                    SetRow(nj, 1, Y * c - Z * sn);
                    SetRow(nj, 2, Z * c + Y * sn);
                    SetPos(nj, Pos(Pn) + Norm(Row(Pn, 1)) * len);
                    if (Finite(nj)) {
                        Store(m + (size_t)j * 16, nj);
                        g_D[j] = Mul(AffineInverse(pub.orig[j]), nj);
                        g_dirty[j] = 1;
                        continue;
                    }
                }
            }
            Mat4 pl;
            if (p > 0 && g_dirty[p] && (usePose[0] || usePose[1]) && PoseLocal(j, &pl)) {
                const Mat4 nj = Mul(pl, Load(m + (size_t)p * 16));  // the learned hand pose on the drawn parent
                if (Finite(nj)) {
                    Store(m + (size_t)j * 16, nj);
                    g_D[j] = Mul(AffineInverse(pub.orig[j]), nj);
                    g_dirty[j] = 1;
                    continue;
                }
            }
            if (p > 0 && g_dirty[p]) {
                if (frozen) {  // (the frozen pose's local on the drawn parent - above)
                    const Mat4 nj = Mul(Mul(base[j], AffineInverse(base[p])), Load(m + (size_t)p * 16));
                    if (Finite(nj)) {
                        Store(m + (size_t)j * 16, nj);
                        g_D[j] = Mul(AffineInverse(pub.orig[j]), nj);
                        g_dirty[j] = 1;
                    }
                    continue;
                }
                const Mat4 nj = Mul(pub.orig[j], g_D[p]);
                Store(m + (size_t)j * 16, nj);
                g_D[j] = g_D[p];
                g_dirty[j] = 1;
            }
        }
    }
    // Playbook 14.13 point 3 (2026-11-28, tools/re/wristcheck_gowr.py on 40 samples of the game's own pose, handdump
    // wrist): the game turns each forearm twist joint <Side>LowerArm1Twist<k> with the wrist by its place along the forearm
    // (right hand: 0.26 / 0.52 / 0.78 / 1.04 at 25 / 49 / 74 / 98 %), every other forearm child is rigid with the forearm
    // (spread 0.0 deg). The pass above carried the twist joints with the forearm's change, which holds arm_twist_share (0.6)
    // of the controller's extra roll while the hand holds all of it - the joint ON the wrist (Twist3, 0.6 cm from it) was
    // 40 % of that roll short of the hand: the skin twisted at the cuff. Now each twist joint is turned about the drawn
    // forearm by its place t (from this frame's animated pose) x the part left at the wrist. Like GoW 2018's (unused)
    // twist-helper step, after the pass: their children (the shield holster 1178 on Twist2) keep the forearm's carry, so
    // the shield and its owner-tuned fold rules (below) are unchanged. gowrvr.ini forearm_twist_spread 0 = off
    {
        static const bool spreadOn = config::GetFloat("forearm_twist_spread", 1.f) > 0.5f;
        static uint64_t spreadFrames = 0;
        bool any = false;
        for (int s = 0; s < 2 && spreadOn; ++s) {
            if (!arm[s].done || r.lower[s] <= 0 || r.wrist[s] <= 0 || Len(arm[s].axis) < 0.5f) continue;
            const float extra = arm[s].wristTwist * armW;
            if (!(fabsf(extra) > 1e-4f) || !std::isfinite(extra)) continue;
            const V3 E = Pos(pub.orig[r.lower[s]]), Wp = Pos(pub.orig[r.wrist[s]]), fo = Wp - E;
            const float l2 = Dot(fo, fo);
            if (l2 < 1e-6f) continue;
            for (int k = 0; k < 5; ++k) {
                const int j = r.twist[s][k];
                if (j <= 0 || j >= n || !g_dirty[j]) continue;
                const float t = fminf(fmaxf(Dot(Pos(pub.orig[j]) - E, fo) / l2, 0.f), 1.f);
                Mat4 cur = Load(m + (size_t)j * 16);
                const V3 keep = Pos(cur);
                SetPos(cur, V3{0, 0, 0});
                Mat4 nj = Mul(cur, AxisAngle(arm[s].axis, extra * t));
                SetPos(nj, keep);
                if (!Finite(nj)) continue;
                Store(m + (size_t)j * 16, nj);
                g_D[j] = Mul(AffineInverse(pub.orig[j]), nj);
                any = true;
            }
        }
        if (any && (++spreadFrames == 1 || spreadFrames % 3600 == 0))
            Log("arms: forearm twist joints turned with the wrist by their place along the forearm (%llu frames, playbook 14.13)",
                (unsigned long long)spreadFrames);
    }
    // the shield's bracer on Kratos himself (GoWR owner 2026-10-26: "you made the inner bit disappear but its outer bit is
    // still there - the point is to make it never open during fist attacks, like the gow 2018 vr mod"): GoWR's shield
    // object folds (ShieldFold) but part of what opens is Kratos' own left forearm - the shield's mount (936 -> 1067 ->
    // 1178, the joint the shield hangs on) and the bracer joints beside it (the lower arm's descendants that are not under
    // the wrist: 1065 .. 1073 and theirs). Their locals are remembered with the shield's folded state; while the shield is
    // held folded they keep those locals on the drawn forearm (blended with the fold's weight)
    {
        static uint8_t* bracerSkel = nullptr;
        static int bracer[96], nBracer = 0;
        static Mat4 bracerLoc[96];
        static uint8_t bracerFlag[96];  // (their visibility flags, inst[4] - see ShieldFold)
        static bool bracerHave = false;
        if (bracerSkel != r.skel) {
            bracerSkel = r.skel;
            nBracer = 0;
            bracerHave = false;
            const int la = r.lower[0], lw = r.wrist[0];
            for (int j = 1; j < n && nBracer < 96 && la > 0 && lw > 0; ++j) {
                bool underLower = false, underWrist = j == lw;
                for (int a = r.parent[j], d = 0; a > 0 && d < 12; a = r.parent[a], ++d) {
                    if (a == lw) underWrist = true;
                    if (a == la) { underLower = true; break; }
                }
                if (underLower && !underWrist) bracer[nBracer++] = j;
            }
            Log("drawbody: %d joints of Kratos' left forearm (the shield's mount / bracer) fold with the shield", nBracer);
        }
        const ULONGLONG nowB = GetTickCount64();
        const FoldState& f = g_fold;
        if (!frozen && f.rememberedAt && nowB - f.rememberedAt < 300 && nBracer > 0) {
            for (int i = 0; i < nBracer; ++i) {
                const int j = bracer[i];
                bracerLoc[i] = Mul(pub.orig[j], AffineInverse(pub.orig[r.parent[j]]));
                if (const uint8_t* fl = (const uint8_t*)inst[4]) bracerFlag[i] = fl[j];
            }
            bracerHave = true;
        }
        float fw = f.wAt && nowB - f.wAt < 150 ? f.wNow : 0.f;
        // the opening rule (ShieldFold) for the bracer itself: Kratos' copy comes before the shield's in a frame, so at an
        // attack's start the shield's weight is a frame late - the bracer more than 2 cm off its folded locals while
        // block (L1) is not held, nor was in the last 0.6 s, is folded this frame (the first 12 logged)
        // (owner log 2026-10-28: outside attacks the forearm's twist joints move 0.04 - 0.19 m with the wrist - this rule
        // held them at stale locals; now only while an attack plays)
        if (bracerHave && fw < 1.f && r.ordered && ShieldFoldActive() && !input::GameBlockHeld() && CombatBusy() &&
            nowB - f.lastBlock > kBlockGraceMs) {
            float off = 0.f;
            int offJ = -1;
            for (int i = 0; i < nBracer; ++i) {
                const int j = bracer[i];
                const float o = Len(Pos(Mul(pub.orig[j], AffineInverse(pub.orig[r.parent[j]]))) - Pos(bracerLoc[i]));
                if (o > off) { off = o; offJ = j; }
            }
            if (off > 0.02f) {
                static int logs = 0;
                static ULONGLONG lastLog = 0;
                if (nowB - lastLog > 400 && logs++ < 12)
                    Log("fp: Kratos' bracer began opening without block (%.2f m off its folded locals at joint %d, parent %d, "
                        "the shield's fold weight %.2f, attack %d, anim '%s') - folded at once", off, offJ,
                        offJ > 0 ? r.parent[offJ] : -1, fw, CombatBusy() ? 1 : 0, FpAnimName());
                lastLog = nowB;
                fw = 1.f;
            }
        }
        if (bracerHave && fw > 0.f && r.ordered) {
            if (uint8_t* fl = (uint8_t*)inst[4]) {
                static int flagLogs = 0;
                for (int i = 0; i < nBracer; ++i) {
                    const int j = bracer[i];
                    if (fl[j] == bracerFlag[i]) continue;
                    if (flagLogs++ < 24)
                        Log("fp: Kratos' bracer joint %d visibility flags %02x, folded %02x (anim '%s') - held", j, fl[j],
                            bracerFlag[i], FpAnimName());
                    fl[j] = bracerFlag[i];
                }
            }
            for (int i = 0; i < nBracer; ++i) {
                const int j = bracer[i], p = r.parent[j];
                Mat4 nj = Mul(bracerLoc[i], Load(m + (size_t)p * 16));
                if (fw < 0.999f) {
                    nj = BlendPose(Load(m + (size_t)j * 16), nj, fw);  // (core/blend.h: rotation slerped, no shrink)
                }
                if (!Finite(nj)) continue;
                Store(m + (size_t)j * 16, nj);
                g_D[j] = Mul(AffineInverse(pub.orig[j]), nj);
                g_dirty[j] = 1;
            }
        }
    }
    // GoWR owner 2026-10-26 / 10-28 ("fix it so the left arm doesn't move the left chest - make the left chest stable no
    // matter what"): the rig hangs chest joints on the arm - the player rig dump (joints_player_named.txt): 1086 .. 1090
    // (chains 1086 -> 1186 ...) under LeftUpperArm1Twist1 (938) lie on the chest at the body's midline, 1073 / 1177 / 1181
    // under the LOWER arm lie at the shoulder. Every joint under a motion-controlled arm keeps the game's local on the drawn
    // parent, so these rode the controller's arm and dragged the chest skin. Now, per rig, a joint under the upper arm
    // (not under the wrist) more than 12 cm off both arm bones keeps its place on the chest (base x base chest^-1 x drawn
    // chest: the held / game pose, whatever the arm does); one under the forearm that lies on the upper arm follows the
    // upper arm; their children follow them. gowrvr.ini chest_stable_left (1) / chest_stable_right (1 since 2026-11-29)
    // GoWR owner 2026-11-29 ("the right chest keeps getting moved by right arm thats motion controlled" - after the right
    // slide went to 0 on 2026-11-28): the full-body decode (tools/re/bodyskin_gowr.py, the owner's armour) put 68 % of the
    // right chest's skin weight on joints under the right CLAVICLE - the chest strap / buckle RightFrontBuckle3 (61 %) hangs
    // on the shoulder pad under it - which the rule above never touched (it starts at the upper arm), and its right side
    // was off. Now the right side is on too (32 joints, the left's mirror: no pads, no twists - the dry run) and on both
    // sides the clavicle's own branches off the shoulder bone are pinned on the chest (fp/chestrules.h: the strap /
    // buckles, AxeRing1 - the axe on the back -, BladesHolsterOffset1 - the Blades at rest; the pad stays on the shoulder).
    // gowrvr.ini chest_pin_clavicle 0 = off
    {
        static uint8_t* csSkel = nullptr;
        static int csN = 0;
        static int16_t csAnchor[kMaxJ];  // -1 none, else the joint it is kept on
        static int csCount[2] = {0, 0};
        static const bool csOn[2] = {config::GetFloat("chest_stable_left", 1.f) > 0.5f,
                                     config::GetFloat("chest_stable_right", 1.f) > 0.5f};
        // the clavicle pins (chestrules.h): per anchor its joint, side, chest joint and learned local on the chest
        static const bool cpOn = config::GetFloat("chest_pin_clavicle", 1.f) > 0.5f;
        constexpr int kMaxPin = 64;
        static int cpN = 0, cpJ[kMaxPin], cpSide[kMaxPin], cpChest[kMaxPin], cpCount[2] = {0, 0};
        static chest::Pin cpPin[kMaxPin];
        static int16_t cpOf[kMaxJ];  // -1 none, else its index in cpJ
        static float cpHeld[2] = {0.f, 0.f};  // the 10 s line: how far a pin held an anchor from where the shoulder put it
        static ULONGLONG cpLogAt = 0;
        if (csSkel != r.skel || csN != n) {
            csSkel = r.skel;
            csN = n;
            for (int j = 0; j < n; ++j) csAnchor[j] = -1;
            // (fp/chestrules.h ArmAnchors - tools/atreustest runs it on Atreus' and Kratos' rigs. GoWR owner 2026-11-30:
            // Atreus' forearm strap - a far cloth root whose own subtree lies on the arm is the arm's cloth, not a chest
            // joint; gowrvr.ini chest_arm_cloth 0 = the 10-28 rule alone)
            static const bool armCloth = config::GetFloat("chest_arm_cloth", 1.f) > 0.5f;
            static V3 csPos[kMaxJ];
            for (int j = 0; j < n; ++j) csPos[j] = Pos(pub.orig[j]);
            int released[2] = {0, 0};
            for (int s = 0; s < 2; ++s) {
                csCount[s] = 0;
                if (!csOn[s]) continue;
                csCount[s] = chest::ArmAnchors(n, r.parent, csPos, r.upper[s], r.lower[s], r.wrist[s], r.clavChest[s], r.ordered,
                                               armCloth, csAnchor, &released[s]);
            }
            Log("drawbody: chest / shoulder joints hung on the arms kept on the body - left %d, right %d (chest_stable_left / "
                "_right); left on the arm as the arm's cloth - left %d, right %d (chest_arm_cloth)", csCount[0], csCount[1],
                released[0], released[1]);
            // the clavicle pins: per side the anchors under the clavicle (chestrules.h SelectAnchors, the game's pose)
            cpN = 0;
            cpCount[0] = cpCount[1] = 0;
            for (int j = 0; j < n; ++j) cpOf[j] = -1;
            const uint64_t* hh = *(const uint64_t**)(r.skel + 0x70);
            static V3 pos[kMaxJ];
            for (int j = 0; j < n; ++j) pos[j] = Pos(pub.orig[j]);
            for (int s = 0; s < 2 && cpOn && r.ordered; ++s) {
                const int cl = r.clav[s], up = r.upper[s], ch = r.clavChest[s];
                if (cl <= 0 || up <= 0 || ch <= 0) continue;
                int got[kMaxPin];
                const int k = chest::SelectAnchors(n, r.parent, pos, hh, cl, up, got, kMaxPin - cpN);
                for (int i = 0; i < k && cpN < kMaxPin; ++i) {
                    if (csAnchor[got[i]] >= 0) continue;  // (never both rules on one joint)
                    cpJ[cpN] = got[i];
                    cpSide[cpN] = s;
                    cpChest[cpN] = ch;
                    cpPin[cpN] = chest::Pin{};
                    cpOf[got[i]] = (int16_t)cpN;
                    ++cpN;
                    ++cpCount[s];
                }
            }
            Log("drawbody: the clavicles' straps / buckles / holsters pinned on the chest (chest_pin_clavicle) - left %d, "
                "right %d anchors", cpCount[0], cpCount[1]);
        }
        if (r.ordered && (csCount[0] || csCount[1] || cpN)) {
            static bool moved[kMaxJ];
            memset(moved, 0, (size_t)n);
            // the pins learn in a plain idle (the shoulder pin's rule: 0.005 a frame; at once the first time)
            const bool cpLearn = CombatHeroIdle() && CombatHoldWeight() <= 0.001f && !g_heroMoving;
            for (int j = 1; j < n; ++j) {
                const int a = csAnchor[j], p = r.parent[j], c = cpOf[j];
                Mat4 nj;
                if (a > 0) nj = Mul(Mul(base[j], AffineInverse(base[a])), Load(m + (size_t)a * 16));
                else if (c >= 0) {
                    const int ch = cpChest[c], s = cpSide[c], w = r.wrist[s];
                    const Mat4 gl = Mul(base[j], AffineInverse(base[ch]));
                    chest::PinStep(cpPin[c], gl, cpLearn);
                    // (that arm on the controller: the pin, by the arm's weight; an authored arm: the game's own place)
                    const float wArm = plan.arm[s] && r.armOk[s] && w > 0 && g_dirty[w] ? armW : 0.f;
                    nj = chest::Place(cpPin[c], gl, Load(m + (size_t)ch * 16), wArm);
                    if (Finite(nj)) cpHeld[s] = fmaxf(cpHeld[s], Len(Pos(Load(m + (size_t)j * 16)) - Pos(nj)));
                } else if (p > 0 && moved[p]) nj = Mul(Mul(base[j], AffineInverse(base[p])), Load(m + (size_t)p * 16));
                else continue;
                if (!Finite(nj)) continue;
                Store(m + (size_t)j * 16, nj);
                g_D[j] = Mul(AffineInverse(pub.orig[j]), nj);
                g_dirty[j] = 1;
                moved[j] = true;
            }
            const ULONGLONG now = GetTickCount64();
            if (!cpLogAt) cpLogAt = now;
            else if (now - cpLogAt >= 10000) {
                cpLogAt = now;
                if (cpHeld[0] > 0.f || cpHeld[1] > 0.f)
                    Log("drawbody: chest pins, 10 s - the straps / buckles / holsters held on the chest up to %.1f cm (left) / "
                        "%.1f cm (right) from where the shoulder would have put them", cpHeld[0] * 100.f, cpHeld[1] * 100.f);
                cpHeld[0] = cpHeld[1] = 0.f;
            }
        }
    }
    RestChainApply(m, pub, base);  // (the Blades' chain joints at rest: after the pins - their far end hangs under one)
    // GoW 2018 D-170..D-174 (owner 2018: the axe gem glow off the axe; GoWR owner: "the particles I saw were not on the
    // axe, they were on the animation"): the gem joints (Kratos' own, under his root) are written by the game on ITS
    // axe, so they are drawn where the game's axe is. With the axe on Kratos (in a hand or on the back) they go onto
    // the drawn axe: game gem x game axe^-1 x drawn axe, the drawn axe = game axe x (its joint's game world^-1 x drawn
    // world) - the rule Correct() places the axe itself by. The drawn axe is also recorded for the effect links (below).
    // gowrvr.ini gem_on_drawn_axe 0 = off
    {
        static const bool gemOn = config::GetFloat("gem_on_drawn_axe", 1.f) > 0.5f;
        Mat4 G, D;
        int aj = -1;
        if (AxeOnKratosSeh((uint8_t*)inst[0], &G, &aj) && aj > 0 && aj < n) {
            const Mat4 Jg = Mul(pub.orig[aj], root);
            const Mat4 Jd = Mul(Load(m + (size_t)aj * 16), rootD);
            const int wr = r.wrist[1];
            // GoWR owner 2026-11-03 ("fighting with the axe, all of a sudden when I hit the enemy the axe stayed in the air for a
            // second, then came back to my hand"; owner log: the fourth light hit attAxeLightCombo04Blend hangs the axe on the LEFT
            // wrist's holster, joint 1163, for ~0.5 s - the generic carry then put it on the left controller). In an attack with
            // the right arm on the controller such a hand-off keeps the axe in the right hand, with its grip (nothing is learned
            // in attacks). 2018's combos never pass the axe over. gowrvr.ini axe_handoff_stays_right 0 = the game's hand-off
            static const bool handoffRight = config::GetFloat("axe_handoff_stays_right", 1.f) > 0.5f;
            const bool handoffKept = handoffRight && HandOfJoint(aj) == 0 && CombatBusy() && plan.arm[1] && FpMode() == 1;
            if (handoffKept) {
                static int told = 0;
                if (told++ < 3) Log("fp: the game passed the axe to the left hand (joint %d) in an attack - kept in the right hand", aj);
            }
            if ((HandOfJoint(aj) == 1 || handoffKept) && AxeInHand() && wr > 0 && wr < n) {
                const Mat4 Jgw = Mul(pub.orig[wr], root), Jdw = Mul(Load(m + (size_t)wr * 16), rootD);
                // 2018 D-088 in the hand's frame (as the axe point above): x lateral, y along the fingers, z the palm normal
                V3 off{0, 0, 0};
                if (plan.arm[1] && r.finger[1][2][0] > 0) {
                    static const float gx = config::GetFloat("axe_grip_x", 0.f), gy = config::GetFloat("axe_grip_y", -0.015f),
                                       gz = config::GetFloat("axe_grip_z", 0.f);
                    const V3 along = Norm(Pos(Mul(Load(m + (size_t)r.finger[1][2][0] * 16), rootD)) - Pos(Jdw));
                    off = Norm(Row(plan.hand[1], 0)) * gx + along * gy + Norm(Row(plan.hand[1], 1)) * gz;
                    if (!(Len(off) < 0.2f)) off = V3{0, 0, 0};
                }
                AxeGripFrame(G, Jgw, Jdw, Jg, Jd, aj, copyEpoch, plan.arm[1], plan.armW, off);
            } else {
                g_axeGripUse = AxeGripUse{};
            }
            D = AxeGripPlace(Mul(Mul(G, AffineInverse(Jg)), Jd), copyEpoch, aj);
            if (Finite(D)) {
                NoteAxeDrawn(G, D, copyEpoch);
                AxeFxFlush(G, D, copyEpoch);
                const Mat4 GD = Mul(AffineInverse(G), D);
                for (int pass = 0; pass < 2 && gemOn; ++pass)  // the axegem roots (under the root), then their children
                    for (int i = 0; i < r.nGem; ++i) {
                        const int g = r.gem[i], gp = r.parent[g];
                        if ((pass == 0) != (gp == 0)) continue;
                        const Mat4 nj = pass == 0 ? Mul(Mul(Mul(pub.orig[g], root), GD), rootDInv)
                                                  : (g_dirty[gp] ? Mul(pub.orig[g], g_D[gp]) : Load(m + (size_t)g * 16));
                        if (!Finite(nj)) continue;
                        Store(m + (size_t)g * 16, nj);
                        g_D[g] = Mul(AffineInverse(pub.orig[g]), nj);
                        g_dirty[g] = 1;
                    }
            }
        }
    }
    // GoWR owner 2026-11-28: the Draupnir Spear in the motion-controlled right hand - its fixed grip on the drawn wrist (the
    // axe's rule, SpearGripFrame), the drawn spear recorded for its effects / trails / hit reads
    {
        Mat4 G;
        int sj = -1;
        if (CurrentWeapon() == 3 && SpearOnKratosSeh((uint8_t*)inst[0], &G, &sj) && sj > 0 && sj < n) {
            const Mat4 Jg = Mul(pub.orig[sj], root), Jd = Mul(Load(m + (size_t)sj * 16), rootD);
            const int wr = r.wrist[1];
            if (wr > 0 && wr < n) {
                const Mat4 Jgw = Mul(pub.orig[wr], root), Jdw = Mul(Load(m + (size_t)wr * 16), rootD);
                // in the right hand: it hangs under the right wrist, or its root is at the right game hand
                const bool inRight = HandOfJoint(sj) == 1 || Len(Pos(G) - Pos(Jgw)) < 0.35f;
                if (inRight) SpearGripFrame(G, Jgw, Jdw, sj, copyEpoch, plan.arm[1], plan.armW);
                else g_spearGripUse = AxeGripUse{};
            }
            const Mat4 D = SpearGripPlace(Mul(Mul(G, AffineInverse(Jg)), Jd), copyEpoch, sj);
            if (Finite(D)) NoteSpearDrawn(G, D, copyEpoch);
        } else {
            g_spearGripUse = AxeGripUse{};
        }
    }
    // GoWR owner 2026-12-09: the Blade of Olympus in the motion-controlled right hand - the spear's rule (BooGripFrame), the
    // drawn sword recorded for its effects / trails / hit reads and the pieces on its joint. On no joint (Kratos' root): by
    // its root at the right game hand. GoWR owner 2026-12-10 ("not satying in my hand during the light attacks ... it just
    // gets out of my hand and displays at one position in air"): the light attacks hang it on the LEFT wrist holster (1163)
    // and animate that joint across to the right hand - kept in the right VR hand (BooKeptInRight); learned only where it
    // hangs in the right hand (fp/boorules.h Learnable)
    {
        Mat4 G;
        int bj = -1;
        if (CurrentWeapon() == boo::kWeapon && BooOnKratosSeh((uint8_t*)inst[0], &G, &bj) && bj < n) {
            const bool onRoot = bj < 1;
            const Mat4 Jg = onRoot ? root : Mul(pub.orig[bj], root), Jd = onRoot ? rootD : Mul(Load(m + (size_t)bj * 16), rootD);
            const int wr = r.wrist[1];
            if (wr > 0 && wr < n) {
                const Mat4 Jgw = Mul(pub.orig[wr], root), Jdw = Mul(Load(m + (size_t)wr * 16), rootD);
                const int hj = onRoot ? -1 : HandOfJoint(bj);
                const bool nearRight = Len(Pos(G) - Pos(Jgw)) < 0.35f;
                const bool kept = BooKeptInRight(hj, plan.arm[1]);
                // in the right hand: it hangs under the right wrist, its root is at the right game hand, or it is kept there
                const bool inRight = hj == 1 || nearRight || kept;
                if (inRight)
                    BooGripFrame(G, Jgw, Jdw, bj, copyEpoch, plan.arm[1], plan.armW, boo::Learnable(hj, onRoot, nearRight), kept);
                else g_booGripUse = BooGripUse{};
                static int farLogs = 0, keptLogs = 0;
                static uint32_t keptEpoch = 0;
                if (!inRight && farLogs++ < 6)
                    Log("fp: the Blade of Olympus is not in the right hand (Kratos joint %d, %.2f m from the game's right wrist) - "
                        "carried by its joint", bj, Len(Pos(G) - Pos(Jgw)));
                if (kept && copyEpoch - keptEpoch > 30 && keptLogs < 12) {  // (each hand-off once)
                    ++keptLogs;
                    Log("fp: the game passed the Blade of Olympus to Kratos joint %d (the LEFT wrist holster, %.2f m from his left "
                        "wrist, %.2f m from his right one; anim %s) - kept in the right VR hand", bj,
                        r.wrist[0] > 0 && r.wrist[0] < n ? Len(Pos(Jg) - Pos(Mul(pub.orig[r.wrist[0]], root))) : -1.f,
                        Len(Pos(Jg) - Pos(Jgw)), FpAnimName());
                }
                if (kept) keptEpoch = copyEpoch;
            }
            const Mat4 D = BooGripPlace(Mul(Mul(G, AffineInverse(Jg)), Jd), copyEpoch, bj);
            if (Finite(D)) NoteBooDrawn(G, D, copyEpoch);
        } else {
            g_booGripUse = BooGripUse{};
        }
    }
    // GoWR owner 2026-11-28: Atreus' bow in the motion-controlled LEFT hand - its fixed grip on the drawn left wrist (the
    // axe's rule, BowGripFrame); AtreusBowInHand for the archery / bow melee (input/vrmap_gowr)
    {
        Mat4 G;
        int bj = -1;
        if (!PlayerIsKratos() && BowOnPlayerSeh((uint8_t*)inst[0], &G, &bj) && bj > 0 && bj < n) {
            const Mat4 Jg = Mul(pub.orig[bj], root), Jd = Mul(Load(m + (size_t)bj * 16), rootD);
            const int wl = r.wrist[0];
            bool inLeft = false;
            // (owner, same day: "bow resting on right hand yk, and the arrow on left hand" - gowrvr.ini bow_hand 1, the
            // default: the VR RIGHT hand holds the bow. The game keeps it in Atreus' left hand; it is drawn on the drawn
            // RIGHT wrist the way his rig's right-hand bow holster JOBowHolster1_JORightWrist1_0 (Atreus00 1107, hash
            // 9701294b6651e6b1) carries it in the bind pose; bow_hand 0 = the left hand with the learned grip)
            static const int bowHand = config::GetFloat("bow_hand", 1.f) > 0.5f ? 1 : 0;
            static uint8_t* holsterSkel = nullptr;
            static int holsterR = -1, bowBackJ = -1;  // (bowBackJ: the joint his bow hangs on while on his back)
            if (holsterSkel != r.skel) {
                holsterSkel = r.skel;
                holsterR = -1;
                bowBackJ = -1;
                int aj = -1, qj = -1, wj = -1, rj = -1;
                static const uint64_t kHashArrowWeapon = atreusshield::NameHash("JOArrowWeapon1");
                static const uint64_t kHashArrowHolsterR = atreusshield::NameHash("JOArrowHolster1_JORightWrist1_0");
                const uint64_t* hh = *(const uint64_t**)(r.skel + 0x70);
                for (int j = 1; hh && j < r.count; ++j) {
                    if (hh[j] == 0x9701294b6651e6b1ull) holsterR = j;
                    // (1254, where every log has it on his back; JOBowHolster1_JOBack3_0, 1255, the same place in the rig)
                    if (hh[j] == 0xb77939bd59cdc122ull || (bowBackJ < 0 && hh[j] == 0xed9ae469f2f5e514ull)) bowBackJ = j;
                    if (hh[j] == kHashArrowHolsterL) aj = j;
                    if (hh[j] == kHashQuiverHolster) qj = j;
                    if (hh[j] == kHashArrowWeapon) wj = j;
                    if (hh[j] == kHashArrowHolsterR) rj = j;
                }
                g_arrowHandJ = aj;
                g_quiverJ = qj;
                g_arrowWeaponJ = wj;
                g_arrowHandRJ = rj;
                Log("fp: Atreus' holsters on this rig - right-hand bow %d, left-hand arrow %d, quiver %d, arrow weapon point %d, "
                    "right-hand arrow %d, bow on his back %d", holsterR, aj, qj, wj, rj, bowBackJ);
            }
            // GoWR owner 2026-11-29 ("when getting the arrow from left shoulder it just wouldnt show up in my hand ... make it
            // so that the mod allows it to draw the bow and arrow even if they arent on the game logic yet"): the bow was
            // drawn in the VR hand (and the arrow placed) only while the GAME had it in his left hand - an arrow taken with
            // the bow on his back stayed in the quiver. Now the VR bow (AtreusVrBowOut: the right-shoulder draw, an arrow or
            // the string taken) is drawn in the VR hand from his back as well - the game's own draw follows, unseen. Not
            // while the game's animation holds his bow hand (a carry / climb / sync move: the bow as the game has it)
            const bool handAuthored = ContextHandAuthored(bowHand == 1 ? 1 : 0);
            const bool vrOut = AtreusVrBowOut() && !handAuthored;
            bool drawIt = false;
            // GoWR owner 2026-12-23 ("uneqpping atreus bow isnt instant ... then the bow still appears in my hand and
            // jitters (appears and disappears switchingly very fast)"): fp/bowrules.h WhereStep - the joint it hangs on says
            // whether it is in his hand (it was also the bow's distance from his left wrist, which on his back comes under the
            // limit as he walks, read from a cache the mod's own drawing refills: a flip every frame), and his put-away shows
            // at once and stays until he takes the bow out or uses it
            static bowrules::WhereState whereSt;
            static uint8_t* whereHero = nullptr;
            if (whereHero != (uint8_t*)inst[0]) {  // (a new Atreus: a load, a change of character)
                whereHero = (uint8_t*)inst[0];
                whereSt = bowrules::WhereState{};
                whereSt.seen = g_bowPutAways.load(std::memory_order_relaxed);
            }
            int where = bowrules::kBowOnBack;
            if (wl > 0 && wl < n) {
                const Mat4 Jgw = Mul(pub.orig[wl], root), Jdw = Mul(Load(m + (size_t)wl * 16), rootD);
                bowrules::WhereIn wi;
                wi.jointHand = HandOfJoint(bj);
                wi.weaponPoint = bj == g_bowWeaponPtJ.load(std::memory_order_relaxed);
                wi.jointToWrist = Len(Pos(Jg) - Pos(Jgw));
                wi.vrOut = vrOut;
                wi.putAways = g_bowPutAways.load(std::memory_order_relaxed);
                wi.use = CombatBusy() || AtreusAimPlays();
                wi.authored = handAuthored || CombatArmsFromAnimation() || SceneAnimating() || InCinematic() || FpMode() != 1 ||
                              !CombatMotionControls();
                where = bowrules::WhereStep(whereSt, wi);
                inLeft = whereSt.gameHand;
                drawIt = bowrules::BowInVrHand(where);
                if (where == bowrules::kBowOnBack && wi.jointHand < 0 && !wi.weaponPoint) bowBackJ = bj;
                const int wr = r.wrist[1];
                if (where == bowrules::kBowPutAway) {
                    // (put away, the game's own still in a hand: on his back as drawn, where the game hangs it there - the
                    // bow's root on that joint, tools/re/atreusbowviz_gowr's picture)
                    const bool ok = bowBackJ > 0 && bowBackJ < n;
                    const Mat4 back = ok ? Unscaled(Mul(Load(m + (size_t)bowBackJ * 16), rootD)) : Identity();
                    g_bowGripUse = {copyEpoch, ok && Finite(back) ? 1.f : 0.f, bj, back};
                } else if (!inLeft && vrOut && bowHand == 0) {
                    // (bow_hand 0 with the game's bow still on his back: on the drawn LEFT wrist the way the right-hand
                    // holster carries it, mirrored - there is no learned grip to place it with yet)
                    const Mat4 fixed = Mul(bowrules::MirrorWrist(bowrules::BowHoldR(bowrules::Params{}.flipDeg)), Unscaled(Jdw));
                    const bool use = plan.arm[0] && Finite(fixed);
                    g_bowGripUse = {copyEpoch, use ? fminf(fmaxf(plan.armW, 0.f), 1.f) : 0.f, bj, fixed};
                } else if (drawIt && bowHand == 1 && wr > 0 && wr < n) {
                    // GoWR 2026-11-28 late: the holster's place on the wrist from the rig file (bowrules::BowHolsterR - the
                    // grip in the fist 8.8 cm from the wrist joint, the string toward the forearm). The 21:30 build took
                    // the game's own inverse binds, which for this joint are not the rig's: it drew the bow AT the wrist
                    // joint ("0.000 m from the wrist") with its string facing away; the owner's "the bow was inverted like
                    // you need to turn it on the y axis" was then done about the bow's own Y (upside down, the string still
                    // away) - the rig's holster is that bow turned about its vertical (its own Z) instead. gowrvr.ini
                    // bow_turn (deg about the bow's vertical, 0) / bow_flip_y (deg about its Y, 0) for a hand that differs
                    // (BowRelR - BowArmTargets places the bow on the hand the same way)
                    const Mat4 fixed = Mul(BowRelR(), Unscaled(Mul(Load(m + (size_t)wr * 16), rootD)));
                    const bool use = plan.arm[1] && Finite(fixed);
                    g_bowGripUse = {copyEpoch, use ? fminf(fmaxf(plan.armW, 0.f), 1.f) : 0.f, bj, fixed};
                    static int told = 0;
                    if (use && told++ == 0) {
                        float gameRel = -1.f;  // (what the game's own binds say, for the record)
                        if (holsterR > 0 && r.invBind)
                            gameRel = Len(Pos(Mul(AffineInverse(Load(r.invBind + (size_t)holsterR * 16)), Load(r.invBind + (size_t)wr * 16))));
                        Log("fp: Atreus' bow drawn in the VR RIGHT hand (bow_hand 1) on his right-hand bow holster's place from "
                            "the rig file (%.3f m from the wrist; the bind table says %.3f m)", Len(Pos(bowrules::BowHolsterR())),
                            gameRel);
                    }
                } else if (inLeft) {
                    BowGripFrame(G, Jgw, Jdw, bj, copyEpoch, plan.arm[0], plan.armW);
                } else {
                    g_bowGripUse = AxeGripUse{};
                }
            }
            {   // (when the VR bow is drawn from his back: logged on every change)
                static int lastWhere = -1, logs = 0;
                if (where != lastWhere && logs++ < 200)
                    Log("fp: Atreus' bow - %s (the game's on joint %d)", where == bowrules::kBowOnBack ? "as the game has it (on his back)"
                        : where == bowrules::kBowGameHand ? "in the VR hand (the game has it in his hand)" : where == bowrules::kBowVrFromBack
                        ? "in the VR hand, drawn by the mod from his back (the game's bow is not drawn yet)"
                        : "on his back: put away by the player (the game still has it in a hand)", bj);
                lastWhere = where;
            }
            // (GoWR 2026-12-23: not in the VR hand -> at once no fist round it, no weight, no swing with it)
            g_bowInHandAt = drawIt ? GetTickCount64() : 0;
            if (inLeft) g_bowGameInHandAt = GetTickCount64();
            g_bowCarrierJ = inLeft ? bj : -1;  // GoWR 2026-11-29: the joint the game's bow hangs on (BowCarrierAnswer)
            const Mat4 D = BowGripPlace(Mul(Mul(G, AffineInverse(Jg)), Jd), copyEpoch, bj);
            // the string / limbs / Longbow aim / the arrow (fp/bowrules.h), while the bow is in the VR hand
            const bool vrHand = g_bowGripUse.epoch == copyEpoch && g_bowGripUse.w >= 0.999f && drawIt && Finite(D);
            if (vrHand && bowHand == 1) {  // (BowArmTargets turns the hands of the next copies)
                g_bowVrHandEpoch.store(copyEpoch, std::memory_order_relaxed);
                g_bowVrHandHave.store(true, std::memory_order_relaxed);
            }
            BowVisFrame(D, r, m, rootD, copyEpoch, vrHand, bowHand);
            // (GoWR 2026-11-29: the bow as drawn - Longbow's aim included - for its effects / trail / hit reads)
            if (Finite(D)) NoteBowDrawn(G, g_bowVis.on && g_bowVis.epoch == copyEpoch ? g_bowVis.o.aimed : D, copyEpoch);
        } else {
            g_bowGripUse = AxeGripUse{};
            g_bowVis.on = false;
            g_bowCarrierJ = -1;
        }
    }
    // 1. the head (after the arms: the copy's chest / neck positions are untouched by them)
    static Mat4 neckSave[512];
    const bool headHidden = plan.headHide && HeadHide(m, neckSave);
    // the root (inst[6] is local - CwFollowOn above)
    if (plan.bodyTurn || shifted) {
        Store(m, rootD);
        if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(root), rootD)));
    }
    memcpy(pub.drawn, m, (size_t)n * sizeof(Mat4));
    // GoW 2018 D-228b: the neck list is hidden in Kratos' own drawing only - an item on one of those joints keeps it
    if (headHidden)
        for (int i = 0; i < r.nNeckHide; ++i) pub.drawn[r.neckHide[i]] = neckSave[i];
    memcpy(pub.changed, g_dirty, (size_t)n);
    if (frozen) memset(pub.changed, 1, (size_t)n);  // every joint is drawn elsewhere than the game has it
    pub.root = root;
    pub.rootD = rootD;
    pub.epoch = copyEpoch;
    pub.valid = true;
    PublishLinkK(pub, r, plan);
    {   // the hands for the game's hit test (combat_gowr hk_VolTest)
        HandCorr hcNow[2];
        for (int s = 0; s < 2; ++s) {
            const int w = r.wrist[s];
            hcNow[s].valid = plan.arm[s] && w > 0 && g_dirty[w];
            hcNow[s].epoch = pub.epoch;
            if (hcNow[s].valid) {
                hcNow[s].game = Mul(pub.orig[w], root);
                hcNow[s].drawn = Mul(pub.drawn[w], rootD);
            }
        }
        AcquireSRWLockExclusive(&g_handCorrLock);
        for (int s = 0; s < 2; ++s) { g_handCorr[1][s] = g_handCorr[0][s]; g_handCorr[0][s] = hcNow[s]; }
        ReleaseSRWLockExclusive(&g_handCorrLock);
    }
    // the items of this frame that came first
    int kept = 0;
    for (int i = 0; i < g_nPending; ++i) {
        const Pending& p = g_pending[i];
        if (p.epoch != pub.epoch) { ++g_pendingDropped; continue; }
        CorrectSeh(p.inst, p.obj, p.joint);
        if (const int pts = p.obj == g_cullObj[1].load() ? 1 : IsShield(p.inst) ? 2 : -1; pts >= 0)
            stereo::PoseTimingNote(pts, "pending copy corrected by the hero's copy", (void*)p.inst[1], p.inst, (const float*)p.inst[3]);
    }
    (void)kept;
    g_nPending = 0;
    if (plan.arm[0] || plan.arm[1]) CensusLog();
    BladeObjLog();
    const uint64_t hc = ++g_heroCopies;
    st.heroCopies = hc;
    st.itemsMoved = g_itemsMoved.load();
    st.itemsKept = g_itemsKept.load();
    AcquireSRWLockExclusive(&g_stateLock);
    g_state = st;
    ReleaseSRWLockExclusive(&g_stateLock);
    if (hc <= 2 || hc % 5400 == 0)
        Log("drawbody: hero copy #%llu - turn %d (%.1f deg), arms L %d R %d (short %.2f / %.2f m), fingers L %d R %d, "
            "holding L %d R %d (axe %d shield %d), items moved %llu kept %llu pending dropped %llu",
            (unsigned long long)hc, plan.bodyTurn, WrapPi(YawOf(rootD) - YawOf(root)) * 57.2958f, arm[0].done, arm[1].done,
            st.reachShort[0], st.reachShort[1], fingersOn[0], fingersOn[1], st.holding[0], st.holding[1], st.axeInRight,
            st.shieldOnLeft, (unsigned long long)g_itemsMoved.load(), (unsigned long long)g_itemsKept.load(),
            (unsigned long long)g_pendingDropped.load());
}

void HeroCopySeh(int64_t* inst, const DrawPlan& plan) {
    __try {
        HeroCopyBody(inst, plan);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_pub.valid = false;
        g_nPending = 0;
        static std::atomic<int> logs{0};
        if (logs++ < 5) Log("drawbody: exception in Kratos' drawing - this frame drawn as the game has it (%d)", logs.load());
    }
}

void HeroCopy(int64_t* inst, const DrawPlan& plan) {
    AcquireSRWLockExclusive(&g_heroLock);
    AcquireSRWLockExclusive(&g_pubLock);
    HeroCopySeh(inst, plan);
    ReleaseSRWLockExclusive(&g_pubLock);
    ReleaseSRWLockExclusive(&g_heroLock);
}

// ---- names and the item diagnostic ---------------------------------------------------------------------------------
// FUN_140542920: name = (char*)(*(*(*(DAT_143b3a420[ctx * 0x321 + obj+0xe]) + 0x40) + 0x50) + 0x50), ctx = *(int*)(
// FUN_140390cc0(1) + 8) - the object's type name (e.g. "Add_AtreusPlayable00")
const char* ObjNameSeh(uint8_t* obj) {
    __try {
        using PFN_Ctx = uint8_t*(__fastcall*)(int);
        uint8_t* ctx = ((PFN_Ctx)GameVa(0x140390cc0))(1);
        if (!ctx) return "";
        const uint64_t k = (uint64_t)(*(int*)(ctx + 8)) * 0x321 + *(uint16_t*)(obj + 0xe);
        const uint64_t entry = *(uint64_t*)((uint8_t*)GameVa(0x143b3a420) + k * 8);
        // GoWR owner 2026-11-30: a free entry of this table holds the next free INDEX (objnamerules.h) - an object with the id
        // 0 read entry 0 = 1 (two caught faults in the 30 Nov log). No name; the steps below checked before they are read
        if (!ObjEntryIsPointer(entry)) return "";
        uint8_t* t = (uint8_t*)entry;
        uint8_t* a = PtrReadable(t + 0x40, 8) ? *(uint8_t**)(t + 0x40) : nullptr;
        uint8_t* b = a && PtrReadable(a + 0x50, 8) ? *(uint8_t**)(a + 0x50) : nullptr;
        const char* n = b && PtrReadable(b + 0x50, 64) ? (const char*)(b + 0x50) : "";
        for (int i = 0; i < 64; ++i) {
            if (!n[i]) return n;
            if (n[i] < 0x20 || n[i] > 0x7e) return "";
        }
        return "";
    } __except (EXCEPTION_EXECUTE_HANDLER) { return ""; }
}

std::atomic<int> g_itemDiag{0};
uint8_t* g_diagSeen[128];
int g_diagN = 0;
SRWLOCK g_diagLock = SRWLOCK_INIT;

// `itemdiag n` counts frames (frame-allocator epochs): Kratos is drawn as many pieces, each its own pose copy
std::atomic<uint32_t> g_diagEpoch{0};
std::atomic<uint64_t> g_diagCopies{0}, g_diagFrames{0};
void DiagFrame() {
    const uint32_t ep = Epoch();
    ++g_diagCopies;
    if (g_diagEpoch.exchange(ep) != ep) {
        ++g_diagFrames;
        if (g_itemDiag.fetch_sub(1) == 1) {
            Log("itemdiag: over - Kratos' rig copied %.1f times a frame (%llu copies in %llu frames)",
                (double)g_diagCopies.load() / (double)(g_diagFrames.load() ? g_diagFrames.load() : 1),
                (unsigned long long)g_diagCopies.load(), (unsigned long long)g_diagFrames.load());
            g_diagCopies = 0;
            g_diagFrames = 0;
        }
    }
}

// the flat game (no first-person plan): Kratos found by his rig and name, his game wrists from his own copy
uint8_t* g_diagHero = nullptr;
V3 g_diagWr[2] = {};
bool g_diagHaveW = false;  // under g_diagLock

void ItemDiag(int64_t* inst, uint8_t* hero) {
    uint8_t* obj = (uint8_t*)inst[0];
    const float* w = (const float*)inst[3];
    if (!obj || !w || !hero || obj == hero) return;
    // Kratos' game wrists (world) from the last published copy (first person) or the flat game's diagnostic copy
    V3 wr[2] = {};
    bool haveW = false;
    AcquireSRWLockShared(&g_pubLock);
    if (g_pub.valid && g_rig.wrist[0] > 0 && g_rig.wrist[1] > 0) {
        for (int s = 0; s < 2; ++s) wr[s] = XformPoint(Pos(g_pub.orig[g_rig.wrist[s]]), g_pub.root);
        haveW = true;
    }
    ReleaseSRWLockShared(&g_pubLock);
    if (!haveW) {
        AcquireSRWLockShared(&g_diagLock);
        if (g_diagHaveW) { wr[0] = g_diagWr[0]; wr[1] = g_diagWr[1]; haveW = true; }
        ReleaseSRWLockShared(&g_diagLock);
    }
    const V3 p{w[12], w[13], w[14]};
    const float dl = haveW ? Len(p - wr[0]) : -1.f, dr = haveW ? Len(p - wr[1]) : -1.f;
    uint8_t* parent = *(uint8_t**)(obj + 0x140);
    bool linked = false;
    for (uint8_t* o = obj; o && !linked;) {
        uint8_t* pp = *(uint8_t**)(o + 0x140);
        if (pp == hero) linked = true;
        o = pp;
    }
    // any joint of the object near a wrist (an item whose root is not at its grip - the axe was found by neither test)
    float jl = -1.f, jr = -1.f;
    int jli = -1, jri = -1;
    if (haveW && !linked && !(dl < 0.6f || dr < 0.6f) && inst[2]) {
        const int cnt0 = *(short*)((uint8_t*)inst[2] + 0xba);
        const Mat4 root = Load(w);
        for (int j = 1; j < cnt0 && j < 400; ++j) {
            const V3 pj = XformPoint(Pos(Load(w + (size_t)j * 16)), root);
            const float a0 = Len(pj - wr[0]), a1 = Len(pj - wr[1]);
            if (jl < 0.f || a0 < jl) { jl = a0; jli = j; }
            if (jr < 0.f || a1 < jr) { jr = a1; jri = j; }
        }
    }
    if (!linked && !(haveW && (dl < 0.6f || dr < 0.6f)) && !(jl >= 0.f && (jl < 0.3f || jr < 0.3f))) return;
    AcquireSRWLockExclusive(&g_diagLock);
    bool seen = false;
    for (int i = 0; i < g_diagN; ++i) seen |= g_diagSeen[i] == obj;
    if (!seen && g_diagN < 128) g_diagSeen[g_diagN++] = obj;
    ReleaseSRWLockExclusive(&g_diagLock);
    if (seen) return;
    uint8_t* sk = (uint8_t*)inst[2];
    const int cnt = sk ? *(short*)(sk + 0xba) : 0;
    const uint64_t* hh = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
    const short joint = *(short*)(obj + 0x14c);
    const uint64_t jh = joint >= 0 && joint < g_rig.count && g_rig.skel ? (*(const uint64_t**)(g_rig.skel + 0x70))[joint] : 0;
    Log("itemdiag: '%s' obj %p (%d joints, root hash %016llx) at %.2f m from the left / %.2f m from the right game wrist | "
        "link +0x140 %p%s +0x148 %d +0x14c joint %d (hash %016llx) | parent +0x28 %p '%s'", ObjNameSeh(obj), (void*)obj, cnt,
        (unsigned long long)(hh ? hh[0] : 0), dl, dr, (void*)parent, linked ? " (Kratos' chain)" : "",
        *(int*)(obj + 0x148), joint, (unsigned long long)jh, *(void**)(obj + 0x28),
        *(uint8_t**)(obj + 0x28) ? ObjNameSeh(*(uint8_t**)(obj + 0x28)) : "");
    if (jl >= 0.f)
        Log("itemdiag:   its nearest joints - %d at %.2f m from the left wrist, %d at %.2f m from the right; root (%.2f %.2f %.2f) "
            "vs the right wrist (%.2f %.2f %.2f)", jli, jl, jri, jr, w[12], w[13], w[14], wr[1].x, wr[1].y, wr[1].z);
}

// ---- items on Kratos ------------------------------------------------------------------------------------------------
// The Kratos joint this object hangs on (through other objects too), or false. -1 = his root.
bool HeroLink(uint8_t* obj, uint8_t* hero, int* joint, int* weaponIdx) {
    *weaponIdx = -1;
    for (int d = 0; d < 6 && obj; ++d) {
        uint8_t* p = *(uint8_t**)(obj + 0x140);
        if (!p) return false;
        if (p == hero) {
            *joint = *(short*)(obj + 0x14c);
            for (int w = 0; w < kNumWeaponPts; ++w)
                if (g_rig.weapon[w] == *joint && *joint > 0) *weaponIdx = w;
            return true;
        }
        obj = p;
    }
    return false;
}

// GoW 2018 D-054 BladeObjectFix, GoWR (the registry and the rules: BladeObj above, bladerules.h ObjGrip / PlaceObj).
// Under g_pubLock exclusive, g_pub valid for this epoch. A pass of a Blade object: its side (the joint it hangs on, else
// the hand its chain starts at, else the nearest game hand attach within 1.5 m), then - in F1 with the Blades, that hand
// on the controller, not on a rest joint - its root = the learned offset x the drawn hand attach (held), or its own flight
// moved by the hand offset (a throw / an L2 move: the Blades' out / back state). Learned from good passes (2018: within
// 0.15 m of the point, no combat hold, no throw, not flipped; on the hand attach / the Blade point / HandBladeStatic).
// Returns true when it placed the pass; every pass is recorded (game / drawn root) for the chain sim's answers.
// gowrvr.ini blades_object_fix 0 = off (the joint's carry, as before)
constexpr uint64_t kHashHandBladeStaticL = 0x674bfb634fd6bce7ull, kHashHandBladeStaticR = 0xd142a77c164fae83ull;
constexpr uint64_t kHashBladeHolsterBack = 0xd126f0be010d0f51ull;  // JORightBladeHolster1_JOBack3_0 (1239, the items line)
int g_bHandStatic[2] = {-1, -1}, g_bHolsterBack = -1;
uint8_t* g_bJointsSkel = nullptr;
void BladeJointsFind() {
    const Rig& r = g_rig;
    if (g_bJointsSkel == r.skel) return;
    g_bJointsSkel = r.skel;
    g_bHandStatic[0] = g_bHandStatic[1] = g_bHolsterBack = -1;
    const uint64_t* h = r.skel ? *(const uint64_t**)(r.skel + 0x70) : nullptr;
    for (int j = 1; h && j < r.count; ++j) {
        if (h[j] == kHashHandBladeStaticL) g_bHandStatic[0] = j;
        if (h[j] == kHashHandBladeStaticR) g_bHandStatic[1] = j;
        if (h[j] == kHashBladeHolsterBack) g_bHolsterBack = j;
    }
}
// the side a Kratos joint means for a Blade object: 0 / 1 a hand, -2 a rest joint (the Blades put away), -1 neither
int BladeObjJointSide(int joint) {
    if (joint <= 0) return -1;
    if (joint == g_bStatic[0] || joint == g_bStatic[1] || joint == g_bHolsterBack) return -2;
    for (int s = 0; s < 2; ++s)
        if (joint == g_bAttach[s] || joint == g_bPoint[s] || joint == g_bHandStatic[s]) return s;
    const int h = HandOfJoint(joint);
    return h == 0 || h == 1 ? h : -1;
}
// GoWR guard: the Blade's own joints in its copy (character space of its root). The Blade mesh is skinned to explosive00
// joints 12 / 15 under JOPelvis1 (10) - if the game's own Blade clip moves them off the root (they stay at the root in the
// bind pose), a held Blade would show them out there whatever its root does. Held, a JOPelvis1 more than 5 cm from its
// bind place takes its subtree back rigidly onto the root (logged; gowrvr.ini blades_object_rebase 0 = off). The farthest
// seen goes into the 10 s line either way
std::atomic<int> g_boPelvisMaxCm{0};
std::atomic<uint32_t> g_boRebased{0};
bool BladeRebaseOn() {
    static const bool on = config::GetFloat("blades_object_rebase", 1.f) > 0.5f;
    return on;
}
void BladeObjRebaseSeh(int64_t* inst, bool held) {
    const bool on = BladeRebaseOn();
    __try {
        float* m = (float*)inst[3];
        uint8_t* sk = (uint8_t*)inst[2];
        if (!m || !sk || *(short*)(sk + 0xba) != kBladeObjJoints) return;
        const uint8_t* links = *(const uint8_t* const*)(sk + 0x58);  // (the hierarchy, BuildRig: u64 per joint, parent in the top 16 bits)
        const Mat4 P = Load(m + (size_t)10 * 16);
        const float d = Len(Pos(P));
        const int cm = (int)lrintf(d * 100.f);
        if (cm > g_boPelvisMaxCm.load()) g_boPelvisMaxCm = cm;
        if (!on || !held || !(d > 0.05f) || !links) return;
        // the subtree of joint 10 (parents precede children in the table)
        static uint8_t in[kBladeObjJoints];
        memset(in, 0, sizeof(in));
        in[10] = 1;
        const Mat4 T = AffineInverse(Unscaled(P));  // (JOPelvis1's bind is the root frame itself)
        for (int j = 10; j < kBladeObjJoints; ++j) {
            if (j > 10) {
                const int par = (int)(*(const uint64_t*)(links + (size_t)j * 8) >> 48);
                if (par < 0 || par >= kBladeObjJoints || !in[par]) continue;
                in[j] = 1;
            }
            const Mat4 M = Mul(Load(m + (size_t)j * 16), T);
            if (Finite(M)) Store(m + (size_t)j * 16, M);
        }
        if (g_boRebased.fetch_add(1) == 0)
            Log("fp: a held Blade's own joints were %.2f m off its root (the game's Blade clip) - taken back onto the drawn "
                "Blade (blades_object_rebase)", d);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool BladeObjectFixBody(int64_t* inst, uint8_t* obj, int joint, bool* lockHeld) {
    const HeroPub& pub = g_pub;
    const Rig& r = g_rig;
    float* w = (float*)inst[3];
    if (!w || !pub.valid) return false;
    BladeJointsFind();
    const Mat4 W = Load(w);
    const bool mode = BladeObjFixOn() && FpMode() == 1 && PlayerIsKratos() && CurrentWeapon() == 2 && BladesRule() >= 2;
    const int js = joint == kBladeUnlinked ? -1 : BladeObjJointSide(joint);
    AcquireSRWLockExclusive(&g_bObjLock);
    *lockHeld = true;
    BladeObj& b = *BladeObjSlot(obj);
    b.skel = ObjSkelSeh(obj);
    b.copySkel = (uint8_t*)inst[2];
    b.joint = joint;
    b.atRest = js == -2;
    if (js >= 0 && (b.side != js || b.sideBy != 1)) { b.side = js; b.sideBy = 1; }
    if (b.side < 0 && joint == kBladeUnlinked) {  // (a free Blade nobody has named yet: the nearest game hand attach)
        float best = 1.5f;
        for (int s = 0; s < 2; ++s) {
            const int a = g_bAttach[s];
            if (a <= 0 || a >= pub.count) continue;
            const float d = Len(Pos(W) - Pos(Mul(pub.orig[a], pub.root)));
            if (d < best) { best = d; b.side = s; b.sideBy = 3; }
        }
    }
    const int s = b.side;
    const int wj = s >= 0 ? r.wrist[s] : -1, a = s >= 0 ? g_bAttach[s] : -1;
    const bool arm = s >= 0 && g_bOk[s] && wj > 0 && wj < pub.count && a > 0 && a < pub.count && pub.changed[wj];
    if (b.placed && b.epoch == pub.epoch && Len(Pos(W) - Pos(b.Wd)) < 0.001f && Len(Row(W, 2) - Row(b.Wd, 2)) < 0.001f) {
        *lockHeld = false;
        ReleaseSRWLockExclusive(&g_bObjLock);  // (a copy already holding this frame's drawn place: kept - never twice)
        return true;
    }
    bool placed = false;
    Mat4 out = W;
    float fwS = 0.f;
    if (mode && arm && !b.atRest) {
        const Mat4 Jga = Mul(pub.orig[a], pub.root), Jda = Mul(pub.drawn[a], pub.rootD);
        const Mat4 Jgw = Mul(pub.orig[wj], pub.root), Jdw = Mul(pub.drawn[wj], pub.rootD);
        const float fw = g_bs.hand[s].followW;
        fwS = blades::Smooth01(fw);
        const bool onPoint = joint == a || joint == g_bPoint[s] || joint == g_bHandStatic[s];
        const bool good = onPoint && CombatHoldWeight() <= 0.001f && fw <= 0.f && !BladesFreeRaw() && !g_bs.follow &&
                          fabsf(FlipAngleDeg(s)) < 0.01f;
        if (blades::LearnObjGrip(b.grip, W, Jga, good) == 1) {
            const Mat4 d = b.grip.rel;
            Log("fp: Blades object %p (%s hand, on Kratos joint %d) rides on the hand attach: offset %.3f m / %.0f deg learned "
                "from the game's pass (GoW 2018 D-054)", (void*)obj, s ? "right" : "left", joint, Len(Pos(d)),
                acosf(fminf(fmaxf((Dot(Norm(Row(d, 0)), V3{1, 0, 0}) + Dot(Norm(Row(d, 1)), V3{0, 1, 0}) +
                                   Dot(Norm(Row(d, 2)), V3{0, 0, 1}) - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f);
            ++g_boLearn;
        }
        out = blades::PlaceObj(b.grip, Jda, W, Pos(Jgw), Pos(Jdw), fw, BladeParams());
        placed = Finite(out);
        b.gameOut = Len(Pos(W) - Pos(Jga));
        if (placed && fwS < 0.001f) {
            const int cm = (int)lrintf(b.gameOut * 100.f);
            if (cm > g_boMaxOutCm.load()) g_boMaxOutCm = cm;
        }
    } else {
        b.gameOut = 0.f;
    }
    if (!b.told) {
        b.told = true;
        Log("fp: Blades object %p (skeleton %p, its copy's %p) - %s, the %s hand%s: %s", (void*)obj, (void*)b.skel,
            (void*)b.copySkel, joint == kBladeUnlinked ? "hangs on no Kratos joint" : "on Kratos joint", s ? "right" : s == 0 ? "left" : "(unknown)",
            b.sideBy == 1 ? " (by its joint)" : b.sideBy == 2 ? " (by its chain)" : b.sideBy == 3 ? " (the nearest)" : "",
            placed ? "placed by its hand (D-054)" : b.atRest ? "at rest (carried by its rest joint)" : !mode ? "not the Blades' time (left as it is)"
                                                                                                      : "that arm is the game's (left as it is)");
        if (joint != kBladeUnlinked) Log("fp: (that Blades object %p hung on Kratos joint %d)", (void*)obj, joint);
    }
    if (placed) {
        Store(w, out);
        if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W), out)));
        ++(fwS > 0.f ? g_boFollow : g_boHeld);
        if (joint == kBladeUnlinked) ++g_boUnlinked;
    } else {
        ++(b.atRest ? g_boRest : g_boGame);
    }
    b.placed = placed;
    b.Wg = W;
    b.Wd = out;  // (not placed: what the rest of Correct does is recorded after it, BladeObjRecord)
    b.fw = fwS;
    b.atMs = QpcMs();
    b.epoch = pub.epoch;
    *lockHeld = false;
    ReleaseSRWLockExclusive(&g_bObjLock);
    if (placed) BladeObjRebaseSeh(inst, fwS < 0.5f);
    return placed;
}
// (the record's lock released even if a pass faults - CorrectSeh's __except catches the fault after it)
bool BladeObjectFix(int64_t* inst, uint8_t* obj, int joint) {
    bool held = false, placed = false;
    __try {
        placed = BladeObjectFixBody(inst, obj, joint, &held);
    } __finally {
        if (held) ReleaseSRWLockExclusive(&g_bObjLock);
    }
    return placed;
}
// a pass the fix did not place: its root as drawn after Correct's carry (the chain at rest pins to the drawn Blade)
void BladeObjRecord(uint8_t* obj, const Mat4& drawn) {
    AcquireSRWLockExclusive(&g_bObjLock);
    for (BladeObj& b : g_bObj)
        if (b.obj == obj) { b.Wd = drawn; break; }
    ReleaseSRWLockExclusive(&g_bObjLock);
}
bool IsBladeCopySeh(int64_t* inst) { return IsBladeSkelSeh((const uint8_t*)inst[2]); }
// the 10 s line
void BladeObjLog() {
    static double t0 = 0;
    const double now = QpcMs();
    if (!t0) { t0 = now; return; }
    if (now - t0 < 10000.0) return;
    t0 = now;
    const uint32_t h = g_boHeld.exchange(0), f = g_boFollow.exchange(0), g = g_boGame.exchange(0), rs = g_boRest.exchange(0),
                   u = g_boUnlinked.exchange(0), rb = g_boRebased.exchange(0);
    const int mx = g_boMaxOutCm.exchange(0), pm = g_boPelvisMaxCm.exchange(0);
    if (h || f || g || u)
        Log("fp: Blades objects, 10 s - passes placed by the hand %u (held; the game had them up to %.2f m from the hand), "
            "following a throw / L2 move %u, %u of them hung on no Kratos joint | left as they are %u, at rest %u | their own "
            "JOPelvis1 up to %.2f m off the root, taken back %u", h, mx / 100.f, f, u, g, rs, pm / 100.f, rb);
}

// GoW 2018 D-308 (GoWR 2026-12-10): the boat's paddle by its skeleton - rig paddle00 (root 9fcdf1af9c4c3e17, 8 joints:
// boatglobal.wad, tools/re/paddle_gowr.py); the owner's boat log: "8 joints 9fcdf1af9c4c3e17 on joint 109"
bool IsPaddleSeh(int64_t* inst) {
    __try {
        const uint8_t* sk = (const uint8_t*)inst[2];
        if (!sk || *(const short*)(sk + 0xba) != paddlegrips::kJoints) return false;
        const uint64_t* h = *(const uint64_t* const*)(sk + 0x70);
        return h && h[0] == paddlegrips::kRootHash;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// under g_pubLock exclusive, g_pub valid for this epoch
void Correct(int64_t* inst, uint8_t* obj, int joint, bool* moved) {
    *moved = false;
    const HeroPub& pub = g_pub;
    // GoW 2018 D-054 (GoWR 2026-11-29): a Blade object - placed by its hand, whatever it hangs on
    const bool bladeObj = BladeObjFixOn() && IsBladeCopySeh(inst);
    if (bladeObj) {
        if (BladeObjectFix(inst, obj, joint)) {
            ++g_itemsMoved;
            *moved = true;
            return;
        }
        if (joint == kBladeUnlinked) return;  // (a free Blade the fix did not take: as the game has it)
    }
    // GoWR 2026-11-30 14:00 (fp/arrowflight.h): the arrow the mod draws - near the joint it hangs on, or away from it (the
    // game's re-nock carrying it; the 13:44 build took that for a shot and left it to the game)
    int arrowD = arrowflight::kUnknown;
    if (obj == g_arrowObj.load(std::memory_order_relaxed)) {
        const bool rl = joint < 1 || joint >= pub.count;
        const Mat4 Jg0 = rl ? pub.root : Mul(pub.orig[joint], pub.root);
        const float* aw = (const float*)inst[3];
        if (aw) arrowD = arrowflight::Decide(true, Len(Pos(Load(aw)) - Pos(Jg0)));
    }
    // GoWR owner 2026-11-28 late: Atreus' arrow in the VR hand / on the drawn string / back in the quiver (BowVisFrame) -
    // before the "nothing moved" test (in the quiver nothing of the body may have changed)
    if (obj == g_arrowObj.load(std::memory_order_relaxed) && ArrowVisApply(inst, joint, pub.epoch, arrowD)) {
        ++g_itemsMoved;
        *moved = true;
        return;
    }
    // GoWR owner 2026-11-30: a part of Atreus' block shield (fp/atreusshield.h) - its mesh on the drawn left hand (the rings
    // on the drawn left arm), the arm not on the controller: the game's place x the drawn body (its effects: LinkFixSeh)
    if (!PlayerIsKratos()) {
        uint8_t* ssk = (uint8_t*)inst[2];
        const short nj = ssk ? *(short*)(ssk + 0xba) : 0;
        const uint64_t* hh = nj > 0 && nj <= 64 ? *(const uint64_t**)(ssk + 0x70) : nullptr;
        float* sw = (float*)inst[3];
        if (hh && sw && atreusshield::KindOf(hh[0]) != atreusshield::kNone) {
            const Mat4 W = Load(sw);
            // (GoWR 2026-11-30 14:00: a part whose own place the game already has on the drawn hand - AtreusShieldOwnLinkSeh -
            // is placed from its GAME place: its local (obj + 0x60, FUN_1405f2df0's) x its joint's game world)
            Mat4 Gs = W;
            if (ShieldRedirected(obj) && joint >= 0 && joint < pub.count &&
                *(uint8_t**)(obj + 0x140) == g_cullObj[0].load(std::memory_order_relaxed)) {
                const Mat4 g = Mul(Load((const float*)(obj + 0x60)), Mul(pub.orig[joint], pub.root));
                if (Finite(g)) Gs = g;
            }
            Mat4 D;
            bool onHand = false;
            if (AtreusShieldPlace(hh[0], joint, Gs, &D, &onHand)) {
                Store(sw, D);
                if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W), D)));
                ++g_itemsMoved;
                *moved = true;
                // the log: every part once (its game place against the disc's SCR place - the evidence for the rule), then 10 s
                static uint64_t seen[8] = {};
                for (int i = 0; i < 8; ++i) {
                    if (seen[i] == hh[0]) break;
                    if (!seen[i]) {
                        seen[i] = hh[0];
                        const LinkK& L = g_linkK[g_linkKCur.load()];
                        if (joint >= 0 && joint < L.n) {
                            const Mat4 Jg = Mul(L.D[joint], AffineInverse(L.K[joint]));
                            const Mat4 rel = Mul(Gs, AffineInverse(atreusshield::GameFrame(Jg, ShieldParams())));
                            Log("fp: Atreus' block shield part %016llx (%s, %d joints) on his joint %d - the game's place is (%.3f %.3f "
                                "%.3f) from the disc's SCR place, scale %.2f, turned %.1f deg - drawn %s",
                                (unsigned long long)hh[0], atreusshield::KindOf(hh[0]) == atreusshield::kRing ? "a ring" : "a shield part",
                                nj, joint, rel.m[3][0], rel.m[3][1], rel.m[3][2], Len(Row(rel, 0)),
                                acosf(fminf(fmaxf((Dot(Norm(Row(rel, 0)), V3{1, 0, 0}) + Dot(Norm(Row(rel, 1)), V3{0, 1, 0}) +
                                                   Dot(Norm(Row(rel, 2)), V3{0, 0, 1}) - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f,
                                onHand ? "on the drawn left hand" : "at the game's place x the drawn body (the left arm is not on the controller)");
                        }
                        break;
                    }
                }
                static ULONGLONG at = 0;
                if (const ULONGLONG t = GetTickCount64(); t - at > 10000) {
                    at = t;
                    Log("fp: Atreus' block shield, 10 s - parts on the drawn left hand %u, rings on the drawn left arm %u, with the "
                        "drawn body (the arm animated) %u, effect reads on the shield parts carried with them %u, the parts' own "
                        "places answered on the hand (their emitters with them) %u", g_shPart.exchange(0), g_shRing.exchange(0),
                        g_shBody.exchange(0), g_shLinks.exchange(0), g_shOwn.exchange(0));
                }
                return;
            }
        }
    }
    const bool rootLink = joint < 1 || joint >= pub.count;
    // GoW 2018 D-308b (GoWR owner 2026-12-10: "the stick paddle in hands ... most of the time its not and its stay at the game
    // boat position"): rowing by hand the paddle is FIXED in the drawn top fist - the game's own T-grip hold on the drawn top
    // wrist (fp/paddlerules.h FromTopWrist; the pose copy put that wrist and the lower one on the paddle's grips), the game's
    // scale kept. Before, it was carried with the drawn JOMeleeWeapon2 (joint 109 under the root) of the held seated pose
    if (g_paddleUse.on && g_paddleUse.epoch == pub.epoch && IsPaddleSeh(inst)) {
        const int top = paddle::TopHand(g_paddleUse.side), wr = g_rig.wrist[top];
        float* pw = (float*)inst[3];
        if (pw && wr > 0 && wr < pub.count) {
            const Mat4 W = Load(pw);
            const Mat4 placed = paddle::WithScaleOf(paddle::FromTopWrist(g_paddleUse.side, Mul(pub.drawn[wr], pub.rootD)), W);
            if (Finite(placed)) {
                Store(pw, placed);
                if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W), placed)));
                ++g_itemsMoved;
                ++g_paddlePlaced;
                *moved = true;
                static int logs = 0;
                if (logs++ < 3)
                    Log("manual row: the paddle (%p, on Kratos joint %d) in the drawn %s fist - %.2f m from where the game had it "
                        "(GoW 2018 D-308b)", (void*)obj, joint, top ? "right" : "left", Len(Pos(placed) - Pos(W)));
                return;
            }
        }
    }
    // the spear in the motion-controlled hand: its fixed grip (SpearGripFrame) - whatever joint it hangs on (also one the
    // drawing left unchanged, e.g. its own weapon point JOSpearWeapon1)
    const bool spearFixed = obj == g_spearObj.load() && !rootLink && g_spearGripUse.epoch == pub.epoch && g_spearGripUse.w > 0.f;
    const bool bowFixed = obj == g_bowObj.load() && !rootLink && g_bowGripUse.epoch == pub.epoch && g_bowGripUse.w > 0.f;
    // GoWR owner 2026-12-09: the Blade of Olympus in the motion-controlled hand - its fixed grip (BooGripFrame), on its joint
    // or on none (Kratos' root, BooGripFrame took it by its root at the right hand)
    // (GoWR 2026-12-10: also in a hand-off to the left holster with no grip share - then its hold on the right wrist)
    const bool booGrip = g_booGripUse.epoch == pub.epoch && (g_booGripUse.w > 0.f || g_booGripUse.handoff);
    const bool booFixed = booGrip && obj == g_booObj.load() && (rootLink ? g_booGripUse.joint < 1 : g_booGripUse.joint == joint);
    // ... and an item hung on the same joint (a piece of the sword - its second model olympusblade00_blade2, an effect in
    // the hand): carried with the drawn sword (this frame's game sword root^-1 x the drawn one), not by the joint
    if (booGrip && !booFixed && !rootLink && joint == g_booGripUse.joint && obj != g_booObj.load()) {
        Mat4 Gb, Db;
        float* wb = (float*)inst[3];
        if (wb && BooDrawnOfEpoch(pub.epoch, &Gb, &Db)) {
            const Mat4 W0 = Load(wb);
            const Mat4 placed = Mul(Mul(W0, AffineInverse(Gb)), Db);
            if (Finite(placed) && Len(Pos(W0) - Pos(Gb)) < 3.f) {
                Store(wb, placed);
                if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W0), placed)));
                ++g_itemsMoved;
                *moved = true;
                ++g_booPieces;
                static uint8_t* told[6] = {};  // (under g_pubLock: each piece once, 6 at most)
                bool slot = false;
                for (uint8_t*& t : told) {
                    if (t == obj) break;
                    if (!t) { t = obj; slot = true; break; }
                }
                if (slot) {
                    const uint8_t* psk = (const uint8_t*)inst[2];
                    const uint64_t* ph = psk ? *(const uint64_t**)(psk + 0x70) : nullptr;
                    Log("fp: an item (%p, %d joints, root %016llx) on the Blade of Olympus' joint %d is carried with the drawn sword",
                        (void*)obj, psk ? *(short*)(psk + 0xba) : 0, (unsigned long long)(ph ? ph[0] : 0), joint);
                }
                return;
            }
        }
    }
    if (!spearFixed && !bowFixed && !booFixed && !rootLink && !pub.changed[joint] && memcmp(&pub.root, &pub.rootD, sizeof(Mat4)) == 0)
        return;  // nothing moved
    const Mat4 Jg = rootLink ? pub.root : Mul(pub.orig[joint], pub.root);
    const Mat4 Jd = rootLink ? pub.rootD : Mul(pub.drawn[joint], pub.rootD);
    const Mat4 JgInv = AffineInverse(Jg), JdInv = AffineInverse(Jd);
    float* w = (float*)inst[3];
    if (!w) return;
    const Mat4 W = Load(w);
    const Mat4 Lg = Mul(W, JgInv), Ld = Mul(W, JdInv);
    // continuity: an item already on the drawn joint keeps its place (its own world may come from Kratos' drawing)
    const unsigned slot = (unsigned)(((uintptr_t)obj >> 4) % kTracks);  // D-124: unsigned modulo
    ItemTrack& t = g_track[slot];
    bool onDrawn = false;
    if (t.obj == obj && pub.epoch - t.epoch < 30) {
        const float dg = Len(Pos(Lg) - Pos(t.local)), dd = Len(Pos(Ld) - Pos(t.local));
        onDrawn = dd + 0.005f < dg;
    }
    t.obj = obj;
    t.epoch = pub.epoch;
    if (onDrawn && !spearFixed && !bowFixed && !booFixed &&
        !(obj == g_cullObj[1].load() && !rootLink && g_axeGripUse.epoch == pub.epoch && g_axeGripUse.w > 0.f)) {
        t.local = Ld;
        ++g_itemsKept;
        return;
    }
    t.local = Lg;
    const Mat4 K = Mul(JgInv, Jd);
    if (spearFixed || bowFixed || booFixed) {
        Mat4 placed = spearFixed ? SpearGripPlace(Mul(W, K), pub.epoch, joint)
                      : booFixed ? BooGripPlace(Mul(W, K), pub.epoch, rootLink ? g_booGripUse.joint : joint)
                                 : BowGripPlace(Mul(W, K), pub.epoch, joint);
        if (bowFixed) placed = BowVisApply(inst, placed, pub.epoch);  // Longbow's aim + the drawn string / limbs
        Store(w, placed);
        if (spearFixed) SpearClothApply(inst, placed, pub.epoch);    // the pennant on the drawn spear
        if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W), placed)));
        ++g_itemsMoved;
        *moved = true;
        return;
    }
    // the player's axe in the motion-controlled hand: GoW 2018's fixed grip (above) - the same rule as the drawn axe the
    // effects and the gem joints are put on
    if (obj == g_cullObj[1].load() && !rootLink && g_axeGripUse.epoch == pub.epoch && g_axeGripUse.w > 0.f) {
        const Mat4 placed = AxeGripPlace(Mul(W, K), pub.epoch, joint);
        Store(w, placed);
        if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), Mul(AffineInverse(W), placed)));
        ++g_itemsMoved;
        *moved = true;
        return;
    }
    Store(w, Mul(W, K));
    if (float* cw = (float*)inst[6]; cw && CwFollowOn()) Store(cw, Mul(Load(cw), K));
    if (bladeObj) BladeObjRecord(obj, Mul(W, K));  // (the Blades at rest: the chain's end follows the drawn Blade)
    ++g_itemsMoved;
    *moved = true;
}

// F1 census of the items on Kratos (GoWR owner: "I still can't see the axe in hand"): every 10 s the objects linked to
// him - joints, skeleton root hash, the joint they hang on and which hand that is, how long ago they were copied - so a
// log shows what is on the hands at all
struct CensusItem { uint8_t* obj; int joints; uint64_t hash; int joint; int hand; ULONGLONG seen; };
CensusItem g_census[24];
int g_censusN = 0;
SRWLOCK g_censusLock = SRWLOCK_INIT;
void CensusNote(int64_t* inst, uint8_t* obj, int joint, int hand) {
    uint8_t* sk = (uint8_t*)inst[2];
    const int joints = sk ? *(short*)(sk + 0xba) : 0;
    const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
    const ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&g_censusLock);
    int i = 0;
    while (i < g_censusN && g_census[i].obj != obj) ++i;
    if (i == g_censusN) {
        if (g_censusN < 24) ++g_censusN;
        else {  // the oldest one goes
            i = 0;
            for (int k = 1; k < 24; ++k)
                if (g_census[k].seen < g_census[i].seen) i = k;
        }
    }
    g_census[i] = {obj, joints, h ? h[0] : 0, joint, hand, now};
    ReleaseSRWLockExclusive(&g_censusLock);
}
void CensusLog() {
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < next) return;
    next = now + 10000;
    char line[1600];
    int len = sprintf_s(line, "fp: items on Kratos, last 10 s:");
    int n = 0;
    AcquireSRWLockShared(&g_censusLock);
    for (int i = 0; i < g_censusN && len < 1450; ++i) {
        const CensusItem& c = g_census[i];
        if (now - c.seen > 10000) continue;
        ++n;
        len += sprintf_s(line + len, sizeof(line) - len, " | %d joints %016llx on joint %d (%s) %llu ms ago%s", c.joints,
                         (unsigned long long)c.hash, c.joint,
                         c.hand == 0 ? "left hand" : c.hand == 1 ? "right hand" : c.hand == 2 ? "left forearm"
                         : c.hand == 3 ? "right forearm" : "body", (unsigned long long)(now - c.seen),
                         c.hash == 0x0101a84cc6162d14ull ? " = THE AXE" : "");
    }
    ReleaseSRWLockShared(&g_censusLock);
    if (!n) len += sprintf_s(line + len, sizeof(line) - len, " none");
    Log("%s", line);
}

// the Leviathan Axe object (flat itemdiag 2026-10-20: 81 joints, root hash 0101a84cc6162d14 - on Kratos' back on
// joint 1323, in the hand on JOMeleeWeapon1 108): where it hangs, for the motion controls (combat_gowr AxeThrown)
constexpr uint64_t kHashAxeRoot = 0x0101a84cc6162d14ull;
void AxeWatch(int64_t* inst, uint8_t* hero) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    if (!sk || !obj || *(short*)(sk + 0xba) != 81) return;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    if (!h || h[0] != kHashAxeRoot) return;
    uint8_t* p = *(uint8_t**)(obj + 0x140);
    if (p && p != hero) {  // the equipment-menu Kratos' axe hangs on that model (another Kratos rig): not the player's
        uint8_t* psk = *(uint8_t**)(p + 0x1b0);
        const uint64_t* ph = psk ? *(const uint64_t**)(psk + 0x70) : nullptr;
        if (ph && ph[0] == kHashRoot) return;
    }
    CombatAxeSeen(p == hero, p == hero ? *(short*)(obj + 0x14c) : -1);
    if (p == hero) g_cullObj[1] = obj;
}

// ---- items carried at a hand --------------------------------------------------------------------------------------
// GoW 2018 (its "axe in hand" rule: scale > 0.95 and <= 0.30 m from the hand, nearest copy): the axe in Kratos' hand is
// the axe object at the hand, not an attachment link. The GoWR owner run showed the same - Axe_* animations, the axe
// point (JOMeleeWeapon1) in the right game hand, and no item hanging on any Kratos joint (holding R 0): the axe was drawn
// at the game's hand while the arm followed the controller. Now an object that hangs on no Kratos joint and sits within
// hand_carry_item_dist (0.30 m) of a game wrist, at full size, is carried by that hand when the game names it a weapon
// (axe / shield / blade / spear / bow ...) or when it stayed at one place on that wrist for 30 frames and has few
// joints (an unnamed small item). It is drawn with the VR hand (K = game wrist^-1 x drawn wrist), like a linked item.
// GoWR owner 2026-11-30 23:00 ("the sky image on bow when aiming isnt fixed"): the only thing this ever carried was the
// level's SKY (its origin = the camera, 0.25 m from the drawing hand while aiming) - fp/handcarry.h: nothing larger than a
// hand item, nothing of a lighting package, nothing unnamed whose size is not known.
struct Carry {
    uint8_t* obj = nullptr;
    uint32_t nameEpoch = 0;  // the name is read again every 600 frames (objects are reused)
    int8_t kind = -1;        // -1 unread, 0 not a weapon, 1 axe, 2 shield, 3 another weapon
    int8_t hand = -1;        // the hand carrying it (-1 none)
    int8_t nearHand = -1;    // the nearest game wrist last frame
    uint8_t stable = 0;      // frames at one place on that wrist (within 1 cm)
    V3 local{};              // its position in that wrist's frame last frame
    uint32_t epoch = 0;
    char name[48] = {};
    float radius = -2.f;     // its model's bounding radius (m; -1 not known, -2 unread - read again with the name)
    int8_t refused = 0;      // the last refusal logged (handcarry::Verdict < 0)
};
constexpr unsigned kCarry = 128;
Carry g_carry[kCarry];  // under g_pubLock (exclusive)

// an object's size: the bounding radius (m) of its first render component's model - the record the game culls with. STATIC:
// FUN_140541bd0 puts the component into inst[1]; it is the class FUN_1403d0b10 / FUN_1403cf650 work on (+0x28 the object,
// +0x170 the model record, its +0x36 the bounds joint, +0x20 the radius - FUN_1403cf810); his logs' "the axe's bounds: local
// radius 0.69" = the axe's record (MG_axe00: 0.6948)
float ItemRadiusSeh(int64_t* inst) {
    __try {
        uint8_t* rc = (uint8_t*)inst[1];
        if (!rc || *(uint8_t**)(rc + 0x28) != (uint8_t*)inst[0]) return -1.f;
        const uint8_t* model = *(const uint8_t**)(rc + 0x170);
        if (!model) return -1.f;
        const float r = *(const float*)(model + 0x20);
        return r > 0.f && r < 1e7f ? r : -1.f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1.f; }
}

bool HasI(const char* s, const char* sub) { return handcarry::HasI(s, sub); }

int WeaponKind(const char* n) {
    if (!n || !*n) return 0;
    if (HasI(n, "axe")) return 1;
    if (HasI(n, "shield")) return 2;
    static const char* kOther[] = {"blade", "spear", "draupnir", "bow", "weapon", "sword", "knife", "hammer"};
    for (const char* k : kOther)
        if (HasI(n, k)) return 3;
    return 0;
}

// which hand a Kratos joint belongs to (the flat test: the world Kratos' shield hangs on joint 1178, a helper under
// JOLeftLowerArm1, not on JOshieldWeapon1): 0 / 1 under that wrist, 2 / 3 under that forearm but not its wrist, -1 neither
int HandOfJoint(int j) {
    for (int d = 0; d < 64 && j > 0 && j < g_rig.count; ++d) {
        if (j == g_rig.wrist[0]) return 0;
        if (j == g_rig.wrist[1]) return 1;
        if (j == g_rig.lower[0]) return 2;
        if (j == g_rig.lower[1]) return 3;
        j = g_rig.parent[j];
    }
    return -1;
}

// under g_pubLock (shared or exclusive): the game hand (0 left, 1 right) this object is at, or -1; its wrist's world and
// the distance. g_pub may be the previous frame's (the item's copy came before Kratos'): one frame of hand motion
int NearHand(int64_t* inst, uint32_t ep, Mat4* wrist, float* dist) {
    const HeroPub& pub = g_pub;
    const float* w = (const float*)inst[3];
    if (!pub.valid || !w || ep - pub.epoch > 2) return -1;
    const Mat4 W = Load(w);
    const float sc = Len(Row(W, 0));
    if (!(sc > 0.95f && sc < 1.05f)) return -1;  // the put-away axe is drawn smaller
    static const float lim = config::GetFloat("hand_carry_item_dist", 0.30f);
    int hand = -1;
    float best = lim;
    for (int s = 0; s < 2; ++s) {
        const int j = g_rig.wrist[s];
        if (j <= 0 || j >= pub.count) continue;
        const Mat4 wr = Mul(pub.orig[j], pub.root);
        const float d = Len(Pos(W) - Pos(wr));
        if (d < best) { best = d; hand = s; *wrist = wr; }
    }
    *dist = best;
    return hand;
}

int NearHandSeh(int64_t* inst, uint32_t ep, Mat4* wrist, float* dist) {
    __try { return NearHand(inst, ep, wrist, dist); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// under g_pubLock (exclusive), the object at game hand `hand` (NearHand): the wrist joint carrying it, or -1
int CarryJoint(int64_t* inst, uint8_t* obj, uint32_t ep, int hand, const Mat4& wrist, float best) {
    Carry& c = g_carry[(unsigned)(((uintptr_t)obj >> 4) % kCarry)];
    if (c.obj != obj) { c = Carry{}; c.obj = obj; }
    if (ep - c.epoch > 5) { c.hand = c.nearHand = -1; c.stable = 0; }  // it was away from the hands
    if (c.kind < 0 || ep - c.nameEpoch > 600) {
        const char* n = ObjNameSeh(obj);
        strncpy_s(c.name, n, _TRUNCATE);
        c.kind = (int8_t)WeaponKind(c.name);
        c.radius = ItemRadiusSeh(inst);
        c.nameEpoch = ep;
    }
    const float* w = (const float*)inst[3];
    const V3 loc = XformPoint({w[12], w[13], w[14]}, AffineInverse(wrist));
    if (ep != c.epoch) {
        if (c.nearHand == hand && Len(loc - c.local) < 0.01f) { if (c.stable < 255) ++c.stable; }
        else c.stable = 0;
    }
    c.nearHand = (int8_t)hand;
    c.local = loc;
    c.epoch = ep;
    const int joints = inst[2] ? *(short*)((uint8_t*)inst[2] + 0xba) : 0;
    const int verdict = handcarry::Judge(c.kind, joints, c.stable, c.radius, c.name);
    if (verdict <= 0) {
        if (verdict < 0 && c.refused != verdict && g_carryLogs.fetch_add(1) < 200)
            Log("drawbody: an object at the %s hand is %s - '%s', %d joints, radius %.2f m, %.2f m from the game wrist (left "
                "where the game draws it)", hand ? "right" : "left", handcarry::VerdictName(verdict), c.name, joints, c.radius, best);
        c.refused = (int8_t)verdict;
        c.hand = -1;
        return -1;
    }
    if (c.hand != hand && g_carryLogs.fetch_add(1) < 200)
        Log("drawbody: carried item '%s' (%s, %d joints, radius %.2f m) in the %s hand - %.2f m from the game wrist, drawn with "
            "the VR hand", c.name, c.kind == 1 ? "axe" : c.kind == 2 ? "shield" : c.kind == 3 ? "weapon" : "held still at the hand",
            joints, c.radius, hand ? "right" : "left", best);
    c.hand = (int8_t)hand;
    const ULONGLONG now = GetTickCount64();
    g_handCarry[hand] = now;
    strncpy_s(g_carryName[hand], sizeof(g_carryName[hand]), c.name, sizeof(c.name) - 1);  // reads at most c.name's size
    if (c.kind == 1 && hand == 1) g_axeCarry = now;
    if (c.kind == 2 && hand == 0) g_shieldCarry = now;
    return g_rig.wrist[hand];
}

int CarryJointSeh(int64_t* inst, uint8_t* obj, uint32_t ep, int hand, const Mat4& wrist, float best) {
    __try { return CarryJoint(inst, obj, ep, hand, wrist, best); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void ItemCopy(int64_t* inst, const DrawPlan& plan) {
    uint8_t* obj = (uint8_t*)inst[0];
    int joint = -1, wi = -1;
    if (!obj) return;
    const bool linked = HeroLink(obj, plan.heroObj, &joint, &wi);
    // GoWR 2026-11-30 12:41 (fp/arrowflight.h): a free arrow (on no joint of his - shot, stuck somewhere) is the game's, never
    // carried by a hand it passes
    if (!linked && ArrowFlightOn() && !PlayerIsKratos() && IsArrowCopySeh(inst)) return;
    if (linked) NoOcclusion(inst);
    // GoW 2018 D-054 (GoWR 2026-11-29): a Blade object hung on no Kratos joint - thrown, out on its chain - is placed by its
    // hand too (BladeObjectFix in Correct; after the hero's copy of this frame, as a linked item)
    if (!linked && (plan.arm[0] || plan.arm[1]) && BladeObjFixOn() && FpMode() == 1 && CurrentWeapon() == 2 &&
        IsBladeCopySeh(inst)) {
        NoOcclusion(inst);
        const uint32_t epB = Epoch();
        AcquireSRWLockExclusive(&g_pubLock);
        if (g_pub.valid && g_pub.epoch == epB) CorrectSeh(inst, obj, kBladeUnlinked);
        else if (g_nPending < kMaxPending) g_pending[g_nPending++] = {inst, obj, kBladeUnlinked, epB};
        ReleaseSRWLockExclusive(&g_pubLock);
        return;
    }
    if (!linked && !plan.arm[0] && !plan.arm[1]) return;  // carried at a hand: only a motion-controlled hand moves it
    if (wi >= 0) g_weaponSeen[wi] = GetTickCount64();
    if (linked) {  // an item on a joint under a hand is held by it; under the left forearm (not the hand) = the shield
        const int hj = HandOfJoint(joint);
        CensusNote(inst, obj, joint, hj);
        const ULONGLONG now = GetTickCount64();
        if (hj == 0 || hj == 1) {
            // (GoWR 2026-12-10: the Blade of Olympus on the left wrist holster kept in the right VR hand - the right fist holds
            // it, the left hand stays open: fp/boorules.h CarryHand)
            const bool booKept = hj == 0 && obj == g_booObj.load(std::memory_order_relaxed) && BooKeptInRight(hj, plan.arm[1]);
            const int ch = boo::CarryHand(hj, booKept);
            g_handCarry[ch] = now;
            AcquireSRWLockExclusive(&g_pubLock);
            if (booKept) _snprintf_s(g_carryName[ch], _TRUNCATE, kBooKeptName, joint);
            else _snprintf_s(g_carryName[ch], _TRUNCATE, "the item on Kratos joint %d", joint);
            ReleaseSRWLockExclusive(&g_pubLock);
        }
        if (hj == 2) g_shieldCarry = now;
    }
    const uint32_t ep = Epoch();
    Mat4 wrist{};
    float dist = 0.f;
    int hand = -1;
    if (!linked) {  // most objects are nowhere near the hands: a shared look first
        AcquireSRWLockShared(&g_pubLock);
        hand = NearHandSeh(inst, ep, &wrist, &dist);
        ReleaseSRWLockShared(&g_pubLock);
        if (hand < 0) return;
    }
    AcquireSRWLockExclusive(&g_pubLock);
    if (!linked) joint = CarryJointSeh(inst, obj, ep, hand, wrist, dist);
    if (!linked && joint <= 0) {
        ReleaseSRWLockExclusive(&g_pubLock);
        return;
    }
    if (!linked) NoOcclusion(inst);  // carried at a hand
    const int pts = obj == g_cullObj[1].load() ? 1 : IsShield(inst) ? 2 : -1;  // (posetiming)
    if (g_pub.valid && g_pub.epoch == ep) {
        CorrectSeh(inst, obj, joint);
        if (pts >= 0) stereo::PoseTimingNote(pts, "copy, corrected at once (the hero's copy came first)", (void*)inst[1], inst, (const float*)inst[3]);
    } else if (g_nPending < kMaxPending) {
        g_pending[g_nPending++] = {inst, obj, joint, ep};
        if (pts >= 0) stereo::PoseTimingNote(pts, "copy, PENDING (before the hero's copy) - game placement for now", (void*)inst[1], inst, (const float*)inst[3]);
    }
    ReleaseSRWLockExclusive(&g_pubLock);
}

// diagnostic `kdump`: the player Kratos' game object (0x800 bytes) and the render component of his pose copy (0x400)
// snapshotted at his next copy; each dump lists the 4-byte fields that changed since the previous one (a hide flag?)
std::atomic<int> g_kdump{0};

// diagnostic `handdump <tag>` (GoWR owner: fingers bend the wrong way / not at all - "this needs more visualisations"):
// the next pose copy of the player Kratos writes both hands - every joint up to 4 levels under each wrist, the wrists and
// forearms - to gowrvr_logs\hands_<tag>.txt: index, parent, hash, then three poses in character space (rows X Y Z and the
// position, row vectors): the game's (F1: before the mod's edits), the drawn one (the copy after them) and the bind pose
// (the inverse bind matrix inverted). tools/re/handaxis_gowr.py measures each finger joint's bone and bend axes from it
// (GoW 2018 tools/re/handaxis.py) and renders the hand (handviz_gowr.py)
std::atomic<int> g_handDump{0};
char g_handTag[40] = "hands";
// playbook 14.13 point 3: `handdump <tag> <n> <ms>` takes n samples ms apart into the same file (each after a "# sample"
// line), and every dump also lists the forearm's own children that are not under the wrist (the twist / bracer / sleeve
// joints, 3 levels) - tools/re/wristcheck_gowr.py finds which bone each of them turns with in the game's own poses
std::atomic<int> g_handSamples{1}, g_handSampleIdx{0}, g_handEveryMs{0};
std::atomic<ULONGLONG> g_handNextAt{0};
bool HandDumpDue() {  // claims this sample when one is due (any thread; the pose copies race for it)
    if (!g_handDump.load()) return false;
    const ULONGLONG now = GetTickCount64();
    if (now < g_handNextAt.load()) return false;
    return g_handDump.exchange(0) != 0;
}
void HandDumpNext() {  // after a sample: arm the next one, if any
    const int k = g_handSampleIdx.fetch_add(1) + 1;
    if (k < g_handSamples.load()) {
        g_handNextAt = GetTickCount64() + (ULONGLONG)g_handEveryMs.load();
        g_handDump = 1;
    }
}
void HandDumpSeh(int64_t* inst, const Mat4* game) {
    FILE* f = nullptr;
    __try {
        uint8_t* sk = (uint8_t*)inst[2];
        const float* m = (const float*)inst[3];
        const int n = *(short*)(sk + 0xba);
        const uint64_t* h = *(const uint64_t**)(sk + 0x70);
        const uint64_t* hier = *(const uint64_t**)(sk + 0x58);
        const uint8_t* def = *(const uint8_t**)(sk + 0x60);
        const float* ib = def && *(const int*)(def + 4) ? (const float*)(def + *(const uint32_t*)(def + 8)) : nullptr;
        if (!m || !h || !hier || n < 2 || n > kMaxJ) return;
        auto par = [&](int j) { return j > 0 ? (int)(int16_t)(hier[j] >> 48) : -1; };
        int wr[2] = {-1, -1}, lo[2] = {-1, -1};
        for (int j = 0; j < n; ++j)
            for (int s = 0; s < 2; ++s) {
                if (h[j] == kWrist[s]) wr[s] = j;
                if (h[j] == kLower[s]) lo[s] = j;
            }
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        *wcsrchr(path, L'\\') = 0;
        wchar_t name[96];
        swprintf_s(name, L"\\gowrvr_logs\\hands_%hs.txt", g_handTag);
        wcscat_s(path, name);
        const int sample = g_handSampleIdx.load();
        if (_wfopen_s(&f, path, sample == 0 ? L"w" : L"a") || !f) return;
        if (sample == 0)
            fprintf(f, "# hands '%s' joints %d wrists L %d R %d forearms L %d R %d; per joint: index parent hash side | game X Y Z P | "
                       "drawn X Y Z P | bind X Y Z P (character space, row vectors)\n", g_handTag, n, wr[0], wr[1], lo[0], lo[1]);
        fprintf(f, "# sample %d of %d t=%llu\n", sample, g_handSamples.load(), (unsigned long long)GetTickCount64());
        int rows = 0;
        for (int j = 1; j < n; ++j) {
            int side = -1;
            for (int s = 0; s < 2 && side < 0; ++s) {
                if (j == wr[s] || j == lo[s]) { side = s; break; }
                bool underWrist = false;
                for (int k = par(j), d = 0; k > 0 && d < 4; k = par(k), ++d)
                    if (k == wr[s]) { side = s; underWrist = true; break; }
                if (underWrist) break;
                for (int k = par(j), d = 0; k > 0 && d < 3; k = par(k), ++d)  // 14.13: the forearm's own children
                    if (k == wr[s]) break;
                    else if (k == lo[s]) { side = s; break; }
            }
            if (side < 0) continue;
            fprintf(f, "%d %d %016llx %c |", j, par(j), (unsigned long long)h[j], side ? 'R' : 'L');
            const float* g = game ? (const float*)&game[j] : m + (size_t)j * 16;
            Mat4 bind = Identity();
            if (ib) bind = AffineInverse(Load(ib + (size_t)j * 16));
            const float* poses[3] = {g, m + (size_t)j * 16, (const float*)&bind};
            for (int q = 0; q < 3; ++q) {
                for (int r = 0; r < 4; ++r) fprintf(f, " %.5f %.5f %.5f", poses[q][r * 4], poses[q][r * 4 + 1], poses[q][r * 4 + 2]);
                fprintf(f, q < 2 ? " |" : "\n");
            }
            ++rows;
        }
        fclose(f);
        f = nullptr;
        Log("handdump: %d hand joints written to gowrvr_logs\\hands_%s.txt (sample %d of %d, %s)", rows, g_handTag,
            sample + 1, g_handSamples.load(), game ? "first person: the game's pose and the drawn one" : "the game's pose");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("handdump: unreadable");
    }
    if (f) fclose(f);
}
// the player character's own render copy - Kratos, or Atreus while the game lets you play him (GoWR owner 2026-11-28;
// fp_gowr HeroObject): a playable rig (HeroA00 / Atreus00 / Son00, >= 300 joints), no parent object (not the equipment
// menu's model) and the very object the player record holds (the companion Atreus has the same rig). It counts the
// player's poses for r1gowr's loading-screen rule (before: Kratos' only - an Atreus section had no "hero" posed and would
// have been the flat 2D screen) and names the skeleton the joint-read fixes work on.
constexpr uint64_t kPlayerRecordVa = 0x145b923f0;
uint8_t* PlayerObjectRaw() {
    uint8_t* rec = *(uint8_t**)GameVa(kPlayerRecordVa);
    uint8_t* xf = rec ? *(uint8_t**)(rec + 8) : nullptr;
    return xf ? *(uint8_t**)(xf + 8) : nullptr;
}
// GoWR owner 2026-11-28 ("why did it turn 2d even in 3d environemnt? i couldnt get back into vr"; owner log: 8.6 s after
// envBabyAtreusBoatEnter - Kratos in the boat with baby Atreus - his poses stopped counting, r1gowr's loading rule took it
// for a loading screen and the 2D screen stayed until the game was closed): seated in that boat the game hangs Kratos on
// it (his object's parent +0x140 set), and a parented copy was never the player. Now it is, when it is the player record's
// own object (PlayerObjectRaw) - a parented copy of something else still is not
bool IsPlayerKratos(int64_t* inst) {
    uint8_t* sk = (uint8_t*)inst[2];
    const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
    if (!h || *(short*)(sk + 0xba) < 300 || !inst[0]) return false;
    if (*(uint8_t**)((uint8_t*)inst[0] + 0x140)) {
        uint8_t* pl = PlayerObjectRaw();
        if (!pl || (uint8_t*)inst[0] != pl) return false;
        static std::atomic<int> logs{0};
        static std::atomic<uint8_t*> lastParent{nullptr};
        uint8_t* par = *(uint8_t**)((uint8_t*)inst[0] + 0x140);
        if (lastParent.exchange(par) != par && logs.fetch_add(1) < 10)
            Log("fp: the player hangs on a parent object %p (a boat / mount) - still the player (his poses count)", (void*)par);
    }
    static const uint64_t kAtreus = [] {
        uint64_t x = 0;
        for (const char* s = "ATREUS00"; *s; ++s) { x = ((uint64_t)(uint8_t)*s + x) * 0x401ull; x ^= x >> 6; }
        return x;
    }();
    static const uint64_t kSon = [] {
        uint64_t x = 0;
        for (const char* s = "SON00"; *s; ++s) { x = ((uint64_t)(uint8_t)*s + x) * 0x401ull; x ^= x >> 6; }
        return x;
    }();
    const bool atreusRig = h[0] == kAtreus || h[0] == kSon;
    if (h[0] != kHashRoot && !atreusRig) return false;
    uint8_t* p = PlayerObjectRaw();
    if (atreusRig) return p && (uint8_t*)inst[0] == p;
    if (*(short*)(sk + 0xba) < 1000) return false;
    // Kratos: as before (his copy without a parent), except while the player record holds Atreus
    uint8_t* psk = p ? *(uint8_t**)(p + 0x1b0) : nullptr;
    const uint64_t* ph = psk ? *(const uint64_t**)(psk + 0x70) : nullptr;
    return !(ph && (ph[0] == kAtreus || ph[0] == kSon)) || (uint8_t*)inst[0] == p;
}
uint8_t g_kdObj[0x800], g_kdRc[0x400];
bool g_kdHave = false;
void KDumpSeh(int64_t* inst) {
    __try {
        uint8_t* obj = (uint8_t*)inst[0];
        uint8_t* rc = (uint8_t*)inst[1];
        uint8_t o[0x800], r[0x400];
        memcpy(o, obj, sizeof(o));
        memcpy(r, rc, sizeof(r));
        char line[1800];
        int len = sprintf_s(line, "kdump: Kratos obj %p rc %p", (void*)obj, (void*)rc);
        if (g_kdHave) {
            int n = 0;
            for (int i = 0; i < 0x800 && len < 1700; i += 4)
                if (memcmp(o + i, g_kdObj + i, 4) && ++n <= 40)
                    len += sprintf_s(line + len, sizeof(line) - len, " o+%x %08x>%08x", i, *(uint32_t*)(g_kdObj + i), *(uint32_t*)(o + i));
            for (int i = 0; i < 0x400 && len < 1700; i += 4)
                if (memcmp(r + i, g_kdRc + i, 4) && ++n <= 80)
                    len += sprintf_s(line + len, sizeof(line) - len, " r+%x %08x>%08x", i, *(uint32_t*)(g_kdRc + i), *(uint32_t*)(r + i));
            len += sprintf_s(line + len, sizeof(line) - len, " | %d fields changed", n);
        } else {
            len += sprintf_s(line + len, sizeof(line) - len, " (first snapshot)");
        }
        Log("%s", line);
        memcpy(g_kdObj, o, sizeof(o));
        memcpy(g_kdRc, r, sizeof(r));
        g_kdHave = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("kdump: unreadable"); }
}

// diagnostic `kratos2 hide|show|off`: the Kratos-rig object that has a parent (+0x140) - the second Kratos model the
// flat itemdiag found next to the player's own - collapsed in its drawing (hide), or only logged (show)
std::atomic<int> g_k2Mode{0};  // 0 off, 1 log, 2 hide
void Kratos2(int64_t* inst) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
    if (!h || !obj || *(short*)(sk + 0xba) < 1000 || h[0] != kHashRoot) return;
    float* m = (float*)inst[3];
    if (!m) return;
    uint8_t* parent = *(uint8_t**)(obj + 0x140);
    static uint8_t* seen[4] = {};
    bool known = false;
    for (uint8_t* k : seen) known |= k == obj;
    if (!known) {
        for (uint8_t*& k : seen)
            if (!k) { k = obj; break; }
        Log("kratos2: Kratos-rig object %p '%s' skeleton %p root (%.2f %.2f %.2f) parent %p '%s' parent joint %d%s", (void*)obj,
            ObjNameSeh(obj), (void*)sk, m[12], m[13], m[14], (void*)parent, parent ? ObjNameSeh(parent) : "",
            *(short*)(obj + 0x14c), parent && g_k2Mode.load() == 2 ? " - HIDDEN in its drawing" : "");
    }
    if (!parent || g_k2Mode.load() != 2) return;
    const int n = *(short*)(sk + 0xba);
    for (int j = 1; j < n && j < kMaxJ; ++j) {
        float* q = m + (size_t)j * 16;
        memset(q, 0, 15 * sizeof(float));
        q[15] = 1.f;
    }
}

// itemdiag in the flat game: Kratos' copy gives his wrists (no drawing changed), every other copy is checked against them
void ItemDiagFlat(int64_t* inst) {
    uint8_t* sk = (uint8_t*)inst[2];
    uint8_t* obj = (uint8_t*)inst[0];
    const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
    const bool kratos = h && *(short*)(sk + 0xba) >= 1000 && h[0] == kHashRoot && obj && HasI(ObjNameSeh(obj), "hero");
    if (!kratos) {
        uint8_t* hero;
        AcquireSRWLockShared(&g_diagLock);
        hero = g_diagHero;
        ReleaseSRWLockShared(&g_diagLock);
        ItemDiag(inst, hero);
        return;
    }
    AcquireSRWLockExclusive(&g_heroLock);
    if (g_rig.skel != sk) BuildRig(sk);
    const int wl = g_rig.wrist[0], wrj = g_rig.wrist[1], n = g_rig.count;
    ReleaseSRWLockExclusive(&g_heroLock);
    const float* m = (const float*)inst[3];
    if (!m || wl <= 0 || wrj <= 0 || wl >= n || wrj >= n) return;
    const Mat4 root = Load(m);
    AcquireSRWLockExclusive(&g_diagLock);
    static uint8_t* logged[4] = {};
    bool known = false;
    for (uint8_t* k : logged) known |= k == obj;
    if (!known) {
        for (uint8_t*& k : logged)
            if (!k) { k = obj; break; }
        uint8_t* xf = obj ? *(uint8_t**)(obj + 0x28) : nullptr;
        Log("itemdiag: Kratos '%s' %p found by his rig (flat game) - skeleton %p, render component %p, obj+0x1b0 skeleton %p, "
            "+0x28 %p, +0x140 %p - wrists %d / %d", ObjNameSeh(obj), (void*)obj, (void*)sk, (void*)inst[1],
            *(void**)(obj + 0x1b0), (void*)xf, *(void**)(obj + 0x140), wl, wrj);
    }
    g_diagHero = obj;
    g_diagWr[0] = XformPoint(Pos(Load(m + (size_t)wl * 16)), root);
    g_diagWr[1] = XformPoint(Pos(Load(m + (size_t)wrj * 16)), root);
    g_diagHaveW = true;
    ReleaseSRWLockExclusive(&g_diagLock);
    DiagFrame();
}

void HideTestSeh(uint8_t* sk, float* m) {
    __try {
        if (g_rig.skel != sk) BuildRig(sk);
        if (m) HeadHide(m);
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_rig.skel = nullptr; }
}

// ---- first person: no occlusion culling for Kratos and his items ----------------------------------------------------
// GoWR owner: "when I look down with my VR headset my whole body including the arms disappears (not the shield) - like a
// line I cross". STATIC (FUN_140489570, the skinned draw submission, per object for all of the frame's views): an
// object is drawn in a view when its bounding sphere passes the view's planes and screen-size test - and, for objects
// in the bounds table (render object +0x198 != -1), when the GPU occlusion result of the last frames (the table's
// per-object view mask, FUN_140548a80) has that view's bit. The occlusion step is skipped for an instance with
// +0x51 bit 8, which the pose copy (FUN_140542920, hooked here) sets itself for some objects (vehicles, a flagged
// creature, one GUID) and rebuilds every frame. In first person the head camera sits inside Kratos' bounds, a case
// where an occlusion answer from the last frames (another eye / head pose) can drop the whole body: in F1 / F3 Kratos
// and every item on him get that bit after the game's copy - the game's own "never occlusion-culled" path; the frustum
// and size tests stay. gowrvr.ini f1_no_occlusion (live, 1 = on).
bool NoOcclusionOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> on{true};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        on = config::GetFloat("f1_no_occlusion", 1.f) > 0.5f;
    }
    return on.load();
}
std::atomic<uint64_t> g_noOcclSet{0};

// inst[6] is the component's LOCAL matrix, not a world one (GoWR owner: "when I look down in first person my whole body
// vanishes"; "when I equip the axe I don't see it in my hand"). STATIC: the bounding sphere the draw submission tests
// (FUN_140488d90) is ro+0x1d4 x (*inst[6]) x copy[j] x copy[0] (j = the model's bounds joint, *(ro+0x170)+0x36), and the
// palette without bind matrices (FUN_140542190) is (*inst[6]) x copy[j] x copy[0] too - copy[0] is the world root, so
// inst[6] sits before it, in the object's own space. A world change (root^-1 x drawn root, the item's game joint^-1 x
// drawn joint) multiplied into it moves the sphere by the change applied about the WORLD origin - metres off as soon as
// the body is turned or an item rides a drawn hand - and the game culls him / the axe in the views that no longer hold
// it. Editing copy[0] alone moves the drawing and the sphere together. gowrvr.ini f1_cw_follow (live) 1 = the old rule.
bool CwFollowOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> on{false};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        on = config::GetFloat("f1_cw_follow", 0.f) > 0.5f;
    }
    return on.load();
}
void NoOcclusion(int64_t* inst) {
    if (!NoOcclusionOn()) return;
    uint8_t* f = (uint8_t*)inst + 0x51;
    if (!(*f & 8)) {
        *f |= 8;
        if (++g_noOcclSet == 1) Log("drawbody: Kratos and his items skip the game's occlusion culling in first person (f1_no_occlusion)");
    }
}

// ---- the culling watch (diagnostic, F1): what the game's draw submission decided for Kratos / the axe / the shield ---
// tools/re/hookgen.py 0x140489570: mov rax, rsp; mov [rax+0x20], rbx (7 bytes; the stack arguments are passed on)
constexpr HookSite kSkinSubmit{"SkinDrawSubmit", 0x140489570, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56}};
constexpr uint64_t kBoundsTableVa = 0x1425157c8;  // the bounds / occlusion table (FUN_140548a30 / FUN_140548a80)
using PFN_Submit = void(__fastcall*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                                     int64_t, int64_t, int64_t, int64_t);
PFN_Submit o_Submit = nullptr;
constexpr int kCullViews = 8;
struct CullStat {
    uint32_t calls = 0, early = 0, alphaZero = 0;
    uint32_t drawn[kCullViews] = {}, culled[kCullViews] = {}, occluded[kCullViews] = {};
    float pitchLo[kCullViews], pitchHi[kCullViews];
    uint8_t kind78[kCullViews] = {}, kind79[kCullViews] = {};
    int views = 0;
    uint8_t flags51 = 0;
    CullStat() { for (int i = 0; i < kCullViews; ++i) { pitchLo[i] = 999.f; pitchHi[i] = -999.f; } }
};
CullStat g_cull[4];  // Kratos (the player), the axe, the shield, Atreus' arrow (GoWR 2026-11-29)
SRWLOCK g_cullLock = SRWLOCK_INIT;
// the bounds watch: per render model of a watched object the sphere the submission tested (the bounds table +0x48,
// FUN_140548a30) against the one the drawn pose gives (ro+0x1d4 x (*inst[6]) x copy[j] x copy[0]), and where it sat in
// the last main view (kind 0/1) that culled it (that view's matrix, x right / y up / z depth)
struct BoundsNote {
    const uint8_t* model = nullptr;
    int j = -1, culled = 0, subs = 0;
    float rl = 0, r = 0, off = -1, w6dev = 0, viewPos[3] = {}, viewR = 0;
    bool haveView = false;
};
constexpr int kBoundsModels = 4;
BoundsNote g_bounds[4][kBoundsModels];  // under g_cullLock

// which watched object this render object draws (-1 none); its instance's alpha (+0x4a half) and flags (+0x51), and
// its occlusion mask in the bounds table (~0 when it has none)
int CullTargetSeh(int64_t ro, float* alpha, uint8_t* flags, uint32_t* occl) {
    __try {
        int64_t* inst = *(int64_t**)(ro + 0x210);
        if (!inst) return -1;
        uint8_t* obj = (uint8_t*)inst[0];
        int t = -1;
        for (int i = 0; i < 3; ++i)
            if (obj && obj == g_cullObj[i].load()) t = i;
        if (t < 0 && obj && obj == g_arrowObj.load()) t = 3;  // (GoWR 2026-11-29: the arrow the mod puts in the hand)
        if (t < 0) return -1;
        const uint16_t hbits = *(uint16_t*)((uint8_t*)inst + 0x4a);
        const int e = (hbits >> 10) & 0x1f;
        *alpha = e == 0 ? 0.f : ldexpf(1.f + (float)(hbits & 0x3ff) / 1024.f, e - 15);
        *flags = *((uint8_t*)inst + 0x51);
        *occl = ~0u;
        const short idx = *(short*)(ro + 0x198);
        if (idx != -1) {
            uint8_t* table = (uint8_t*)GameVa(kBoundsTableVa);
            const uint32_t* masks = *(const uint32_t**)(table + 0x50);
            if (masks) *occl = masks[(uint16_t)idx];
        }
        return t;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void CullNoteSeh(int t, const uint8_t* out, int n, const uint8_t* views, float alpha, uint8_t flags, uint32_t occl) {
    const float pitch = stereo::HeadcamHeadPitch() * 57.2958f;
    AcquireSRWLockExclusive(&g_cullLock);
    __try {
        CullStat& c = g_cull[t];
        ++c.calls;
        c.flags51 = flags;
        if (alpha <= 0.f) ++c.alphaZero;
        c.views = n;
        if (n > 0 && out[0] == 0xee) {
            ++c.early;  // the submission returned before its view loop (alpha 0, flags, LOD)
        } else {
            for (int i = 0; i < n && i < kCullViews; ++i) {
                const uint8_t* vd = views + 0x160 + (size_t)i * 0x200;
                c.kind78[i] = vd[0x78];
                c.kind79[i] = vd[0x79];
                if (out[i]) { ++c.drawn[i]; continue; }
                ++c.culled[i];
                const uint32_t vbit = *(const uint32_t*)(vd - 0x1c);
                if (!(flags & 8) && vbit && !(vbit & occl)) ++c.occluded[i];
                c.pitchLo[i] = fminf(c.pitchLo[i], pitch);
                c.pitchHi[i] = fmaxf(c.pitchHi[i], pitch);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ReleaseSRWLockExclusive(&g_cullLock);
}
// after the submission: the sphere it tested for this render object (only objects in the bounds table keep it)
void BoundsNoteSeh(int t, int64_t ro, const uint8_t* out, int n, const uint8_t* views) {
    __try {
        int64_t* inst = *(int64_t**)(ro + 0x210);
        const uint8_t* model = *(const uint8_t**)(ro + 0x170);
        if (!inst || !model || !inst[2] || !inst[3]) return;
        const int j = *(const uint16_t*)(model + 0x36);
        const int cnt = *(const short*)((uint8_t*)inst[2] + 0xba);
        if (j >= cnt) return;
        const float* copy = (const float*)inst[3];
        const Mat4 J0 = Load(copy);
        const Mat4 Jj = j ? Mul(Load(copy + (size_t)j * 16), J0) : J0;
        Mat4 W6 = Identity();
        if (const float* cw = (const float*)inst[6]) W6 = Load(cw);
        float dev = 0.f;
        {
            const Mat4 I = Identity();
            for (int a = 0; a < 4; ++a)
                for (int b = 0; b < 4; ++b) dev = fmaxf(dev, fabsf(W6.m[a][b] - I.m[a][b]));
        }
        const float* lc = (const float*)(ro + 0x1d4);
        const V3 want = XformPoint(V3{lc[0], lc[1], lc[2]}, Mul(W6, Jj));
        float sph[4] = {0, 0, 0, -1};
        const short idx = *(const short*)(ro + 0x198);
        if (idx != -1) {
            uint8_t* table = (uint8_t*)GameVa(kBoundsTableVa);
            const float* sp = *(const float**)(table + 0x48);
            if (sp) memcpy(sph, sp + (size_t)(uint16_t)idx * 4, sizeof(sph));
        }
        AcquireSRWLockExclusive(&g_cullLock);
        BoundsNote* b = nullptr;
        for (int i = 0; i < kBoundsModels && !b; ++i)
            if (g_bounds[t][i].model == model || !g_bounds[t][i].model) b = &g_bounds[t][i];
        if (b) {
            b->model = model;
            b->j = j;
            b->rl = *(const float*)(ro + 0x1d0);
            b->w6dev = dev;
            ++b->subs;
            if (sph[3] >= 0.f) {
                b->r = sph[3];
                b->off = Len(V3{sph[0], sph[1], sph[2]} - want);
            }
            for (int i = 0; i < n && i < kCullViews && sph[3] >= 0.f; ++i) {
                const uint8_t* vd = views + 0x160 + (size_t)i * 0x200;
                if (out[i] || vd[0x78] || !vd[0x79]) continue;
                ++b->culled;
                const float* V = (const float*)(vd - 0x10);  // row vectors: p x V
                for (int k = 0; k < 3; ++k)
                    b->viewPos[k] = sph[0] * V[k] + sph[1] * V[4 + k] + sph[2] * V[8 + k] + V[12 + k];
                b->viewR = sph[3];
                b->haveView = true;
                break;
            }
        }
        ReleaseSRWLockExclusive(&g_cullLock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// ---- per-eye culling (PORT_STATUS (c); GoWR owner 2026-12-01: "please tell me if the frustrum works in vr"): STATIC, the RenderView
// build culls with each eye's own camera and the VR tangents (0x1404e87b0 -> 0x140658cb0 -> 0x140658d60, the planes at RenderView +0x3f0)
// - now counted live. Every skinned object's draw submission (this function's view loop: out[i] 1 drawn, 0 culled) in the MAIN view (the
// view's kind bytes +0x78 0 / +0x79 1, the culling watch's "main view"), in the kick of each eye (R1CtxSet: 0 while the left eye's kick
// records, 1 from between the eyes - the eye rvseam builds with). An object submitted by both eyes' kicks of a frame and drawn by one eye only =
// culled by the other eye's own frustum: if both eyes culled with one shared frustum there would be none. Every 10 s a line "culling: ..."
// (the flat check of 2026-12-01 21:12 paired a frame's first and second submission instead: the left eye's kick submits ~2.7 x as many
// objects - those its shadow views need - so the totals did not compare)
struct CullPair { int64_t ro; uint32_t epoch; uint8_t drawn0, paired; };
constexpr unsigned kCullPairs = 8192, kCullProbe = 64;
CullPair g_cullPair[kCullPairs];
SRWLOCK g_cullPairLock = SRWLOCK_INIT;
std::atomic<uint32_t> g_ceDrawn[2], g_ceCulled[2], g_ceOnly[2], g_ceBoth{0}, g_ceNeither{0}, g_ceAlone{0}, g_ceFull{0};
std::atomic<ULONGLONG> g_ceAt{0};
int MainViewSeh(const uint8_t* views, int n) {
    __try {
        for (int i = 0; i < n && i < 64; ++i) {
            const uint8_t* vd = views + 0x160 + (size_t)i * 0x200;
            if (vd[0x78] == 0 && vd[0x79] == 1) return i;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}
void EyeCullNote(int64_t ro, const uint8_t* out, int n, const uint8_t* views) {
    if (!ro || !out || !views || n <= 0 || n > 64 || !stereo::R1Doubling()) return;
    const int m = MainViewSeh(views, n);
    if (m < 0 || out[m] == 0xee) return;  // (no main view / returned before the view loop)
    const uint8_t drawn = out[m] ? 1 : 0;
    const int eye = stereo::R1CtxSet() == 1 ? 1 : 0;
    const uint32_t ep = Epoch();
    ++(drawn ? g_ceDrawn[eye] : g_ceCulled[eye]);
    int pair = -1;  // eye 1: -1 no left-eye entry, else the left eye's decision
    bool full = true;
    AcquireSRWLockExclusive(&g_cullPairLock);
    unsigned s = (unsigned)(((uint64_t)ro >> 4) % kCullPairs);
    for (unsigned k = 0; k < kCullProbe; ++k, s = (s + 1) % kCullPairs) {
        CullPair& p = g_cullPair[s];
        if (!p.ro || p.epoch != ep) {  // (a free place, or one of an older frame)
            if (eye == 0) p = {ro, ep, drawn, 0};
            full = false;
            break;
        }
        if (p.ro == ro) {
            if (eye == 0) p.drawn0 = drawn;
            else if (!p.paired) { pair = p.drawn0; p.paired = 1; }
            full = false;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_cullPairLock);
    if (full) ++g_ceFull;
    if (eye == 1) {
        if (pair < 0) ++g_ceAlone;
        else if (pair && drawn) ++g_ceBoth;
        else if (pair) ++g_ceOnly[0];
        else if (drawn) ++g_ceOnly[1];
        else ++g_ceNeither;
    }
    const ULONGLONG now = GetTickCount64();
    ULONGLONG at = g_ceAt.load();
    if (!at) { g_ceAt.compare_exchange_strong(at, now); return; }
    if (now - at < 10000 || !g_ceAt.compare_exchange_strong(at, now)) return;
    const uint32_t d0 = g_ceDrawn[0].exchange(0), c0 = g_ceCulled[0].exchange(0), d1 = g_ceDrawn[1].exchange(0), c1 = g_ceCulled[1].exchange(0);
    const uint32_t o0 = g_ceOnly[0].exchange(0), o1 = g_ceOnly[1].exchange(0), both = g_ceBoth.exchange(0), none = g_ceNeither.exchange(0);
    Log("culling: 10 s, skinned objects' submissions to each eye's main view - the left eye's kick %u drawn, %u culled; the right eye's %u drawn, "
        "%u culled (the left kick submits more: its extra views) | objects submitted by both: drawn by the left eye only %u, by the right eye only %u, "
        "by both %u, by neither %u%s; the right eye's without the left's %u (table full %u)", d0, c0, d1, c1, o0, o1, both, none,
        o0 + o1 ? " - each eye culls with its OWN frustum" : both ? " - no object differed between the eyes" : "", g_ceAlone.exchange(0),
        g_ceFull.exchange(0));
}

void __fastcall hk_Submit(int64_t ro, int64_t a2, int64_t a3, int64_t views, int64_t nViews, int64_t planes, int64_t planes2,
                          int64_t out, int64_t a9, int64_t a10, int64_t a11, int64_t a12, int64_t a13) {
    const uint64_t perfA = __rdtsc();
    float alpha = 1.f;
    uint8_t flags = 0;
    uint32_t occl = ~0u;
    const int n = (int)nViews;
    const int t = ro && g_planOn ? CullTargetSeh(ro, &alpha, &flags, &occl) : -1;
    // (overwritten by the view loop; untouched = it returned before it. STATIC: out is the caller's per-thread scratch, the same for every
    // object of its loop 0x140481fc0 -> 0x140482157, read only inside this function - the mark is safe for any object)
    const bool eyeCull = out && n > 0 && n <= 64 && stereo::R1Doubling();
    if ((t >= 0 || eyeCull) && out && n > 0 && n <= 64) memset((void*)out, 0xee, (size_t)n);
    const uint64_t perfB = __rdtsc();
    o_Submit(ro, a2, a3, views, nViews, planes, planes2, out, a9, a10, a11, a12, a13);
    const uint64_t perfC = __rdtsc();
    if (t >= 0 && out && views && n > 0 && n <= 64) {
        CullNoteSeh(t, (const uint8_t*)out, n, (const uint8_t*)views, alpha, flags, occl);
        BoundsNoteSeh(t, ro, (const uint8_t*)out, n, (const uint8_t*)views);
    }
    if (eyeCull) EyeCullNote(ro, (const uint8_t*)out, n, (const uint8_t*)views);
    perf::Add(perf::kSkinSubmit, (perfB - perfA) + (__rdtsc() - perfC));  // (the mod's part, not the game's submit)
}

// the plan is off (third person): the shoulder pin keeps sampling the animation (GoW 2018 arms.cpp)
void PinSampleThirdPerson(int64_t* inst) {
    static const bool pinOn = config::GetFloat("shoulder_pin", 1.f) > 0.5f;
    if (!pinOn || !TryAcquireSRWLockExclusive(&g_heroLock)) return;
    for (int s = 0; s < 2; ++s) {
        g_authoredFrames[s] = g_authoredFrames[s] < 100000 ? g_authoredFrames[s] + 1 : 100000;
        if (g_authoredFrames[s] > 60) CapturePin(s, (const float*)inst[3]);
    }
    ReleaseSRWLockExclusive(&g_heroLock);
}

// ---- the hook -------------------------------------------------------------------------------------------------------
std::atomic<uint64_t> g_heroPoses{0};  // the player Kratos' pose copies (any mode): r1gowr's stuck-fade rule
// GoWR owner 2026-11-28 ("for atreus ... find out all the transformations he does in the game ... whenever he transforms
// during an cutscene or during gameplay to an animal make the camera not first person (just the default 3rd person
// camera)"; "sometimes even during cutscenes he turns into the animal transformation and untransforms"). No 2018
// equivalent (GoW 2018's Atreus never changes). Atreus' animal forms, read from the game files (2026-11-28, STATIC; all
// 453 r_ / add_ / char_ / c_ wads scanned for his forms): the BEAR AtreusBear00 (r_atreusbear00.wad: goatreusbear00,
// 406 joints, root hash below; Kratos' sync moves with it csAtreusBear00* in r_heroa00.wad; a cutscene spawn
// ENT_CineSpawn_AtreusBear in c_350_asgardcalls.wad) and the WOLF AtreusWolf00 (add_atreusplayable00.wad - playable:
// navAtreusWolfSprintF, attWolf*, navWolfTransformEnter / Exit - and c_580_odinreveal.wad: goatreuswolf00, 287 joints).
// The exe's subtitle speakers "BEAR ATREUS" / "WOLF ATREUS" name the same two. No fox: Fox00 (r_fox00.wad, 79 joints) is
// Angrboda's (its textures are angrboda_fox00_*). Each form is a rig / game object of its own, in the scene only while he
// is that animal. The pose copy runs for every skinned object of the frame's scene BEFORE any view's culling (the draw
// submission FUN_140489570 culls per view afterwards), so a form counts while its skeleton is copied here, in view or not.
constexpr uint64_t kHashAtreusBear = 0x66759f418bb99561ull;  // AtreusBear00 (rig root joint)
constexpr uint64_t kHashAtreusWolf = 0x526ba4ea29c0df9eull;  // AtreusWolf00
std::atomic<ULONGLONG> g_animalAt[2] = {0, 0};               // [0] bear, [1] wolf: the last pose copy (tick)
std::atomic<uint32_t> g_animalCopies[2] = {0, 0};
// true = this copy is one of Atreus' animal forms (also counted as the player posed for r1gowr's loading rule: a section
// played as the wolf, or a cutscene showing only the bear, is not a loading screen)
bool AnimalFormNote(int64_t* inst) {
    uint8_t* sk = (uint8_t*)inst[2];
    if (!sk) return false;
    const short n = *(short*)(sk + 0xba);
    if (n < 100 || n > 1000) return false;
    const uint64_t* h = *(const uint64_t**)(sk + 0x70);
    if (!h) return false;
    const int k = h[0] == kHashAtreusBear ? 0 : h[0] == kHashAtreusWolf ? 1 : -1;
    if (k < 0) return false;
    g_animalAt[k] = GetTickCount64();
    if (++g_animalCopies[k] == 1)
        Log("drawbody: Atreus' %s form drawn for the first time this session (%s, %d joints)", k ? "wolf" : "bear",
            k ? "AtreusWolf00" : "AtreusBear00", (int)n);
    return true;
}
// ---- GoW 2018 D-147 / D-298 / D-326 for GoWR: the HUD's skeletal UI objects at draw time ------------------------------
// STATIC (r_ui.wad, decompressed 2026-11-17): as in 2018 every HUD piece is a skeletal UI game object (model MDL_*, mesh
// MG_*_0_gpu, prototype go*), each skeleton's root joint named after the piece; the joint hash (2018 JointHash = the
// mod's kHashRoot / kHashHead: "HeroA00" / "JOHead1" check out) of these roots is at the start of a joint-hash table in
// the wad: bossHealthMeter 0x8272f39e25672fa8 (gobosshealthmeter, 2018's own value), HUD_Playable_Kratos_Group
// 0xa47acd9a4e741066 (combathud.lua's Kratos group: health, Rage ...), rage_bar 0x3f997ecb7b0d11c7. Ragnarok's UI is drawn
// with the 2D ortho views (rvseam: x +-17.01, y +-9 UI units, +y up), from the same per-frame render instances as every
// skinned object (inst[3] joint 0 = the world root = its UI spot): moving that copy's root moves what is DRAWN only.
// Untested in the game: the first sightings are logged ("hud: ... UI object seen ...").
constexpr uint64_t kHudBossMeter = 0x8272f39e25672fa8ull, kHudKratosGroup = 0xa47acd9a4e741066ull,
                   kHudRageBar = 0x3f997ecb7b0d11c7ull;
// GoW 2018 D-326 (the compass arrows): the compass bar (root "Compass" 0x9e7414d4f1066a5f / "Compass_Base"
// 0xfd11b1a4624aaf5d) and its marker icons, the arrows at its ends among them (root "compassicons" 0xfcf1387ff296fbe3,
// placed by C++), measured while drawn: their joints' horizontal extent as a share of the HUD's width (x +-17.01 UI
// units), logged against the band xr.cpp moves down with the compass (hud_obj_w .. 1 - hud_obj_w). Evidence only
constexpr uint64_t kHudCompass = 0x9e7414d4f1066a5full, kHudCompassBase = 0xfd11b1a4624aaf5dull,
                   kHudCompassIcons = 0xfcf1387ff296fbe3ull;
void CompassExtentNote(uint64_t h0, uint8_t* sk, const float* m) {
    const int nj = *(short*)(sk + 0xba);
    const float sc = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    if (nj < 1 || nj > 512 || sc < 0.01f) return;
    float lo = m[12], hi = m[12];
    for (int j = 1; j < nj; ++j) {
        const float* q = m + (size_t)j * 16;
        const float x = m[12] + q[12] * m[0] + q[13] * m[4] + q[14] * m[8];  // the joint's spot: character space -> UI
        if (!(fabsf(x) < 1000.f)) continue;
        lo = fminf(lo, x);
        hi = fmaxf(hi, x);
    }
    static std::atomic<int> logs{0};
    static std::atomic<ULONGLONG> lastAt[3] = {0, 0, 0};
    const int k = h0 == kHudCompassIcons ? 2 : h0 == kHudCompassBase ? 1 : 0;
    const ULONGLONG now = GetTickCount64();
    if (now - lastAt[k].load() < 30000 || logs.load() >= 30) return;  // (a line per piece at most every 30 s, 30 in all)
    lastAt[k] = now;
    logs.fetch_add(1);
    static const float objW = fminf(fmaxf(config::GetFloat("hud_obj_w", 0.22f), 0.05f), 0.6f);
    const float f0 = (lo + 17.01f) / 34.02f, f1 = (hi + 17.01f) / 34.02f;
    Log("hud: %s drawn from x %.2f to %.2f UI units = %.2f .. %.2f of the HUD's width (%d joints) - the band moved with the "
        "compass is %.2f .. %.2f: %s (D-326)", k == 2 ? "compass markers / arrows" : k == 1 ? "compass base" : "compass bar", lo,
        hi, f0, f1, nj, objW, 1.f - objW, f0 >= objW && f1 <= 1.f - objW ? "inside" : "NOT all inside - lower hud_obj_w");
}
// GoWR owner 2026-12-10 ("the hud ui is broken when in dlc ... something on top saying atlas out 0/6 ... broken maybe cuz of some
// cropping out you did"; "the selecting of of upgrades ui is messed up i think the upper left corner and bottom"): the DLC's
// challenge HUDs and the choice cards (vr/hudcuts.h, decoded from r_ui.wad's UI scripts by tools/re/hudcuts_gowr.py) - when one
// was last drawn on the HUD (its render instance's root scale > 0.01, a joint on the canvas: the boss bar's own visibility
// test), and whether a challenge piece lies in the boss bar's box. xr.cpp / hud12 leave the HUD uncut across them
std::atomic<ULONGLONG> g_cutChallengeAt{0}, g_cutChoiceAt{0}, g_cutChallengeBossAt{0};
void HudCutNote(const hudcuts::Piece& p, uint8_t* sk, const float* m) {
    const int nj = *(short*)(sk + 0xba);
    const float sc = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    if (nj < 1 || nj > 600 || !(sc > 0.01f)) return;
    int on = 0;
    bool inBox = false;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (int j = 0; j < nj; ++j) {
        float x = m[12], y = m[13];  // (joint 0 = the root itself: its UI spot; the others are in the root's frame)
        if (j) hudcuts::JointUi(m, m + (size_t)j * 16, &x, &y);
        if (!(fabsf(x) < 1000.f) || !(fabsf(y) < 1000.f) || !hudcuts::OnCanvas(x, y)) continue;
        ++on;
        x0 = fminf(x0, x);
        x1 = fmaxf(x1, x);
        y0 = fminf(y0, y);
        y1 = fmaxf(y1, y);
        if (p.group == hudcuts::kChallenge && hudcuts::InBossBox(x, y)) inBox = true;
    }
    if (!on) return;
    const ULONGLONG now = GetTickCount64();
    (p.group == hudcuts::kChoice ? g_cutChoiceAt : g_cutChallengeAt) = now;
    if (inBox) g_cutChallengeBossAt = now;
    // each piece when first drawn, then every 30 s while it is (60 lines at most): its place - the evidence for the cuts
    static std::atomic<ULONGLONG> lastAt[hudcuts::kNumPieces] = {};
    static std::atomic<int> logs{0};
    const int k = (int)(&p - hudcuts::kPieces);
    if (k >= 0 && k < hudcuts::kNumPieces && now - lastAt[k].load() >= 30000 && logs.load() < 60) {
        lastAt[k] = now;
        logs.fetch_add(1);
        Log("hud: %s drawn - its joints on the HUD x %.2f .. %.2f (%.2f .. %.2f of its width), y %.2f .. %.2f UI units, scale %.2f%s "
            "- the headset's HUD is not cut across it: %s (vr/hudcuts.h)", p.name, x0, x1, (x0 + 17.01f) / 34.02f,
            (x1 + 17.01f) / 34.02f, y0, y1, sc, inBox ? ", in the boss bar's box" : "",
            p.group == hudcuts::kChoice ? "the whole HUD" : "the top band (the bars stay on the hand)");
    }
}
bool HudCutsOn() {
    static const bool on = config::GetFloat("hud_dlc_whole", 1.f) > 0.5f;
    return on;
}
bool Within(const std::atomic<ULONGLONG>& at, unsigned ms) {
    const ULONGLONG t = at.load();
    return t && GetTickCount64() - t < ms;
}
std::atomic<ULONGLONG> g_hudBarsSeenAt{0};
std::atomic<bool> g_hudBarsEverSeen{false};
std::atomic<uint32_t> g_bossMoves{0};
std::atomic<ULONGLONG> g_bossRaisedAt{0};  // the last draw of a raised, visible boss bar (BossBarLiftNow)
std::atomic<ULONGLONG> g_bossBarSeenAt{0};  // the last draw of a visible boss bar (BossBarSeenWithin)
std::atomic<float> g_bossRaisedBy{0.f};
void HudObjectNote(int64_t* inst) {
    uint8_t* sk = (uint8_t*)inst[2];
    float* m = (float*)inst[3];
    if (!sk || !m || *(short*)(sk + 0xba) < 1) return;
    const uint64_t* hh = *(const uint64_t**)(sk + 0x70);
    if (!hh) return;
    const uint64_t h0 = hh[0];
    if (const hudcuts::Piece* cp = hudcuts::Find(h0)) {  // GoWR 2026-12-10: a DLC challenge HUD / the choice cards
        if (stereo::R1VrOn()) HudCutNote(*cp, sk, m);
        return;
    }
    if (h0 == kHudCompass || h0 == kHudCompassBase || h0 == kHudCompassIcons) {  // D-326: evidence for the compass band
        if (stereo::R1VrOn()) CompassExtentNote(h0, sk, m);
        return;
    }
    if (h0 != kHudBossMeter && h0 != kHudKratosGroup && h0 != kHudRageBar) return;
    const float sc = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    {
        static std::atomic<int> logs{0};
        static uint8_t* seen[12] = {};
        bool known = false;
        for (uint8_t* s : seen) known |= s == sk;
        if (!known) {
            const int k = logs.fetch_add(1);
            if (k < 12) {
                seen[k] = sk;
                Log("hud: %s UI object seen - skeleton %p (%d joints), its UI spot (%.2f %.2f %.2f), scale %.2f (D-298 / D-326)",
                    h0 == kHudBossMeter ? "boss health bar" : h0 == kHudKratosGroup ? "Kratos' HUD group (health, Rage)"
                                                                                    : "Spartan Rage bar",
                    (void*)sk, (int)*(short*)(sk + 0xba), m[12], m[13], m[14], sc);
            }
        }
    }
    if (h0 == kHudBossMeter) {
        // GoWR owner 2026-12-07: the R3 finishers' boss test (fp_gowr AnimTick, fp/finisherrules.h) - any visible boss bar
        if (sc > 0.01f) {
            const ULONGLONG t = GetTickCount64();
            if (!g_bossBarSeenAt.load() || t - g_bossBarSeenAt.load() > 5000)
                Log("hud: a boss health bar is up - R3 on a mini-boss / boss type plays as a boss fight's scene");
            g_bossBarSeenAt = t;
        }
        // GoW 2018 D-326 (v0.3.0; owner 2018: "move the boss health bar more up - the boss's name is part of the bar"):
        // boss_bar_up (2.5) UI units higher while VR stereo runs (the flat game unchanged). 2018 moved the bar's root here;
        // in GoWR the game draws the boss's NAME as text at the un-lifted spot (owner 2026-12-06 screenshots: "THOR" under
        // the lifted bar), so the lift is done on the finished HUD instead - hud12's shaders move the bar's box (bar, name,
        // emblem) up in the headset's HUD, the desktop window keeps the flat layout. Here: a visible boss bar was drawn
        static const float bossUp = config::GetFloat("boss_bar_up", 2.5f);
        if (bossUp != 0.f && stereo::R1VrOn() && sc > 0.01f) {
            g_bossRaisedBy = bossUp;
            g_bossRaisedAt = GetTickCount64();
            if (g_bossMoves.fetch_add(1) == 0)
                Log("hud: boss health bar drawn - its box (bar, name) %.2f UI units up in the headset's HUD (gowrvr.ini "
                    "boss_bar_up, D-326; the desktop window as flat)", bossUp);
        }
        return;
    }
    if (sc > 0.01f) {  // D-298: Kratos' own bars drawn now
        g_hudBarsSeenAt = GetTickCount64();
        if (!g_hudBarsEverSeen.exchange(true)) Log("hud: Kratos' HUD seen - the hand bars follow it from now on (D-298)");
    }
}

// ---- GoW 2018 D-048 / D-074 / D-169 (body.cpp FlameOnBlade + the hand rule): the Blades' fire pieces ---------------
// The Blades' fire is small skinned pieces (root joint hash 0x65301791f418f62d - the same asset family in GoWR's
// r_heroa00.wad: part_Blade_fire_StillShape / MovingShape, part_Chain_Blade_LoopShape, goblade_trail_basic_lvl3) that the
// game places from ITS Blades - in GoWR the Blades are Kratos' own weapon points (JORightBladeWeapon1 /
// JOLeftBladeWeapon1), drawn in the VR hands while the game's stay at the animated pose. 2018 D-074 (owner: "the flame
// effect on the Blades misaligns when attacking"): a piece not hung on Kratos takes the correction of the Blade nearest
// to it in the GAME's placement (within 1.3 m): root x (game Blade^-1 x drawn Blade), so it burns on the drawn Blade;
// further away the hand rule (ItemCopy's carry at a hand, 2018 D-048) is left to it. 2018 D-169 (owner: "sometimes the
// flame effect gets stuck on my left hand for a few seconds"): only while the Blades are the weapon, thrown or in an L2
// move - otherwise such a piece (other fire effects use the same asset) stays where the game has it, never carried by a
// hand. F1 only. gowrvr.ini blade_fire_on_blade 0 = off (2018's "flameblade off")
constexpr uint64_t kBladesPieceHash = 0x65301791f418f62dull;
std::atomic<uint32_t> g_bfOnBlade{0}, g_bfLeft{0}, g_bfFar{0};
// true = handled here (ItemCopy must not move it)
bool BladeFireCopySeh(int64_t* inst, const DrawPlan& plan) {
    __try {
        uint8_t* sk = (uint8_t*)inst[2];
        float* w = (float*)inst[3];
        if (!sk || !w || !inst[0]) return false;
        const int n = *(short*)(sk + 0xba);
        const uint64_t* h = *(const uint64_t**)(sk + 0x70);
        if (n < 1 || n > 4 || !h || h[0] != kBladesPieceHash) return false;
        static std::atomic<ULONGLONG> readAt{0};
        static std::atomic<bool> onA{true};
        if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
            readAt = t;
            onA = config::GetFloat("blade_fire_on_blade", 1.f) > 0.5f;
        }
        if (!onA.load() || FpMode() != 1) return false;
        int joint = -1, wi = -1;
        if (HeroLink((uint8_t*)inst[0], plan.heroObj, &joint, &wi)) return false;  // hung on Kratos: Correct() places it
        if (CurrentWeapon() != 2 && !BladesFreeRaw()) { ++g_bfLeft; return true; }  // D-169: not the Blades' own fire
        const LinkK& L = g_linkK[g_linkKCur.load()];
        if (!L.at || GetTickCount64() - L.at > 150) return false;
        const Mat4 W = Load(w);
        int best = -1;
        float bd = 1.3f;
        for (int b = 0; b < 2; ++b) {
            if (L.bladeJ[b] <= 0 || L.bladeJ[b] >= L.n) continue;
            const float d = Len(Pos(W) - L.bladeG[b]);
            if (d < bd) { bd = d; best = b; }
        }
        if (best < 0) { ++g_bfFar; return false; }  // not at a game Blade: the hand rule (ItemCopy) may carry it
        const Mat4 M = Mul(W, L.K[L.bladeJ[best]]);
        if (!Finite(M)) return true;
        Store(w, M);
        const uint32_t k = ++g_bfOnBlade;
        if (k == 1) Log("fp: a Blades fire piece put on the drawn %s Blade (%.2f m from the game's Blade, 2018 D-074)",
                        best ? "left" : "right", bd);
        static std::atomic<ULONGLONG> noteAt{0};
        if (const ULONGLONG t = GetTickCount64(); t - noteAt.load() > 30000) {
            noteAt = t;
            Log("fp: Blades fire pieces: %u put on the drawn Blades, %u left at the game's place (not the Blades' own), "
                "%u away from both Blades (last 30 s)", g_bfOnBlade.exchange(0), g_bfLeft.exchange(0), g_bfFar.exchange(0));
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void PoseCopyBodySeh(int64_t* inst) {
    __try {
        HudObjectNote(inst);  // D-298 / D-326
        if (IsPlayerKratos(inst)) {
            ++g_heroPoses;
            // GoWR 2026-11-29: his object's own skeleton (the chain sim reads Kratos' joints through it too)
            if (uint8_t* os = ObjSkelSeh((uint8_t*)inst[0]); os && os != g_heroObjSkel.load(std::memory_order_relaxed)) {
                g_heroObjSkel = os;
                static int logs = 0;
                if (logs++ < 6)
                    Log("drawbody: the player Kratos' object %p - its own skeleton %p, his pose copy's %p%s", (void*)inst[0],
                        (void*)os, (void*)inst[2], os == (uint8_t*)inst[2] ? " (the same)" : "");
            }
            // GoWR owner 2026-11-28 ("native was lagging a lot all of sudden"; owner log: the save loaded as Atreus, then
            // access violations in LinkFixSeh reading the axe object +0x1b0 - Kratos' axe from before the load, freed -
            // caught on every effect link read, 90 -> 60 fps, and the bow's effect rule after it never ran): a new
            // player skeleton (a load, another character) forgets the old weapon / shield objects; they are learned again
            if (g_heroSkelC.exchange((uint8_t*)inst[2]) != (uint8_t*)inst[2]) {
                g_cullObj[1] = nullptr;
                g_cullObj[2] = nullptr;
                g_shieldObjA = nullptr;
                g_spearObj = nullptr;
                g_booObj = nullptr;  // GoWR 2026-12-09: the Blade of Olympus
                g_bowObj = nullptr;
                g_arrowObj = nullptr;
                g_arrowHandJ = -1;
                g_quiverJ = -1;
                g_arrowWeaponJ = -1;
                g_arrowHandRJ = -1;
                static int logs = 0;
                if (logs++ < 10) Log("drawbody: a new player skeleton %p - the remembered axe / shield / spear / bow / arrow forgotten", (void*)inst[2]);
            }
        } else if (AnimalFormNote(inst)) {
            ++g_heroPoses;  // Atreus as the bear / wolf: the player is in the scene (r1gowr's loading rule)
        } else if (uint8_t* sk = (uint8_t*)inst[2]; sk && *(short*)(sk + 0xba) == 81) {
            const uint64_t* hh = *(const uint64_t**)(sk + 0x70);
            if (hh && hh[0] == 0x0101a84cc6162d14ull) {  // the Leviathan Axe (AxeWatch's hash)
                uint8_t* par = inst[0] ? *(uint8_t**)((uint8_t*)inst[0] + 0x140) : nullptr;
                uint8_t* psk = par ? *(uint8_t**)(par + 0x1b0) : nullptr;
                const uint64_t* ph = psk ? *(const uint64_t**)(psk + 0x70) : nullptr;
                if (!(ph && ph[0] == kHashRoot && psk != g_heroSkelC.load())) g_axeSkelC = sk;  // (not the menu model's)
            }
        }
        if (const ULONGLONG u = g_fxCensusUntil.load(); u && GetTickCount64() >= u && g_fxCensusUntil.exchange(0)) FxCensusReport();
        if (g_k2Mode.load()) Kratos2(inst);
        if (g_kdump.load()) {  // the player Kratos (his rig, no parent object)
            uint8_t* sk = (uint8_t*)inst[2];
            const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
            if (h && *(short*)(sk + 0xba) >= 1000 && h[0] == kHashRoot && inst[0] && !*(uint8_t**)((uint8_t*)inst[0] + 0x140) &&
                g_kdump.exchange(0))
                KDumpSeh(inst);
        }
        if (g_hideTest.load()) {  // diagnostic: the head hide on the title-scene Kratos
            uint8_t* sk = (uint8_t*)inst[2];
            const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
            if (h && *(short*)(sk + 0xba) >= 1000 && h[0] == kHashRoot) {
                AcquireSRWLockExclusive(&g_heroLock);
                HideTestSeh(sk, (float*)inst[3]);
                ReleaseSRWLockExclusive(&g_heroLock);
            }
            return;
        }
        DrawPlan plan;
        bool on = false;
        if (g_planOn) {
            AcquireSRWLockShared(&g_planLock);
            on = g_planOn;
            if (on) plan = g_plan;
            ReleaseSRWLockShared(&g_planLock);
        }
        if (!on || !plan.skel) {
            if (g_handDump.load() && IsPlayerKratos(inst) && HandDumpDue()) { HandDumpSeh(inst, nullptr); HandDumpNext(); }
            // GoW 2018 arms.cpp: the shoulder pin samples the animation whenever the arms are not motion controlled -
            // third person too (the hero's copy, the plan off)
            if (inst[2] && (uint8_t*)inst[2] == g_rig.skel && inst[3]) PinSampleThirdPerson(inst);
            if (g_itemDiag.load() > 0) ItemDiagFlat(inst);  // the flat game: the item diagnostic without first person
            return;
        }
        if ((uint8_t*)inst[2] == plan.skel) {
            g_cullObj[0] = (uint8_t*)inst[0];
            NoOcclusion(inst);
            stereo::PoseTimingNote(0, "pose copy, game pose", (void*)inst[1], inst, (const float*)inst[3]);
            HeroCopy(inst, plan);
            stereo::PoseTimingNote(0, "pose copy, drawn pose", (void*)inst[1], inst, (const float*)inst[3]);
            if (g_handDump.load() && HandDumpDue()) {
                AcquireSRWLockShared(&g_pubLock);
                HandDumpSeh(inst, g_pub.valid && g_pub.count == *(short*)((uint8_t*)inst[2] + 0xba) ? g_pub.orig : nullptr);
                ReleaseSRWLockShared(&g_pubLock);
                HandDumpNext();
            }
            if (g_itemDiag.load() > 0) DiagFrame();
        } else {
            AxeWatch(inst, plan.heroObj);
            SpearWatch(inst, plan.heroObj);  // GoWR owner 2026-11-28: the Draupnir Spear on Kratos
            BooWatch(inst, plan.heroObj);    // GoWR owner 2026-12-09: the Blade of Olympus on Kratos
            BowWatch(inst, plan.heroObj);    // GoWR owner 2026-11-28: Atreus' bow on him
            ArrowWatch(inst, plan.heroObj);  // ... and his arrow (in the VR hand / on the drawn string)
            if (AxeFxDrawOn()) AxeFxCopySeh(inst);  // D-096: the axe's effect pieces on this frame's drawn axe
            if (g_itemDiag.load() > 0) ItemDiag(inst, plan.heroObj);
            const bool bladeFire = BladeFireCopySeh(inst, plan);  // 2018 D-074 / D-169: the Blades' fire pieces
            if (!bladeFire && (plan.bodyTurn || plan.arm[0] || plan.arm[1])) ItemCopy(inst, plan);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static std::atomic<int> logs{0};
        if (logs++ < 5) Log("drawbody: exception in the pose copy hook - skipped (%d)", logs.load());
    }
}
void __fastcall hk_PoseCopy(int64_t* inst) {
    o_PoseCopy(inst);
    GOWVR_PERF(kPoseCopy);  // (the mod's part only: after the game's copy)
    PoseCopyBodySeh(inst);
}

// GoW 2018 body.cpp (owner 2018: both hands authored while in the boat): the boat's docking state machine. STATIC
// (decompile): FUN_140c01960(boat, newState) - 2018's sub_140803760; states 1 / 4 = boarded (the game's own BoatEntered
// telemetry FUN_14046e460 takes them), 3 / 5 = left (BoatExited, FUN_14046e500), 2 seated, 6 on the beach after 5, 0 idle
constexpr HookSite kBoatDockState{"BoatDockState", 0x140c01960, 5,
    {0x40, 0x55, 0x56, 0x41, 0x56, 0x48, 0x81, 0xec, 0xa0, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, 0xc5}};
using PFN_BoatDock = void(__fastcall*)(uint8_t* boat, char state);
PFN_BoatDock o_BoatDock = nullptr;
std::atomic<int> g_boatState{0};
void __fastcall hk_BoatDock(uint8_t* boat, char state) {
    o_BoatDock(boat, state);
    g_boatState = state;
    const bool in = state == 1 || state == 2 || state == 4;
    if (in != g_inBoat.load()) Log("fp: boat %s (state %d)", in ? "entered" : "exited", state);
    g_inBoat = in;
}

// GoW 2018 arms.cpp / body.cpp NarrativeCarry: the story carry is the game's own "NarrativeCarry" tag on Kratos, asked the
// way his animation code asks it. STATIC: FUN_1409ec560 -> FUN_140404790(the creature's game object (creature + 8), the
// case-folded hash of "NarrativeCarry": h = (c + h) * 0x401, h ^= h >> 6) - 2018's sub_1405041e0. Polled on the game's
// update of his controller (combat_gowr hk_MoverUpdate), read by the arm plan
std::atomic<bool> g_narrCarry{false};
uint64_t TagHash(const char* s) {
    uint64_t h = 0;
    for (; *s; ++s) {
        uint8_t c = (uint8_t)*s;
        if ((uint8_t)(c + 0x9f) <= 0x19) c = (uint8_t)(c - 0x20);
        h = (c + h) * 0x401;
        h ^= h >> 6;
    }
    return h;
}
bool HasTagSeh(uint8_t* obj, uint64_t hash) {
    using PFN_HasTag = bool(__fastcall*)(uint8_t* obj, uint64_t hash);
    __try {
        return ((PFN_HasTag)((uint8_t*)GameVa(0x140404790ull)))(obj, hash);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- GoWR owner 2026-11-28 late ("you need to decompile how to equip and unequip the bow liek find the function not
// touchpad. you know the same way the axe equping works"): Atreus' bow drawn / put away by the game's own weapon functions.
// STATIC (decompile 2026-11-28): the visual-script nodes SCR_UseWeapon / SCR_StowWeapon (FUN_140a74f60 with 0 / 1) write a
// reason "<NoMoveName>:SCR_UseWeapon" (FUN_140990000: +0x00 u64 0x80, +0x08 char* -> +0x10, 0x80 chars; +0x90 u32 =
// DAT_14253d5b4) and call FUN_1409883e0 (use) / FUN_140988970 (stow) on the creature's weapons - creature = game object
// +0x198 (type 2 at +0x14), weapons = creature +0x6660 - with the weapon's id, the node's style (0 / 2 / 3; 2 = its
// default) and 0, 1, nullptr. The weapons: +0x008 every weapon (0x20 each, count +0x208; slot +8 -> entry, entry +8 ->
// definition: id +0x1c, second id +0x2c - FUN_140b5da40 matches either; name +0xa0), +0x210 the drawn ones (0x10 each,
// count +0x310 - FUN_14098b480: "drawn"). FUN_1409883e0 itself puts away what else is drawn and draws the weapon (the
// animated switch for style >= 2); a weapon already drawn is left alone. The pad thread asks (AtreusBowRequest); the game
// thread calls it (CombatTick -> AtreusBowWeaponTick) on a thread with the game's thread-local scratch block (walls_gowr's
// check, FUN_14035c3c0), the bow found among Atreus' weapons by name (every name logged once)
constexpr uint64_t kWeaponUseVa = 0x1409883e0, kWeaponStowVa = 0x140988970, kScrWeaponReasonVa = 0x14253d5b4;
constexpr uint64_t kGameTlsIndexVa = 0x1465deb10;  // the exe's _tls_index
using PFN_WeaponUseStow = void(__fastcall*)(uint8_t* weapons, void* reason, int id, unsigned style, uint64_t a5, uint8_t a6,
                                            void* a7);
std::atomic<int> g_bowReq{0};          // 1 draw, 2 put away (the pad thread -> the game thread)
std::atomic<ULONGLONG> g_bowReqAt{0};
std::atomic<int> g_bowReqResult{0};    // 0 not answered yet, 1 the game's function called (or nothing to do), -1 not possible
std::atomic<int> g_bowGameDrawn{-1};   // the bow among Atreus' drawn weapons (-1 unknown)
bool GameScratchThread() {
    uint8_t** tls = (uint8_t**)__readgsqword(0x58);
    const uint32_t idx = *(const uint32_t*)GameVa(kGameTlsIndexVa);
    if (!tls || idx > 64 || !tls[idx]) return false;
    void** p = *(void***)(tls[idx] + 0x10);
    return p && *p;
}
struct BowWeapon {
    uint8_t* weapons = nullptr;
    int id = -1, count = 0, drawnCount = 0;
    bool drawn = false;
    bool between = false;  // (in the game's animated switch right now: weapons +0x318, count +0x398 - FUN_14098a6e0's 2)
    char name[32] = {};
    char list[640] = {};
    char why[64] = {};
};
// GoWR owner 2026-11-29 ("you grab the bow from right shoulder (make sure it works, last time it didnt)"): the owner's 00:50
// log - "fp: Atreus' weapons (7, 1 drawn):  (18),  (19),  (22),  (20),  (23),  (24),  (17) - his bow: NONE by name": the
// definitions' +0xa0 names are EMPTY for his weapons, so every shoulder draw fell back to a D-pad press that does nothing for
// him ("Atreus' bow unchanged 2.5 s later"). STATIC (r_atreus00.wad, the R_Perm records): his bow's data is named by HASH -
// "AtreusBow" (e1fddfcf2e50e325), its weapon kind "kWeaponAtreusBow" (2077a6aa64e116fc); the quiver / arrow / strap are
// "AtreusQuiver", "AtreusArrow", "AtruesBowStrap" (sic). Now the bow is found by, best first: the weapon entry pointing at
// the bow OBJECT itself (Bow00, BowWatch - an entry's first 0x200 bytes), its definition holding one of the bow's name
// hashes (first 0x400 bytes), else the old name test. Every list logged once with what was found where.
// GoWR 2026-12-23: by its ID first - kWeaponAtreusBow = 17 (r_perm's list of weapon kinds: its hash is number 17; Atreus' own
// mode table in r_atreus00: "Bow" draws 17, "Bare" draws 24 = kWeaponAtreusBare). The rule that LEARNED it here (the weapon
// drawn whenever the bow is in his hand and never otherwise) is gone: the VR bow counted as "in his hand" while the game had
// his bare hands drawn, so it took 24 for the bow in every session (once 23, the grapple hook) - put-aways were answered "put
// away already" and draws asked the game for his bare hands
constexpr int kWeaponAtreusBow = 17;
constexpr uint64_t kHashAtreusBowName = 0xe1fddfcf2e50e325ull;    // H("AtreusBow")
constexpr uint64_t kHashWeaponAtreusBow = 0x2077a6aa64e116fcull;  // H("kWeaponAtreusBow")
// the offset of an 8-byte value v in [p, p + n) (8-aligned), -1 none - pages checked readable first
int FindQwordSeh(const uint8_t* p, size_t n, uint64_t v) {
    __try {
        if (!p || !PtrReadable(p, n)) return -1;
        for (size_t o = 0; o + 8 <= n; o += 8)
            if (*(const uint64_t*)(p + o) == v) return (int)o;
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void CopyName(char* out, size_t n, const char* s) {
    size_t k = 0;
    for (; s && s[k] && k + 1 < n && k < 30; ++k) out[k] = (s[k] >= 0x20 && s[k] < 0x7f) ? s[k] : '?';
    out[k] = 0;
}
int BowNameScore(const char* s) {  // 3 "bow", 2 starts with "bow", 1 has "bow" (not "elbow"), 0 none
    char l[32];
    size_t k = 0;
    for (; s[k] && k < 31; ++k) l[k] = (char)tolower((unsigned char)s[k]);
    l[k] = 0;
    if (!strcmp(l, "bow")) return 3;
    if (!strncmp(l, "bow", 3)) return 2;
    const char* f = strstr(l, "bow");
    return f && !(f >= l + 2 && f[-2] == 'e' && f[-1] == 'l') ? 1 : 0;
}
bool BowWeaponSeh(uint8_t* hero, BowWeapon* bw) {
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        if (!cr || *(int*)(cr + 0x14) != 2) return false;
        uint8_t* wm = *(uint8_t**)(cr + 0x6660);
        if (!wm) return false;
        const int n = *(int*)(wm + 0x208), nd = *(int*)(wm + 0x310);
        if (n <= 0 || n > 64 || nd < 0 || nd > 16) return false;
        bw->weapons = wm;
        bw->count = n;
        bw->drawnCount = nd;
        uint8_t* const bowObj = g_bowObj.load();
        int best = 0;
        size_t at = 0;
        for (int i = 0; i < n; ++i) {
            uint8_t* e = *(uint8_t**)(wm + 8 + (size_t)i * 0x20 + 8);
            uint8_t* d = e && PtrReadable(e + 8, 8) ? *(uint8_t**)(e + 8) : nullptr;
            if (d && !PtrReadable(d, 0x30)) d = nullptr;
            const char* nm = d && PtrReadable(d + 0xa0, 8) ? *(const char**)(d + 0xa0) : nullptr;
            char s[32];
            CopyName(s, sizeof(s), nm && PtrReadable(nm, 1) ? nm : "?");
            const int id = d ? *(int*)(d + 0x1c) : -1;
            const int objAt = bowObj ? FindQwordSeh(e, 0x200, (uint64_t)bowObj) : -1;
            int hashAt = d ? FindQwordSeh(d, 0x400, kHashAtreusBowName) : -1;
            if (hashAt < 0 && d) hashAt = FindQwordSeh(d, 0x400, kHashWeaponAtreusBow);
            if (at + 128 < sizeof(bw->list)) {  // (one weapon's text is at most 113 characters: sprintf_s ends the game past the end)
                at += (size_t)sprintf_s(bw->list + at, sizeof(bw->list) - at, "%s'%s' (%d", i ? ", " : "", s, id);
                if (objAt >= 0) at += (size_t)sprintf_s(bw->list + at, sizeof(bw->list) - at, ", the bow object at +0x%x", objAt);
                if (hashAt >= 0) at += (size_t)sprintf_s(bw->list + at, sizeof(bw->list) - at, ", a bow name hash at +0x%x", hashAt);
                at += (size_t)sprintf_s(bw->list + at, sizeof(bw->list) - at, ")");
            }
            const int sc = id < 0 ? 0 : id == kWeaponAtreusBow ? 7 : objAt >= 0 ? 6 : hashAt >= 0 ? 5 : d ? BowNameScore(s) : 0;
            if (sc > best) {
                best = sc;
                bw->id = id;
                if (s[0] && strcmp(s, "?")) memcpy(bw->name, s, sizeof(bw->name));
                else sprintf_s(bw->name, "id %d", id);
                strcpy_s(bw->why, sc == 7 ? "kWeaponAtreusBow" : sc == 6 ? "its entry points at the bow object"
                                  : sc == 5 ? "its definition holds the bow's name hash" : "by name");
            }
        }
        for (int i = 0; i < nd; ++i) {
            uint8_t* e = *(uint8_t**)(wm + 0x210 + (size_t)i * 0x10);
            uint8_t* d = e && PtrReadable(e + 8, 8) ? *(uint8_t**)(e + 8) : nullptr;
            if (bw->id >= 0 && d && PtrReadable(d, 0x30) && (*(int*)(d + 0x1c) == bw->id || *(int*)(d + 0x2c) == bw->id)) bw->drawn = true;
        }
        const int nb = *(int*)(wm + 0x398);
        for (int i = 0; i < nb && i < 16; ++i) {
            uint8_t* e = *(uint8_t**)(wm + 0x318 + (size_t)i * 8);
            uint8_t* d = e && PtrReadable(e + 8, 8) ? *(uint8_t**)(e + 8) : nullptr;
            if (bw->id >= 0 && d && PtrReadable(d, 0x30) && (*(int*)(d + 0x1c) == bw->id || *(int*)(d + 0x2c) == bw->id)) bw->between = true;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int BowWeaponCallSeh(uint8_t* wm, int id, bool draw, unsigned style, DWORD* code) {
    __try {
        alignas(16) uint8_t reason[0xa0] = {};
        static const char kUse[] = "<NoMoveName>:SCR_UseWeapon", kStow[] = "<NoMoveName>:SCR_StowWeapon";
        *(uint64_t*)reason = 0x80;
        *(uint8_t**)(reason + 8) = reason + 0x10;
        memcpy(reason + 0x10, draw ? kUse : kStow, draw ? sizeof(kUse) : sizeof(kStow));
        *(uint32_t*)(reason + 0x90) = *(const uint32_t*)GameVa(kScrWeaponReasonVa);
        ((PFN_WeaponUseStow)GameVa(draw ? kWeaponUseVa : kWeaponStowVa))(wm, reason, id, style, 0, 1, nullptr);
        return 1;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// ---- GoWR owner 2026-11-29 ("read and decompile how the equip and disequip function works for spear yk i dont want
// touchpad sends"): Kratos' weapon MODES through the game's own switch. STATIC (decompile 2026-11-29): the visual-script
// node SCR_SetWeaponMode (FUN_140e5c730), the behaviour tree's SetWeaponMode task (FUN_140b8ce60) and
// SetWeaponModeEvent::Run (FUN_141b14500) all call FUN_1409c5d60(creature, reason, mode key, instant, p5, p6, out); the
// key is a name hash (the boat's CheckForMimirWeaponUpdate passes H("MIMIRHEAD") - the hash the mod's TagHash makes).
// FUN_1409c5d60 checks the creature (brain +0x6500 alive, object +8) and hands the switch to FUN_140988f80(weapons,
// ...): the key looked up in the creature's mode table (creature +0x2a98 -> +8 -> +0x4d8: {entries, count}; entry 0x18
// bytes: key, items, item count; item 0x18 bytes: +0x10 weapon id, +0x14 1 draw / 2 put away, +0x15 style), each listed
// weapon drawn / put away with FUN_1409883e0 / FUN_140988970 (the animated switch; instant 1 = no animation). Kratos'
// keys H("Axe"), H("Blades"), H("Spear"), H("Bare") are in r_heroa00.wad's weapon data. Called here as SCR_SetWeaponMode
// calls it (its reason code DAT_14253d1d4, instant 0, 0, 0, no out), on the game thread (CombatTick), not while an attack
// / a hit / a sync move plays (waited for, up to 1.6 s)
constexpr uint64_t kSetWeaponModeVa = 0x1409c5d60, kScrSetWeaponModeReasonVa = 0x14253d1d4;
using PFN_SetWeaponMode = void(__fastcall*)(uint8_t* creature, void* reason, uint64_t key, uint8_t instant, uint8_t p5,
                                            uint8_t p6, void* out);
std::atomic<uint64_t> g_modeReqKey{0};
std::atomic<ULONGLONG> g_modeReqAt{0};
std::atomic<int> g_modeReqResult{0};  // 0 waiting, 1 called, -1 not possible
char g_modeReqName[24] = {};          // (written by the requesting thread before the key)
const char* ModeName(uint64_t key) {
    static const char* kNames[] = {"Axe", "Blades", "Spear", "Bare", "MIMIRHEAD", "RageMode", "Shield", "Bow"};
    static uint64_t hashes[8] = {};
    if (!hashes[0])
        for (int i = 0; i < 8; ++i) hashes[i] = TagHash(kNames[i]);
    for (int i = 0; i < 8; ++i)
        if (hashes[i] == key) return kNames[i];
    return nullptr;
}
// the creature's mode table as text (every key with its items: weapon id, draw / put away, style); found = `key` in it
bool ModeTableSeh(uint8_t* creature, uint64_t key, bool* found, char* text, size_t cap) {
    *found = false;
    size_t at = 0;
    text[0] = 0;
    __try {
        uint8_t* a = *(uint8_t**)(creature + 0x2a98);
        uint8_t* b = a ? *(uint8_t**)(a + 8) : nullptr;
        uint8_t* tab = b ? *(uint8_t**)(b + 0x4d8) : nullptr;
        if (!tab) return false;
        uint8_t* ent = *(uint8_t**)tab;
        const int n = *(int*)(tab + 8);
        if (!ent || n <= 0 || n > 64) return false;
        // (FUN_140988f80 gives up on a listed weapon the creature does not have - the spear before it is unlocked: such a
        // mode does not count as found)
        uint8_t* wm = *(uint8_t**)(creature + 0x6660);
        const int nw = wm ? *(int*)(wm + 0x208) : 0;
        auto has = [&](int id) {
            for (int w = 0; w < nw && w < 64; ++w) {
                uint8_t* se = *(uint8_t**)(wm + 8 + (size_t)w * 0x20 + 8);
                uint8_t* d = se ? *(uint8_t**)(se + 8) : nullptr;
                if (d && (*(int*)(d + 0x1c) == id || *(int*)(d + 0x2c) == id)) return true;
            }
            return false;
        };
        for (int i = 0; i < n; ++i) {
            uint8_t* e = ent + (size_t)i * 0x18;
            const uint64_t k = *(uint64_t*)e;
            uint8_t* items = *(uint8_t**)(e + 8);
            const int ni = *(int*)(e + 0x10);
            if (k == key) {
                bool all = true;
                for (int j = 0; items && j < ni && j < 16; ++j) all &= has(*(int*)(items + (size_t)j * 0x18 + 0x10));
                *found = all;
                if (!all && at + 40 < cap) at += (size_t)sprintf_s(text + at, cap - at, "[a weapon of this mode not owned] ");
            }
            const char* nm = ModeName(k);
            if (at + 80 < cap) {
                at += nm ? (size_t)sprintf_s(text + at, cap - at, "%s%s:", i ? " | " : "", nm)
                         : (size_t)sprintf_s(text + at, cap - at, "%s%016llx:", i ? " | " : "", (unsigned long long)k);
            }
            for (int j = 0; items && j < ni && j < 8; ++j) {
                uint8_t* it = items + (size_t)j * 0x18;
                if (at + 40 < cap)
                    at += (size_t)sprintf_s(text + at, cap - at, " %s %d (style %u)", it[0x14] == 1 ? "draw" : it[0x14] == 2 ? "put away" : "?",
                                            *(int*)(it + 0x10), (unsigned)it[0x15]);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint8_t* CreatureOfSeh(uint8_t* hero) {  // the game object's creature (+0x198, type 2), or nullptr
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        return cr && *(int*)(cr + 0x14) == 2 ? cr : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// (instant 1: each weapon of the mode is swapped on the spot - FUN_140988f80 gives FUN_1409883e0 style 1, which calls
// FUN_14098ddc0 / FUN_14098d2d0 directly; 0: with the character's sheathe / draw animation)
int SetWeaponModeSeh(uint8_t* creature, uint64_t key, DWORD* code, uint8_t instant = 0) {
    __try {
        alignas(16) uint8_t reason[0xa0] = {};
        static const char kText[] = "SCR_SetWeaponMode";  // (the node's own label text, FUN_140e5c730)
        *(uint64_t*)reason = 0x80;
        *(uint8_t**)(reason + 8) = reason + 0x10;
        memcpy(reason + 0x10, kText, sizeof(kText));
        *(uint32_t*)(reason + 0x90) = *(const uint32_t*)GameVa(kScrSetWeaponModeReasonVa);
        ((PFN_SetWeaponMode)GameVa(kSetWeaponModeVa))(creature, reason, key, instant, 0, 0, nullptr);
        return 1;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

}  // namespace

void NarrativeCarryPoll(uint8_t* creature) {
    static const uint64_t h = TagHash("NarrativeCarry");
    uint8_t* obj = creature ? *(uint8_t**)(creature + 8) : nullptr;
    uint8_t* hero = FpHeroObject();
    static std::atomic<int> told{0};
    if (!obj || obj != hero) {  // only ever on the player's own object (a wrong one could walk a foreign list)
        if (told.fetch_add(1) < 3)
            Log("fp: NarrativeCarry not asked - the creature's object %p is not the player object %p", (void*)obj, (void*)hero);
        g_narrCarry = false;
        return;
    }
    if (told.exchange(1000) < 1000) Log("fp: NarrativeCarry tag asked on Kratos' object %p (his controller's update)", (void*)obj);
    g_narrCarry = HasTagSeh(obj, h);
}
bool NarrativeCarry() { return g_narrCarry.load(); }
bool InBoat() { return g_inBoat.load(); }
bool HudBarsShown() {
    static const ULONGLONG ms = (ULONGLONG)fmaxf(config::GetFloat("hud_bars_seen_ms", 400.f), 50.f);
    if (!g_hudBarsEverSeen.load()) return true;  // (never seen this session: the gate stays open, as before)
    return GetTickCount64() - g_hudBarsSeenAt.load() < ms;
}
float BossBarLiftNow() {
    const ULONGLONG at = g_bossRaisedAt.load();
    const float lift = at && GetTickCount64() - at < 250 ? g_bossRaisedBy.load() : 0.f;
    // GoWR 2026-12-10 (vr/hudcuts.h): no lift while a DLC challenge piece lies in the box (or the choice cards are up) - the
    // box would cut it
    if (lift > 0.f && HudCutsOn() &&
        !hudcuts::Decide(false, false, false, true, false, Within(g_cutChallengeBossAt, 400), Within(g_cutChoiceAt, 400)).bossLift) {
        static std::atomic<ULONGLONG> told{0};
        if (const ULONGLONG t = GetTickCount64(); t - told.load() > 30000) {
            told = t;
            Log("hud12: the boss bar's box NOT lifted - a DLC challenge piece lies in it / the choice cards are up (vr/hudcuts.h)");
        }
        return 0.f;
    }
    return lift;
}
bool HudChallengeShownWithin(unsigned ms) { return HudCutsOn() && Within(g_cutChallengeAt, ms); }
bool HudChoiceShownWithin(unsigned ms) { return HudCutsOn() && Within(g_cutChoiceAt, ms); }
bool BossBarSeenWithin(unsigned ms) {
    const ULONGLONG at = g_bossBarSeenAt.load();
    return at && GetTickCount64() - at < ms;
}
int BoatDockState() { return g_boatState.load(); }  // GoW 2018 D-308 (fp/manual_gowr): 2 = seated
bool SeatPoseEye(float rootLocal[3]) {  // GoW 2018 D-181 / D-219c (drawplan.h)
    if (!g_seatEyeOk.load()) return false;
    for (int i = 0; i < 3; ++i) rootLocal[i] = g_seatEye[i].load();
    return true;
}
bool WeaponHitSegment(int slot, float cur[2][3], float prev[2][3]) {
    if (slot < 0 || slot > 3) return false;  // (3 = Atreus' bow)
    AcquireSRWLockShared(&g_weaponSegLock);
    const WeaponSeg& s = g_weaponSeg[slot];
    const bool ok = s.obj && Epoch() - s.epoch <= 3;  // (a recent copy only)
    memcpy(cur, s.cur, sizeof(s.cur));
    memcpy(prev, s.havePrev ? s.prev : s.cur, sizeof(s.cur));
    ReleaseSRWLockShared(&g_weaponSegLock);
    return ok;
}
bool DrawnHandCorrection(int hand, bool previous, Mat4* gameWrist, Mat4* drawnWrist) {
    if (hand < 0 || hand > 1) return false;
    AcquireSRWLockShared(&g_handCorrLock);
    const HandCorr c = g_handCorr[previous ? 1 : 0][hand];
    ReleaseSRWLockShared(&g_handCorrLock);
    if (!c.valid || Epoch() - c.epoch > (previous ? 4u : 3u)) return false;  // (a recent copy only)
    *gameWrist = c.game;
    *drawnWrist = c.drawn;
    return true;
}

void PublishPlan(const DrawPlan& p) {
    AxeGripSave();
    SpearGripSave();
    SpearAimGripSave();  // GoWR 2026-11-29: the spear's aim hold
    BooGripSave();       // GoWR 2026-12-09: the Blade of Olympus' grip
    BladeGrip3Save();    // GoWR 2026-11-29: the Blades' learned grips (rule 3)
    BowGripSave();
    AcquireSRWLockExclusive(&g_planLock);
    g_plan = p;
    g_planOn = p.skel && (p.headHide || p.bodyTurn || p.arm[0] || p.arm[1]);
    ReleaseSRWLockExclusive(&g_planLock);
    // GoW 2018 log: the head hide's state changes (game thread)
    static bool lastHide = false, told = false;
    const bool hide = p.skel && p.headHide;
    if (hide != lastHide) {
        lastHide = hide;
        if (hide && !told) {
            told = true;
            Log("fp: head hidden in Kratos' drawing only (his skinning copy, skeleton %p) - his skeleton keeps the real head for "
                "lights / effects / the game", (void*)p.skel);
        }
        Log("fp: head %s (collapse)", hide ? "hidden" : "shown");
    }
}

bool CurrentPlan(DrawPlan* out) {
    AcquireSRWLockShared(&g_planLock);
    const bool on = g_planOn;
    if (on) *out = g_plan;
    ReleaseSRWLockShared(&g_planLock);
    return on;
}

BodyDrawState CurrentBodyState() {
    AcquireSRWLockShared(&g_stateLock);
    BodyDrawState s = g_state;
    ReleaseSRWLockShared(&g_stateLock);
    return s;
}

// ---- first person: no shadows from the player's own light rig ------------------------------------------------------
// GoWR owner 2026-10-22: "there is extra shadows that are big casting from my hands and weapons which they probably
// shouldn't (they're casting from my head I think, because the closer I get my hands and axe to me the bigger the
// shadow)". STATIC: every frame the light server (FUN_14048e4f0) builds its render lights (FUN_1404ef4c0), each set up
// from its description by FUN_1404ee700(render light, description, view): description +0x93 = the light's category
// (fxLightCategories, FUN_140738150: 10 / 11 / 12 bifrost - 2018's cave "flashlight", the BifrostLight hung on Kratos,
// D-229 -, 0x1a camera, 0x1c player_fill_light), +0x9d / +0x9e its two shadow switches (render light +0xc8 bits 0x1 /
// 0x10; with both off no shadow map: +0xd0 / +0xd4 = -1). That rig sits on Kratos / at the camera - in first person at
// the eyes, with the motion-controlled hands and the axe right in front of it, so every hand threw a shadow over the
// scene, the larger the nearer it came. In F1 / F3 those lights - and any shadow-casting light within
// f1_light_shadow_near (0.5 m) of the view - are set up from a copy of their description with both shadow switches off;
// the light itself still shines. Each such light is logged once, and the other shadow-casting lights within 3 m of the
// view too (the evidence if it is another one). gowrvr.ini f1_rig_light_shadows 1 = the game's shadows
constexpr HookSite kLightSetup{"LightSetup", 0x1404ee700, 5,
    {0x48, 0x8b, 0xc4, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xec}};
using PFN_LightSetup = void(__fastcall*)(uint8_t* rl, uint8_t* desc, uint8_t* view);
PFN_LightSetup o_LightSetup = nullptr;
std::atomic<uint32_t> g_rigShadowsOff{0};
const char* LightCategoryName(uint8_t c) {
    static const char* kNames[40] = {"default", "natural_sun_sky", "interior_or_artificial", "gameplay_combat",
        "cinematic_key", "cinematic_rim_shaping", "special_fx_magic", "special_fx_environment_fx", "special_fx_characters",
        "special_fx_bosses", "bifrost", "bifrost_2", "bifrost_3", "visual_language", "character_readability", "dir_light",
        "navigation", "custom_1", "custom_2", "custom_3", "custom_4", "custom_5", "cine_custom_1", "cine_custom_2",
        "cine_custom_3", "cine_custom_4", "camera", "vehicle", "player_fill_light", "companion_bifrost",
        "companion_fill_light", "player_atreus_bifrost", "player_atreus_bifrost_2", "player_atreus_bifrost_3",
        "player_atreus_fill_light", "companion_atreus_bifrost", "companion_atreus_fill_light", "vendor",
        "custom_fill_light_1", "custom_fill_light_2"};
    return c < 40 ? kNames[c] : "?";
}
bool RigCategory(uint8_t c) { return c == 10 || c == 11 || c == 12 || c == 0x1a || c == 0x1c; }
// 1 = set up from `copy` (shadows off), 0 = as it is; *cat / *dist / *type for the log (dist < 0: unknown)
int LightShadowCopySeh(const uint8_t* desc, const uint8_t* rl, const uint8_t* view, uint8_t* copy, float nearM,
                       uint8_t* cat, float* dist, uint8_t* type) {
    __try {
        if (!desc[0x9d] && !desc[0x9e]) return 0;
        *cat = desc[0x93];
        *type = desc[0x90];
        *dist = -1.f;
        if (rl && view) {
            const float* lp = (const float*)(rl + 0x30);
            const float* vp = (const float*)(view + 0x30);
            const float dx = lp[0] - vp[0], dy = lp[1] - vp[1], dz = lp[2] - vp[2];
            const float d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d == d && d < 1e6f) *dist = d;
        }
        if (!RigCategory(*cat) && !(nearM > 0.f && *dist >= 0.f && *dist < nearM)) return 0;
        memcpy(copy, desc, 0xb0);  // (the setup reads the description up to +0xaa)
        copy[0x9d] = copy[0x9e] = 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void LightNoteOnce(const uint8_t* desc, uint8_t cat, uint8_t type, float dist, bool off) {
    static std::atomic<const uint8_t*> seen[32];
    for (int i = 0; i < 32; ++i) {
        const uint8_t* o = seen[i].load(std::memory_order_relaxed);
        if (o == desc) return;
        if (!o) {
            const uint8_t* expect = nullptr;
            if (!seen[i].compare_exchange_strong(expect, desc)) continue;
            Log("lights: first person - a shadow-casting light (category %u '%s', type %u) %.2f m from the view%s", cat,
                LightCategoryName(cat), type, dist,
                off ? " - its shadows off (the player's light rig / at the head; f1_rig_light_shadows)" : " - kept");
            return;
        }
    }
}
void __fastcall hk_LightSetup(uint8_t* rl, uint8_t* desc, uint8_t* view) {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> gameA{false};
    static std::atomic<float> nearA{0.5f};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load(std::memory_order_relaxed) > 1000) {
        readAt = t;
        gameA = config::GetFloat("f1_rig_light_shadows", 0.f) > 0.5f;
        nearA = config::GetFloat("f1_light_shadow_near", 0.5f);
    }
    const int mode = FpMode();
    if ((mode == 1 || mode == 3) && desc && !gameA.load(std::memory_order_relaxed)) {
        alignas(16) uint8_t copy[0xb0];
        uint8_t cat = 0, type = 0;
        float dist = -1.f;
        const int r = LightShadowCopySeh(desc, rl, view, copy, nearA.load(std::memory_order_relaxed), &cat, &dist, &type);
        if (r == 1) {
            if (g_rigShadowsOff.fetch_add(1) < 4096) LightNoteOnce(desc, cat, type, dist, true);
            o_LightSetup(rl, copy, view);
            return;
        }
        if (dist >= 0.f && dist < 3.f) LightNoteOnce(desc, cat, type, dist, false);
    }
    o_LightSetup(rl, desc, view);
}

bool DrawBodyInstall() {
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    for (auto& w : g_weaponSeen) w = 0;
    for (auto& c : g_weaponCarrier) c = -1;
    const bool ok = DetourInstall(kRenderPoseCopy, (void*)&hk_PoseCopy, (void**)&o_PoseCopy);
    Log("drawbody: render pose copy hook %s (head hide, body turn, arm IK, fingers, items on the drawn body)",
        ok ? "installed" : "FAILED");
    const bool cw = DetourInstall(kSkinSubmit, (void*)&hk_Submit, (void**)&o_Submit);
    Log("drawbody: culling watch %s (the game's draw decisions for Kratos / the axe / the shield in first person)",
        cw ? "installed" : "FAILED");
    Log("drawbody: boat docking state hook %s", DetourInstall(kBoatDockState, (void*)&hk_BoatDock, (void**)&o_BoatDock)
                                                     ? "installed" : "FAILED");
    Log("drawbody: effect link hook %s (effects on the axe and the gem glow read the drawn axe in first person)",
        DetourInstall(kLinkWorld, (void*)&hk_LinkWorld, (void**)&o_LinkWorld) ? "installed" : "FAILED");
    Log("drawbody: joint getter census hooks %s / %s (fxcensus)",
        DetourInstall(kJointWorldA, (void*)&hk_JointWorldA, (void**)&o_JointWorldA) ? "installed" : "FAILED",
        DetourInstall(kJointWorldB, (void*)&hk_JointWorldB, (void**)&o_JointWorldB) ? "installed" : "FAILED");
    Log("drawbody: light setup hook %s (first person: no shadows from the player's own light rig)",
        DetourInstall(kLightSetup, (void*)&hk_LightSetup, (void**)&o_LightSetup) ? "installed" : "FAILED");
    Log("drawbody: Blades chain sim hook %s (tChainedWeapon update: the chain from the drawn hand to the drawn Blade)",
        DetourInstall(kChainedWeaponUpdate, (void*)&hk_ChainUpdate, (void**)&o_ChainUpdate) ? "installed" : "FAILED");
    Log("drawbody: effect spawner hook %s (Atreus' block magic not spawned in first person, the disc kept - atreus_shield_fx "
        "%.0f)", DetourInstall(kEffectSpawn, (void*)&hk_EffectSpawn, (void**)&o_EffectSpawn) ? "installed" : "FAILED",
        config::GetFloat("atreus_shield_fx", 0.f));
    return ok;
}

void DrawBodyStatus() {
    const BodyDrawState s = CurrentBodyState();
    Log("drawbody: hero copies %llu, head hidden %llu, items moved %llu / kept %llu, pending dropped %llu, holding L %d "
        "R %d axe %d shield %d, short %.2f / %.2f m", (unsigned long long)g_heroCopies.load(),
        (unsigned long long)g_hidden.load(), (unsigned long long)g_itemsMoved.load(),
        (unsigned long long)g_itemsKept.load(), (unsigned long long)g_pendingDropped.load(), s.holding[0], s.holding[1],
        s.axeInRight, s.shieldOnLeft, s.reachShort[0], s.reachShort[1]);
}

void ShieldPaletteFold(void* inst, void* ro) {
    static const bool on = config::GetFloat("shield_fold_palette", 1.f) > 0.5f;
    if (on && inst && g_shieldObjA.load(std::memory_order_relaxed)) ShieldPaletteFoldSeh((int64_t*)inst, (uint8_t*)ro);
}
void ShieldPsdHold(void* psd) {
    if (psd && g_shieldObjA.load(std::memory_order_relaxed)) ShieldPsdHoldSeh((uint8_t*)psd);
}
bool IsShieldObject(const void* obj) { return obj && obj == g_shieldObjA.load(std::memory_order_relaxed); }
// (stereo/audio_gowr) block is opening the shield (its first 0.4 s) or has just closed it (0.5 s)
bool ShieldBlockWindow() {
    const ULONGLONG now = GetTickCount64();
    if (g_shieldBlocking.load()) return now - g_shieldBlockStart.load() < 400;
    const ULONGLONG last = g_shieldLastBlock.load();
    return last && now - last < 500;
}
// GoWR owner 2026-11-02 ("I don't want to hear the shield sound during that attack, only Kratos' grunt"): while the fold
// holds (no block now or in the last 0.6 s, when the game's own close plays) the shield is closed, so it makes no sound
// the game plays the shield's close after a punch too (owner log: cf26c0eb, ~360 ms into attShieldComboLightL02a and in the move after it), when the fold has
// already let go or a stance-cancel tap of L1 has counted as a block: its close is real only within 1.5 s of a block held at least 0.2 s
bool ShieldCloseIsReal() {
    const ULONGLONG at = g_shieldHeldBlockAt.load();
    return at && GetTickCount64() - at < 1500;
}
bool ShieldSoundMuted() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true};
    const ULONGLONG now = GetTickCount64();
    if (now - readAt.load() > 1000) {
        readAt = now;
        onA = config::GetFloat("shield_mute_sound", 1.f) > 0.5f;
    }
    return onA.load() && g_shieldHoldW.load() > 0.f && now - g_shieldHoldAt.load() < 150 && !input::GameBlockHeld() &&
           now - g_shieldLastBlock.load() > kBlockGraceMs;
}

void DrawBodyItemDiag(int copies) {
    AcquireSRWLockExclusive(&g_diagLock);
    g_diagN = 0;
    ReleaseSRWLockExclusive(&g_diagLock);
    g_itemDiag = copies;
    Log("itemdiag: the objects on / near Kratos' hands for %d frames (each logged once)", copies);
}

const char* GameObjectName(uint8_t* obj) { return obj ? ObjNameSeh(obj) : ""; }

// F1, every frame (game thread): every 10 s, what the game's draw submission decided for Kratos / the axe / the shield
void DrawBodyCullLog() {
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (!next) next = now + 10000;
    if (now < next) return;
    next = now + 10000;
    CullStat c[4];
    BoundsNote bn[4][kBoundsModels];
    AcquireSRWLockExclusive(&g_cullLock);
    for (int i = 0; i < 4; ++i) { c[i] = g_cull[i]; g_cull[i] = CullStat{}; }
    memcpy(bn, g_bounds, sizeof(bn));
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < kBoundsModels; ++k) g_bounds[i][k] = BoundsNote{};
    ReleaseSRWLockExclusive(&g_cullLock);
    static const char* kName[4] = {"Kratos", "the axe", "the shield", "Atreus' arrow"};
    const int nT = PlayerIsKratos() ? 3 : 4;
    char line[1400];
    int len = sprintf_s(line, "fp: the game's culling, last 10 s (f1_no_occlusion %d):", NoOcclusionOn() ? 1 : 0);
    for (int t = 0; t < nT && len < 1200; ++t) {
        const CullStat& s = c[t];
        if (!s.calls) { len += sprintf_s(line + len, sizeof(line) - len, " | %s: not submitted", kName[t]); continue; }
        len += sprintf_s(line + len, sizeof(line) - len, " | %s: %u submissions, %d views, flags 0x%02x%s", kName[t], s.calls,
                         s.views, s.flags51, s.alphaZero ? " ALPHA 0" : "");
        if (s.early) len += sprintf_s(line + len, sizeof(line) - len, ", %u returned early (alpha / flags / LOD)", s.early);
        bool any = false;
        for (int i = 0; i < s.views && i < kCullViews && len < 1250; ++i) {
            if (!s.culled[i]) continue;
            any = true;
            len += sprintf_s(line + len, sizeof(line) - len, ", view %d (%u/%u) culled %u of %u (occlusion %u) at head pitch %.0f .. %.0f",
                             i, s.kind78[i], s.kind79[i], s.culled[i], s.culled[i] + s.drawn[i], s.occluded[i], s.pitchLo[i],
                             s.pitchHi[i]);
        }
        if (!any) len += sprintf_s(line + len, sizeof(line) - len, ", drawn in every view");
    }
    Log("%s", line);
    for (int t = 0; t < nT; ++t) {
        char bl[900];
        int bn2 = sprintf_s(bl, "fp: %s's bounds (f1_cw_follow %d):", kName[t], CwFollowOn() ? 1 : 0);
        bool anyB = false;
        for (int k = 0; k < kBoundsModels && bn2 < 760; ++k) {
            const BoundsNote& b = bn[t][k];
            if (!b.model) continue;
            anyB = true;
            bn2 += sprintf_s(bl + bn2, sizeof(bl) - bn2, " | model %d: joint %d, %d submissions, local radius %.2f, inst[6] off identity %.3f",
                             k, b.j, b.subs, b.rl, b.w6dev);
            if (b.off >= 0.f)
                bn2 += sprintf_s(bl + bn2, sizeof(bl) - bn2, ", tested sphere r %.2f, %.2f m from the drawn pose's", b.r, b.off);
            else
                bn2 += sprintf_s(bl + bn2, sizeof(bl) - bn2, ", not in the bounds table");
            if (b.haveView)
                bn2 += sprintf_s(bl + bn2, sizeof(bl) - bn2, ", culled in %d main views, last at view (%.2f %.2f %.2f) r %.2f",
                                 b.culled, b.viewPos[0], b.viewPos[1], b.viewPos[2], b.viewR);
        }
        if (anyB) Log("%s", bl);
    }
}

void DrawBodyKDump() { g_kdump = 1; }

uint64_t DrawBodyHeroPoses() { return g_heroPoses.load(); }

int AtreusAnimalDrawn(unsigned ms, unsigned* agoMs) {
    const ULONGLONG now = GetTickCount64(), b = g_animalAt[0].load(), w = g_animalAt[1].load();
    const ULONGLONG last = b > w ? b : w;
    if (!last || now - last > ms) return 0;
    if (agoMs) *agoMs = (unsigned)(now - last);
    return b >= w ? 1 : 2;
}

void DrawBodyFxCensus(int seconds) {
    if (seconds <= 0) seconds = 8;
    AcquireSRWLockExclusive(&g_fxLock);
    g_nFxCalls = 0;
    ReleaseSRWLockExclusive(&g_fxLock);
    g_fxCensusUntil = GetTickCount64() + (ULONGLONG)seconds * 1000;
    Log("fxcensus: %d s of joint reads of Kratos (skeleton %p) / the axe (skeleton %p)", seconds, (void*)g_heroSkelC.load(),
        (void*)g_axeSkelC.load());
}

void DrawBodyHandDump(const char* tag, int samples, int everyMs) {
    strncpy_s(g_handTag, tag && *tag ? tag : "hands", _TRUNCATE);
    for (char* c = g_handTag; *c; ++c)
        if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') *c = '_';
    g_handSamples = samples < 1 ? 1 : samples > 600 ? 600 : samples;
    g_handEveryMs = everyMs < 0 ? 0 : everyMs;
    g_handSampleIdx = 0;
    g_handNextAt = 0;
    g_handDump = 1;
    Log("handdump: %d pose copies of the player, %d ms apart -> gowrvr_logs\\hands_%s.txt", g_handSamples.load(),
        g_handEveryMs.load(), g_handTag);
}

void DrawBodyKratos2(int mode) {
    g_k2Mode = mode;
    Log("kratos2: %s", mode == 2 ? "the parented Kratos model hidden in its drawing" : mode == 1 ? "logging Kratos-rig objects" : "off");
}

void ArmsBladeFlip(int hand) {
    if (hand < 0 || hand > 1) return;
    // D-087 v2 (owner 2018: "the second press should not go on round, it should go back the same way"): flipping back
    // turns the Blade back along the same path (180 -> 0); a press mid-flip reverses
    const float cur = FlipAngleDeg(hand);
    const bool toReversed = g_flipTo[hand].load() < 90.f;  // where it was heading: normal -> now upside down, and back
    const float to = toReversed ? 180.f : 0.f;
    if (toReversed && fabsf(cur) < 1.f) g_flipAxisHave[hand] = false;  // D-258: a new round trip - take its axis anew
    g_flipFrom[hand] = cur;
    g_flipTo[hand] = to;
    g_flipT0[hand] = (long long)QpcMs();
    Log("arms: %s Blade flipped -> %s", hand ? "right" : "left", toReversed ? "upside down" : "normal grip");
}
void ArmsBladeFlipReset() {
    for (int h = 0; h < 2; ++h) { g_flipFrom[h] = 0.f; g_flipTo[h] = 0.f; g_flipAxisHave[h] = false; }
}
// Atreus' bow in his hand (the last hero copies, 300 ms): the game's in his left hand, or the VR bow drawn in the VR hand
bool AtreusBowInHand() {
    const ULONGLONG t = g_bowInHandAt.load(std::memory_order_relaxed);
    return t && GetTickCount64() - t < 300 && !PlayerIsKratos();
}
// GoWR owner 2026-11-29: the VR bow (combat_gowr.h) - drawn in the VR hand by the hero copy's bow block while out
std::atomic<bool> g_vrBowOut{false};
std::atomic<uint8_t*> g_vrBowHero{nullptr};  // (the player object it was taken out for: a new one - a load, Kratos - is out)
void AtreusVrBow(bool out, const char* why) {
    if (out) g_vrBowHero = FpHeroObject();
    const bool was = g_vrBowOut.exchange(out);
    if (!out) {  // (GoWR 2026-12-23: put away - on his back from the next hero copy on, the game's own in his hand or not)
        g_bowInHandAt = 0;
        ++g_bowPutAways;
    }
    if (was != out) {
        static int logs = 0;
        if (logs++ < 200)
            Log("fp: Atreus' VR bow %s (%s) - %s", out ? "OUT" : "put away", why ? why : "",
                out ? "drawn in the VR hand whether or not the game has drawn its bow yet" : "on his back at once");
    }
}
bool AtreusVrBowOut() {
    return g_vrBowOut.load(std::memory_order_relaxed) && !PlayerIsKratos() && FpMode() == 1 && CombatMotionControls() &&
           !InCinematic() && FpHeroObject() == g_vrBowHero.load(std::memory_order_relaxed);
}
bool AtreusBowGameInHand() {
    const ULONGLONG t = g_bowGameInHandAt.load(std::memory_order_relaxed);
    return t && GetTickCount64() - t < 300 && !PlayerIsKratos();
}
float AtreusBowVisualPull() {
    const ULONGLONG t = g_bowVisPullAt.load(std::memory_order_relaxed);
    if (!t || GetTickCount64() - t > 100 || PlayerIsKratos() || !g_bowVis.on) return -1.f;
    return g_bowVisPull.load(std::memory_order_relaxed);
}
float AtreusBowVisualNock() {
    const ULONGLONG t = g_bowVisPullAt.load(std::memory_order_relaxed);
    if (!t || GetTickCount64() - t > 100 || PlayerIsKratos() || !g_bowVis.on) return -1.f;
    return g_bowVisNock.load(std::memory_order_relaxed);
}
float AtreusBowVisualString() {
    const ULONGLONG t = g_bowVisPullAt.load(std::memory_order_relaxed);
    if (!t || GetTickCount64() - t > 100 || PlayerIsKratos() || !g_bowVis.on) return -1.f;
    return g_bowVisString.load(std::memory_order_relaxed);
}
int BladesRuleNow() { return BladesRule(); }  // GoWR 2026-11-29: the Blades' rule (combat_gowr: rule 3's Y spin)
// GoWR 2026-11-29: the left hand at the spear's cloth or holding it (the last 150 ms) - vrmap: the left grip is no shield
bool SpearClothHandBusy() {
    return (g_clothHandNear.load() || g_clothHandHeld.load()) && GetTickCount64() - g_clothHandAt.load() < 150;
}
// GoWR 2026-11-29: Kratos' weapon mode by the game's own switch (SCR_SetWeaponMode's call - above)
void KratosWeaponMode(const char* mode) {
    strncpy_s(g_modeReqName, mode, _TRUNCATE);
    g_modeReqResult = 0;
    g_modeReqAt = GetTickCount64();
    g_modeReqKey = TagHash(mode);
}
int KratosWeaponModeResult() { return g_modeReqResult.load(); }
void KratosWeaponModeTick(uint8_t* hero) {
    const uint64_t key = g_modeReqKey.load();
    uint8_t* const cr = CreatureOfSeh(hero);
    {   // Kratos' weapon modes, once per creature (the next log shows what each mode draws / puts away)
        static uint8_t* told = nullptr;
        if (cr && PlayerIsKratos() && cr != told) {
            told = cr;
            char t[1024];
            bool found = false;
            if (ModeTableSeh(cr, 0, &found, t, sizeof(t))) Log("fp: Kratos' weapon modes (the game's mode table): %s", t);
            else Log("fp: Kratos' weapon mode table not readable");
        }
    }
    if (!key) return;
    const ULONGLONG age = GetTickCount64() - g_modeReqAt.load();
    auto finish = [&](int r, const char* why) {
        g_modeReqKey = 0;
        g_modeReqResult = r;
        Log("fp: weapon mode '%s' - %s", g_modeReqName, why);
    };
    if (!PlayerIsKratos() || !cr) { finish(-1, "not possible (not Kratos / no creature) - the button instead"); return; }
    if (age > 1600) { finish(-1, "Kratos stayed busy 1.6 s - the button instead"); return; }
    if (CombatBusy() || CombatHeroCaught()) return;  // (an attack / a hit / a sync move: wait for its end)
    char t[1024];
    bool found = false;
    if (!ModeTableSeh(cr, key, &found, t, sizeof(t)) || !found) {
        Log("fp: weapon mode '%s' is not in Kratos' mode table (%s)", g_modeReqName, t);
        finish(-1, "the button instead");
        return;
    }
    static bool dead = false;
    static const bool fnOn = config::GetFloat("weapon_mode_function", 1.f) > 0.5f;
    if (dead || !fnOn || !GameScratchThread() || !GameVa(kSetWeaponModeVa) || !GameVa(kScrSetWeaponModeReasonVa)) {
        finish(-1, dead ? "the game's switch raised an exception before - the button instead"
                   : !fnOn ? "weapon_mode_function 0 - the button instead" : "no game thread / addresses here - the button instead");
        return;
    }
    DWORD code = 0;
    const int r = SetWeaponModeSeh(cr, key, &code);
    if (r > 0) {
        finish(1, "the game's own switch called (SCR_SetWeaponMode's FUN_1409c5d60, no button)");
    } else {
        dead = true;
        char why[96];
        sprintf_s(why, "the game's switch raised exception 0x%08lx - off for this session, the button instead", code);
        finish(-1, why);
    }
}
// GoWR 2026-11-28 late: the game's own draw / put away of Atreus' bow (SCR_UseWeapon / SCR_StowWeapon - above)
// GoWR owner 2026-12-23 ("uneqpping atreus bow isnt instant, unlike uneqpping kratos axe or blades. Can you make it better?"):
// the axe / Blades go by the game's weapon MODE (KratosWeaponMode); his bow went by SCR_UseWeapon / SCR_StowWeapon on a weapon
// that was not the bow (kWeaponAtreusBow above): of his put-aways 56 were answered "put away already - nothing to do" and 41
// stowed his bare hands; the bow left his hand when the game felt like it (0.3 .. 7 s). Now his own modes, as Kratos':
// "Bare" draws his bare hands, which puts the bow away (they share the hands: FUN_1409883e0 puts away whatever else is drawn
// in the new weapon's slots), "Bow" the other way round (r_atreus00's mode table). gowrvr.ini bow_toggle_instant 1 (default):
// swapped on the spot, no sheathe animation to wait for; 0 = with it. Not while an attack / a hit / an aim / a block plays
// (waited for: the bow is drawn on his back meanwhile, bowrules.h WhereStep). Looked at again 200 ms later - if the game's
// list still says otherwise, SCR_UseWeapon / SCR_StowWeapon on the bow's own id
void AtreusBowRequest(bool draw) {
    g_bowReqResult = 0;
    g_bowReqAt = GetTickCount64();
    g_bowReq = draw ? 1 : 2;
}
int AtreusBowRequestResult() { return g_bowReqResult.load(); }
int AtreusBowGameDrawn() { return g_bowGameDrawn.load(); }
void AtreusBowWeaponTick(uint8_t* hero) {
    const int req = g_bowReq.load();
    const ULONGLONG now = GetTickCount64();
    static ULONGLONG lookAt = 0, calledAt = 0, checkAt = 0;  // (checkAt: the last switch is looked at again)
    static bool checkDraw = false;
    const bool check = checkAt && now >= checkAt;
    if (!req && !check && now - lookAt < 500) return;  // (the game's state twice a second for the log, at once for a request)
    lookAt = now;
    auto answer = [&](int r) {  // (the request done with; a newer one the pad thread asked meanwhile stays)
        int was = req;
        if (req && g_bowReq.compare_exchange_strong(was, 0)) g_bowReqResult = r;
    };
    if (PlayerIsKratos() || !hero) {
        g_bowGameDrawn = -1;
        checkAt = 0;
        answer(-1);
        return;
    }
    BowWeapon bw;
    const bool ok = BowWeaponSeh(hero, &bw);
    g_bowGameDrawn = ok && bw.id >= 0 ? (bw.drawn ? 1 : 0) : -1;
    uint8_t* const cr = CreatureOfSeh(hero);
    {   // every new weapon list once (the next log names Atreus' weapons and which one is his bow), his weapon modes once
        static char lastList[640] = {};
        static int logs = 0;
        if (ok && strcmp(lastList, bw.list) != 0 && logs++ < 12) {
            memcpy(lastList, bw.list, sizeof(lastList));
            char who[112];
            _snprintf_s(who, sizeof(who), _TRUNCATE, "%s - %s", bw.name, bw.why);
            Log("fp: Atreus' weapons (%d, %d drawn): %s - his bow: %s", bw.count, bw.drawnCount, bw.list,
                bw.id >= 0 ? who : "NOT FOUND (the shoulder draw falls back to a short L2 / the pad)");
        }
        static int lastDrawn = -2;
        if (g_bowGameDrawn.load() != lastDrawn && logs < 60) {
            ++logs;
            lastDrawn = g_bowGameDrawn.load();
            if (lastDrawn >= 0) Log("fp: Atreus' bow '%s' is %s (the game's weapons)", bw.name, lastDrawn ? "DRAWN" : "put away");
        }
        static uint8_t* told = nullptr;
        if (cr && cr != told) {
            told = cr;
            char t[1024];
            bool found = false;
            Log("fp: Atreus' weapon modes (the game's mode table): %s", ModeTableSeh(cr, 0, &found, t, sizeof(t)) ? t : "not readable");
        }
    }
    static bool dead = false;  // (an exception once: never again this session - the pad from then on)
    static const bool fnOn = config::GetFloat("bow_toggle_function", 1.f) > 0.5f;
    static const bool instant = config::GetFloat("bow_toggle_instant", 1.f) > 0.5f;
    static const unsigned style = (unsigned)config::GetFloat("bow_draw_style", 2.f);
    const bool can = !dead && fnOn && ok && bw.id >= 0 && GameScratchThread() && GameVa(kWeaponUseVa) && GameVa(kWeaponStowVa) &&
                     GameVa(kScrWeaponReasonVa);
    const bool busy = CombatBusy() || CombatHeroCaught() || AtreusAimPlays() || AtreusBlockPlays();
    auto raised = [&](const char* what, DWORD code) {
        dead = true;
        Log("fp: Atreus' bow - the game's %s raised exception 0x%08lx - off for this session, the pad instead", what, code);
    };
    if (check) {
        checkAt = 0;
        static int logs = 0;
        if (ok && bw.id >= 0 && bw.drawn == checkDraw) {
            if (logs++ < 100)
                Log("fp: Atreus' bow - %s, looked at %llu ms after the switch (the game's weapons)", checkDraw ? "drawn" : "put away",
                    (unsigned long long)(now - calledAt));
        } else if (can && !busy && !req) {
            DWORD code = 0;
            const int r = BowWeaponCallSeh(bw.weapons, bw.id, checkDraw, style, &code);
            if (r < 0) raised(checkDraw ? "SCR_UseWeapon" : "SCR_StowWeapon", code);
            else if (logs++ < 100)
                Log("fp: Atreus' bow - still %s %llu ms after the switch -> the game's %s on '%s' (style %u)", checkDraw ? "put away" : "drawn",
                    (unsigned long long)(now - calledAt), checkDraw ? "SCR_UseWeapon" : "SCR_StowWeapon", bw.name, style);
        }
    }
    if (!req) return;
    const bool draw = req == 1;
    const ULONGLONG age = now - g_bowReqAt.load();
    if (ok && bw.id >= 0 && bw.drawn == draw && !bw.between) {
        answer(1);
        Log("fp: Atreus' bow '%s' is %s already (the game's weapons) - nothing to do", bw.name, draw ? "drawn" : "put away");
        return;
    }
    if (!can) {
        answer(-1);
        Log("fp: Atreus' bow - %s: %s - the pad instead", draw ? "draw" : "put away",
            !ok ? "his weapons are not readable" : bw.id < 0 ? "his bow is not found among his weapons"
            : dead ? "the game's functions raised an exception before" : !fnOn ? "bow_toggle_function 0" : "no game thread / addresses here");
        return;
    }
    if (busy) {  // (an attack, a hit, an aim, a block: its end first - then the game itself has the bow out or leaves it)
        if (age > (draw ? 1600ull : 10000ull)) {
            answer(2);
            Log("fp: Atreus' bow - %s: he stayed busy for %.1f s - left to the game", draw ? "draw" : "put away", age / 1000.f);
        }
        return;
    }
    DWORD code = 0;
    int r = 0;
    char t[1024];
    bool found = false;
    if (cr && GameVa(kSetWeaponModeVa) && GameVa(kScrSetWeaponModeReasonVa) &&
        ModeTableSeh(cr, TagHash(draw ? "Bow" : "Bare"), &found, t, sizeof(t)) && found) {
        r = SetWeaponModeSeh(cr, TagHash(draw ? "Bow" : "Bare"), &code, instant ? 1 : 0);
        if (r < 0) raised("weapon-mode switch", code);
        else Log("fp: Atreus' bow - %s %llu ms after the request: the game's weapon mode '%s'%s", draw ? "drawn" : "put away",
                 (unsigned long long)age, draw ? "Bow" : "Bare", instant ? ", on the spot" : " (with its animation)");
    } else {
        r = BowWeaponCallSeh(bw.weapons, bw.id, draw, instant ? 1u : style, &code);
        if (r < 0) raised(draw ? "SCR_UseWeapon" : "SCR_StowWeapon", code);
        else Log("fp: Atreus' bow - %s %llu ms after the request: the game's %s on '%s' (no such weapon mode)", draw ? "drawn" : "put away",
                 (unsigned long long)age, draw ? "SCR_UseWeapon" : "SCR_StowWeapon", bw.name);
    }
    answer(r > 0 ? 1 : -1);
    if (r > 0) {
        calledAt = now;
        checkAt = now + 200;
        checkDraw = draw;
    }
}
// Blades v2 (bladerules.h): out of the drawn hands (following the game's move) / because of a throw or L2 move
bool BladesFollowing() { return g_bFollowing.load(std::memory_order_relaxed); }
bool BladesThrownOut() { return g_bThrown.load(std::memory_order_relaxed); }
// GoWR owner 2026-12-23: this hand's Blade stays held while the other one is thrown (combat_gowr.h)
bool BladeStaysHeld(int hand) {
    return hand == 0 && BladesRule() >= 2 && BladeParams().leftStays && !g_bLeftOut.load(std::memory_order_relaxed) &&
           !(BladesRule() < 3 && CombatBladesSpin());
}
bool BladesTwirlNow() { return g_bTwirl.load(std::memory_order_relaxed); }

void DrawBodyHideTest(bool on) {
    g_hideTest = on;
    Log("drawbody: head hide test %s", on ? "ON (any skeleton with Kratos' rig)" : "off");
}

}  // namespace gowvr::fp
