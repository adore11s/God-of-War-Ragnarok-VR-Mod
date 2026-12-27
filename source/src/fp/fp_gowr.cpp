// GoWR first person (port of gowvr fp/firstperson.cpp + the F1 parts of stereo/mutate.cpp, fp/body.cpp, fp/arms.cpp,
// input/turning.cpp; GoW 2018 D-010 / D-012 / D-013 / D-014 / D-037 / D-040 / D-066 / D-097 / D-114 / D-126 / D-235 /
// D-239 / D-240).
//
// Hero (LIVE 2026-10-14, docs/SKELETON.md): player record *(0x145b923f0) -> +8 transform -> +8 game object HeroA00 ->
// +0x1b0 skeleton (count +0xba, hashes +0x70, hierarchy +0x58 parent = bits 48..63, matrix cache +0x90 with joint j at
// [count + j]: joint 0 = the world root, the others in character space -> world = local x root). Character space is
// the 2018 convention (bind pose dump 2026-10-17): -Z forward, +X right, +Y up.
//
// Modes: F1 in gameplay (cinematic flag FUN_1403f64b0 = 0), F3 in cutscenes; each enabled / disabled by the player
// (D-097 gesture in vrmap_gowr, or `fp f1|f3|off`). gowrvr.ini fp_f1 / fp_f3 = on at start.
// F1 view (D-012 / D-013 / D-114): the eye point = Kratos' eye joints, smoothed RELATIVE TO HIS ROOT (0.10 s across,
//   0.30 s in height: no animation bob, no lag while he walks); yaw = the VIEW yaw, detached from the game camera: it
//   follows the camera only while the player turns it with the right stick (smooth turning, turn_speed) or on a camera
//   cut (> 60 deg); snap turning (turn_snap) turns the view by snap_turn_degrees at once and the game camera catches up
//   behind it (owner 2026-10-17: axe throws go where you look). The left stick is rotated so "forward" walks where the
//   player looks (D-012 / D-037), only in gameplay F1 (D-235: never on a 2D screen).
// F1 body (D-014 / D-040 / D-066): the DRAWN body turns toward the head's yaw (tau body_follow_tau 0.10 s, 0.03 s while
//   the right stick turns, deadband 2 deg, <= 690 deg/s, snaps at once), less 85 % of the stance twist so the chest -
//   not the hips - faces the view; it turns about his eyes (drawbody_gowr.cpp), so his head stays under the view. The
//   arms follow the controllers (two-bone IK), the fingers the finger sensing / grip / trigger (D-240: Y = both fists
//   on controllers without finger sensing).
// F3 base (D-126): the eye midpoint, yaw = the head's facing (head joint -> eyes), smoothed 0.08 s, snapped at F3 start
//   and on cuts; pitch from the headset only. The animation keeps the body (head hidden).
#include "fp_gowr.h"
#include "../core/addr.h"
#include "drawplan.h"
#include "finisherrules.h"
#include "roomscalerules.h"  // [ROOMSCALE 2026-12-09]
#include "scenerules.h"
#include "bowrules.h"
#include "hookpose.h"
#include "combat_gowr.h"
#include "manual_gowr.h"
#include "walls.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/vec3.h"
#include "../stereo/headcam_gowr.h"
#include "../stereo/rvseam.h"
#include "../stereo/r1gowr.h"
#include "../vr/xr.h"
#include "../input/vrmap_gowr.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace gowvr::input {
void SetLocomotionYaw(float rad);
void SetCameraSteer(bool on, float x, float y = 0.f);  // F1: the game camera steered behind / toward the view (vpad)
bool PlayerAimInput();      // D-245: aiming with any device (vpad)
bool ExternalLookActive();  // D-245: a real pad's right stick / the mouse turned the camera (vpad)
void SetTurnMode(bool f1, bool snap, float speed);
bool Aiming();  // D-204: the left trigger aims (hysteresis, vpad)
}

namespace gowvr::fp {
namespace {

constexpr uint64_t kPlayerRecord = 0x145b923f0;
constexpr uint64_t kHashRoot = 0xfe57caacf699afe4ull;   // HeroA00
constexpr uint64_t kHashHead = 0xf2648c102f472469ull;   // JOHead1
constexpr uint64_t kHashEyeL = 0xe5c906c7cf6a0d27ull;   // JOLeftEye1
constexpr uint64_t kHashEyeR = 0xe2b5b598d6973beeull;   // JORightEye1
constexpr uint64_t kHashUpperL = 0x05c2b5ca793d4bf2ull, kHashUpperR = 0xe783988515993319ull;
// JOLeftWrist1 / JORightWrist1 (2018's hashes, the same in GoWR - drawbody: joints 1064 / 1103) - GoW 2018 D-307's palms
constexpr uint64_t kHashWristL = 0x6de47b0b82506234ull, kHashWristR = 0x3626a7d4c72e93aeull;
// JOLeftMiddleA1 / JORightMiddleA1 (the middle finger's knuckle): the palm's length, per rig (GoWR owner 2026-11-28, Atreus
// playable - tools/re/rigcheck_gowr.py on the game files: Kratos 0.1158 m, Atreus 0.0895, young Atreus 0.0809)
constexpr uint64_t kHashMidAL = 0x209a00cb35e9fec1ull, kHashMidAR = 0x268ead8706316598ull;
constexpr float kKratosPalm = 0.1158f;
// JOPelvis1 / JOBack3: his torso (pelvis -> chest) for F3's "lying" (GoWR owner 2026-12-06). All three player rigs have
// both (tools/re/rigcheck_gowr.py loader on the game files: Kratos 79 / 193, Atreus 54 / 128, young Atreus 21 / 194; bind
// pose 0 - 4 deg from upright)
constexpr uint64_t kHashPelvis = 0x3d270e37bbb0d5a6ull, kHashChest = 0xf1bc142992438c01ull;

uint8_t* g_base = nullptr;

std::atomic<bool> g_enF1{false}, g_enF3{false};
std::atomic<int> g_mode{0};
int g_lastMode = 0;
Mat4 g_lastBase{};           // the last first-person view base (held over a failed eye read)
int g_lastGoodAge = 1 << 20;  // frames since it was set

struct HeroJoints {
    uint8_t* skel = nullptr;
    int count = 0, head = -1, eyeL = -1, eyeR = -1, upperL = -1, upperR = -1;
    int wrist[2] = {-1, -1}, forearm[2] = {-1, -1};  // (the wrists' parents: the hand points from the forearm through the wrist)
    int midA[2] = {-1, -1};  // the middle finger's knuckle (the palm's length)
    int pelvis = -1, chest = -1;  // F3 lying: the torso's angle from upright
};
HeroJoints g_hj;

// view state (game thread)
float g_viewYaw = 0.f, g_lastCamYaw = 0.f, g_f3Yaw = 0.f;
bool g_viewYawValid = false, g_f3YawValid = false;
float g_eyeLocal[3] = {0, 0, 0};  // the eye relative to the root, in the root's yaw frame (right, up, back)
std::atomic<float> g_pivot[2] = {0.f, 0.f};  // 2018 BodyPivot (right, back)
std::atomic<float> g_lookYaw{0.f};            // 2018 ViewYaw: where the player looks (F1: view yaw + head yaw)
bool g_eyeLogDue = false;          // GoW 2018 log: the view's eye point once a first-person session
bool g_eyeValid = false;
LARGE_INTEGER g_lastT{};
// body
float g_bodyYaw = 0.f, g_stance = 0.f;
bool g_bodyValid = false;
float g_bodySnap = 0.f;
// snap turning
bool g_snapArmed = true;
float g_alignLeft = 0.f;   // how far the game camera still has to turn to face the view again (rad)
float g_alignStuck = 0.f;
ULONGLONG g_alignSince = 0;
float g_camSign = 0.f;     // right stick +X -> camera yaw direction (learned, gowrvr.ini camsync_sign)
float g_learn = 0.f;
// GoW 2018 mutate.cpp CamSync: the stick law and its guards (camera steering while aiming / camsync=1)
struct CamSyncState {
    bool loaded = false, stickHeld = false;
    float signY = 1.f, learnY = 0.f, pitchPrev = 0.f, hmdPrev = 0.f;
    float prevErr = 0.f, prevErrY = 0.f, spin = 0.f, stuck = 0.f, badY = 0.f;
    double pauseUntil = 0.0, lastT = 0.0, alignSinceS = 0.0;
    uint64_t trips = 0, aligns = 0;
    bool camSyncOn = false;
    float full = 8.f, minStick = 0.18f, dead = 1.f;  // degrees to full stick, least stick that moves, deadband
};
CamSyncState g_cs;

float Wrap(float a) { return WrapPi(a); }
// The head joint's own axes for "his face points here" / "the top of his head" (GoWR owner 2026-11-08, lying on a bed).
// The rig's axis convention is not assumed: while Kratos walks / stands in gameplay F1 (his head about upright, facing his
// root's forward) both directions are taken in the head joint's frame (averaged), saved to gowrvr.ini once
// (f3_head_fwd_* / f3_head_up_*) so a session that starts in a cutscene has them too
float g_f3Pitch = 0.f;  // the F3 base's pitch (rad, looking up > 0; 0 = level)
struct HeadAxes { float fwd[3] = {0, 0, 0}, up[3] = {0, 0, 0}; int n = 0; bool loaded = false, saved = false; };
HeadAxes g_ha;
bool RowsUnit(const Mat4& m, float r[3][3]) {
    for (int i = 0; i < 3; ++i) {
        const float l = sqrtf(m.m[i][0] * m.m[i][0] + m.m[i][1] * m.m[i][1] + m.m[i][2] * m.m[i][2]);
        if (!(l > 1e-4f) || !std::isfinite(l)) return false;
        for (int k = 0; k < 3; ++k) r[i][k] = m.m[i][k] / l;
    }
    return true;
}
void HeadAxesLoad() {
    if (g_ha.loaded) return;
    g_ha.loaded = true;
    const char* kf[3] = {"f3_head_fwd_0", "f3_head_fwd_1", "f3_head_fwd_2"};
    const char* ku[3] = {"f3_head_up_0", "f3_head_up_1", "f3_head_up_2"};
    float lf = 0.f, lu = 0.f;
    for (int i = 0; i < 3; ++i) {
        g_ha.fwd[i] = config::GetFloat(kf[i], 0.f);
        g_ha.up[i] = config::GetFloat(ku[i], 0.f);
        lf += g_ha.fwd[i] * g_ha.fwd[i];
        lu += g_ha.up[i] * g_ha.up[i];
    }
    if (lf > 0.5f && lu > 0.5f) {
        g_ha.n = 600;
        g_ha.saved = true;
        Log("fp: Kratos' head axes from gowrvr.ini (face %.2f %.2f %.2f, top %.2f %.2f %.2f in the head joint's frame)", g_ha.fwd[0],
            g_ha.fwd[1], g_ha.fwd[2], g_ha.up[0], g_ha.up[1], g_ha.up[2]);
    }
}
void HeadAxesLearn(const Mat4& head, const Mat4& root) {
    HeadAxesLoad();
    float r[3][3];
    if (!RowsUnit(head, r)) return;
    float fw[3] = {-root.m[2][0], 0.f, -root.m[2][2]};
    const float l = sqrtf(fw[0] * fw[0] + fw[2] * fw[2]);
    if (!(l > 1e-3f)) return;
    fw[0] /= l;
    fw[2] /= l;
    const float k = g_ha.n < 60 ? 1.f / (float)(g_ha.n + 1) : 0.01f;
    for (int i = 0; i < 3; ++i) {
        g_ha.fwd[i] += (fw[0] * r[i][0] + fw[2] * r[i][2] - g_ha.fwd[i]) * k;
        g_ha.up[i] += (r[i][1] - g_ha.up[i]) * k;
    }
    ++g_ha.n;
    if (g_ha.n >= 900 && !g_ha.saved) {
        g_ha.saved = true;
        config::SetFloats({{"f3_head_fwd_0", g_ha.fwd[0]}, {"f3_head_fwd_1", g_ha.fwd[1]}, {"f3_head_fwd_2", g_ha.fwd[2]},
                           {"f3_head_up_0", g_ha.up[0]}, {"f3_head_up_1", g_ha.up[1]}, {"f3_head_up_2", g_ha.up[2]}});
        Log("fp: Kratos' head axes learned while he stands (face %.2f %.2f %.2f, top %.2f %.2f %.2f in the head joint's frame) - "
            "saved to gowrvr.ini", g_ha.fwd[0], g_ha.fwd[1], g_ha.fwd[2], g_ha.up[0], g_ha.up[1], g_ha.up[2]);
    }
}
// his face direction and the top of his head in the world now (unit, orthogonal); false = not learned yet
bool HeadAxesWorld(const Mat4& head, float f[3], float u[3]) {
    HeadAxesLoad();
    if (g_ha.n < 120) {
        static bool told = false;
        if (!told) { told = true; Log("fp: F3 - Kratos' head axes not learned yet (walk in first person a few seconds) - the view stays level"); }
        return false;
    }
    float r[3][3];
    if (!RowsUnit(head, r)) return false;
    for (int k = 0; k < 3; ++k) {
        f[k] = g_ha.fwd[0] * r[0][k] + g_ha.fwd[1] * r[1][k] + g_ha.fwd[2] * r[2][k];
        u[k] = g_ha.up[0] * r[0][k] + g_ha.up[1] * r[1][k] + g_ha.up[2] * r[2][k];
    }
    const float lf = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (!(lf > 1e-3f)) return false;
    for (int k = 0; k < 3; ++k) f[k] /= lf;
    const float d = u[0] * f[0] + u[1] * f[1] + u[2] * f[2];
    for (int k = 0; k < 3; ++k) u[k] -= d * f[k];
    const float lu = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (!(lu > 1e-3f)) return false;
    for (int k = 0; k < 3; ++k) u[k] /= lu;
    return true;
}
Mat4 YawFrame(float yaw, const float* p) {
    Mat4 r{};
    const float bx = sinf(yaw), bz = cosf(yaw);
    r.m[0][0] = bz; r.m[0][2] = -bx;
    r.m[1][1] = 1.f;
    r.m[2][0] = bx; r.m[2][2] = bz;
    r.m[3][0] = p[0]; r.m[3][1] = p[1]; r.m[3][2] = p[2];
    r.m[3][3] = 1.f;
    return r;
}

// GoWR owner 2026-11-28 ("when you start playing as atreus the first person camera should switch to him, sometimes it can
// happen during cutscene"): the player record (0x145b923f0 -> +8 -> +8 = the player's game object; the game's own
// FindEnemies takes the player creature from the same record) holds whoever the game lets you play. The playable rigs, read
// from the game files (tools/re/rigcheck_gowr.py, 2026-11-28): Kratos HeroA00 (1458 joints, r_heroa00.wad), Atreus
// Atreus00 (1257, r_atreus00.wad, the teen), young Atreus Son00 (531, r_son00.wad) - all with Kratos' joint names (JOHead1,
// joLeftEye1, joLeftWrist1, JO<Side><Finger><A..C>1 ...), so the head, eyes, arms and fingers are found by the same hashes.
// The switch follows the record the frame the game changes it - inside a cutscene too (FpTick: "the player is now ...").
std::atomic<int> g_playerChar{0};
// GoWR owner 2026-11-28: the player record holds one of Atreus' animal forms (you play the bear / wolf): 0 no, 1 bear
// AtreusBear00, 2 wolf AtreusWolf00 (rig root hashes, drawbody_gowr.cpp's note on the forms). HeroObject returns no hero
// for them (no first person on an animal), AnimalFormTick turns it into the third-person rule
std::atomic<int> g_playerAnimal{0};
constexpr uint64_t kHashAtreusBear = 0x66759f418bb99561ull, kHashAtreusWolf = 0x526ba4ea29c0df9eull;
std::atomic<float> g_rootPos[3] = {};  // playbook 11.5: the player character's root (world), FpTick
std::atomic<ULONGLONG> g_rootAt{0};
int CharOfRoot(uint64_t root) {
    static const uint64_t kAtreus = [] {
        uint64_t h = 0;
        for (const char* s = "ATREUS00"; *s; ++s) { h = ((uint64_t)(uint8_t)*s + h) * 0x401ull; h ^= h >> 6; }
        return h;
    }();
    static const uint64_t kSon = [] {
        uint64_t h = 0;
        for (const char* s = "SON00"; *s; ++s) { h = ((uint64_t)(uint8_t)*s + h) * 0x401ull; h ^= h >> 6; }
        return h;
    }();
    if (root == kHashRoot) return 1;
    if (root == kAtreus) return 2;
    if (root == kSon) return 3;
    return 0;
}
uint8_t* HeroObject(uint8_t** skelOut) {
    __try {
        uint8_t* rec = *(uint8_t**)(((uint8_t*)GameVa(kPlayerRecord)));
        uint8_t* xf = rec ? *(uint8_t**)(rec + 8) : nullptr;
        uint8_t* obj = xf ? *(uint8_t**)(xf + 8) : nullptr;
        uint8_t* skel = obj ? *(uint8_t**)(obj + 0x1b0) : nullptr;
        if (!skel) { g_playerChar = 0; g_playerAnimal = 0; return nullptr; }
        const int count = *(short*)(skel + 0xba);
        const uint64_t* h = *(const uint64_t**)(skel + 0x70);
        g_playerAnimal = h && count > 0 && count <= 4096 ? (h[0] == kHashAtreusBear ? 1 : h[0] == kHashAtreusWolf ? 2 : 0) : 0;
        const int who = h && count >= 300 && count <= 4096 ? CharOfRoot(h[0]) : 0;
        g_playerChar = who;
        if (!who) return nullptr;
        *skelOut = skel;
        return obj;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_playerChar = 0; g_playerAnimal = 0; return nullptr; }
}

const HeroJoints* Prepare(uint8_t* skel) {
    if (g_hj.skel == skel) return &g_hj;
    HeroJoints n;
    n.skel = skel;
    n.count = *(short*)(skel + 0xba);
    const uint64_t* h = *(const uint64_t**)(skel + 0x70);
    for (int j = 0; j < n.count; ++j) {
        if (h[j] == kHashHead) n.head = j;
        else if (h[j] == kHashEyeL) n.eyeL = j;
        else if (h[j] == kHashEyeR) n.eyeR = j;
        else if (h[j] == kHashUpperL) n.upperL = j;
        else if (h[j] == kHashUpperR) n.upperR = j;
        else if (h[j] == kHashWristL) n.wrist[0] = j;
        else if (h[j] == kHashWristR) n.wrist[1] = j;
        else if (h[j] == kHashMidAL) n.midA[0] = j;
        else if (h[j] == kHashMidAR) n.midA[1] = j;
        else if (h[j] == kHashPelvis) n.pelvis = j;
        else if (h[j] == kHashChest) n.chest = j;
    }
    {   // the wrists' parents (hierarchy skel +0x58: u64 per joint, the parent index in bits 48..63)
        const uint64_t* hier = *(const uint64_t**)(skel + 0x58);
        for (int k = 0; k < 2; ++k)
            if (hier && n.wrist[k] > 0) {
                const int p = (int)(int16_t)(hier[n.wrist[k]] >> 48);
                n.forearm[k] = p > 0 && p < n.count ? p : -1;
            }
    }
    Log("fp: hero skeleton %p - %d joints, head %d eyes %d / %d, upper arms %d / %d, pelvis %d chest %d", (void*)skel, n.count,
        n.head, n.eyeL, n.eyeR, n.upperL, n.upperR, n.pelvis, n.chest);
    g_hj = n;
    return &g_hj;
}

bool JointWorld(const HeroJoints& s, int j, Mat4* out) {
    if (j < 0) return false;
    __try {
        const uint8_t* cache = *(const uint8_t**)(s.skel + 0x90);
        Mat4 root, local;
        memcpy(&root, cache + (size_t)s.count * 0x40, sizeof(Mat4));
        memcpy(&local, cache + (size_t)(s.count + j) * 0x40, sizeof(Mat4));
        *out = j == 0 ? root : Mul(local, root);
        return Finite(*out);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// the palm's length of this character over Kratos' (1 for Kratos; Atreus 0.77): 1 when it cannot be read
float HandScale(const HeroJoints* s, int h) {
    Mat4 w, m;
    if (!s || s->wrist[h] < 0 || s->midA[h] < 0 || !JointWorld(*s, s->wrist[h], &w) || !JointWorld(*s, s->midA[h], &m)) return 1.f;
    const float d = Len(Pos(m) - Pos(w));
    return d > 0.04f && d < 0.2f ? fminf(fmaxf(d / kKratosPalm, 0.5f), 1.3f) : 1.f;
}

bool JointLocal(const HeroJoints& s, int j, Mat4* out) {
    if (j < 1) return false;
    __try {
        const uint8_t* cache = *(const uint8_t**)(s.skel + 0x90);
        memcpy(out, cache + (size_t)(s.count + j) * 0x40, sizeof(Mat4));
        return Finite(*out);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Kratos' primary animation name (Lua GetPrimaryAnimationName, FUN_14071e620): the object's animation component
// FUN_140589740(obj) -> its first layer FUN_1403dcfa0(anim, 0) -> +0xe8 -> +0x88 -> the name at +8. Read-only, game thread.
// Any layer by its id (GoWR owner 2026-11-28, Atreus' carries: the book carry's tree navBookCarry has an "Additive Blend"
// node - such a carry may play on another layer over the walk). STATIC FUN_1403dcfa0(anim, id): walks the component's
// layer list (+0x70) for the layer with id (+0x84) == id, 0 when there is none - asking for a missing layer is safe
int HeroLayerName(uint8_t* obj, unsigned id, char* out, size_t cap) {
    out[0] = 0;
    __try {
        using PFN_Comp = uint8_t*(__fastcall*)(uint8_t*);
        using PFN_Layer = uint8_t*(__fastcall*)(uint8_t*, unsigned);
        uint8_t* anim = ((PFN_Comp)(((uint8_t*)GameVa(0x140589740))))(obj);
        if (!anim) return 0;
        uint8_t* layer = ((PFN_Layer)(((uint8_t*)GameVa(0x1403dcfa0))))(anim, id);
        if (!layer || !*(uint8_t**)(layer + 0xe8)) return 0;
        uint8_t* nm = *(uint8_t**)(*(uint8_t**)(layer + 0xe8) + 0x88);
        if (!nm) return 0;
        const char* s = (const char*)(nm + 8);
        size_t i = 0;
        for (; i + 1 < cap && s[i] && s[i] >= 0x20 && s[i] < 0x7f; ++i) out[i] = s[i];
        out[i] = 0;
        return (int)i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return 0;
    }
}
int HeroAnimName(uint8_t* obj, char* out, size_t cap) { return HeroLayerName(obj, 0, out, cap); }

bool StartsWithI(const char* a, const char* p) { return _strnicmp(a, p, strlen(p)) == 0; }
bool ContainsI(const char* a, const char* p) {
    char low[128];
    size_t i = 0;
    for (; a[i] && i + 1 < sizeof(low); ++i) low[i] = (char)tolower((unsigned char)a[i]);
    low[i] = 0;
    return strstr(low, p) != nullptr;
}
// D-232 / D-233: Kratos being hit (hit*, not the traps' hitTrap*)
bool HitName(const char* a) { return a[0] && StartsWithI(a, "hit") && !StartsWithI(a, "hittrap"); }
// D-184 / D-195 / D-206 / D-207 / D-227 / D-233: scenes played by the game that count as cutscenes for F1 / F3 - death,
// the narrative moves (nar*), anything *Cine*, the points of interest (poi*), the buddy boost, a boss fight's scripted
// phase moves (phase<N>_cs*)
// GoWR owner ("last pose animation in newest log should be F3 mode and not F1 mode": envFayeKratosCoopMoment): a scene
// Kratos plays together with another character - a "coop" move, or a name holding Kratos and another character - is
// scripted (2018 D-206: the Atreus boost). Not the sync kills (cs*, finishers) nor the shop (envVendor*)
// GoWR owner 2026-11-28 (Atreus as Kratos, B3): as Atreus the same with his name (r_atreus00.as: envMid10FreyaAtreusHug,
// envRBRAtreusFetchesTyr, envRBRTyrTheCookAtreus*), and an env* scene naming Kratos is one with him (not a nav* move
// such as navCtxtEntry2mDuckUnderKratosLead - his traversal behind Kratos stays gameplay)
bool PairSceneName(const char* a) {
    if (StartsWithI(a, "cs") || StartsWithI(a, "envvendor")) return false;
    if (ContainsI(a, "coop")) return true;
    const bool kratos = PlayerIsKratos();
    if (!kratos && StartsWithI(a, "env") && ContainsI(a, "kratos")) return true;
    if (!ContainsI(a, kratos ? "kratos" : "atreus")) return false;
    static const char* kOthers[] = {"faye", "atreus", "freya", "mimir", "brok", "sindri", "thor", "odin", "tyr",
                                    "angrboda", "heimdall", "thrud", "durlin", "lunda", "ratatoskr", "kratos"};
    for (const char* o : kOthers)
        if (_stricmp(o, kratos ? "kratos" : "atreus") != 0 && ContainsI(a, o)) return true;
    return false;
}

// GoW 2018 D-184 / D-192 / D-227: a boss fight's scripted cs* sequences are cutscenes, not finishers (csBaldur*, the
// mounted brawl csMMA*, the blizzard's shield moves csMaMo*). GoWR's counterparts: the bosses' own cs* families (names
// by the 2018 pattern cs<Boss>*; to confirm from a log with the boss fights)
bool BossScriptName(const char* a) {
    // (+ GoWR owner 2026-11-28, Atreus as Kratos, B3 - r_atreus00.as: a boss fight's phase moves csPhaseOne.. Four*
    // (csPhaseOneWolfFreeEnter, csPhaseTwoFirstRuneBreak*, ...), the twin Valkyries' beatdown csTwinValkBeatdown_*, the
    // Svartalfheim train fight csSvartTrain_*)
    static const char* kBoss[] = {"csbaldur", "csmma", "csmamo", "csthor", "csheimdall", "csfreya", "csodin", "csgarm",
                                  "cshraezlyr", "csgna", "cssurtr", "csthrud", "csphase", "cstwinvalk", "cssvarttrain"};
    for (const char* b : kBoss)
        if (StartsWithI(a, b)) return true;
    return false;
}

// 2018 ScriptedName, rule by rule: hits stay gameplay (D-233); death (D-233), the narrative moves nar* and the boss
// fights' scripted cs* (D-184 / D-192 / D-227), the buddy boost (D-206), the points of interest poi* (D-207), the troll
// kill - any cs* on a troll and the csRage* grab / beatdown family (D-210), a boss fight's phase moves phase<N>_cs*
// (D-227), anything *cine* (D-184); + GoWR: scenes with another character (PairSceneName)
// GoWR owner 2026-12-09 (fp/scenerules.h): this round's scenes - gowrvr.ini scene_moves 0 = off (read live)
bool SceneMovesOn() {
    static ULONGLONG readAt = 0;
    static bool on = true;
    if (const ULONGLONG t = GetTickCount64(); !readAt || t - readAt > 1000) {
        readAt = t;
        on = config::GetFloat("scene_moves", 1.f) > 0.5f;
    }
    return on;
}
bool ScriptedName(const char* a) {
    // GoWR owner 2026-12-09: the Freyr carry, Thor's jump with Atreus, Atreus' level shots (the R2 HOLD), the realm travel,
    // getting up again (respawn / the companion's revive) - before the hit exception: a hit inside the carry stays the scene.
    // 2026-12-26: the cable cars too (the Svartalfheim train's R1 / R2 fight, the Applecore's cable ferry)
    if (a[0] && SceneMovesOn() && scene::SceneMoveKind(a, PlayerIsKratos())) return true;
    // GoWR owner 2026-11-28 (Atreus as Kratos, B3): Atreus' death is hitDeath (r_atreus00.as has no death*) - a scene, as
    // Kratos' death*, not a hit reaction
    if (a[0] && StartsWithI(a, "hitdeath")) return true;
    if (!a[0] || HitName(a)) return false;
    if (StartsWithI(a, "death") || StartsWithI(a, "nar") || StartsWithI(a, "poi") || StartsWithI(a, "navbuddyboost")) return true;
    if (BossScriptName(a)) return true;
    if (PairSceneName(a)) return true;
    if (StartsWithI(a, "cs") && (ContainsI(a, "troll") || StartsWithI(a, "csrage"))) return true;
    if (StartsWithI(a, "phase")) {
        const char* p = a + 5;
        while (*p >= '0' && *p <= '9') ++p;
        if (p > a + 5 && (p[0] == '_') && (p[1] == 'c' || p[1] == 'C') && (p[2] == 's' || p[2] == 'S')) return true;
    }
    return ContainsI(a, "cine");
}
// 2018 FinisherName (owner 2026-10-18, panel "Finishers Perspective"): the sync kills whose move names start with "cs" -
// not the boss fights' scripted cs* (cutscenes) nor csDef* (parries, ordinary combat). The troll kill is both: third
// person with finisher_third_person, else F3 (D-210). FinisherScene adds the game's own sync-move flag (below)
bool FinisherName(const char* a) { return a[0] && StartsWithI(a, "cs") && !StartsWithI(a, "csdef") && !BossScriptName(a); }
bool TrollKill(const char* a) { return FinisherName(a) && ContainsI(a, "troll"); }

// 2018 HeroInSyncMove (LuaInteract::IsDoingSyncMove: grabs, finishers). GoWR's binding FUN_140c51990: the creature's
// sync bit (+0x663f & 2, IsSyncMaster) or a partner in its sync list (+0x6600 not empty); the creature is the game
// object's +0x198 component of type 2 (FUN_1405e3440). -1 = not readable (finishers then by name alone)
int HeroSyncMove(uint8_t* hero) {
    __try {
        uint8_t* cr = hero ? *(uint8_t**)(hero + 0x198) : nullptr;
        if (!cr || *(int*)(cr + 0x14) != 2) return -1;
        return ((*(uint8_t*)(cr + 0x663f) & 2) != 0 || *(uint8_t**)(cr + 0x6600) != cr + 0x6600) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// D-207: the shop (envVendor*) is third person while it plays
bool ShopName(const char* a) { return a[0] && StartsWithI(a, "envvendor"); }

// ---- GoWR owner 2026-12-07 ("make atreus finisher work based off perspective in vr menu panel, basically decompile and find
// out what animations play after you click R3 next to a enemy, dont guess ... Also do this for kratos cuz i think were just
// guessing there as well. This finisher perspective is suppose to be just for ordinary enemys, not for boss fights like the
// bear, thor, and all the bosses"): the R3 finishers from the heroes' move data, not 2018's "a cs* sync move" guess (which
// never caught Atreus' finishers - the owner's 2026-12-01 00:41 log: navBrutalRunFStartSprint_R3 -> attContextualMeleeShot02,
// "attack started", first person - and counted every cs* sync move: enemy grabs, struggles ...). fp/finisherrules.h
// (tools/re/finishers_gowr.py, docs/FINISHERS.md): STATIC - a branch conditioned on the game's "RageGrab" action (R3 /
// "Hold [InteractButton]") leads through the weapon's run-up and the grab (command 0x39, the target's type tested by
// condition token 0x4001 = *(*(move state + 0x38) + 0x18)) to each enemy's finisher. Ordinary enemy (the full per-weapon
// finisher sets, or no boss health bar when the chain began) = the panel's "Finishers perspective"; a boss (the online
// boss list matched to the types the conditions name: Thor, Odin, Heimdall / Gulltoppr, Garm, the Valkyries, the bear,
// the Berserker Souls, Gryla ... - or a mini-boss type with its boss bar up) = a scripted scene: the cutscene setting.
// gowrvr.ini finisher_r3_table 0 = 2018's cs* rule. Game thread (AnimTick)
r3::Chain g_r3Chain;
int g_r3Kind = 0;  // 0 none, 1 an ordinary enemy's finisher, 2 a boss's (AnimTick)
bool R3TableOn() {
    static ULONGLONG readAt = 0;
    static bool on = true;
    if (const ULONGLONG t = GetTickCount64(); !readAt || t - readAt > 1000) {
        readAt = t;
        on = config::GetFloat("finisher_r3_table", 1.f) > 0.5f;
    }
    return on;
}

bool Cinematic();  // (below: the game's cinematic mode)
char g_anim[96] = "";
std::atomic<bool> g_inShop{false}, g_sceneAnimating{false};  // D-257 / D-252
ULONGLONG g_scriptedSeen = 0, g_finisherSeen = 0, g_shopSeen = 0, g_hitSeen = 0;
std::atomic<ULONGLONG> g_ferrySeen{0};  // the last tick on the cable ferry (scenerules.h kCableFerry; read by vrmap)

// GoWR owner 2026-11-28 ("these things should not be motion controlled (no motion controls on both hands): holding snow
// as atreus no motion controls (R1 THROW, O DROP) F3 / atreus holding books F1"). Atreus' two-hand carries, from the
// game files (r_atreus00.wad move names, STATIC): the book stack navBookCarry (with an "Additive Blend" node), the bucket
// navBucketCarry, the two-hand carry envCarryUnderneathTwoHandIdle / TwoHandCarry - one class (both hands on a carried
// object): F1, both hands from the animation and no swings / attack presses, the body follows the head, turning as
// usual (combat_gowr ClassifyContext reads BothHandsCarryNow). The snowball (mid_cal330_chasmshop.wad, chapter "Doubt
// and Regret": envAtreusSnowBallThrowEnter, the sync action SyncAction_SnowballThrow, the level hooks EnterSnowball /
// SnowballEnterPinSnowballToHand / SnowballReady / ThrowSnowball / DropSnowball; Atreus' hold moves are not named in the
// files): any layer name holding "snowball" (owner, second message: "make the snow animation F1 but no motion controls")
// = F1, both hands from the animation, the body keeps the game's facing, plain buttons - the grip / trigger / O are the
// game's own R1 throw / R2 / O drop (combat_gowr ClassifyContext reads SnowballNow). Read on layer 0 and on the layers
// 1 .. 15 (an additive carry over the walk); every new layer name is logged once
bool BothHandsCarryName(const char* a) {
    return a[0] && (ContainsI(a, "bookcarry") || ContainsI(a, "bucketcarry") || ContainsI(a, "twohandcarry") ||
                    ContainsI(a, "carryunderneathtwohand"));
}
bool SnowballName(const char* a) { return a[0] && ContainsI(a, "snowball"); }
ULONGLONG g_bothCarrySeen = 0, g_snowballSeen = 0;
char g_carryName[96] = "", g_snowName[96] = "";
// the other layers' names this tick (layer ids 1 .. 15: the game's own code asks for layers 0 and 10 by number, others
// by a script's argument - STATIC, every FUN_1403dcfa0 call site); bit 1 = a two-hand carry on a layer, bit 2 = the snowball
int LayerTick(uint8_t* hero, const char* primary) {
    int found = 0;
    if (BothHandsCarryName(primary)) { found |= 1; strcpy_s(g_carryName, primary); }
    if (SnowballName(primary)) { found |= 2; strcpy_s(g_snowName, primary); }
    static std::string seen;
    static int logs = 0;
    for (unsigned id = 1; id <= 15; ++id) {
        char n[96];
        if (!HeroLayerName(hero, id, n, sizeof(n)) || !n[0]) continue;
        if (BothHandsCarryName(n)) { found |= 1; strcpy_s(g_carryName, n); }
        if (SnowballName(n)) { found |= 2; strcpy_s(g_snowName, n); }
        if (logs < 300) {
            std::string k(n);
            k = "|" + std::to_string(id) + ":" + k.substr(0, k.find('#')) + "|";
            if (seen.find(k) == std::string::npos && seen.size() < 60000) {
                seen += k;
                ++logs;
                Log("anim: layer %u '%s' (primary '%s')", id, n, primary);
            }
        }
    }
    return found;
}

void AnimTick(uint8_t* hero) {
    char a[96];
    HeroAnimName(hero, a, sizeof(a));
    const int layers = LayerTick(hero, a);
    {
        const ULONGLONG t = GetTickCount64();
        if (layers & 1) {
            if (!g_bothCarrySeen || t - g_bothCarrySeen > 2000)
                Log("fp: two-hand carry '%s' - both hands from the animation, no swings / attacks (owner 2026-11-28)", g_carryName);
            g_bothCarrySeen = t;
        }
        if (layers & 2) {
            if (!g_snowballSeen || t - g_snowballSeen > 2000)
                Log("fp: holding the snowball ('%s') - F1, both hands from the animation, grip = the game's R1 throw, O = drop "
                    "(owner 2026-11-28)", g_snowName);
            g_snowballSeen = t;
        }
    }
    const int sync = HeroSyncMove(hero);
    {
        static int lastKnown = -2;
        const int known = sync >= 0 ? 1 : 0;
        if (known != lastKnown && (lastKnown == -2 || known))
            Log("fp: Kratos' sync-move flag (the game's IsDoingSyncMove) %s", known ? "read (the finishers: the decoded R3 table "
                                                                                     "fp/finisherrules.h; finisher_r3_table 0 = 2018's cs* rule)"
                                                                                   : "not readable (the finishers: the decoded R3 table)");
        lastKnown = known;
    }
    // 2018 FinisherScene: a finisher while the game has Kratos in a sync move, or the troll kill (not all of its moves
    // are sync moves); by name alone when the flag cannot be read. GoWR owner 2026-11-03 ("I couldn't turn into first
    // person, it was a cutscene"; owner log: csAtreusBear00IntroTackle, a cs* sync move while the game is in its cinematic
    // mode - the finisher rule kept it third person whatever F3 said; the real finishers, csBerserker00Axe_Enter, play with
    // cinematic 0): a cs* move during the game's cinematic mode is a cutscene, not a finisher
    // GoWR owner 2026-12-07: the R3 table (above). An ordinary enemy's finisher follows the panel's Finishers perspective; a
    // boss's is a scripted scene; the 2018 troll / csRage* scene rule (D-210) and the boss cs* prefixes no longer take an
    // ordinary enemy's R3 finisher (owner: the troll / ogre ride "its one of the finishers")
    const bool tableOn = R3TableOn();
    {
        const int was = g_r3Kind;
        g_r3Kind = tableOn ? r3::Step(g_r3Chain, r3::NameHash(a), PlayerIsKratos() ? 1 : 2, BossBarSeenWithin(1500)) : 0;
        if (g_r3Kind != was && g_r3Kind) {
            static int logs = 0;
            if (logs++ < 400)
                Log("fp: R3 finisher '%s' on %s - %s (fp/finisherrules.h%s)", a,
                    g_r3Kind == 2 ? "a boss" : "an ordinary enemy",
                    g_r3Kind == 2 ? "a scripted scene: the cutscene setting" : "the Finishers perspective",
                    g_r3Chain.bossBar ? ", the boss bar was up when R3 began" : "");
        }
    }
    const bool finisher = tableOn ? g_r3Kind == 1 && !Cinematic() : FinisherName(a) && (sync != 0 || TrollKill(a)) && !Cinematic();
    // GoWR owner 2026-12-09 ("the animation when you get down (health drops to zero i think) and someone comes to revive you,
    // make it f3"): downed - the hero's health at 0 (combat_gowr HealthTick, every 100 ms; -1 = not read) - is a scene
    // whatever plays, until the revive gives him health again (DeathReSpawn, a scene by its name, takes it from there).
    // Health exactly 0 appeared in the owner's logs only with a death (3 of 3)
    const float health = CombatHealthFraction();
    const bool downed = SceneMovesOn() && health >= 0.f && health < 0.001f;
    {
        static bool was = false;
        static int logs = 0;
        if (downed != was && logs++ < 60)
            Log("fp: %s (health %.3f, anim '%s')", downed ? "the hero is down (health 0) - a scene until he is up again"
                                                          : "the hero's health is back - the downed scene is over", health, a);
        was = downed;
    }
    {   // this round's scene kinds (fp/scenerules.h), each when it starts
        static int lastKind = 0;
        static int logs = 0;
        const int kind = a[0] && SceneMovesOn() ? scene::SceneMoveKind(a, PlayerIsKratos()) : 0;
        if (kind && kind != lastKind && logs++ < 200)
            Log("fp: %s ('%s') - a scene: the cutscene setting, the plain controller (scene_moves)", scene::KindName(kind), a);
        lastKind = kind;
        if (kind == scene::kCableFerry) g_ferrySeen = GetTickCount64();
    }
    const bool scriptedNow = downed || (tableOn ? (g_r3Kind == 2 || (ScriptedName(a) && g_r3Kind != 1)) : ScriptedName(a));
    if (strcmp(a, g_anim) != 0) {
        static int logs = 0;
        const bool special = HitName(a) || scriptedNow || finisher || ShopName(a);
        if (a[0] && (logs < 3000 || special)) {
            ++logs;
            Log("anim: '%s'%s%s%s%s%s", a, HitName(a) ? " (hit reaction)" : "", scriptedNow ? " (scripted scene)" : "",
                finisher ? " (finisher)" : "", ShopName(a) ? " (shop)" : "", sync == 1 ? " (sync move)" : "");
        }
        strcpy_s(g_anim, a);
    }
    const ULONGLONG now = GetTickCount64();
    // the 2018 lines, each when it starts or after 2 s without it
    if (scriptedNow) {
        if (!g_scriptedSeen || now - g_scriptedSeen > 2000) Log("fp: scripted scene '%s' - treated as a cutscene for F1 / F3", a);
        g_scriptedSeen = now;
    }
    if (finisher) {
        if (config::GetFloat("finisher_third_person", 1.f) > 0.5f && (!g_finisherSeen || now - g_finisherSeen > 2000))
            Log("fp: finisher '%s' - third person while it plays (finisher_third_person)", a);
        g_finisherSeen = now;
    }
    if (ShopName(a)) {
        if (!g_shopSeen || now - g_shopSeen > 2000) Log("fp: at the shop - F1 off while it lasts (D-207)");
        g_shopSeen = now;
    }
    g_inShop = g_shopSeen && now - g_shopSeen < 500;  // D-257: every frame, whatever the F1 / D-207 settings
    if (HitName(a)) g_hitSeen = now;
    CombatTick(hero, a, sync);  // GoW 2018's combat state for the motion controls (combat_gowr)
}
bool Held(ULONGLONG seen, ULONGLONG ms) { return seen && GetTickCount64() - seen < ms; }

// GoWR owner 2026-11-28 ("whenever he transforms during an cutscene or during gameplay to an animal make the camera not
// first person (just the default 3rd person camera)"; "sometimes even during cutscenes he turns into the animal
// transformation and untransforms"): while Atreus is the bear or the wolf, no first person (F1 or F3) - the game's own
// camera, as the mode "off". Every tick, so it follows each change inside one cutscene; first person (as switched) comes
// back once he is himself again. He is an animal when the player record holds the animal's rig (you play it) or the
// animal's rig was drawn within animal_form_hold_ms (default 1500: the form's own skeleton is in the scene - the
// companion bear Kratos fights, a cutscene's bear / wolf - drawbody AtreusAnimalDrawn). gowrvr.ini
// animal_form_third_person: 1 = whoever you play (default; Kratos too, e.g. his fight with the bear), 2 = only while you
// play Atreus or the animal, 0 = off. Returns 0 none, 1 bear, 2 wolf. Game thread
int g_animalForm = 0;
int AnimalFormTick() {
    static ULONGLONG readAt = 0;
    static int setting = 1;
    static unsigned holdMs = 1500;
    const ULONGLONG now = GetTickCount64();
    if (!readAt || now - readAt > 1000) {
        readAt = now;
        setting = (int)config::GetFloat("animal_form_third_person", 1.f);
        holdMs = (unsigned)fminf(fmaxf(config::GetFloat("animal_form_hold_ms", 1500.f), 100.f), 30000.f);
    }
    const int played = g_playerAnimal.load();
    unsigned ago = 0;
    const int drawn = AtreusAnimalDrawn(holdMs, &ago);
    int form = played ? played : drawn;
    const int who = g_playerChar.load();
    if (setting <= 0 || (setting == 2 && !played && who != 2 && who != 3)) form = 0;
    if (form != g_animalForm) {
        static int logs = 0;
        if (logs++ < 200) {
            if (form)
                Log("fp: Atreus is the %s now (%s) - the game's own camera (third person) while he is one "
                    "(animal_form_third_person %d)", form == 1 ? "bear" : "wolf",
                    played ? "you play it" : who == 1 ? "drawn - you play Kratos" : "its rig is drawn", setting);
            else
                Log("fp: Atreus is himself again (the %s not drawn for %u ms) - first person as switched (F1 %s, F3 %s)",
                    g_animalForm == 1 ? "bear" : "wolf", holdMs, g_enF1.load() ? "on" : "off", g_enF3.load() ? "on" : "off");
        }
        g_animalForm = form;
    }
    return form;
}

bool Cinematic() {  // Lua IsInCinematicMode -> FUN_1403f64b0
    using PFN_Bool = bool(__fastcall*)();
    __try { return ((PFN_Bool)(((uint8_t*)GameVa(0x1403f64b0))))(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

float Dt() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    float dt = g_lastT.QuadPart ? (float)((double)(t.QuadPart - g_lastT.QuadPart) / (double)f.QuadPart) : 0.f;
    g_lastT = t;
    return dt > 0.2f ? 0.2f : dt;
}

// ---- turning (input/turning.cpp + mutate.cpp CamSync, GoW 2018 owner 2026-10-17) -------------------------------------
bool SnapMode() { return config::GetFloat("turn_snap", 0.f) > 0.5f; }
float SnapStep() { return fminf(fmaxf(config::GetFloat("snap_turn_degrees", 45.f), 5.f), 180.f) * 0.0174533f; }
float TurnSpeed() { return fminf(fmaxf(config::GetFloat("turn_speed", 1.f), 0.05f), 1.f); }

double Seconds() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}
float StickFor(float errDeg, float sign) {
    const float a = fabsf(errDeg);
    if (sign == 0.f || a <= g_cs.dead) return 0.f;
    const float m = fminf((a - g_cs.dead) / g_cs.full, 1.f);
    return sign * (errDeg > 0.f ? 1.f : -1.f) * (g_cs.minStick + (1.f - g_cs.minStick) * m);
}
// GoW 2018 mutate.cpp CamSyncYaw: the yaw the first-person view is built on this frame (gameplay F1). In F1 the VIEW turns
// only with the headset and the player's own right stick - God of War's camera swings behind Kratos on its own, and a view
// following it turned the world around the player (owner 2018: "turning is broken"). The game camera still decides where
// throws and shots go, so a virtual right stick steers it toward where the head looks: while aiming (any device, D-245)
// yaw and pitch; otherwise only with gowrvr.ini camsync=1 (right-stick flicks switch lock-on targets). Stick law
// (proportional, full stick camsync_full_deg off, no fighting the player's own stick) plus a spin detector (the camera
// runs away while the physical head is still -> pause) and a stuck detector (the camera does not answer: a scripted
// camera -> pause). The stick directions are learned from the player's own stick use. camYaw / camPitch = the game
// camera's, gameYaw = Kratos' root (the game's facing), rx / ry = the physical right stick
float ViewYawStep(float camYaw, float camPitch, float gameYaw, float rx, float ry, bool aiming, float dt) {
    (void)dt;
    if (!g_cs.loaded) {
        g_cs.loaded = true;
        g_cs.signY = config::GetFloat("camsync_sign_y", 1.f) >= 0.f ? 1.f : -1.f;
        g_cs.camSyncOn = config::GetFloat("camsync", 0.f) > 0.5f;
        g_cs.full = fmaxf(config::GetFloat("camsync_full_deg", 8.f), 1.f);
        g_cs.minStick = config::GetFloat("camsync_min", 0.18f);
        g_cs.dead = config::GetFloat("camsync_dead_deg", 1.f);
    }
    if (g_camSign == 0.f) g_camSign = config::GetFloat("camsync_sign", 0.f);
    const float hmdYaw = stereo::HeadcamHeadYaw(), hmdPitch = stereo::HeadcamHeadPitch();
    const double now = Seconds();
    const float dts = (float)fmin(fmax(now - g_cs.lastT, 0.001), 0.1);
    g_cs.lastT = now;
    if (!g_viewYawValid) {
        g_viewYaw = camYaw;
        g_lastCamYaw = camYaw;
        g_cs.pitchPrev = camPitch;
        g_cs.hmdPrev = hmdYaw;
        g_viewYawValid = true;
        g_alignLeft = 0.f;
        g_cs.spin = g_cs.stuck = g_cs.badY = 0.f;
        input::SetCameraSteer(false, 0.f, 0.f);
        return camYaw;
    }
    const float d = Wrap(camYaw - g_lastCamYaw), dp = camPitch - g_cs.pitchPrev;
    g_lastCamYaw = camYaw;
    g_cs.pitchPrev = camPitch;
    const float hmdRate = fabsf(Wrap(hmdYaw - g_cs.hmdPrev)) / dts * 57.2958f;  // deg/s of the physical head
    // GoW 2018 D-316 (v0.3.0, diagnostic; a Quest 3 / Virtual Desktop player with smooth turning: "Kratos' body sometimes
    // fails to follow the VR rotation and glitches; the interaction icon doesn't appear because his body isn't facing the
    // interaction"): a head yaw jump of > 25 deg in one frame is a tracking glitch / runtime recenter, not a head turn
    {
        const float hj = Wrap(hmdYaw - g_cs.hmdPrev) * 57.2958f;
        static int logs = 0;
        if (fabsf(hj) > 25.f && logs++ < 40)
            Log("facing: HEAD YAW JUMP %.0f deg in one frame (%.1f -> %.1f deg, pitch %.0f, frame %.1f ms) - tracking glitch / "
                "recenter? (D-316)", hj, g_cs.hmdPrev * 57.2958f, hmdYaw * 57.2958f, hmdPitch * 57.2958f, dts * 1000.f);
    }
    g_cs.hmdPrev = hmdYaw;
    const bool snap = SnapMode();
    // D-316: smooth turning - the right stick pushed but the game camera (which the view and the body follow) does not
    // turn: the turn never reaches the game (pad merge, focus, a scripted camera, lock-on)
    {
        static float pushedFor = 0.f, turnedDeg = 0.f;
        static int logs = 0;
        if (!snap && fabsf(rx) > 0.5f) {
            pushedFor += dts;
            turnedDeg += fabsf(d) * 57.2958f;
            if (pushedFor >= 0.5f) {
                if (turnedDeg < 3.f && logs++ < 40) {
                    const vr::InputSnapshot fin = vr::XrInput();
                    Log("facing: right stick pushed %.2f for 0.5 s but the game camera turned only %.1f deg - the turn does not "
                        "reach the game (focused %d, body-locked %d, cinematic %d, boat %d, turn_speed %.2f) (D-316)", rx,
                        turnedDeg, (int)fin.focused, (int)ContextBodyLocked(), (int)InCinematic(), (int)InBoat(),
                        config::GetFloat("turn_speed", 1.f));
                }
                pushedFor = 0.f;
                turnedDeg = 0.f;
            }
        } else {
            pushedFor = 0.f;
            turnedDeg = 0.f;
        }
    }
    const float csSign = g_camSign != 0.f ? g_camSign : -1.f;  // (God of War: stick right turns right = yaw down)
    // snap turning (the VR settings panel): a push turns the view's own yaw at once - and the drawn body with it - the way
    // the stick turns the camera in smooth turning (camsync_sign); the game camera follows in the background (below)
    if (snap) {
        if (fabsf(rx) < 0.35f) g_snapArmed = true;
        if (g_snapArmed && fabsf(rx) > 0.7f) {
            g_snapArmed = false;
            const float dy = csSign * (rx > 0.f ? 1.f : -1.f) * SnapStep();
            g_viewYaw = Wrap(g_viewYaw + dy);
            g_bodySnap += dy;
            g_alignLeft += dy;
            g_cs.alignSinceS = now;
            g_alignStuck = 0.f;
            static int snapLogs = 0;
            if (snapLogs++ < 5)
                Log("turning: snap %+d x %.0f deg (view and body turned %.0f deg)", rx > 0.f ? 1 : -1, SnapStep() * 57.2958f,
                    dy * 57.2958f);
        }
    }
    // D-255 (owner 2018: "approaching a rope that goes down a wall facing away from me, Kratos flips his whole body to face
    // the wall, but the view does not flip"): during a body-locked traversal move (nav*: ropes, ladders, climbing, chains -
    // not the boat) every turn the game gives Kratos' body turns the view with it. gowrvr.ini climb_view_follows 0 = off
    bool traversal = false;  // (also: no camera-cut following meanwhile - the body turn is the view's turn)
    {
        static const bool followOn = config::GetFloat("climb_view_follows", 1.f) > 0.5f;
        static bool haveGy = false;
        static float lastGy = 0.f, turned = 0.f;
        // D-278 (owner 2018: "make chest opening animations like the F1 boat or climbing scenes"): chest moves count too. The
        // GoWR names (r_heroa00.wad): CommonChest, LockedChest, LegendaryChest, Coffin; not the shop
        // GoWR owner 2026-11-03 (the crack squeeze: "don't move my head to where Kratos is looking, but keep the motion
        // controls off"): he turns sideways into the crack - the view stays where the player looks (arms still animated)
        // (GoWR owner 2026-11-28, rides: not on a mount - the player steers it where he looks, as when walking; the view
        // following the mount's turns would keep turning it while he looks to one side)
        if (followOn && ContextBodyLocked() && !InBoat() && !RideMount()) {
            const char* an = FpAnimName();
            traversal = (_strnicmp(an, "nav", 3) == 0 && !ContainsI(an, "cracksqueeze")) ||
                        (_strnicmp(an, "envVendor", 9) != 0 && (ContainsI(an, "chest") || ContainsI(an, "coffin") || ContainsI(an, "container")));
        }
        if (traversal) {
            if (haveGy) {
                const float dg = Wrap(gameYaw - lastGy);
                if (fabsf(dg) < 0.6f) {  // a turn over frames (not a teleport / respawn)
                    g_viewYaw = Wrap(g_viewYaw + dg);
                    turned += dg;
                }
            }
            lastGy = gameYaw;
            haveGy = true;
        } else {
            if (haveGy && fabsf(turned) > 0.5f) {
                static int logs = 0;
                if (logs++ < 20) Log("camsync: the view turned with Kratos' body in a climb / rope / chest move (%.0f deg) (D-255 / D-278)", turned * 57.2958f);
            }
            haveGy = false;
            turned = 0.f;
        }
    }
    {   // D-251 (owner 2018: after a quick get-off from a rope "no button prompts to get on again, I can't jump over edges"):
        // when a body-locked context ends the game camera catches up with the view in the background (the snap catch-up)
        static bool wasLocked = false;
        const bool locked = ContextBodyLocked();
        if (wasLocked && !locked) {
            const float off = Wrap(g_viewYaw + hmdYaw - camYaw);
            if (fabsf(off) > 0.44f) {  // 25 deg
                g_alignLeft = off;
                g_cs.alignSinceS = now;
                g_alignStuck = 0.f;
                static int realigns = 0;
                if (realigns++ < 20)
                    Log("camsync: body-locked move over - the game camera turned back toward the view (%.0f deg) (D-251)",
                        off * 57.2958f);
            }
        }
        wasLocked = locked;
    }
    const float sx = snap ? 0.f : rx;
    g_cs.stickHeld = g_cs.stickHeld ? (fabsf(sx) > 0.05f || fabsf(ry) > 0.05f) : (fabsf(sx) > 0.15f || fabsf(ry) > 0.15f);
    // D-245: a physical pad's right stick or the mouse turning the camera is the player turning too (the view follows; no
    // steering against it)
    const bool extLook = input::ExternalLookActive();
    if (g_cs.stickHeld || extLook || fabsf(d) > 0.35f) {  // the player turns (or a quick turn / cut): the view turns with it
        if (fabsf(sx) > 0.05f || extLook || (fabsf(d) > 0.35f && !traversal)) g_viewYaw = Wrap(g_viewYaw + d);
        {   // D-316: which kind of follow moved the view (a camera jump without the player's stick = a cut / game turn)
            static int logs = 0;
            if (fabsf(d) > 0.35f && logs++ < 60)
                Log("facing: game camera jumped %.0f deg in one frame - the view %s (right stick %.2f, external look %d, "
                    "traversal %d) (D-316)", d * 57.2958f,
                    fabsf(sx) > 0.05f || extLook || !traversal ? "turned with it" : "did NOT turn with it", sx, (int)extLook,
                    (int)traversal);
        }
        if (fabsf(sx) > 0.5f && fabsf(d) < 0.35f && fabsf(d) > 1e-4f) {
            g_learn += d * (sx > 0.f ? 1.f : -1.f);
            if (fabsf(g_learn) > 0.6f) {
                const float sg = g_learn > 0.f ? 1.f : -1.f;
                if (sg != g_camSign) {
                    g_camSign = sg;
                    config::SetFloat("camsync_sign", sg);
                    Log("camsync: learned stick direction %+.0f (right stick +X %s the camera yaw)", sg,
                        sg > 0.f ? "increases" : "decreases");
                }
                g_learn = 0.f;
            }
        }
        if (fabsf(ry) > 0.5f && fabsf(sx) < 0.3f && fabsf(dp) < 0.2f) {
            g_cs.learnY += dp * (ry > 0.f ? 1.f : -1.f);
            if (fabsf(g_cs.learnY) > 0.25f) {
                const float sg = g_cs.learnY > 0.f ? 1.f : -1.f;
                if (sg != g_cs.signY) {
                    g_cs.signY = sg;
                    config::SetFloat("camsync_sign_y", sg);
                    Log("camsync: learned pitch stick direction %+.0f", sg);
                }
                g_cs.learnY = 0.f;
            }
        }
        g_cs.spin = g_cs.stuck = g_cs.badY = 0.f;
        input::SetCameraSteer(false, 0.f, 0.f);
        return g_viewYaw;
    }
    // the snap's camera catch-up: what the camera turned this frame comes off; done when it got there, after 3 s, or when
    // the camera does not answer (lock-on, a scripted camera: steering there would switch lock-on targets)
    if (g_alignLeft != 0.f) {
        const float before = g_alignLeft;
        g_alignLeft -= d;
        const float camRateA = fabsf(d) / dts * 57.2958f;
        g_alignStuck = camRateA < 5.f ? g_alignStuck + dts : 0.f;
        if (before * g_alignLeft <= 0.f || fabsf(g_alignLeft) < 0.03f || now - g_cs.alignSinceS > 3.0 || g_alignStuck > 0.3f) {
            if (++g_cs.aligns <= 5 || g_cs.aligns % 50 == 0)
                Log("camsync: snap catch-up %s (%.0f deg left, %llu)",
                    g_alignStuck > 0.3f ? "stopped - the camera does not answer" : "done", g_alignLeft * 57.2958f,
                    (unsigned long long)g_cs.aligns);
            g_alignLeft = 0.f;
        }
    }
    if (g_alignLeft != 0.f && !aiming && now >= g_cs.pauseUntil) {
        g_cs.prevErr = Wrap(g_viewYaw + hmdYaw - camYaw) * 57.2958f;
        const float x = StickFor(g_alignLeft * 57.2958f, csSign);
        input::SetCameraSteer(x != 0.f, x, 0.f);
        return g_viewYaw;
    }
    const bool steerYaw = aiming || g_cs.camSyncOn;
    float err = Wrap(g_viewYaw + hmdYaw - camYaw) * 57.2958f;  // the head's world yaw vs the game camera
    // a snap's catch-up still running: the far side of 180 deg is the way the snap went, not the shorter-looking one
    if (g_alignLeft != 0.f && fabsf(err) > 90.f && err * g_alignLeft < 0.f) err += g_alignLeft > 0.f ? 360.f : -360.f;
    const float errY = (hmdPitch - camPitch) * 57.2958f;  // head pitch vs the game camera's
    if (!steerYaw || now < g_cs.pauseUntil) {
        g_cs.spin = g_cs.stuck = g_cs.badY = 0.f;
        g_cs.prevErr = err;
        g_cs.prevErrY = errY;
        input::SetCameraSteer(false, 0.f, 0.f);
        return g_viewYaw;
    }
    float x = StickFor(err, g_camSign);
    float y = aiming ? StickFor(errY, g_cs.signY) : 0.f;
    const float camRate = fabsf(d) / dts * 57.2958f;
    // spin detector: the camera keeps turning, the physical head is still and the error does not close
    if (fabsf(x) > 0.5f && camRate > 30.f && hmdRate < 35.f && fabsf(err) >= fabsf(g_cs.prevErr) - 0.1f) g_cs.spin += dts;
    else g_cs.spin = 0.f;
    // stuck detector: steering hard, the camera does not answer (scripted camera, lock-on)
    if (fabsf(x) > 0.8f && fabsf(err) > 30.f && camRate < 5.f) g_cs.stuck += dts;
    else g_cs.stuck = 0.f;
    if (g_cs.spin > 0.25f || g_cs.stuck > 1.f) {
        ++g_cs.trips;
        g_cs.pauseUntil = now + (g_cs.spin > 0.25f ? 0.5 : 2.0);
        if (g_cs.trips <= 20 || g_cs.trips % 100 == 0)
            Log("camsync: %s (error %.0f deg, camera %.0f deg/s, head %.0f deg/s) -> steering paused (%llu)",
                g_cs.spin > 0.25f ? "camera runs away" : "camera does not answer", err, camRate, hmdRate,
                (unsigned long long)g_cs.trips);
        g_cs.spin = g_cs.stuck = 0.f;
        x = y = 0.f;
    }
    // pitch: the stick direction is only learned from the player's own stick; a pitch error that grows while steering
    // means the direction is inverted in the game's settings -> flip it
    if (fabsf(y) > 0.5f && fabsf(errY) > 8.f && fabsf(errY) > fabsf(g_cs.prevErrY) + 0.05f) g_cs.badY += dts;
    else g_cs.badY = 0.f;
    if (g_cs.badY > 0.3f) {
        g_cs.signY = -g_cs.signY;
        config::SetFloat("camsync_sign_y", g_cs.signY);
        Log("camsync: pitch error grows while steering -> pitch stick direction flipped to %+.0f", g_cs.signY);
        g_cs.badY = 0.f;
        y = 0.f;
    }
    g_cs.prevErr = err;
    g_cs.prevErrY = errY;
    static uint64_t steered = 0;
    if (++steered % 90 == 1)  // live evidence for tuning (how fast the game's camera answers the stick)
        Log("camsync: %s err %.1f deg pitchErr %.1f deg stick(%.2f %.2f) camera %.0f deg/s sign(%+.0f %+.0f) (%llu frames)",
            aiming ? "aim" : "always", err, errY, x, y, camRate, g_camSign, g_cs.signY, (unsigned long long)steered);
    input::SetCameraSteer(x != 0.f || y != 0.f, x, y);
    return g_viewYaw;
}

// ---- the drawn body's facing (fp/body.cpp BodyFollowYaw) -----------------------------------------------------------
float BodyFollow(float viewYaw, float gameYaw, float stanceTwist, float rx, float dt) {
    if (!g_bodyValid) { g_bodyYaw = gameYaw; g_bodyValid = true; g_stance = 0.f; }
    if (g_bodySnap != 0.f) { g_bodyYaw = Wrap(g_bodyYaw + g_bodySnap); g_bodySnap = 0.f; }
    static const bool stanceOn = config::GetFloat("body_stance_twist", 1.f) > 0.5f;
    float st = stanceOn ? fmaxf(-1.2f, fminf(1.2f, stanceTwist)) * 0.85f : 0.f;
    g_stance += Wrap(st - g_stance) * (1.f - expf(-dt / 0.4f));
    static const float dead = config::GetFloat("body_follow_deadband_deg", 2.f) * 0.0174533f;
    static const float tau = fmaxf(config::GetFloat("body_follow_tau", 0.10f), 0.01f);
    const float target = Wrap(viewYaw - g_stance);
    const float t = fabsf(rx) > 0.2f ? 0.03f : tau;
    const float diff = Wrap(target - g_bodyYaw);
    if (fabsf(diff) > dead) {
        const float e = diff - (diff > 0.f ? dead : -dead);
        float step = e * (1.f - expf(-dt / t));
        const float maxStep = 12.f * dt;  // ~690 deg/s
        step = fmaxf(-maxStep, fminf(maxStep, step));
        g_bodyYaw = Wrap(g_bodyYaw + step);
    }
    static uint64_t frames = 0;
    if (++frames % 1800 == 1)
    {
        const vr::InputSnapshot in = vr::XrInput();
        const float lx = in.focused ? in.hand[0].stick[0] : 0.f, ly = in.focused ? in.hand[0].stick[1] : 0.f;
        Log("fp: body follows the head: body %.1f deg, view %.1f deg, game %.1f deg, walking %d aiming %d (deadband %.1f, "
            "tau %.2f s), stance twist %.1f deg", g_bodyYaw * 57.2958f, viewYaw * 57.2958f, gameYaw * 57.2958f,
            lx * lx + ly * ly > 0.04f ? 1 : 0, input::Aiming() ? 1 : 0, dead * 57.2958f, tau, g_stance * 57.2958f);
    }
    return g_bodyYaw;
}

// GoW 2018 D-316 (v0.3.0, diagnostic only, no behaviour change): a Quest 3 / Virtual Desktop player with smooth turning
// reports Kratos' body sometimes not following the headset's turn (glitching) and interaction icons missing because his
// body does not face the interaction. Logged every gameplay-F1 frame (FpTick):
//  - "facing:" every 2 s (the first 400 lines, then every 10 s): head / view / game camera / game facing / drawn body
//    yaws and their differences, the follow state, sticks, turning mode, frame time;
//  - "facing: body lags": the drawn body > 30 deg from the view for > 0.4 s while it should follow (start + end);
//  - "facing: follow flickers": the body-follow switched on / off >= 6 times in 2 s (and why);
//  - "facing: standing, game facing": standing still with the game's Kratos > 50 deg from the view for > 1.5 s (the
//    game's own facing / camera decide interaction prompts; the mod turns only the drawn body);
//  - "facing: frame hitch" (> 100 ms).
// GoWR: view = the look yaw (view yaw + head yaw, as BodyFollow's target), game facing = Kratos' root yaw, walking = the
// player's left stick (2018: its drawn-hero motion flag)
void FacingDiag(float hmdYaw, float stickYaw, float viewYaw, float camYaw, float gameYaw, float drawnYaw, bool active,
                bool aiming, const vr::InputSnapshot& in) {
    static double lastT = 0.0;
    const double now = Seconds();
    const float dt = lastT > 0.0 ? (float)(now - lastT) : 0.f;
    lastT = now;
    const float D = 57.2958f;
    const float bodyOff = Wrap(drawnYaw - viewYaw) * D, gameOff = Wrap(gameYaw - viewYaw) * D, camOff = Wrap(camYaw - viewYaw) * D;
    const bool locked = ContextBodyLocked();
    const vr::HandState& L = in.hand[0];
    const vr::HandState& R = in.hand[1];
    const bool walking = in.focused && L.active && L.stick[0] * L.stick[0] + L.stick[1] * L.stick[1] > 0.04f;
    const char* an = FpAnimName();
    auto state = [&](char* b, size_t n) {
        sprintf_s(b, n,
                  "head %.0f, view %.0f (stick yaw %.0f), game camera %.0f (%+.0f), game facing %.0f (%+.0f), drawn body %.0f "
                  "(%+.0f) | follow %d, body-locked %d, walking %d, aiming %d, boat %d, cinematic %d | turning %s speed %.2f, "
                  "right stick %.2f %.2f (held %d), left stick %.2f %.2f, focused %d, steering pause %d, snap catch-up %.0f | "
                  "anim %s",
                  hmdYaw * D, viewYaw * D, stickYaw * D, camYaw * D, camOff, gameYaw * D, gameOff, drawnYaw * D, bodyOff,
                  (int)active, (int)locked, (int)walking, (int)aiming, (int)InBoat(), (int)InCinematic(),
                  SnapMode() ? "snap" : "smooth", config::GetFloat("turn_speed", 1.f), R.stick[0], R.stick[1],
                  (int)g_cs.stickHeld, L.stick[0], L.stick[1], (int)in.focused, (int)(now < g_cs.pauseUntil),
                  g_alignLeft * D, an && an[0] ? an : "-");
    };
    char b[700];
    {   // periodic
        static double at = 0.0;
        static int lines = 0;
        if (now - at >= (lines < 400 ? 2.0 : 10.0)) {
            at = now;
            ++lines;
            state(b, sizeof(b));
            Log("facing: %s (D-316)", b);
        }
    }
    {   // frame hitch
        static int logs = 0;
        if (dt > 0.1f && dt < 5.f && logs++ < 40) Log("facing: frame hitch %.0f ms in gameplay F1 (D-316)", dt * 1000.f);
    }
    {   // body lags the head while it should follow
        static double since = 0.0;
        static bool lagging = false;
        static float maxOff = 0.f;
        static int logs = 0;
        if (active && fabsf(bodyOff) > 30.f) {
            if (since == 0.0) since = now;
            maxOff = fmaxf(maxOff, fabsf(bodyOff));
            if (!lagging && now - since > 0.4) {
                lagging = true;
                if (logs++ < 60) { state(b, sizeof(b)); Log("facing: body lags the head %.0f deg for 0.4 s: %s (D-316)", bodyOff, b); }
            }
        } else {
            if (lagging && logs < 120) {
                ++logs;
                Log("facing: body caught up after %.1f s (worst %.0f deg; now follow %d, drawn %+.0f) (D-316)", now - since, maxOff,
                    (int)active, bodyOff);
            }
            since = 0.0;
            lagging = false;
            maxOff = 0.f;
        }
    }
    {   // follow switching on / off quickly
        static bool prev = false;
        static int flips = 0, logs = 0;
        static double winT = 0.0;
        if (active != prev) {
            prev = active;
            if (now - winT > 2.0) { winT = now; flips = 0; }
            if (++flips == 6 && logs++ < 30) {
                state(b, sizeof(b));
                Log("facing: body follow flickers on / off (6 times in %.1f s) - body-locked context changing? %s (D-316)", now - winT, b);
            }
        }
    }
    {   // standing still, the game's Kratos facing away from the view (interaction prompts)
        static double since = 0.0;
        static bool logged = false;
        static int logs = 0;
        if (!walking && !locked && fabsf(gameOff) > 50.f) {
            if (since == 0.0) since = now;
            if (!logged && now - since > 1.5) {
                logged = true;
                if (logs++ < 40) {
                    state(b, sizeof(b));
                    Log("facing: standing, game facing %+.0f deg / game camera %+.0f deg from the view for 1.5 s - the game's "
                        "prompts use its own facing / camera: %s (D-316)", gameOff, camOff, b);
                }
            }
        } else {
            since = 0.0;
            logged = false;
        }
    }
}

// GoWR owner: "sometimes when I lower my head it [the body] disappears". Once a look-down (the head 40 deg or more below
// level for 0.5 s; at most every 10 s) the log gets what decides it: whether the game still draws Kratos (his render
// pose copies since the look-down began - none = the game hid / culled him), where the head camera is against his head
// joint and root (inside the body?), and the drawn body's facing against the head's.
// Kratos' object +0x1e8 bit 0x10000000: set by the skinned draw submission when it drew him (flat camera test
// 2026-10-20: cleared once the camera had him behind it) - 1 drawn, 0 not drawn, -1 unreadable
int HeroDrawnBit(uint8_t* hero) {
    __try { return hero ? ((*(uint32_t*)(hero + 0x1e8) & 0x10000000u) ? 1 : 0) : -1; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void LookDownLog(const Mat4& base, const HeroJoints* s, float bodyYaw, float viewYaw, const Mat4& root, uint8_t* hero) {
    static ULONGLONG since = 0, last = 0;
    static uint64_t copies0 = 0;
    const float pitch = stereo::HeadcamHeadPitch();
    const ULONGLONG now = GetTickCount64();
    if (pitch > -0.698f) { since = 0; return; }
    const BodyDrawState bs = CurrentBodyState();
    if (!since) { since = now; copies0 = bs.heroCopies; return; }
    if (now - since < 500 || now - last < 10000) return;
    last = now;
    Mat4 e0, e1, head;
    float tx = 0.f, ty = 0.f;
    if (!s || !stereo::HeadcamEye(0, &e0, &tx, &ty) || !stereo::HeadcamEye(1, &e1, &tx, &ty) || !JointWorld(*s, s->head, &head))
        return;
    const V3 cam = XformPoint((Pos(e0) + Pos(e1)) * 0.5f, base);
    const V3 h = Pos(head), r = Pos(root);
    const float secs = (float)(now - since) / 1000.f;
    Log("fp: looking down %.0f deg for %.1f s: Kratos posed %llu times since (%.0f a second), the game's drawn flag %d | head "
        "camera %.2f m from his "
        "head joint, %.2f m above his root, %.2f m from it across | body %.1f deg, head %.1f deg (apart %.1f) | head "
        "camera moved %.2f m from the re-center point | the game's near plane %.3f m", -pitch * 57.2958f, secs,
        (unsigned long long)(bs.heroCopies - copies0), (float)(bs.heroCopies - copies0) / secs, HeroDrawnBit(hero), Len(cam - h),
        cam.y - r.y,
        sqrtf((cam.x - r.x) * (cam.x - r.x) + (cam.z - r.z) * (cam.z - r.z)), bodyYaw * 57.2958f, viewYaw * 57.2958f,
        Wrap(bodyYaw - viewYaw) * 57.2958f, Len((Pos(e0) + Pos(e1)) * 0.5f), stereo::RvGameNear());
}

// ---- hands ----------------------------------------------------------------------------------------------------------
const float kPitchDefault[4] = {0.f, 25.f, 30.f, 0.f};  // hand_pitch_* by controller kind (below)
// controller kind for the hand offsets: 0 other, 1 Quest / Rift (Touch), 2 PSVR2 (reports the Touch profile on SteamVR),
// 3 Index
int ControllerKind(const vr::InputSnapshot& in, int h) {
    const char* p = in.profile[h][0] ? in.profile[h] : in.profile[1 - h];
    if (strstr(p, "index_controller")) return 3;
    if (strstr(p, "touch_controller")) return strstr(vr::XrSystemName(), "playstation") ? 2 : 1;
    return 0;
}

// The hand frame (drawplan.h) of a controller's grip pose (world). OpenXR grip: -Z = the fist's tube (little finger ->
// thumb), +X = the palm normal (out of the left palm, into the right one), so wrist -> knuckles = -Y and index -> little
// = +Z. Per controller kind gowrvr.ini hand_pitch_* (deg, about the grip's X; playbook 17.3 revision 32, the owner's rule
// in every port: the pitch is the only wrist adjustment - no hand_yaw_* / hand_roll_*) and the wrist joint hand_wrist_back (m behind the grip along the hand) / hand_wrist_in (m toward the back of the hand).
Mat4 HandFromGrip(const Mat4& grip, int h, int kind, float handScale) {
    static const char* kNames[4] = {"other", "quest", "psvr2", "index"};
    // GoW 2018 arms.cpp per headset family (owner 2018: "PSVR2 hand bent like Count Dooku's hilt"; GoWR owner 2026-10-22:
    // "the psvr2 controllers have the Count Dooku offset - look at gow 2018"): 2018 pitched the grip about its X axis by
    // -wristpitch (default 35 / Quest 25; the 2018 owner's gowvr.ini: psvr2 30). GoWR owner 2026-10-23 on -30: "no, make it
    // the other way (reverse) - like 30": psvr2 +30, quest +25 by default (2018's own numbers)
    char key[48];
    sprintf_s(key, "hand_pitch_%s", kNames[kind]);
    const float pitch = config::GetFloat(key, kPitchDefault[kind & 3]) * 0.0174533f;
    const Mat4 adj = AxisAngle({1, 0, 0}, pitch);
    // GoWR owner 2026-11-28 ("the atreus arms theyre both wrong, i had to rotate both controllers left and up 90 degrees",
    // "both left and up 90 degrees"): as Atreus the controller's grip was first turned left about its up axis (+Y) by
    // atreus_grip_yaw, then up about its new right axis (+X) by atreus_grip_pitch (deg; OpenXR grip: -Z forward, +Y up, +X
    // right). GoWR owner 2026-11-29 ("his both hands need to be turned 90 degrees to the right and then 90 degrees
    // forward"): the cause found - his runtime inverse-bind table is identity (the 00:50 log's "hand bind" lines: wrist
    // 358 at 0 0 0), so the hand frame was built from nothing; drawbody_gowr now takes his rig file's bind pose
    // (RigFileInvBind, fp/rigbinds.h), with which his hands map as Kratos' do. So the turn defaults to 0 / 0 (as Kratos);
    // the keys stay for a hand-made adjustment
    Mat4 grip0 = grip;
    if (!PlayerIsKratos()) {
        static const float ay = config::GetFloat("atreus_grip_yaw", 0.f) * 0.0174533f,
                           ap = config::GetFloat("atreus_grip_pitch", 0.f) * 0.0174533f;
        grip0 = Mul(AxisAngle({1, 0, 0}, ap), Mul(AxisAngle({0, 1, 0}, ay), grip));
        static bool told = false;
        if (!told) {
            told = true;
            Log("arms: Atreus - the controllers' grips turned %.0f deg left, then %.0f deg up (atreus_grip_yaw / _pitch)",
                ay * 57.2958f, ap * 57.2958f);
        }
    }
    const Mat4 g = Mul(adj, grip0);
    const V3 f = Row(g, 1) * -1.f, l = Row(g, 2);
    Mat4 H = HandFrame(f, l, h == 1, Pos(grip));
    static const float back = config::GetFloat("hand_wrist_back", 0.07f), in = config::GetFloat("hand_wrist_in", 0.02f);
    // GoWR owner 2026-11-28 (Atreus playable): the wrist sits as far behind the grip as THIS character's hand is long
    // (the offsets were set on Kratos' hand; Atreus' palm is 0.77 of his)
    SetPos(H, Pos(grip) - Row(H, 2) * (back * handScale) - Row(H, 1) * (in * handScale));
    return H;
}

// GoW 2018's finger curl, 1:1 (fp/arms.cpp; GoWR owner: "look at how finger curling is done in GoW 2018 and do it the
// same way"): three inputs per hand - grip (middle / ring / little), trigger (index), thumb - 0 open .. 1 fist.
//  - the grip from the squeeze (full at grip_fist_full 0.35), the index from the trigger;
//  - finger sensing (PSVR2 touch sensors, Index capacitive grip): fingers RESTING on the grip already read a full fist
//    (their mean curl / 0.7), the index its own curl; a sensing dropout keeps the last reading 0.4 s (D-038);
//  - D-240: no finger sensing on either hand, Y held = both fists (0.99);
//  - the index closes with the grip (no pointing hand), the thumb = max(grip, 0.6 x index);
//  - the axe in the right hand = a closed fist (owner preferred), the Blades = both fists (D-044);
//  - at most 12 curl units a second (a fist in ~80 ms): no single-frame snaps (D-038)
void FingerCurls(const vr::InputSnapshot& in, float curl[2][5]) {
    static const float gripFull = fmaxf(config::GetFloat("grip_fist_full", 0.35f), 0.1f);
    static const bool fistOnY = config::GetFloat("fist_on_y", 1.f) > 0.5f;
    static float heldCurl[2][5] = {};
    static ULONGLONG heldAt[2] = {0, 0};
    static float shown[2][3] = {};
    static ULONGLONG last[2] = {0, 0};
    const ULONGLONG nowMs = GetTickCount64();
    for (int h = 0; h < 2; ++h) {
        const vr::HandState& hs = in.hand[h];
        float c[3];
        c[0] = fminf(fmaxf((hs.squeeze - 0.05f) / (gripFull - 0.05f), 0.f), 1.f);
        c[1] = fminf(fmaxf((hs.trigger - 0.05f) / 0.9f, 0.f), 1.f);
        const float* fc = nullptr;
        if (hs.fingersValid) {
            memcpy(heldCurl[h], hs.fingerCurl, sizeof(heldCurl[h]));
            heldAt[h] = nowMs;
            fc = hs.fingerCurl;
        } else if (heldAt[h] && nowMs - heldAt[h] < 400) {
            fc = heldCurl[h];
        }
        if (fc) {
            const float grip = (fc[2] + fc[3] + fc[4]) / 3.f;
            c[0] = fmaxf(c[0], fminf(grip / 0.7f, 1.f));  // resting on the grip reads ~0.7 curl
            c[1] = fmaxf(c[1], fc[1]);
        }
        // D-293: switched on / off with a press of Y (vrmap_gowr)
        if (fistOnY && input::FistsClosed()) c[0] = c[1] = 0.99f;
        c[1] = fmaxf(c[1], c[0]);  // the index closes with the grip too: no pointing hand (owner)
        c[2] = fmaxf(c[0], c[1] * 0.6f);
        if (h == 1 && AxeInHand()) c[0] = c[1] = c[2] = 1.f;  // closed fist (owner preferred)
        if (h == 1 && CurrentWeapon() == 3) c[0] = c[1] = c[2] = 1.f;  // the spear: a closed fist round the shaft, as the axe
        if (h == 1 && CurrentWeapon() == 4) c[0] = c[1] = c[2] = 1.f;  // GoWR 2026-12-09: the Blade of Olympus' grip, as the axe
        // GoWR owner 2026-11-28 (Atreus' bow): the bow hand (gowrvr.ini bow_hand, the right by default) a closed fist round
        // the bow's grip; the arrow hand keeps the controller's fingers
        static const int bowHand = config::GetFloat("bow_hand", 1.f) > 0.5f ? 1 : 0;
        if (h == bowHand && AtreusBowInHand()) c[0] = c[1] = c[2] = 1.f;
        // GoWR owner 2026-11-29 ("when you put the arrow neare the bow it makes the position of holding both hands on bow"):
        // the arrow hand holding an arrow or the string (input/archery.h states 1 / 2 / 3 / 5 / 6) - a draw hand: the
        // index, middle and ring hooked round the string / the nock (0.62), the thumb tucked (0.55) and the little finger
        // with the ring - whatever the controller's fingers do (the trigger holds the arrow, so the index would close
        // fully). Let go (released / idle): the controller's fingers again
        if (h != bowHand && !PlayerIsKratos() && FpMode() == 1) {
            int ast = 0;
            double since = 0.0;
            float relPull = 0.f;
            input::ArcheryVisual(&ast, &since, &relPull);
            if (ast == 1 || ast == 2 || ast == 3 || ast == 5 || ast == 6) {
                static const float hook = config::GetFloat("arrow_hand_curl", 0.62f);
                c[0] = hook;
                c[1] = hook;
                c[2] = 0.55f;
            }
        }
        if (CurrentWeapon() == 2) c[0] = c[1] = c[2] = 1.f;  // D-044: both fists around the Blades
        const float dt = last[h] ? fminf((float)(nowMs - last[h]) * 0.001f, 0.1f) : 1.f;
        last[h] = nowMs;
        for (int k = 0; k < 3; ++k) {
            const float d = c[k] - shown[h][k], step = 12.f * dt;
            shown[h][k] += fmaxf(-step, fminf(step, d));
            c[k] = shown[h][k];
        }
        // GoWR owner: "the middle and ring fingers are glitching and not curling" - the owner log's plan had them at
        // -0.07 / 0.06 next to the little finger's 1.00: MSVC compiled the chained `[2] = [3] = [4] = c[0]` as ONE 16-byte
        // store whose middle / ring lanes were the array's old [3] / [4] read before anything was stored (the caller's
        // uninitialised stack). Separate stores
        const float grip = c[0];
        curl[h][0] = c[2];  // thumb
        curl[h][1] = c[1];  // index (the trigger)
        curl[h][2] = grip;  // middle / ring / little (the grip)
        curl[h][3] = grip;
        curl[h][4] = grip;
    }
}

}  // namespace

bool FpInstall() {
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    // GoW 2018 D-271 / D-274: off until the first load of the session has ended, then the remembered switches
    // (first_person_walking, default on; first_person_cutscenes, default off) - FpTick
    g_enF1 = false;
    g_enF3 = false;
    const bool ok = DrawBodyInstall();
    CombatInstall();  // GoW 2018 G1: Kratos' character controller (the attack position hold)
    Log("fp: first person ready (F1 %s, F3 %s at start; turning %s, speed %.0f%%, snap %.0f deg)", g_enF1 ? "on" : "off",
        g_enF3 ? "on" : "off", SnapMode() ? "snap" : "smooth", TurnSpeed() * 100.f, SnapStep() * 57.2958f);
    return ok;
}

int FpTick(bool vr) {
    const float dt = fmaxf(Dt(), 1e-4f);
    uint8_t* skel = nullptr;
    uint8_t* hero = HeroObject(&skel);
    if (!vr) {
        if (hero && CombatTesting()) AnimTick(hero);  // diagnostic `combattest on`: the combat rules in the flat game
        // D-235: no walking rotation, no camera steering and no first-person drawing on the 2D screen / flat game
        input::SetLocomotionYaw(0.f);
        input::SetCameraSteer(false, 0.f);
        input::SetTurnMode(false, false, 1.f);
        PublishPlan(DrawPlan{});
        g_mode = 0;
        return 0;
    }
    if (hero) AnimTick(hero);
    {   // GoWR owner 2026-11-28: the player character changed (Kratos <-> Atreus) - the game switched who you play, often in
        // a cutscene: the view, the eye point and the body start again on the new character (as a mode change does)
        static uint8_t* lastHero = nullptr;
        static int lastChar = 0;
        const int who = g_playerChar.load();
        if (hero && hero != lastHero) {
            if (lastHero && who != lastChar) {
                Log("fp: the player is now %s (was %s) - first person follows (skeleton %p, %d joints)",
                    PlayerCharacterName(who), PlayerCharacterName(lastChar), (void*)skel, *(short*)(skel + 0xba));
                if (g_lastMode) stereo::HeadcamRecenter();
                g_viewYawValid = g_f3YawValid = g_eyeValid = g_bodyValid = false;
                g_bodySnap = 0.f;
                g_eyeLogDue = true;
            } else if (!lastHero) {
                Log("fp: playing as %s (skeleton %p, %d joints)", PlayerCharacterName(who), (void*)skel, *(short*)(skel + 0xba));
            }
            lastHero = hero;
            lastChar = who;
        }
    }
    {   // GoW 2018 D-271: the remembered switches, once the first load of the session is over. D-274 (owner: "the game
        // starts with first person while walking on, first person in cutscenes off, finishers in third person")
        static bool restored = false;
        if (!restored && stereo::R1LoadsFinished() > 0) {
            restored = true;
            const bool w = config::GetFloat("first_person_walking", 1.f) > 0.5f;
            const bool c = config::GetFloat("first_person_cutscenes", 0.f) > 0.5f;
            g_enF1 = w;
            g_enF3 = c;
            Log("fp: remembered switches back after the load - first person walking %s, cutscenes %s (D-271)",
                w ? "ON" : "off", c ? "ON" : "off");
        }
    }
    static const bool scriptedOn = config::GetFloat("scripted_as_cutscene", 1.f) > 0.5f;
    static const bool shopOn = config::GetFloat("shop_third_person", 1.f) > 0.5f;
    const bool scripted = scriptedOn && Held(g_scriptedSeen, 500);
    const bool cine = Cinematic() || scripted;
    g_sceneAnimating = cine;
    const bool thirdNow = (config::GetFloat("finisher_third_person", 1.f) > 0.5f && Held(g_finisherSeen, 500)) ||  // D-274
                          (shopOn && Held(g_shopSeen, 500));
    const int animal = AnimalFormTick();  // GoWR owner 2026-11-28: Atreus as the bear / wolf = the game's camera
    int mode = 0;
    if (hero && !thirdNow && !animal) mode = cine ? (g_enF3.load() ? 3 : 0) : (g_enF1.load() ? 1 : 0);
    const HeroJoints* s = hero ? Prepare(skel) : nullptr;
    Mat4 eyeL, eyeR, root, cam;
    const bool haveEyes = s && JointWorld(*s, s->eyeL, &eyeL) && JointWorld(*s, s->eyeR, &eyeR) && JointWorld(*s, 0, &root);
    {   // playbook 11.5: the player character's root (world) for the third-person "Camera closer" push (rvseam)
        Mat4 r0;
        if (s && JointWorld(*s, 0, &r0) && std::isfinite(r0.m[3][0]) && std::isfinite(r0.m[3][2])) {
            g_rootPos[0] = r0.m[3][0];
            g_rootPos[1] = r0.m[3][1];
            g_rootPos[2] = r0.m[3][2];
            g_rootAt = GetTickCount64();
        }
    }
    const bool haveCam = stereo::RvGameCamera(&cam);
    // GoW 2018 firstperson.cpp (owner 2018: F1 "flashes between first and third person"): a single failed eye read does not
    // drop the frame to third person - the last good view is held for up to 45 frames (~0.5 s), the reasons counted
    if (mode && !haveEyes) {
        static uint64_t failNoJoint = 0, held = 0;
        ++failNoJoint;
        if (g_lastGoodAge < 45 && mode == g_lastMode) {
            ++g_lastGoodAge;
            ++held;
            stereo::RvSetBase(true, &g_lastBase);
            if (held <= 5 || held % 600 == 0)
                Log("fp: eye lookup failed (%llu) - holding the last first-person view (%llu held)",
                    (unsigned long long)failNoJoint, (unsigned long long)held);
            return mode;  // (the last draw plan stays published)
        }
        mode = 0;
    }
    if (mode != g_lastMode) {
        Log("fp: mode %s -> %s (cinematic %d)", g_lastMode == 1 ? "F1" : g_lastMode == 3 ? "F3" : "off",
            mode == 1 ? "F1 (gameplay first person)" : mode == 3 ? "F3 (cutscene first person)" : "off", cine);
        if (mode) stereo::HeadcamRecenter();  // the player's current head = Kratos' eyes
        g_viewYawValid = g_f3YawValid = g_eyeValid = g_bodyValid = false;
        g_bodySnap = 0.f;
        g_lastMode = mode;
        g_eyeLogDue = mode != 0;
    }
    g_mode = mode;
    // (GoW 2018 in the boat: the view is the game camera's - the right stick turns that camera as it is, below)
    input::SetTurnMode(mode == 1 && !InBoat(), SnapMode(), TurnSpeed());
    if (!mode) {
        WallsIdle();
        ManualIdle();  // GoW 2018 D-307 / D-308
        stereo::RvSetBase(false, nullptr);
        input::SetLocomotionYaw(0.f);
        input::SetCameraSteer(false, 0.f);
        PublishPlan(DrawPlan{});
        return 0;
    }
    const vr::InputSnapshot in = vr::XrInput();
    const float rx = in.focused ? in.hand[1].stick[0] : 0.f;
    // eye point: the eye midpoint relative to the root, in the root's yaw frame, smoothed (no bob, no walking lag)
    const float ex = 0.5f * (eyeL.m[3][0] + eyeR.m[3][0]), ey = 0.5f * (eyeL.m[3][1] + eyeR.m[3][1]),
                ez = 0.5f * (eyeL.m[3][2] + eyeR.m[3][2]);
    const float ry = YawOf(root), cr = cosf(ry), sr = sinf(ry);
    const float dx = ex - root.m[3][0], dy = ey - root.m[3][1], dz = ez - root.m[3][2];
    float loc[3] = {dx * cr - dz * sr, dy, dx * sr + dz * cr};  // right = (cos, 0, -sin), back = (sin, 0, cos)
    // GoW 2018 D-181 / D-219c (firstperson.cpp; GoWR owner 2026-12-10 "the height when in boat"): in the boat the view is at the
    // DRAWN seated body's current eye, filtered 0.4 s horizontally and 0.5 s in height "so rowing does not bob it". GoWR read
    // the game's ANIMATED eyes: rowing by hand draws the seated pose held from the row's start (2018 D-308 row_body_still)
    // while the game plays its stroke clips under it - and those carry his eyes up to 0.30 m down and 0.52 m fore / aft
    // (navBoatRowSlowRF; RowStartRFEnter 0.38 / 0.56 m - tools/re/paddle_gowr.py), so the view dipped and lunged away from
    // the still body. Now the held pose's eyes (drawbody SeatPoseEye) with the pose's weight, and the boat's filters
    const bool boatEye = mode == 1 && InBoat();
    if (boatEye) {
        float se[3];
        const float pw = ManualPoseKind() == 2 ? fminf(fmaxf(ManualPoseWeight(), 0.f), 1.f) : 0.f;
        if (pw > 0.f && SeatPoseEye(se)) {
            const V3 w = XformPoint(V3{se[0], se[1], se[2]}, root);
            const float hx = w.x - root.m[3][0], hy = w.y - root.m[3][1], hz = w.z - root.m[3][2];
            const float held[3] = {hx * cr - hz * sr, hy, hx * sr + hz * cr};
            if (std::isfinite(held[0]) && std::isfinite(held[1]) && std::isfinite(held[2]))
                for (int k = 0; k < 3; ++k) loc[k] += (held[k] - loc[k]) * pw;
        }
        static ULONGLONG boatLog = 0;
        if (const ULONGLONG t = GetTickCount64(); t - boatLog > 10000) {
            boatLog = t;
            Log("fp: boat view - the eye %.2f m up / %.2f m back from his root (%s, filtered 0.4 / 0.5 s); the game's animated "
                "eye %.2f / %.2f", loc[1], loc[2], pw > 0.f ? "the held seated pose's - rowing by hand" : "the game's pose",
                dy, dx * sr + dz * cr);
        }
    }
    if (!g_eyeValid) { memcpy(g_eyeLocal, loc, sizeof(loc)); g_eyeValid = true; }
    // D-232: while Kratos is hit the view stays at its eye point (the stagger does not move the head). 2018 FreezeLocal:
    // the eye point is the HELD pose's while a move is held (D-062 HOLD, the throw) - the eyes of the game's animation
    // are followed only by the part the hold weight leaves (none while it is 1)
    static const bool hitFreeze = config::GetFloat("hit_reaction_freeze", 1.f) > 0.5f;
    const bool hitNow = mode == 1 && hitFreeze && Held(g_hitSeen, 150);
    const float holdW = mode == 1 ? fmaxf(CombatFreezeWeight(), hitNow ? 1.f : 0.f) : 0.f;
    const float ka = (1.f - expf(-dt / (mode == 3 ? 0.03f : boatEye ? 0.40f : 0.10f))) * (1.f - holdW),
                kh = (1.f - expf(-dt / (mode == 3 ? 0.05f : boatEye ? 0.50f : 0.30f))) * (1.f - holdW);
    if (fabsf(loc[0] - g_eyeLocal[0]) + fabsf(loc[1] - g_eyeLocal[1]) + fabsf(loc[2] - g_eyeLocal[2]) > 1.0f && holdW <= 0.f)
        memcpy(g_eyeLocal, loc, sizeof(loc));  // a cut / a different pose entirely
    g_eyeLocal[0] += (loc[0] - g_eyeLocal[0]) * ka;
    g_eyeLocal[2] += (loc[2] - g_eyeLocal[2]) * ka;
    g_eyeLocal[1] += (loc[1] - g_eyeLocal[1]) * kh;
    // GoW 2018 firstperson.cpp (D-066 / D-077 / D-084): while an attack holds Kratos the view uses the held spot, height
    // and facing (the game root may follow the attack's lunge up to attack_reach, D-075); after it, it eases onto the
    // game's position; walking during it, the height without the attack's own bob. The drawn body is put on the same
    // spot (2018 body.cpp D-065 / D-088: horizontal, the held height while standing, the same release ease)
    float gp[3] = {root.m[3][0], root.m[3][1], root.m[3][2]};
    float gy = ry;
    float bodyShift[3] = {0.f, 0.f, 0.f};
    if (mode == 1) {
        float hx, hz, hy, hyaw;
        if (CombatHeldRoot(&hx, &hz, &hy)) {
            gp[0] = hx;
            gp[2] = hz;
            if (!std::isnan(hy)) gp[1] = hy;
            if (CombatHeldYaw(&hyaw)) gy = hyaw;
            bodyShift[0] = hx - root.m[3][0];
            bodyShift[2] = hz - root.m[3][2];
            if (!std::isnan(hy)) bodyShift[1] = hy - root.m[3][1];
        } else if (CombatReleaseOffset(gp[0], gp[2], &hx, &hz)) {
            gp[0] += hx;
            gp[2] += hz;
            bodyShift[0] = hx;
            bodyShift[2] = hz;
        }
        float vh;
        if (CombatViewHeight(gp[1], &vh)) gp[1] = vh;
    }
    const float cg = cosf(gy), sg = sinf(gy);
    float eye[3] = {gp[0] + cg * g_eyeLocal[0] + sg * g_eyeLocal[2], gp[1] + g_eyeLocal[1],
                    gp[2] - sg * g_eyeLocal[0] + cg * g_eyeLocal[2]};
    // GoW 2018 D-307c (firstperson.cpp): climbing by hand - the view pushed back from the rope / wall (manual_gowr, the
    // last frame's)
    if (mode == 1) {
        float mv[3];
        if (ManualViewPush(mv)) { eye[0] += mv[0]; eye[1] += mv[1]; eye[2] += mv[2]; }
    }
    g_pivot[0] = g_eyeLocal[0];  // 2018 BodyPivot: the view's eye point in the body frame (right, back)
    g_pivot[1] = g_eyeLocal[2];
    if (g_eyeLogDue) {
        g_eyeLogDue = false;
        Log("fp: view at Kratos' eyes (right %.2f up %.2f back %.2f from his root); the body %s", g_eyeLocal[0], g_eyeLocal[1],
            g_eyeLocal[2], mode == 1 ? "follows it" : "plays the scene");
    }
    {   // GoW 2018 log: "fp: frame N eye(...) head(...) camBack(...) rootBack(...)" every 1800 first-person frames
        static uint64_t frames = 0;
        if (++frames % 1800 == 1) {
            Mat4 hj;
            const bool hv = JointWorld(*s, s->head, &hj);
            Log("fp: frame %llu eye(%.2f %.2f %.2f) head(%.2f %.2f %.2f) camBack(%.2f %.2f) rootBack(%.2f %.2f) mode %d",
                (unsigned long long)frames, eye[0], eye[1], eye[2], hv ? hj.m[3][0] : 0.f, hv ? hj.m[3][1] : 0.f,
                hv ? hj.m[3][2] : 0.f, haveCam ? cam.m[2][0] : 0.f, haveCam ? cam.m[2][2] : 0.f, root.m[2][0], root.m[2][2], mode);
        }
    }
    float yaw;
    const float headYaw = stereo::HeadcamHeadYaw();
    if (mode == 1) {
        // (the head joint's axes for F3 lying scenes, HeadAxesLearn: standing / walking, nothing held)
        if (holdW <= 0.f && !CombatBusy()) {
            const char* an = FpAnimName();
            const bool calm = an && (strstr(an, "Walk") || strstr(an, "walk") || strstr(an, "Idle") || strstr(an, "idle")) &&
                              !strstr(an, "Climb") && !strstr(an, "Crouch") && !strstr(an, "Swim") && !strstr(an, "Boat") &&
                              !strstr(an, "Squeeze") && !strstr(an, "Combat");
            if (calm) {
                Mat4 hj;
                if (JointWorld(*s, s->head, &hj)) HeadAxesLearn(hj, root);
            }
        }
        const float camYaw = haveCam ? YawOf(cam) : g_lastCamYaw;
        // pitch, looking up positive: the camera looks down -Z, so its "back" row points down when it looks up
        const float camPitch = haveCam ? asinf(fmaxf(-1.f, fminf(1.f, -cam.m[2][1]))) : g_cs.pitchPrev;
        const float ryStick = in.focused ? in.hand[1].stick[1] : 0.f;
        // D-245 (owner 2018: "when using mouse or gamepad I can't do head-based aiming"): aiming with any device
        const bool aiming = (in.focused && in.hand[0].active && in.hand[0].trigger > 0.3f && input::LeftTriggerIsAim()) ||
                            input::PlayerAimInput();
        if (InBoat()) {
            // GoW 2018 mutate.cpp (syncActive = FpMode() == 1 && !InBoat() && !InCinematic(): CamSyncYaw gives the game
            // camera's yaw while it is not active; GoWR owner 2026-12-10 "read how gow 2018 vr mod does the rowing and
            // rotating ... when in boat"): in the boat the view is built on the GAME CAMERA's yaw. The boat's camera sits
            // behind it and turns with it, so when the boat turns the view turns with it (GoWR's free view yaw left the view
            // where it was while the boat - and seated Kratos with it - turned under the player). The right stick turns that
            // camera (SetTurnMode: in the boat the stick reaches the game as it is); no camera steering, no snap step, no
            // rotation of the left stick (2018: SetLocomotionYaw(0) outside gameplayFp - the boat's stick is in its camera's
            // frame). Off the boat the free view yaw starts again from the camera's (2018: init again from camYaw)
            yaw = camYaw;
            g_viewYawValid = false;
            g_lastCamYaw = camYaw;
            g_cs.pitchPrev = camPitch;
            input::SetCameraSteer(false, 0.f, 0.f);
            input::SetLocomotionYaw(0.f);
            static bool told = false;
            if (!told) {
                told = true;
                Log("fp: in the boat the view follows the game camera's yaw (it turns with the boat), the body keeps the boat's "
                    "facing, the eye at the seated body's (GoW 2018 mutate.cpp / D-181)");
            }
        } else {
            yaw = ViewYawStep(camYaw, camPitch, ry, rx, ryStick, aiming, dt);
            // walk where the player looks: the game moves relative to its camera; rotate the stick by (look - camera)
            static const float locoSign = config::GetFloat("loco_sign", 1.f);
            input::SetLocomotionYaw(locoSign * Wrap(yaw + headYaw - camYaw));
        }
        g_lookYaw = Wrap(yaw + headYaw);
    } else {
        // facing from the head joint to the eyes (horizontal) - independent of the rig's axis convention
        Mat4 head;
        const bool haveHead = JointWorld(*s, s->head, &head);
        const float fx = ex - head.m[3][0], fz = ez - head.m[3][2];
        float hy = (fx * fx + fz * fz) > 1e-6f ? atan2f(-fx, -fz) : (g_f3YawValid ? g_f3Yaw : 0.f);
        // GoWR owner 2026-11-08 ("when lying on the bed the head is flipped - I see down onto the bed instead of looking
        // up"): while he lies the base is pitched to where his face points, the top of the view toward the top of his head.
        // GoWR owner 2026-12-06 ("when kratos lies down a bed ... it doesnt switch the view right away"; "flying with thor
        // ... the view was switching back and forth with the laying down and normal times few times"; owner log
        // 20261206_1530: 48 lies-down / up-again lines, half of them the view snapping level). Kratos' clips decoded with
        // the game's own decoder (narMidEpilogueRevisited010, csThorIntroLaunchEnter / Loop / Exit, csThorDashSlamHitB - eye
        // heights = the log's) and the 2026-11-08 rule replayed on them reproduce the log: lying was "his face past 50 deg",
        // so in bed the view stayed level ~2 s while he lay flat with his head raised (face ~27 deg up), and in the flight
        // his face bobs around 50 deg - in, out, in; at that line the yaw also switched formula (2018's head -> eyes turns
        // 120 - 180 deg once the face is past ~60 deg up), so each switch snapped the view round.
        // Now LYING = his torso (pelvis -> chest) at least f3_lie_enter_deg (55) from upright, until it is back under
        // f3_lie_leave_deg (40) - replayed: one lie in bed (from 11.0 s as he lies back; was 12.4 s, a snap, 14.6 s) and one
        // for the whole launch / flight / landing (was 20 switches, 19 snaps). While lying the view's pitch = his face's.
        // The face = head -> eyes without its part along the top of his head: square to his eyes, its yaw = 2018's within
        // ~2 deg (median) while the head is upright, and defined when he lies or looks up - the yaw always comes from it
        // (one formula: no switch, no snap). f3_lie 0 = off (2018's F3: yaw from head -> eyes, the view level)
        static const bool lieOn = config::GetFloat("f3_lie", 1.f) > 0.5f;
        static const float lieEnter = config::GetFloat("f3_lie_enter_deg", 55.f),
                           lieLeave = config::GetFloat("f3_lie_leave_deg", 40.f);
        static bool lying = false;
        float torso = -1.f;  // his torso's angle from upright (deg), -1 = not read
        {
            Mat4 pel, che;
            if (JointWorld(*s, s->pelvis, &pel) && JointWorld(*s, s->chest, &che)) {
                const float vx = che.m[3][0] - pel.m[3][0], vy = che.m[3][1] - pel.m[3][1], vz = che.m[3][2] - pel.m[3][2];
                const float l = sqrtf(vx * vx + vy * vy + vz * vz);
                if (l > 1e-3f) torso = acosf(fmaxf(-1.f, fminf(1.f, vy / l))) * 57.2958f;
            }
        }
        float liePitch = 0.f, facePitch = 0.f;
        float f[3], u[3];
        bool face = false;
        if (lieOn && haveHead && HeadAxesWorld(head, f, u)) {
            float d[3] = {ex - head.m[3][0], ey - head.m[3][1], ez - head.m[3][2]};
            const float du = d[0] * u[0] + d[1] * u[1] + d[2] * u[2];
            for (int k = 0; k < 3; ++k) d[k] -= du * u[k];
            const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (l > 1e-4f)
                for (int k = 0; k < 3; ++k) f[k] = d[k] / l;  // (else the learned face)
            facePitch = asinf(fmaxf(-1.f, fminf(1.f, f[1])));
            // the facing's yaw that stays defined face up / face down (as HeadcamHeadYaw): back_h - back_y * up_h
            const float bx = -f[0] + f[1] * u[0], bz = -f[2] + f[1] * u[2];
            if (bx * bx + bz * bz > 1e-4f) hy = atan2f(bx, bz);
            else if (g_f3YawValid) hy = g_f3Yaw;
            face = true;
        }
        {
            bool now = lying;
            if (!face) now = false;
            else if (!g_f3YawValid) now = torso >= lieEnter;  // a new F3 stretch: as he lies now
            else if (!lying && torso >= lieEnter) now = true;
            else if (lying && torso >= 0.f && torso < lieLeave) now = false;
            if (now != lying) {
                lying = now;
                static int logs = 0;
                if (logs++ < 300)
                    Log("fp: F3 - Kratos %s (his torso %.0f deg from upright, his face %.0f deg %s) - anim '%s'",
                        now ? "lies down: the view follows his face" : "is up again: the view level", torso,
                        fabsf(facePitch) * 57.2958f, facePitch >= 0.f ? "up" : "down", FpAnimName());
            }
            if (lying) liePitch = facePitch;
            static bool told = false;
            if (!told && face && (s->pelvis < 0 || s->chest < 0)) {
                told = true;
                Log("fp: F3 - no pelvis / chest joint on this skeleton - lying is not detected (the view stays level)");
            }
        }
        if (!g_f3YawValid || fabsf(Wrap(hy - g_f3Yaw)) > 1.0472f) {
            g_f3Yaw = hy;
            g_f3Pitch = liePitch;
            g_f3YawValid = true;
        }
        g_f3Yaw = Wrap(g_f3Yaw + Wrap(hy - g_f3Yaw) * (1.f - expf(-dt / 0.08f)));
        g_f3Pitch += (liePitch - g_f3Pitch) * (1.f - expf(-dt / 0.15f));
        yaw = g_f3Yaw + config::GetFloat("fp_f3_yaw", 0.f) * 0.0174533f;
        input::SetLocomotionYaw(0.f);
        input::SetCameraSteer(false, 0.f);
    }
    // fp_forward along the view's forward (F1 and F3, D-019 / D-104: 0 = at the eye); fp_right / fp_down in gameplay F1
    // only (D-067: owner 2026-10-17 "0 cm to the right"; D-079 / D-080, owner 2018 after trying 5 cm lower: "make the
    // default F1 head position way higher" - -0.10 = 10 cm ABOVE the eye)
    static const float fwd = config::GetFloat("fp_forward", 0.f), right = config::GetFloat("fp_right", 0.f),
                       down = config::GetFloat("fp_down", -0.10f);
    const float bx = sinf(yaw), bz = cosf(yaw);  // back axis
    const float r1 = mode == 1 ? right : 0.f, d1 = mode == 1 ? down : 0.f;
    const float p[3] = {eye[0] - bx * fwd + bz * r1, eye[1] - d1, eye[2] - bz * fwd - bx * r1};
    Mat4 base = YawFrame(yaw, p);
    if (mode == 3 && fabsf(g_f3Pitch) > 1e-3f) {  // Kratos lying (above): the base pitched about its right axis
        const float c = cosf(g_f3Pitch), sn = sinf(g_f3Pitch);
        const float bh[3] = {bx, 0.f, bz};
        for (int i = 0; i < 3; ++i) {
            const float y = i == 1 ? 1.f : 0.f;
            base.m[1][i] = sn * bh[i] + c * y;  // up
            base.m[2][i] = c * bh[i] - sn * y;  // back (forward = cos * level forward + sin * world up: looking up > 0)
        }
    }
    stereo::RvSetBase(true, &base);
    g_lastBase = base;
    g_lastGoodAge = 0;
    if (mode == 3) {  // D-184 diagnostic: the F3 eye under 1.2 m above Kratos' root - what played
        static ULONGLONG lastLow = 0;
        const float above = eye[1] - root.m[3][1];
        const ULONGLONG nowLow = GetTickCount64();
        if (above < 1.2f && nowLow - lastLow > 2000) {
            lastLow = nowLow;
            Log("fp: F3 eye only %.2f m above Kratos' root (eye y %.2f, root y %.2f, cinematic flag %d) - anim '%s'", above,
                eye[1], root.m[3][1], Cinematic() ? 1 : 0, FpAnimName());
        }
    }
    // GoW 2018 D-160 / D-161 (mutate.cpp's view update): in gameplay F1 the head is kept out of walls (both eyes shifted),
    // the hands below; anything else resets the contacts (and the boat: 2018 mutate.cpp wallsOn ... && !InBoat(); GoWR
    // owner 2026-11-28: the mounts as the boat - the head rides high on them past branches / rock the game lets the mount
    // brush)
    {   // rides (combat_gowr RideTick): the view's height on the mount, once per ride - evidence for the first ride
        static int lastMount = 0, n = 0;
        static float rootLo = 0.f, rootHi = 0.f, aboveLo = 0.f, aboveHi = 0.f;
        static ULONGLONG t0 = 0;
        const int rm = mode == 1 ? RideMount() : 0;
        const float above = eye[1] - root.m[3][1];
        if (rm) {
            if (!lastMount) { n = 0; t0 = GetTickCount64(); rootLo = rootHi = root.m[3][1]; aboveLo = aboveHi = above; }
            rootLo = fminf(rootLo, root.m[3][1]); rootHi = fmaxf(rootHi, root.m[3][1]);
            aboveLo = fminf(aboveLo, above); aboveHi = fmaxf(aboveHi, above);
            ++n;
        } else if (lastMount && n > 0) {
            static int logs = 0;
            if (logs++ < 40)
                Log("fp: a ride in F1 over (%.1f s, %d frames): the view %.2f .. %.2f m above Atreus' root (his eyes on the "
                    "mount), his root's height %.2f .. %.2f m", (float)(GetTickCount64() - t0) / 1000.f, n, aboveLo, aboveHi,
                    rootLo, rootHi);
        }
        if (rm && !lastMount) Log("fp: riding %s in F1 - the view at his eyes (%.2f m above his root)", RideMountText(), above);
        lastMount = rm;
    }
    if (mode == 1 && !InBoat() && !RideMount()) {
        Mat4 center;
        if (stereo::HeadcamCenter(&center)) WallsHead(center, base);
    } else {
        WallsIdle();
    }

    // the drawing
    DrawPlan plan;
    plan.heroObj = hero;
    plan.skel = skel;
    plan.headHide = true;
    if (mode == 1) {
        // stance twist: the shoulder line's yaw against the root (character space +X = his right)
        float twist = 0.f;
        Mat4 ul, ur;
        if (JointLocal(*s, s->upperL, &ul) && JointLocal(*s, s->upperR, &ur)) {
            const float sx = ur.m[3][0] - ul.m[3][0], sz = ur.m[3][2] - ul.m[3][2];
            if (sx * sx + sz * sz > 0.01f) twist = atan2f(-sz, sx);
        }
        // GoWR owner 2026-10-26 ("maybe the body is frozen, but the chest isn't frozen during the fist attack"): the twist
        // above is the GAME's shoulder line - a punch swings it, and the drawn body turned with it while the pose was held.
        // 2018 arms.cpp measured it from the pass locals FreezeLocal had already replaced: while a move holds Kratos the
        // twist is the one from before the move (blended back with the hold weight)
        {
            static float calmTwist = 0.f, swing = 0.f;
            static bool haveCalm = false;
            static int swingLogs = 0;
            if (holdW <= 0.f) {
                if (swing > 0.0873f && swingLogs++ < 12)  // (> 5 deg: what the drawn body no longer turns by)
                    Log("fp: the held move swung the game's shoulder line up to %.1f deg - the drawn body kept the twist "
                        "from before it (%.1f deg)", swing * 57.2958f, calmTwist * 57.2958f);
                swing = 0.f;
                calmTwist = twist;
                haveCalm = true;
            } else if (haveCalm) {
                swing = fmaxf(swing, fabsf(Wrap(twist - calmTwist)));
                twist = Wrap(twist + Wrap(calmTwist - twist) * fminf(holdW, 1.f));
            }
        }
        plan.holdW = holdW;  // 2018 FreezeLocal: HOLD / throw / hit (combat_gowr)
        memcpy(plan.rootShift, bodyShift, sizeof(bodyShift));  // the held attack spot (above)
        {   // GoW 2018 D-307b: climbing by hand - the drawn body moved toward the head (the view is built from the game's root,
            // so this never feeds back into it); D-307 / D-308: the held standing / seated pose
            float mo[3];
            if (ManualBodyOffset(mo))
                for (int i = 0; i < 3; ++i) plan.rootShift[i] += mo[i];
            plan.manualW = ManualPoseWeight();
            plan.manualKind = ManualPoseKind();
            plan.standCalm = ManualStandingCalm();
        }
        memcpy(plan.viewEye, eye, sizeof(eye));  // D-114: the drawn body's eye kept under it while its pose is held
        plan.viewEyeValid = true;
        static const bool bodyOn = config::GetFloat("body_follow", 1.f) > 0.5f;
        plan.bodyTurn = bodyOn;
        plan.bodyYaw = BodyFollow(Wrap(yaw + headYaw), ry, twist, rx, dt);
        if (!bodyOn || ContextBodyLocked()) plan.bodyYaw = ry;  // D-097 / D-164: an interaction keeps the game's facing
        // GoW 2018 mutate.cpp (BodyFollowYaw(viewYaw, gameplayFp && ...), gameplayFp false in the boat): seated in the boat
        // the drawn body keeps the boat's facing - GoWR's owner log 2026-12-09 17:43 had the seated body turned with the head
        // ("follow 1 ... boat 1", the drawn body 30 deg off the game's while rowing by hand)
        if (InBoat()) plan.bodyYaw = ry;
        {   // [ROOMSCALE 2026-12-09] Detroit's body under the head (fp/roomscalerules.h): the headset's offset from its
            // re-centered place, at a neck point (a head turn is no lean): its horizontal part moves the drawn body (world,
            // <= 0.5 m), going lower crouches it. Walking F1 with the body turning, never on a mount, in the boat, climbing /
            // rowing by hand or in an interaction that keeps the game's facing. gowrvr.ini body_follows_head / physical_crouch
            // (live; 0 = off). Reverse: docs/reverse_bodyfollow_20261209/README.md
            static bool leanOn = true, crouchOn = true, logged = false;
            static ULONGLONG readAt = 0;
            if (const ULONGLONG t = GetTickCount64(); !readAt || t - readAt > 1000) {
                readAt = t;
                const bool l = config::GetFloat("body_follows_head", 1.f) > 0.5f, c = config::GetFloat("physical_crouch", 1.f) > 0.5f;
                if (!logged || l != leanOn || c != crouchOn)
                    Log("fp: the body follows the head %s, physical crouch %s (body_follows_head / physical_crouch, Detroit's rules)",
                        l ? "ON" : "off", c ? "ON" : "off");
                logged = true;
                leanOn = l;
                crouchOn = c;
            }
            Mat4 center;
            if ((leanOn || crouchOn) && plan.bodyTurn && !ContextBodyLocked() && !InBoat() && !RideMount() &&
                !ManualClimbActive() && !ManualRowActive() && stereo::HeadcamCenter(&center)) {
                const roomscale::HeadAsk ask = roomscale::HeadAskFrom(center, crouchOn);
                if (ask.valid) {
                    if (leanOn)  // the base's frame -> world (its rows: right, up, back)
                        for (int i = 0; i < 3; ++i) plan.lean[i] = ask.lean.x * base.m[0][i] + ask.lean.z * base.m[2][i];
                    plan.crouch = ask.crouch;
                }
            }
        }
        {   // GoW 2018 D-316: the facing diagnostics (log only)
            const bool aimingNow =
                (in.focused && in.hand[0].active && in.hand[0].trigger > 0.3f && input::LeftTriggerIsAim()) || input::PlayerAimInput();
            FacingDiag(headYaw, yaw, Wrap(yaw + headYaw), haveCam ? YawOf(cam) : g_lastCamYaw, ry, plan.bodyYaw,
                       bodyOn && !ContextBodyLocked() && !InBoat(), aimingNow, in);
        }
        static const bool armsOn = config::GetFloat("arms_f1", 1.f) > 0.5f;
        // the controllers' hands in the world (once a frame: their smoothing and the axe's weight run here); GoW 2018 D-307 /
        // D-308 (mutate.cpp -> manual.cpp ManualHands): climbing / rowing by hand pins them on holds, turns pulls / strokes
        // into the stick, and holds the body
        Mat4 mhw[2];
        bool mhv[2] = {false, false}, wallsSkip[2] = {false, false};
        {   // D-295 + GoWR owner 2026-11-28: each hand's weapon weight - the axe, the Blades (in the hands, not out on their
            // chains), the spear, Atreus' bow (on the bow hand, gowrvr.ini bow_hand); none with motion controls off
            int held[2] = {0, 0};
            if (config::GetFloat("motion_controls", 1.f) > 0.5f) {
                if (!PlayerIsKratos()) {
                    static const int bowHand = config::GetFloat("bow_hand", 1.f) > 0.5f ? 1 : 0;
                    if (AtreusBowInHand()) held[bowHand] = 4;
                } else if (CurrentWeapon() == 2) {
                    // (GoWR owner 2026-12-23: the left Blade stays in the hand while the right one is thrown)
                    for (int side = 0; side < 2; ++side) held[side] = !BladesOutRaw() || BladeStaysHeld(side) ? 2 : 0;
                } else if (CurrentWeapon() == 3) {
                    held[1] = 3;
                } else if (CurrentWeapon() == 4) {
                    held[1] = 5;  // GoWR 2026-12-09: the Blade of Olympus (headcam_gowr WeightOf kind 5)
                } else if (AxeInHand()) {
                    held[1] = 1;
                }
            }
            stereo::HeadcamHandsWorld(base, mhw, mhv, true, held);
        }
        {
            Mat4 center, headW = base;
            if (stereo::HeadcamCenter(&center)) headW = Mul(center, base);
            ManualFrame mf;
            mf.root = root;
            mf.rootYaw = ry;
            mf.camYaw = haveCam ? YawOf(cam) : g_lastCamYaw;
            mf.prim = FpAnimName();
            for (int k = 0; k < 2; ++k) {
                Mat4 wj, fj, uj;
                if (JointWorld(*s, s->wrist[k], &wj)) {
                    V3 d{0.f, 0.f, 0.f};
                    if (JointWorld(*s, s->forearm[k], &fj)) d = Norm(Pos(wj) - Pos(fj));
                    const V3 palm = Pos(wj) + d * 0.07f;  // (2018 kPalm: 7 cm from the wrist into the hand)
                    mf.palm[k][0] = palm.x; mf.palm[k][1] = palm.y; mf.palm[k][2] = palm.z;
                    mf.palmValid[k] = palm.x == palm.x;
                }
                if (JointWorld(*s, k ? s->upperR : s->upperL, &uj)) {
                    mf.shoulder[k][0] = uj.m[3][0]; mf.shoulder[k][1] = uj.m[3][1]; mf.shoulder[k][2] = uj.m[3][2];
                    mf.shoulderValid[k] = true;
                }
            }
            ManualHands(mhw, mhv, wallsSkip, base, headW, mf);
        }
        // GoW 2018 arms.cpp g_ikWeight: an ANIMATE move (sync moves, the Rage entries, the bare R2 kick, button moves),
        // both hands in an interaction (D-097) or motion controls off (D-244) hand the arms back to the animation -
        // eased over arm_blend_ms (180) both ways, not switched
        {
            static float w = 1.f;
            static const float blendMs = config::GetFloat("arm_blend_ms", 180.f);
            // (2018 mutate.cpp armsOn ... && !InBoat(): in the boat both hands are authored)
            // (GoW 2018 D-308: rowing by hand keeps the arms on the controllers in the boat)
            const bool toAnim = CombatArmsFromAnimation() || (ContextHandAuthored(0) && ContextHandAuthored(1)) ||
                                config::GetFloat("motion_controls", 1.f) < 0.5f || (InBoat() && !ManualRowActive());
            const float step = dt * 1000.f / fmaxf(blendMs, 1.f);
            w = toAnim ? fmaxf(0.f, w - step) : fminf(1.f, w + step);
            plan.armW = w;
        }
        if (armsOn && plan.armW > 0.01f) {
            Mat4 hw[2] = {mhw[0], mhw[1]};
            bool hv[2] = {mhv[0], mhv[1]};
            if (!InBoat()) {  // D-160 (a hand held on a climbing surface keeps its hold - 2018 D-307 wallsSkip)
                WallsHands(hw, hv, base);
                for (int k = 0; k < 2; ++k)
                    if (wallsSkip[k]) hw[k] = mhw[k];
            }
            float curl[2][5] = {};
            FingerCurls(in, curl);
            // GoW 2018 D-307 / D-308 (arms.cpp): a fist round the rope / a wall hold / the paddle; fingers hooked over a
            // ledge (GoWR's hand has no hook pose of its own: a three-quarter curl)
            for (int k = 0; k < 2; ++k) {
                const float mfst = fmaxf(ManualFist(k), ManualHook(k) * 0.75f);
                if (mfst > 0.f)
                    for (float& c : curl[k]) c = fmaxf(c, mfst);
            }
            // GoW 2018 arms.cpp: while the game's NarrativeCarry tag is on (a story carry on the left shoulder) the left arm
            // stays authored; debounced, a change needs 8 frames in a row
            static bool carry = false;
            static int carryStreak = 0;
            {
                const bool raw = NarrativeCarry();
                carryStreak = raw != carry ? carryStreak + 1 : 0;
                if (carryStreak >= 8) {
                    carry = raw;
                    carryStreak = 0;
                    Log("arms: left hand %s (NarrativeCarry)", carry ? "CARRYING (authored)" : "free (motion controlled)");
                }
            }
            for (int h = 0; h < 2; ++h) {
                if (h == 0 && carry) continue;
                if (!hv[h] || ContextHandAuthored(h)) continue;  // D-097: that hand on something follows the animation
                plan.arm[h] = true;
                plan.hand[h] = HandFromGrip(hw[h], h, ControllerKind(in, h), HandScale(s, h));
                // D-049: holding the Blades the fingers keep the game's own grip (the handle is in the fist)
                static const bool bladesAuthored = config::GetFloat("blades_authored_fingers", 1.f) > 0.5f;
                plan.fingers[h] = !(bladesAuthored && CurrentWeapon() == 2);
                memcpy(plan.curl[h], curl[h], sizeof(curl[h]));
                // GoWR owner 2026-11-28 ("when throwing blades (L2 hold and then throw gesture) it doesnt make my fists always
                // open during the throw"): the held-Blades hand pose (the game's grip / 2018's learned idle hand, D-088 v2)
                // stayed a fist while the Blades flew. While they are out on a throw / L2 move (drawbody's Blades v2: from
                // the throw until they are back in the hands) both hands are open (curl 0: the relaxed 4 deg bend).
                // Owner 2026-12-23: only the right one - the left Blade stays in its fist (BladeStaysHeld)
                // gowrvr.ini blades_throw_open_hands 0 = off
                // (opening / closing at 8 units a second, as fast as a fist closes - no single-frame snap)
                static const bool throwOpen = config::GetFloat("blades_throw_open_hands", 1.f) > 0.5f;
                static float openW[2] = {0.f, 0.f};
                static ULONGLONG openAt[2] = {0, 0};
                const ULONGLONG tNow = GetTickCount64();
                const float odt = openAt[h] ? fminf((float)(tNow - openAt[h]) * 0.001f, 0.1f) : 0.f;
                openAt[h] = tNow;
                const float target = throwOpen && CurrentWeapon() == 2 && BladesThrownOut() && !BladeStaysHeld(h) ? 1.f : 0.f;
                openW[h] += fmaxf(-8.f * odt, fminf(8.f * odt, target - openW[h]));
                if (openW[h] > 0.001f) {
                    plan.fingers[h] = true;
                    for (float& c : plan.curl[h]) c = (CurrentWeapon() == 2 ? 1.f : c) * (1.f - openW[h]);
                }
                // GoWR owner 2026-11-30 12:41 ("make a custom finger pose for when pulling the bow string"): the string hand,
                // while the string is in it (input/archery.h states 2 nocked / 3 drawing / 5 aiming / 6 the bare string),
                // takes the archer's hook of fp/hookpose.h - index above the arrow, middle and ring below, the string in their
                // last crease, thumb and little finger tucked - blended by the drawn string's draw (AtreusBowVisualPull: the
                // last hero copy's), over FingerCurls' curl (whose 0.62 hook put the string up to 7.6 / 9.4 mm INSIDE the
                // index / middle fingers, at their middle joints: tools/re/hookpose_gowr.py on his hand mesh and bowtest's
                // drawn frames). In / out at 8 a second (no snap at the nock or the release). gowrvr.ini bow_hook_pose 0 = off
                {
                    static const bool hookOn = config::GetFloat("bow_hook_pose", 1.f) > 0.5f;
                    static const int bowHandH = config::GetFloat("bow_hand", 1.f) > 0.5f ? 1 : 0;
                    static const float maxPull = fmaxf(config::GetFloat("bow_max_pull", bowrules::Params{}.maxPull), 0.05f);
                    static float hookW[2] = {0.f, 0.f};
                    static ULONGLONG hookAt[2] = {0, 0};
                    static bool hookShown[2] = {false, false};
                    static int hookLogs = 0;
                    int ast = 0;
                    double since = 0.0;
                    float relPull = 0.f;
                    input::ArcheryVisual(&ast, &since, &relPull);
                    const bool want = hookOn && h != bowHandH && !PlayerIsKratos() && FpMode() == 1 &&
                                      (ast == 2 || ast == 3 || ast == 5 || ast == 6);
                    const ULONGLONG tn = GetTickCount64();
                    const float hdt = hookAt[h] ? fminf((float)(tn - hookAt[h]) * 0.001f, 0.1f) : 0.f;
                    hookAt[h] = tn;
                    hookW[h] += fmaxf(-8.f * hdt, fminf(8.f * hdt, (want ? 1.f : 0.f) - hookW[h]));
                    const float pull = AtreusBowVisualPull();
                    if (hookW[h] > 0.001f) {
                        hookpose::At(pull > 0.f ? pull / maxPull : 0.f, plan.fingerDeg[h]);
                        plan.fingerPoseW[h] = fminf(hookW[h], 1.f);
                    }
                    if (want != hookShown[h]) {
                        hookShown[h] = want;
                        if (hookLogs < 40) {
                            ++hookLogs;
                            Log("fp: Atreus' %s hand - the archer's hook %s (fp/hookpose.h; archery state %d, the drawn string %.0f %% "
                                "of a full draw)", h ? "right" : "left", want ? "ON (the string in it)" : "off (the curl again)", ast,
                                pull > 0.f ? 100.f * pull / maxPull : 0.f);
                        }
                    }
                }
            }
            // GoW 2018 D-308b .. D-308e (GoWR owner 2026-12-10: "the stick paddle in hands ... most of the time its not and its
            // stay at the game boat position"): rowing by hand with both arms on the controllers - the paddle in the VR hands.
            // drawbody (fp/paddlerules.h) puts both wrists on the paddle's grips the way the game's own fists hold it (the
            // controllers only aim the shaft: the top hand places it, the line to the other hand points it, its blade turned to
            // the bow) and the paddle object in the drawn top fist. The fingers keep the game's own grip round the shaft (the
            // held seated pose's - 2018 D-049's rule for a held handle). gowrvr.ini row_paddle_in_hands 0 = the hands follow
            // the controllers as fists and the paddle is left as the game has it (the 2026-12-09 build)
            {
                static const bool paddleOn = config::GetFloat("row_paddle_in_hands", 1.f) > 0.5f;
                float d[3];
                int side = 1;
                plan.rowPaddle = paddleOn && plan.arm[0] && plan.arm[1] && ManualRowShaft(d, &side);
                if (plan.rowPaddle) {
                    memcpy(plan.rowDir, d, sizeof(d));
                    plan.rowSide = side;
                    plan.rowBow[0] = -sinf(ry);
                    plan.rowBow[1] = 0.f;
                    plan.rowBow[2] = -cosf(ry);
                    plan.fingers[0] = plan.fingers[1] = false;
                    plan.fingerPoseW[0] = plan.fingerPoseW[1] = 0.f;
                }
                static bool lastPaddle = false;
                if (plan.rowPaddle != lastPaddle) {
                    lastPaddle = plan.rowPaddle;
                    Log("fp: rowing by hand - the paddle %s", plan.rowPaddle ? (side ? "in the VR hands, on his right (the left hand on the "
                        "T-grip; GoW 2018 D-308b..e, the game's own hold)" : "in the VR hands, on his left (the right hand on the T-grip; "
                        "GoW 2018 D-308b..e, the game's own hold)") : "back to the game");
                }
            }
            static bool logged = false;
            if (!logged && (hv[0] || hv[1])) {
                logged = true;
                {
                    static const char* kKind[4] = {"other", "quest", "psvr2", "index"};
                    const int k = ControllerKind(in, 1);
                    char kp[40];
                    sprintf_s(kp, "hand_pitch_%s", kKind[k]);
                    // (playbook 17.3 revision 32: the pitch is the only wrist adjustment - no yaw / roll)
                    Log("arms: headset '%s' -> %s, hand pitch %.0f deg (gowrvr.ini %s), wrist %.3f m behind the grip, %.3f m in",
                        vr::XrSystemName(), kKind[k], config::GetFloat(kp, kPitchDefault[k & 3]), kp,
                        config::GetFloat("hand_wrist_back", 0.07f), config::GetFloat("hand_wrist_in", 0.02f));
                }
                Log("fp: arms follow the controllers (left %s, right %s; hand offsets %s / %s)", in.profile[0], in.profile[1],
                    ControllerKind(in, 0) == 2 ? "psvr2" : ControllerKind(in, 0) == 1 ? "quest" : ControllerKind(in, 0) == 3 ? "index" : "other",
                    ControllerKind(in, 1) == 2 ? "psvr2" : ControllerKind(in, 1) == 1 ? "quest" : ControllerKind(in, 1) == 3 ? "index" : "other");
            }
        }
    } else {
        g_bodyValid = false;
        ManualIdle();  // GoW 2018 D-307 / D-308: not in gameplay F1
    }
    {
        static bool lastTurn = false;
        if (plan.bodyTurn != lastTurn) {
            lastTurn = plan.bodyTurn;
            Log("fp: body facing %s", plan.bodyTurn ? "follows the head (rendered root yaw)" : "released to the game");
        }
        // GoW 2018 log: "arms: frame N left=N right=N curlR(gN tN)" every 900 F1 frames
        static uint64_t armFrames = 0;
        if (mode == 1 && ++armFrames % 900 == 1)
            Log("arms: frame %llu left=%d right=%d curlR(g%.2f t%.2f) curl R %.2f %.2f %.2f %.2f %.2f",
                (unsigned long long)armFrames, plan.arm[0], plan.arm[1], in.hand[1].squeeze, in.hand[1].trigger,
                plan.curl[1][0], plan.curl[1][1], plan.curl[1][2], plan.curl[1][3], plan.curl[1][4]);
    }
    static uint64_t seq = 0;
    plan.seq = ++seq;
    PublishPlan(plan);
    if (mode == 1) {
        LookDownLog(base, s, plan.bodyYaw, Wrap(yaw + headYaw), root, hero);
        DrawBodyCullLog();
    }
    return mode;
}

// GoW 2018 D-271 (owner: "the mod doesn't remember when I change to first person during my playthrough - I restarted
// and it forgot"): both switches are kept in gowrvr.ini (first_person_walking / first_person_cutscenes) whenever they
// change, and come back once the first loading screen of the session ends (FpTick)
void FpSet(int which, bool on) {
    (which == 3 ? g_enF3 : g_enF1) = on;
    config::SetFloat(which == 3 ? "first_person_cutscenes" : "first_person_walking", on ? 1.f : 0.f);
    Log("fp: %s %s", which == 3 ? "F3 (cutscene first person)" : "F1 (gameplay first person)", on ? "ON" : "off");
}

void FpHideTest(bool on) { DrawBodyHideTest(on); }

void FpToggle(int which) { FpSet(which, !(which == 3 ? g_enF3 : g_enF1).load()); }

bool FpEnabled(int which) { return (which == 3 ? g_enF3 : g_enF1).load(); }
uint8_t* FpHeroObject() {
    uint8_t* skel = nullptr;
    return HeroObject(&skel);
}

int PlayerCharacter() { return g_playerChar.load(); }
bool BothHandsCarryNow() { return g_bothCarrySeen && GetTickCount64() - g_bothCarrySeen < 300; }
bool SnowballNow() { return g_snowballSeen && GetTickCount64() - g_snowballSeen < 300; }
bool PlayerRootPos(float out[3]) {
    const ULONGLONG at = g_rootAt.load();
    if (!at || GetTickCount64() - at > 250 || !g_playerChar.load()) return false;
    out[0] = g_rootPos[0].load();
    out[1] = g_rootPos[1].load();
    out[2] = g_rootPos[2].load();
    return true;
}
const char* PlayerCharacterName(int c) {
    return c == 1 ? "Kratos" : c == 2 ? "Atreus" : c == 3 ? "young Atreus" : "nobody";
}

int FpMode() { return g_mode.load(); }

float FpViewYaw() { return g_viewYaw; }
float FpLookYaw() { return g_lookYaw.load(); }
bool InShop() { return g_inShop.load(); }
bool SceneAnimating() { return g_sceneAnimating.load(); }
bool OnCableFerry() {
    const ULONGLONG t = g_ferrySeen.load();
    return t && GetTickCount64() - t < 500;
}
void FpBodyPivot(float* right, float* back) {
    *right = g_pivot[0].load();
    *back = g_pivot[1].load();
}

const char* FpAnimName() { return g_anim; }
bool InCinematic() { return Cinematic(); }
// D-288 (a Meta Quest 2 player 2018: "when I hold the axe with my hand pointing forward its top points backward"): the VR
// settings row "Hand angle" = hand_pitch_<this controller kind>, 5 degrees a click, saved; read live by the hand frame
static int HandPitchKey(char (&key)[48]) {
    static const char* kKinds[4] = {"other", "quest", "psvr2", "index"};
    const vr::InputSnapshot in = vr::XrInput();  // (also in the menus, before any gameplay frame)
    const int kind = ControllerKind(in, 1) & 3;
    sprintf_s(key, "hand_pitch_%s", kKinds[kind]);
    return kind;
}
float HandAngle() {
    char key[48];
    const int kind = HandPitchKey(key);
    return config::GetFloat(key, kPitchDefault[kind]);
}
void HandAngleAdjust(float deg) {
    char key[48];
    const int kind = HandPitchKey(key);
    const float v = config::GetFloat(key, kPitchDefault[kind]) + deg;
    config::SetFloat(key, v);
    Log("arms: %s = %.0f deg (VR settings: Hand angle)", key, v);
}

void FpStatus() {
    Log("fp: mode %d (F1 %s, F3 %s) hero skeleton %p, view yaw %.1f deg, body yaw %.1f deg, turning %s", g_mode.load(),
        g_enF1 ? "on" : "off", g_enF3 ? "on" : "off", (void*)g_hj.skel, g_viewYaw * 57.2958f, g_bodyYaw * 57.2958f,
        SnapMode() ? "snap" : "smooth");
    {
        unsigned ago = 0;
        const int d = AtreusAnimalDrawn(60000, &ago);
        char when[48] = "";
        if (d) sprintf_s(when, "%u ms ago", ago);
        Log("fp: Atreus' animal form %s (you play %s; last drawn: %s%s)", g_animalForm == 1 ? "BEAR - third person" :
            g_animalForm == 2 ? "WOLF - third person" : "none", g_playerAnimal.load() == 1 ? "the bear" :
            g_playerAnimal.load() == 2 ? "the wolf" : PlayerCharacterName(g_playerChar.load()),
            d == 1 ? "the bear " : d == 2 ? "the wolf " : "none in the last 60 s", when);
    }
    DrawBodyStatus();
}

}  // namespace gowvr::fp
