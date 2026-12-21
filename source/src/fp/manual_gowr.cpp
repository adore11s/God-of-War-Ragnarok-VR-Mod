// GoW 2018 D-307 manual climbing / D-308 manual rowing in GoWR (fp/manual_gowr.h). 2018's fp/manual.cpp ported as it is
// (rules, defaults, log lines, its decisions D-307 .. D-307k / D-308 .. D-308k); only what Ragnarok needs changed: the
// traversal record's place and layout, Kratos' joints (handed in by fp_gowr), the boat's seated state, the stick frame.
#include "manual_gowr.h"
#include "combat_gowr.h"
#include "climbrules.h"
#include "drawplan.h"
#include "fp_gowr.h"
#include "paddlegrips.h"  // (the constants only - fp/paddlerules.h's vec3.h would clash with this file's own V3)
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../vr/xr.h"
#include "../stereo/r1gowr.h"
#include <windows.h>
#include <Xinput.h>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gowvr::input { bool GripHeld(int h); }
namespace gowvr::fp {
bool CombatTimeScaleWish(int owner, float scale);  // combat_gowr: the D-203 time-scale arbiter (owner 2 = getting on)
int BoatDockState();                                // drawbody_gowr: the boat's docking state (2 = seated)
namespace {

struct V3 { float x, y, z; };
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Len(V3 a) { return sqrtf(Dot(a, a)); }
V3 Norm(V3 a) { const float l = Len(a); return l > 1e-6f ? a * (1.f / l) : V3{0.f, 0.f, 0.f}; }
V3 Pos(const Mat4& m) { return {m.m[3][0], m.m[3][1], m.m[3][2]}; }
V3 Flat(V3 a) { return {a.x, 0.f, a.z}; }
float Clamp1(float v) { return v < -1.f ? -1.f : v > 1.f ? 1.f : v; }
float Cfg(const char* k, float d) { return config::GetFloat(k, d); }
SHORT AxisS(float v) { return (SHORT)lrintf(Clamp1(v) * 32767.f); }
bool MotionControls() { return Cfg("motion_controls", 1.f) > 0.5f; }

constexpr uint64_t kTraversalListVa = 0x1425744c0ull;  // GoWR: the traversal records (sentinel = this address)
constexpr uint64_t kHandleResolveVa = 0x1405e3490ull;  // GoWR: the object-handle lookup (FUN_1409fae20 uses it)
constexpr uint64_t kPlayerRecordVa = 0x145b923f0ull;   // the player record (+8 = the transform object = the record key)

// ---- climbing kinds from Kratos' animation names: fp/climbrules.h (ropes / chains the game's own since 2026-12-01 -
// gowrvr.ini manual_climb_rope 1 = by hand)
const char* ClimbName(Climb c) {
    switch (c) {
        case Climb::Rope: return "rope / chain";
        case Climb::Wall: return "wall (up / down / sideways)";
        case Climb::Ledge: return "ledge (sideways)";
        case Climb::Enter: return "getting on";
        case Climb::Other: return "a climbing move of the game's own";
        default: return "none";
    }
}
Climb ClassifyAnim(const char* a) {
    static const bool ropeByHand = Cfg("manual_climb_rope", 0.f) > 0.5f;
    return ClassifyClimbAnim(a, ropeByHand);
}
// D-307h: the game's own moves INSIDE a climb - the section changes (HOD), the corner turns (90 / 45), navClimbTrans* - keep
// the climb by hand going; exits, jumps, traverse jumps and the peek-over stay the game's
bool ClimbTransfer(const char* a, bool* corner) {
    if (!a || !a[0]) return false;
    char s[96];
    size_t i = 0;
    for (; a[i] && a[i] != '#' && i < sizeof(s) - 1; ++i) s[i] = (char)tolower((unsigned char)a[i]);
    s[i] = 0;
    auto starts = [&](const char* p) { return strncmp(s, p, strlen(p)) == 0; };
    auto has = [&](const char* p) { return strstr(s, p) != nullptr; };
    if (!(starts("navclimbwall") || starts("navclimboverhang") || starts("navclimbtrans"))) return false;
    if (has("exit") || has("jump") || has("traverse") || has("peekover")) return false;
    const bool turn = has("90") || has("45");
    if (!(turn || has("hod") || has("trans"))) return false;
    if (corner) *corner = turn;
    return true;
}

// ---- Kratos' traversal record (GoWR, see manual_gowr.h) ----------------------------------------------------------------
struct TravInfo {
    bool found = false, onPath = false, choice = false;
    char type[48] = "";
    V3 left{}, up{}, fwd{}, pos{};
};
using PFN_Resolve = void*(__fastcall*)(uint64_t* handle);
void ReadTraversalSeh(TravInfo* t) {
    __try {
        uint8_t* rec = *(uint8_t**)GameVa(kPlayerRecordVa);
        uint8_t* key = rec ? *(uint8_t**)(rec + 8) : nullptr;
        if (!key) return;
        uint8_t* head = (uint8_t*)GameVa(kTraversalListVa);
        uint8_t* node = *(uint8_t**)head;
        for (int i = 0; i < 512 && node && node != head; ++i, node = *(uint8_t**)node) {
            if (*(uint8_t**)(node + 0x18) != key) continue;
            t->found = true;
            t->onPath = ((PFN_Resolve)GameVa(kHandleResolveVa))((uint64_t*)(node + 0x20)) != nullptr;
            const uint64_t data = *(const uint64_t*)(node + 0x38);
            if (data) {
                // (GoWR keeps a handle and its data, not 2018's type-name string: named by the data's address)
                sprintf_s(t->type, "climb %llx", (unsigned long long)(data & 0xffffffffffull));
                const float* f = (const float*)(node + 0x40);
                t->left = {f[0], f[1], f[2]};
                t->up = {f[4], f[5], f[6]};
                t->fwd = {f[8], f[9], f[10]};
                t->pos = {f[12], f[13], f[14]};
                t->choice = t->pos.x == t->pos.x && fabsf(t->pos.x) + fabsf(t->pos.y) + fabsf(t->pos.z) > 1.f;
            }
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        t->found = false;
    }
}
bool ReadTraversal(TravInfo* t) {
    ReadTraversalSeh(t);
    return t->found;
}

// ---- shared state ---------------------------------------------------------------------------------------------------
std::atomic<bool> g_climbActive{false}, g_rowActive{false}, g_rowMode{false}, g_standCalm{false};
std::atomic<float> g_poseW{0.f};
std::atomic<int> g_poseKind{0};
std::atomic<float> g_hook[2] = {0.f, 0.f}, g_fist[2] = {0.f, 0.f};
std::atomic<float> g_climbX{0.f}, g_climbY{0.f}, g_rowX{0.f}, g_rowY{0.f};
std::atomic<ULONGLONG> g_entryPulseUntil{0};
std::atomic<int> g_rowSide{1};  // +1 paddle on the right, -1 on the left (Y flips it)
// GoW 2018 D-308b (GoWR 2026-12-10, fp/paddlerules.h): the shaft's direction from the top hand to the lower one (world, smoothed
// 0.08 s) for drawbody, which puts both wrists on the paddle's grips and the paddle in the drawn top fist
std::atomic<float> g_rowDir[3] = {0.f, -1.f, 0.f};
std::atomic<bool> g_rowDirOk{false};

// ---- climbing -------------------------------------------------------------------------------------------------------
struct ClimbState {
    Climb kind = Climb::None;
    bool engaged = false;
    bool pin[2] = {false, false}, pinPrev[2] = {false, false}, zone[2] = {false, false}, gripPrev[2] = {false, false};
    V3 pinP[2]{}, lastHand[2]{};
    bool haveLast[2] = {false, false};
    V3 lastBase{}, lastRoot{};
    bool haveBase = false, haveRoot = false;
    float req[2] = {0.f, 0.f};  // metres still to climb: up, right
    bool everGripped = false;
    ULONGLONG noGripSince = 0;
    bool haveSurf = false;
    V3 surfP{};
    V3 wallIn{0.f, 0.f, 1.f};
    bool haveChoiceIn = false;
    V3 choiceIn{};
    char choiceType[48] = "";
    float pulled = 0.f, consumed = 0.f;
    ULONGLONG engagedAt = 0;
    bool autoHold[2] = {false, false}, needAuto = false, holdGripPrev[2] = {false, false}, waitRelease[2] = {false, false};
    bool fromEnter = false, inTransfer = false, noGrab = false;
    ULONGLONG stillSince = 0, rootStillSince = 0;
    float coast[3] = {0.f, 0.f, 0.f};
    bool releaseOpen = false;
    V3 releaseRoot{};
    float releaseDir[2] = {0.f, 0.f};
    float lastStick[2] = {0.f, 0.f};
    V3 bodyOff{}, push{}, backV{}, bodyBack{};
    float ropeAhead = 0.f, clearDist = 0.f, lastStickY = 0.f;
} g_c;
std::atomic<float> g_viewPush[3] = {0.f, 0.f, 0.f};
std::atomic<bool> g_viewPushOn{false};
std::atomic<float> g_padStick[2] = {0.f, 0.f};
std::atomic<float> g_bodyOff[3] = {0.f, 0.f, 0.f};
std::atomic<bool> g_bodyOffOn{false};
bool g_enterBoost = false;
// D-307g / D-307j: the rope / chain grab line against the line through Kratos' animated palms (-0.37 = toward his back)
float g_lineF = 0.f, g_lineR = 0.f;
bool g_lineLoaded = false, g_lineDirty = false;
int g_lineGrabs = 0;
void RopeLineLoad() {
    if (g_lineLoaded) return;
    g_lineLoaded = true;
    g_lineF = Cfg("climb_rope_line_f", -0.37f);
    g_lineR = Cfg("climb_rope_line_r", 0.f);
}
void RopeLineSave() {
    if (!g_lineDirty) return;
    g_lineDirty = false;
    config::SetFloats({{"climb_rope_line_f", g_lineF}, {"climb_rope_line_r", g_lineR}});
    Log("manual climb: the rope / chain grab line saved - %.2f m %s and %.2f m %s of Kratos' palms (%d grabs this climb)",
        fabsf(g_lineF), g_lineF < 0.f ? "toward his back" : "toward the chain's far side", fabsf(g_lineR),
        g_lineR < 0.f ? "to his left" : "to his right", g_lineGrabs);
    g_lineGrabs = 0;
}
void ClimbReset() {
    RopeLineSave();
    for (int h = 0; h < 2; ++h) {
        g_c.pin[h] = g_c.pinPrev[h] = g_c.zone[h] = g_c.haveLast[h] = false;
        g_hook[h] = 0.f;
        g_fist[h] = 0.f;
    }
    g_c.haveBase = g_c.haveRoot = g_c.haveSurf = g_c.engaged = false;
    g_c.req[0] = g_c.req[1] = 0.f;
    g_c.everGripped = false;
    g_c.noGripSince = 0;
    g_c.pulled = g_c.consumed = 0.f;
    g_c.autoHold[0] = g_c.autoHold[1] = g_c.needAuto = false;
    g_c.waitRelease[0] = g_c.waitRelease[1] = false;
    g_c.stillSince = g_c.rootStillSince = 0;
    g_c.releaseOpen = false;
    g_c.lastStick[0] = g_c.lastStick[1] = 0.f;
    g_climbActive = false;
    g_climbX = g_climbY = 0.f;
}

void ClimbTick(Mat4 hands[2], const bool valid[2], bool wallsSkip[2], const Mat4& base, const Mat4& head, float dt,
               ULONGLONG now, const ManualFrame& f) {
    const char* prim = f.prim ? f.prim : "";
    const bool opt = Cfg("manual_climb", 0.f) > 0.5f && MotionControls() && !InBoat();
    Climb kind = ClassifyAnim(prim);
    if (kind == Climb::Enter && !g_c.engaged) g_c.fromEnter = true;
    {   // D-307h: a game move inside the climb by hand keeps it going
        bool corner = false;
        const bool tr = opt && g_c.engaged && (kind == Climb::Other || kind == Climb::Enter) && ClimbTransfer(prim, &corner);
        if (tr) {
            if (!g_c.inTransfer) {
                g_c.inTransfer = true;
                static int logs = 0;
                if (logs++ < 200)
                    Log("manual climb: the game's move '%s' inside the climb - the hands stay yours%s (D-307h)", prim,
                        corner ? ", the holds let go round the corner" : "");
                if (corner) {
                    for (int h = 0; h < 2; ++h) { g_c.pin[h] = g_c.autoHold[h] = false; g_c.waitRelease[h] = false; }
                    g_c.noGrab = true;
                    g_c.haveSurf = false;
                }
            }
            kind = g_c.kind;
        } else if (g_c.inTransfer) {
            g_c.inTransfer = false;
            g_c.noGrab = false;
        }
    }
    if (kind != g_c.kind) {
        static int logs = 0;
        if (opt && logs++ < 200) Log("manual climb: %s ('%s')", ClimbName(kind), prim);
    }
    {   // getting on: the game's own entry move, played fast (the D-203 time-scale arbiter, owner 2)
        const bool want = opt && kind == Climb::Enter;
        if (want != g_enterBoost) {
            const float sp = fminf(fmaxf(Cfg("climb_enter_speed", 4.f), 1.f), 10.f);
            if (CombatTimeScaleWish(2, want ? sp : 0.f)) g_enterBoost = want;
            if (want) Log("manual climb: getting on at %.1fx speed", sp);
        }
    }
    const float gy = f.rootYaw;
    const V3 root = Pos(f.root);
    const V3 fwd{-sinf(gy), 0.f, -cosf(gy)}, right{cosf(gy), 0.f, -sinf(gy)};
    const V3 basePos = Pos(base);
    TravInfo t;
    const bool travOk = opt && ReadTraversal(&t);
    if (travOk && t.choice && kind == Climb::None) {
        V3 in = Norm(Flat(t.fwd));
        if (Len(in) > 0.5f) {
            if (Dot(in, fwd) < 0.f) in = in * -1.f;
            g_c.choiceIn = in;
            g_c.haveChoiceIn = true;
        }
        if (strcmp(t.type, g_c.choiceType) != 0) {
            memcpy(g_c.choiceType, t.type, sizeof(t.type));
            static int logs = 0;
            if (logs++ < 120)
                Log("manual climb: the game offers '%s' at (%.2f %.2f %.2f), %.2f m from Kratos, forward (%.2f %.2f %.2f) up "
                    "(%.2f %.2f %.2f)", t.type, t.pos.x, t.pos.y, t.pos.z, Len(t.pos - root), t.fwd.x, t.fwd.y, t.fwd.z,
                    t.up.x, t.up.y, t.up.z);
        }
    } else if (travOk && !t.choice && kind == Climb::None && g_c.choiceType[0]) {
        g_c.choiceType[0] = 0;
    }

    // ---- on the ground: a grip reaching for the climb the game offers -> its climb button
    if (opt && kind == Climb::None && !CombatBusy()) {
        static ULONGLONG cool = 0;
        static const float reach = fmaxf(Cfg("climb_entry_reach_m", 1.2f), 0.3f);
        for (int h = 0; h < 2; ++h) {
            const bool grip = input::GripHeld(h);
            const bool edge = grip && !g_c.gripPrev[h];
            g_c.gripPrev[h] = grip;
            if (!edge || !valid[h] || now < cool) continue;
            const V3 hp = Pos(hands[h]);
            const float ahead = Dot(hp - basePos, fwd);
            if (ahead < 0.2f) continue;  // a grip at the body (shield, fists, the over-shoulder grab) is not a reach
            const float off = travOk && t.choice ? Len(Flat(hp - t.pos)) : 99.f;
            static int logs = 0;
            if (travOk && t.choice && off < reach) {
                g_entryPulseUntil = now + 150;
                cool = now + 1000;
                vr::XrHaptic(h, 0.45f, 0.05f);
                if (logs++ < 120)
                    Log("manual climb: %s hand gripped %.2f m from the offered '%s' -> the game's climb button", h ? "right" : "left",
                        off, t.type);
            } else if (logs++ < 120) {
                Log("manual climb: %s hand gripped ahead (%.2f m) - %s", h ? "right" : "left", ahead,
                    !travOk ? "no traversal record for Kratos" : !t.choice ? "the game offers no climb here"
                                                                            : "too far from the offered climb");
            }
        }
    } else {
        for (int h = 0; h < 2; ++h) g_c.gripPrev[h] = input::GripHeld(h);
    }

    const bool engage = opt && (kind == Climb::Rope || kind == Climb::Wall || kind == Climb::Ledge);
    if (!engage) {
        if (g_c.engaged) {
            Log("manual climb: hands back to the game (%s, '%s') - our stick up %.2f, the player's stick %.2f %.2f, the "
                "drawn body %.2f m from the game's (view pushed back %.2f m)", ClimbName(kind), prim, g_c.lastStickY,
                g_padStick[0].load(), g_padStick[1].load(), Len(g_c.bodyOff + g_c.push), Len(g_c.push));
            ClimbReset();
        }
        g_climbActive = false;
        g_climbX = g_climbY = 0.f;
        g_c.kind = kind;
        if (g_bodyOffOn.load() || g_viewPushOn.load()) {  // the body and the view ease back (0.1 / 0.2 s)
            g_c.bodyOff = g_c.bodyOff * expf(-dt / 0.1f);
            g_c.push = g_c.push * expf(-dt / 0.2f);
            g_c.backV = g_c.backV * expf(-dt / 0.2f);
            g_c.bodyBack = g_c.bodyBack * expf(-dt / 0.2f);
            if (Len(g_c.bodyOff) < 0.005f && Len(g_c.push) < 0.005f && Len(g_c.bodyBack) < 0.005f) {
                g_c.bodyOff = g_c.push = g_c.backV = g_c.bodyBack = V3{0.f, 0.f, 0.f};
                g_bodyOffOn = g_viewPushOn = false;
            }
            const V3 o = g_c.bodyOff + g_c.push + g_c.bodyBack;
            g_bodyOff[0] = o.x; g_bodyOff[1] = o.y; g_bodyOff[2] = o.z;
            g_viewPush[0] = g_c.push.x; g_viewPush[1] = g_c.push.y; g_viewPush[2] = g_c.push.z;
        }
        return;
    }
    if (!g_c.engaged) {
        g_c.engaged = true;
        g_c.engagedAt = now;
        g_c.haveSurf = false;
        // D-307h / D-307j: the starting holds only right after the game's getting-on move, and off by default
        g_c.needAuto = Cfg("climb_start_holds", 0.f) > 0.5f && g_c.fromEnter;
        g_c.fromEnter = false;
        for (int h = 0; h < 2; ++h) g_c.holdGripPrev[h] = input::GripHeld(h);
        Log("manual climb: ON - %s; %s, grip to hold, pull to climb", ClimbName(kind),
            g_c.needAuto ? "both hands start on it at head height (a grip press lets a hand go)"
                         : "no starting holds (not just got on) - a held grip takes hold");
    }
    g_c.kind = kind;
    g_climbActive = true;
    const V3 headP = Pos(head);

    // ---- the surface: Kratos' own animated holds (his palms) give where it is; the game's offered choice (or his
    // facing) which way it faces
    g_c.wallIn = g_c.haveChoiceIn && Dot(g_c.choiceIn, fwd) > 0.5f ? g_c.choiceIn : fwd;
    const bool pl = f.palmValid[0], pr = f.palmValid[1];
    if (pl || pr) {
        const V3 pa[2] = {{f.palm[0][0], f.palm[0][1], f.palm[0][2]}, {f.palm[1][0], f.palm[1][1], f.palm[1][2]}};
        V3 c = pl && pr ? (pa[0] + pa[1]) * 0.5f : pl ? pa[0] : pa[1];
        if (kind == Climb::Rope) {  // D-307f / g / j: the rope's grab line behind his palms
            RopeLineLoad();
            const V3 fl = Norm(Flat(g_c.wallIn)), rg{-fl.z, 0.f, fl.x};
            c = c + fl * g_lineF + rg * g_lineR;
        }
        const float k = g_c.haveSurf ? 1.f - expf(-dt / 0.15f) : 1.f;
        const float kh = g_c.haveSurf ? 1.f - expf(-dt / (kind == Climb::Rope ? 0.6f : 0.15f)) : 1.f;
        g_c.surfP.x += (c.x - g_c.surfP.x) * kh;
        g_c.surfP.y += (c.y - g_c.surfP.y) * k;
        g_c.surfP.z += (c.z - g_c.surfP.z) * kh;
        g_c.haveSurf = true;
    }
    if (!g_c.haveSurf) { g_climbX = g_climbY = 0.f; return; }

    auto onSurface = [&](V3 p) {
        if (kind == Climb::Rope) return V3{g_c.surfP.x, p.y, g_c.surfP.z};
        V3 q = p - g_c.wallIn * Dot(p - g_c.surfP, g_c.wallIn);
        if (kind == Climb::Ledge) q.y = g_c.surfP.y;
        return q;
    };
    if (g_c.needAuto) {  // D-307b starting holds (D-307j: off by default)
        g_c.needAuto = false;
        for (int h = 0; h < 2; ++h) {
            const float sideH = h ? 1.f : -1.f;
            V3 p = headP + right * (0.22f * sideH);
            if (kind == Climb::Rope) p = V3{headP.x, headP.y + (h ? 0.12f : -0.05f), headP.z};
            else p.y = headP.y + 0.05f;
            g_c.pinP[h] = onSurface(p);
            g_c.pin[h] = g_c.autoHold[h] = true;
            g_c.pinPrev[h] = false;
        }
        Log("manual climb: both hands start on the %s at head height (%.2f)", kind == Climb::Rope ? "rope" : kind == Climb::Ledge
            ? "ledge" : "wall", headP.y);
    }

    // ---- hands: held where they took hold on the surface, free otherwise
    static const float ropeGrab = Cfg("rope_grab_m", 0.25f), wallGrab = Cfg("wall_grab_m", 0.15f),
                       ledgeGrab = Cfg("ledge_grab_m", 0.15f), slip = fmaxf(Cfg("climb_slip_m", 0.45f), 0.15f),
                       span = Cfg("climb_span_m", 1.1f);
    V3 pull{0.f, 0.f, 0.f};
    int pulling = 0;
    const V3 dBase = g_c.haveBase ? basePos - g_c.lastBase : V3{0.f, 0.f, 0.f};
    for (int h = 0; h < 2; ++h) {
        const bool grip = input::GripHeld(h);
        const bool press = grip && !g_c.holdGripPrev[h];
        g_c.holdGripPrev[h] = grip;
        if (!valid[h]) { if (!g_c.autoHold[h]) g_c.pin[h] = false; g_c.haveLast[h] = false; continue; }
        const V3 hp = Pos(hands[h]);
        if (g_c.autoHold[h] && press) {
            g_c.autoHold[h] = g_c.pin[h] = false;
            g_c.waitRelease[h] = true;
            vr::XrHaptic(h, 0.2f, 0.03f);
            Log("manual climb: %s hand lets go of its starting hold", h ? "right" : "left");
        }
        if (!grip) g_c.waitRelease[h] = false;
        const V3 proj = onSurface(hp);
        bool zone = false;
        if (kind == Climb::Rope) {
            zone = Len(Flat(hp - g_c.surfP)) < ropeGrab && fabsf(hp.y - g_c.surfP.y) < span;
        } else {
            const float into = Dot(hp - g_c.surfP, g_c.wallIn);
            const V3 along = proj - g_c.surfP;
            zone = kind == Climb::Ledge ? into > -wallGrab && fabsf(hp.y - g_c.surfP.y) < ledgeGrab && Len(Flat(along)) < span
                                        : into > -wallGrab && Len(along) < span;
        }
        if (zone && !g_c.zone[h] && !g_c.pin[h]) vr::XrHaptic(h, 0.12f, 0.02f);  // a hold within reach
        g_c.zone[h] = zone;
        if (!g_c.autoHold[h]) {
            if (grip && !g_c.pin[h] && zone && !g_c.waitRelease[h] && !g_c.noGrab) {
                g_c.pin[h] = true;
                g_c.pinP[h] = proj;
                if (kind == Climb::Rope) {  // D-307g: the hold is where the hand closed
                    g_c.pinP[h] = hp;
                    const V3 fl = Norm(Flat(g_c.wallIn)), rg{-fl.z, 0.f, fl.x};
                    const V3 e = Flat(hp - g_c.surfP);
                    const float ef = Dot(e, fl), er = Dot(e, rg);
                    static const float learn = fminf(fmaxf(Cfg("climb_rope_line_learn", 0.f), 0.f), 1.f);  // D-307j: off
                    g_lineF = fminf(fmaxf(g_lineF + learn * ef, -0.5f), 0.25f);
                    g_lineR = fminf(fmaxf(g_lineR + learn * er, -0.25f), 0.25f);
                    if (learn > 0.f) g_lineDirty = true;
                    ++g_lineGrabs;
                    static int glogs = 0;
                    if (glogs++ < 200)
                        Log("manual climb:   the grab %.2f m %s / %.2f m %s of the grab line -> the line now %.2f m %s, %.2f m "
                            "%s of Kratos' palms (D-307g)", fabsf(ef), ef < 0.f ? "toward his back" : "toward the far side",
                            fabsf(er), er < 0.f ? "left" : "right", fabsf(g_lineF), g_lineF < 0.f ? "back" : "forward",
                            fabsf(g_lineR), g_lineR < 0.f ? "left" : "right");
                }
                g_c.everGripped = true;
                vr::XrHaptic(h, 0.55f, 0.05f);
                const int o = 1 - h;  // D-307c: the other hand's starting hold lets go
                if (g_c.autoHold[o]) {
                    g_c.autoHold[o] = g_c.pin[o] = false;
                    g_c.waitRelease[o] = input::GripHeld(o);
                    vr::XrHaptic(o, 0.2f, 0.03f);
                    Log("manual climb: %s hand's starting hold let go (the %s hand took hold)", o ? "right" : "left",
                        h ? "right" : "left");
                }
                static int logs = 0;
                if (logs++ < 200)
                    Log("manual climb: %s hand holds the %s (%.2f m from Kratos' hold line)", h ? "right" : "left",
                        kind == Climb::Rope ? "rope" : kind == Climb::Ledge ? "ledge" : "wall", Len(proj - hp));
            } else if (!grip && g_c.pin[h]) {
                g_c.pin[h] = false;
                vr::XrHaptic(h, 0.15f, 0.02f);
            }
        }
        if (g_c.pin[h]) {
            {   // D-307i: starting holds / holds while the player's own stick moves Kratos ride along with the view's base
                const bool physStick = fabsf(g_padStick[0].load()) > 0.35f || fabsf(g_padStick[1].load()) > 0.35f;
                if (g_c.autoHold[h] || physStick) g_c.pinP[h] = g_c.pinP[h] + dBase;
            }
            const V3 off = hp - g_c.pinP[h];
            const float d = Len(off);
            if (!g_c.autoHold[h] && d > slip) {  // the hand pulled far from its hold: the hold slides along
                g_c.pinP[h] = g_c.pinP[h] + off * (1.f - slip / d);
                if (kind == Climb::Rope) { g_c.pinP[h].x = hp.x - off.x; g_c.pinP[h].z = hp.z - off.z; }
                if (kind == Climb::Ledge) g_c.pinP[h].y = g_c.surfP.y;
            }
            if (!g_c.autoHold[h] && g_c.pinPrev[h] && g_c.haveLast[h]) {
                pull = pull + ((hp - g_c.lastHand[h]) - dBase);
                ++pulling;
            }
            hands[h].m[3][0] = g_c.pinP[h].x;
            hands[h].m[3][1] = g_c.pinP[h].y;
            hands[h].m[3][2] = g_c.pinP[h].z;
            wallsSkip[h] = true;
        }
        g_c.lastHand[h] = hp;
        g_c.haveLast[h] = true;
        g_c.pinPrev[h] = g_c.pin[h];
        g_fist[h] = g_c.pin[h] && kind != Climb::Ledge ? (kind == Climb::Rope ? 1.f : 0.9f) : 0.f;
        g_hook[h] = g_c.pin[h] && kind == Climb::Ledge ? 1.f : 0.f;
    }
    g_c.lastBase = basePos;
    g_c.haveBase = true;
    // ---- pulls -> how far the body still has to move; the game's own movement uses it up (D-307b: never past zero)
    static const float reqMax = fmaxf(Cfg("climb_request_max", 0.5f), 0.1f);
    static const ULONGLONG settleMs = (ULONGLONG)fmaxf(Cfg("climb_settle_ms", 250.f), 0.f);
    if (pulling > 0) {
        pull = pull * (1.f / (float)pulling);
        g_c.req[0] -= pull.y;
        g_c.req[1] -= Dot(pull, right);
        g_c.pulled += Len(pull);
        if (Len(pull) / fmaxf(dt, 1e-3f) > 0.08f) g_c.stillSince = 0;
        else if (!g_c.stillSince) g_c.stillSince = now;
    } else {
        g_c.stillSince = g_c.stillSince ? g_c.stillSince : now;
    }
    if (g_c.haveRoot) {
        const V3 rd = root - g_c.lastRoot;
        if (Len(rd) > 0.002f) g_c.rootStillSince = 0;
        else if (!g_c.rootStillSince) g_c.rootStillSince = now;
        if (Len(rd) < 0.5f) {  // (a jump of the root is a teleport / a new path, not climbing)
            const float use[2] = {rd.y, Dot(rd, right)};
            for (int k = 0; k < 2; ++k) {
                const float before = g_c.req[k], after = before - use[k];
                g_c.req[k] = before > 0.f ? fmaxf(after, 0.f) : before < 0.f ? fminf(after, 0.f) : 0.f;
            }
            g_c.consumed += Len(rd);
        }
    }
    g_c.lastRoot = root;
    g_c.haveRoot = true;
    if (g_c.stillSince && now - g_c.stillSince >= settleMs && g_c.rootStillSince && now - g_c.rootStillSince >= 400)
        g_c.req[0] = g_c.req[1] = 0.f;
    if (kind == Climb::Rope) g_c.req[1] = 0.f;
    for (float& r : g_c.req) r = fminf(fmaxf(r, -reqMax), reqMax);
    // ---- letting go: D-307k - both hands off leaves Kratos where he is (2018's "climb down to the ground" is off by
    // default there, gowvr.ini climb_release_descend; not ported - GoWR has no ground ray of 2018's kind in the mod)
    if (g_c.pin[0] || g_c.pin[1]) g_c.noGripSince = 0;
    else if (g_c.everGripped && !g_c.noGripSince) g_c.noGripSince = now;
    // ---- the stick: what is left to climb, less the distance the game coasts on after a stop (learned per kind)
    static const float full = fmaxf(Cfg("climb_full_m", 0.15f), 0.02f), dead = Cfg("climb_dead_m", 0.03f);
    static const float sx = Cfg("climb_sign_x", 1.f) < 0.f ? -1.f : 1.f, sy = Cfg("climb_sign_y", 1.f) < 0.f ? -1.f : 1.f;
    const int ck = kind == Climb::Rope ? 0 : kind == Climb::Wall ? 1 : 2;
    float x = 0.f, y = 0.f;
    {
        const float mag = sqrtf(g_c.req[0] * g_c.req[0] + g_c.req[1] * g_c.req[1]);
        const float eff = mag - g_c.coast[ck];
        if (eff > dead && mag > 1e-4f) {
            const float k = fminf(eff / full, 1.f) / mag;
            x = Clamp1(g_c.req[1] * k) * sx;
            y = Clamp1(g_c.req[0] * k) * sy;
        }
    }
    {   // learn the coast
        const bool wasOn = g_c.lastStick[0] != 0.f || g_c.lastStick[1] != 0.f, isOn = x != 0.f || y != 0.f;
        if (wasOn && !isOn) {
            const float l = sqrtf(g_c.lastStick[0] * g_c.lastStick[0] + g_c.lastStick[1] * g_c.lastStick[1]);
            g_c.releaseOpen = true;
            g_c.releaseRoot = root;
            g_c.releaseDir[0] = g_c.lastStick[1] * sy / l;  // up
            g_c.releaseDir[1] = g_c.lastStick[0] * sx / l;  // right
        }
        if (isOn) g_c.releaseOpen = false;
        if (g_c.releaseOpen && g_c.rootStillSince && now - g_c.rootStillSince >= 150) {
            g_c.releaseOpen = false;
            const V3 d = root - g_c.releaseRoot;
            const float over = d.y * g_c.releaseDir[0] + Dot(d, right) * g_c.releaseDir[1];
            if (over > -0.05f && over < 0.6f) {
                const float prev = g_c.coast[ck];
                g_c.coast[ck] = fminf(fmaxf(prev + (over - prev) * 0.5f, 0.f), 0.3f);
                static int logs = 0;
                if (logs++ < 30)
                    Log("manual climb: the game coasted %.2f m after the stick let go (%s) - the stick now lets go %.2f m early",
                        over, ClimbName(kind), g_c.coast[ck]);
            }
        }
        g_c.lastStick[0] = x;
        g_c.lastStick[1] = y;
    }
    g_climbX = x;
    g_climbY = y;
    g_c.lastStickY = y;
    // ---- D-307c / d / e / i: the view kept clear of the rope / wall (pushed toward Kratos' back on a rope)
    {
        const V3 raw = headP - g_c.push;
        float dist;
        V3 away;
        if (kind == Climb::Rope) {
            const V3 d = Flat(raw - g_c.surfP);
            dist = Len(d);
            const V3 fl = Norm(Flat(g_c.wallIn));
            away = fl * -1.f;
            g_c.ropeAhead = Dot(g_c.surfP - raw, fl);
        } else {
            dist = Dot(g_c.surfP - raw, g_c.wallIn);
            away = g_c.wallIn * -1.f;
        }
        static const float ropeClear = Cfg("climb_rope_clear_m", 0.32f), wallClear = Cfg("climb_wall_clear_m", 0.35f),
                           wallBack = Cfg("climb_wall_back_m", 0.06f), ropeBack = Cfg("climb_rope_back_m", 0.16f);
        const float len = kind == Climb::Rope ? fmaxf(ropeClear - dist, 0.f) + ropeBack : fmaxf(wallClear - dist, 0.f) + wallBack;
        const V3 target = Flat(away) * fminf(len, 0.6f);
        const float k = 1.f - expf(-dt / 0.2f);
        g_c.push = g_c.push + (target - g_c.push) * k;
        const V3 backT = kind == Climb::Rope ? Flat(away) * fminf(ropeBack, fminf(len, 0.6f)) : V3{0.f, 0.f, 0.f};
        g_c.backV = g_c.backV + (backT - g_c.backV) * k;
        g_c.clearDist = dist;
        g_viewPush[0] = g_c.push.x; g_viewPush[1] = g_c.push.y; g_viewPush[2] = g_c.push.z;
        g_viewPushOn = true;
    }
    {   // D-307b: the drawn body follows the head, within the held hands' reach; D-307f: on a rope 0.10 m further back
        static const float follow = Cfg("climb_body_follow_m", 0.6f);
        V3 want = headP - basePos;
        V3 hz = Flat(want);
        if (Len(hz) > follow) hz = hz * (follow / Len(hz));
        want = V3{hz.x, fminf(fmaxf(want.y, -0.5f), 0.35f), hz.z};
        for (int it = 0; it < 2; ++it)
            for (int h = 0; h < 2; ++h) {
                if (!g_c.pin[h]) continue;
                const V3 sh = basePos + want + right * (h ? 0.2f : -0.2f) + V3{0.f, -0.13f, 0.f};
                const V3 d = g_c.pinP[h] - sh;
                const float dl = Len(d);
                if (dl > 0.62f) want = want + d * ((dl - 0.62f) / dl);
            }
        if (Cfg("climb_body_follow", 1.f) < 0.5f) want = V3{0.f, 0.f, 0.f};
        g_c.bodyOff = g_c.bodyOff + (want - g_c.bodyOff) * (1.f - expf(-dt / 0.08f));
        {
            static const float bodyBackM = Cfg("climb_rope_body_back_m", 0.10f);
            V3 bt = kind == Climb::Rope ? Norm(Flat(g_c.wallIn)) * -bodyBackM : V3{0.f, 0.f, 0.f};
            for (int h = 0; h < 2 && kind == Climb::Rope; ++h) {
                if (!g_c.pin[h]) continue;
                const V3 sh = basePos + g_c.bodyOff + g_c.push + bt + right * (h ? 0.2f : -0.2f) + V3{0.f, -0.13f, 0.f};
                const float over = Len(g_c.pinP[h] - sh) - 0.62f;
                if (over > 0.f) bt = bt * fmaxf(0.f, 1.f - over / fmaxf(bodyBackM, 0.01f));
            }
            g_c.bodyBack = g_c.bodyBack + (bt - g_c.bodyBack) * (1.f - expf(-dt / 0.2f));
        }
        V3 o = g_c.bodyOff + g_c.push;
        if (kind == Climb::Rope) {
            static const float ropeMax = Cfg("climb_rope_offset_m", 0.5f);
            const V3 hzo = Flat(o - g_c.backV);
            if (Len(hzo) > ropeMax) { const V3 c = hzo * (ropeMax / Len(hzo)) + Flat(g_c.backV); o.x = c.x; o.z = c.z; }
        }
        o = o + g_c.bodyBack;
        g_bodyOff[0] = o.x;
        g_bodyOff[1] = o.y;
        g_bodyOff[2] = o.z;
        g_bodyOffOn = true;
    }
    static ULONGLONG tLog = 0;
    if (now - tLog >= 5000) {
        tLog = now;
        Log("manual climb: %s, holding L %d%s R %d%s, to climb up %.2f right %.2f m, stick %.2f %.2f, pulled %.2f m, the game "
            "moved %.2f m (last 5 s), body toward the head (%.2f %.2f %.2f), the head %.2f m from the %s%s, view pushed back "
            "%.2f m (%.2f %.2f)", ClimbName(kind), (int)g_c.pin[0], g_c.autoHold[0] ? " (start)" : "", (int)g_c.pin[1],
            g_c.autoHold[1] ? " (start)" : "", g_c.req[0], g_c.req[1], x, y, g_c.pulled, g_c.consumed, g_c.bodyOff.x,
            g_c.bodyOff.y, g_c.bodyOff.z, g_c.clearDist, kind == Climb::Rope ? "rope" : "wall",
            kind == Climb::Rope ? (g_c.ropeAhead >= 0.f ? " (in front of it)" : " (PAST it)") : "", Len(g_c.push), g_c.push.x,
            g_c.push.z);
        if (kind == Climb::Rope)
            Log("manual climb:   the grab line %.2f m %s / %.2f m %s of Kratos' palms; the view and body pushed back %.2f m "
                "(%.2f of it the fixed back-off, D-307i), the drawn body %.2f m further back than the view (D-307f / g)",
                fabsf(g_lineF), g_lineF < 0.f ? "back" : "forward", fabsf(g_lineR), g_lineR < 0.f ? "left" : "right",
                Len(g_c.push), Len(g_c.backV), Len(g_c.bodyBack));
        g_c.pulled = g_c.consumed = 0.f;
    }
}

// ---- rowing (2018 D-308 .. D-308k: the paddle in the hands, the glide; D-315 (v0.3.0): any stroke through the water pushes, the left stick steers) ----
struct RowState {
    bool seated = false, active = false;
    ULONGLONG seatedAt = 0;
    V3 lastBlade{}, lastBase{}, lastBladeLocal{};
    bool haveLast = false, inWater = false;
    float drive = 0.f, turn = 0.f;
    int strokes = 0;
    float minBlade = 1e9f, maxBlade = -1e9f;
    ULONGLONG rudderSince = 0;
    bool ruddering = false;
    float dipWide = 0.f, bladeSpeed = 0.f;
    ULONGLONG stillSince = 0;
    bool stopped = false;     // (unused since GoW 2018 D-315)
    V3 strokeDir{};           // D-315: this stroke's direction in the view base's frame (a reversal = a new stroke)
    bool haveStrokeDir = false;
    V3 dir{};
    bool haveDir = false;
    float dipBack = 0.f;
    bool dipBoosted = false;
    char lastAnim[64] = "";
} g_r;

V3 ToBase(V3 p, const Mat4& base) {  // a world point in the view base's frame (rigid: transposed rotation)
    const V3 d = p - Pos(base);
    return {d.x * base.m[0][0] + d.y * base.m[0][1] + d.z * base.m[0][2], d.x * base.m[1][0] + d.y * base.m[1][1] + d.z * base.m[1][2],
            d.x * base.m[2][0] + d.y * base.m[2][1] + d.z * base.m[2][2]};
}

void RowTick(Mat4 hands[2], const bool valid[2], const Mat4& base, float dt, ULONGLONG now, const ManualFrame& f) {
    const bool opt = Cfg("manual_row", 0.f) > 0.5f && MotionControls();
    g_rowMode = opt && InBoat();
    char lp[96];
    size_t ci = 0;
    for (; f.prim && f.prim[ci] && f.prim[ci] != '#' && ci < sizeof(lp) - 1; ++ci) lp[ci] = (char)tolower((unsigned char)f.prim[ci]);
    lp[ci] = 0;
    // GoWR: the boat's docking state 2 = seated (its boarding / leaving moves are not 2018's navBoat* names); a boarding /
    // leaving move by its name still ends it (enter, exit, dock, push off)
    const bool rowMove = strstr(lp, "row") != nullptr;
    const bool boarding = !rowMove && (strstr(lp, "enter") || strstr(lp, "exit") || strstr(lp, "dock") || strstr(lp, "pushoff"));
    const bool seatedNow = InBoat() && BoatDockState() == 2 && !boarding;
    if (InBoat() && strcmp(lp, g_r.lastAnim) != 0) {  // (evidence: GoWR's boat animations, by name)
        strncpy_s(g_r.lastAnim, lp, _TRUNCATE);
        static int logs = 0;
        if (opt && logs++ < 80) Log("manual row: in the boat, anim '%s', dock state %d%s", lp, BoatDockState(), seatedNow ? " (seated)" : "");
    }
    if (!seatedNow) g_r.seated = false;
    else if (!g_r.seated) { g_r.seated = true; g_r.seatedAt = now; }
    if (!opt || !g_r.seated) {
        if (g_r.active) {
            Log("manual row: OFF (%s) - the fists open", !opt ? "option / motion controls off or left the boat" : "boarding / leaving");
            for (int h = 0; h < 2; ++h) { g_fist[h] = 0.f; g_hook[h] = 0.f; }  // D-308h
        }
        g_r.stillSince = 0;
        g_r.stopped = false;
        g_r.bladeSpeed = 0.f;
        g_r.active = false;
        g_rowActive = false;
        g_rowX = g_rowY = 0.f;
        g_r.drive = g_r.turn = 0.f;
        g_r.haveLast = false;
        g_r.haveDir = false;
        g_rowDirOk = false;
        return;
    }
    if (!g_r.active) {
        g_r.active = true;
        Log("manual row: ON - paddle on the %s (Y flips it), held in both hands", g_rowSide.load() > 0 ? "right" : "left");
    }
    g_rowActive = true;
    if (!valid[0] || !valid[1]) { g_rowX = g_rowY = 0.f; g_rowDirOk = false; return; }
    const int side = g_rowSide.load() >= 0 ? 1 : -1;
    const int low = side > 0 ? 1 : 0, top = 1 - low;
    for (int h = 0; h < 2; ++h) { g_fist[h] = 1.f; g_hook[h] = 0.f; }
    const float gy = f.rootYaw;
    const V3 root = Pos(f.root);
    const V3 fwd{-sinf(gy), 0.f, -cosf(gy)}, right{cosf(gy), 0.f, -sinf(gy)};
    const V3 basePos = Pos(base);
    const V3 topP = Pos(hands[top]), lowP = Pos(hands[low]);
    {
        V3 d = lowP - topP;
        if (Len(d) > 0.08f) {
            d = Norm(d);
            if (!g_r.haveDir) { g_r.dir = d; g_r.haveDir = true; }
            else g_r.dir = Norm(g_r.dir + (d - g_r.dir) * (1.f - expf(-dt / 0.08f)));
        }
    }
    if (!g_r.haveDir) { g_rowX = g_rowY = 0.f; g_rowDirOk = false; return; }
    const V3 axis = g_r.dir;
    for (int i = 0; i < 3; ++i) g_rowDir[i] = i == 0 ? axis.x : i == 1 ? axis.y : axis.z;
    g_rowDirOk = true;
    // GoWR 2026-12-10 (tools/re/paddle_gowr.py, the game's own paddle and stroke clips; the paddle now drawn in the hands): the
    // blade's middle on the DRAWN paddle - its own length from the top hand (the game's hold puts the top wrist at the
    // paddle's z +0.743 on his right / +0.708 on his left, the blade's middle is at z -0.469: 1.21 / 1.18 m; 2018's estimate,
    // grips 0.82 + blade end 0.9 - 0.2 = 1.52 m, was past the blade's tip, 1.49 m from the T-grip). The water: the game's own strokes (navBoatRowSlowRF / FastRF / SlowLF / FastLF) put the blade's middle into
    // the water at the catch and out of it at the exit of each pull - those heights, against the seated eyes of navBoatIdleR,
    // give the surface the rule needs: paddlegrips::kWaterBelowView, 1.11 m under the view (fp_down: the view 0.10 m above the
    // eyes; tools/re/paddle_gowr.py). 2018 D-308j's 0.7 was the 2018 owner's estimate for 2018's boat: here strokes counted
    // with the blade's point ~0.4 m above GoWR's water. gowrvr.ini row_water_below_eye / row_water_m / row_blade_extra_m
    const int gs = side > 0 ? 1 : 0, gTop = paddlegrips::kTopHand[gs];
    const float toBlade = paddlegrips::kWrist[gs][gTop][3][2] - paddlegrips::kBladeMidZ + Cfg("row_blade_extra_m", 0.f);
    static const float belowEye = Cfg("row_water_below_eye", paddlegrips::kWaterBelowView);
    const float water = basePos.y - belowEye + Cfg("row_water_m", 0.f);
    const V3 blade = topP + axis * toBlade;
    g_r.minBlade = fminf(g_r.minBlade, blade.y);
    g_r.maxBlade = fmaxf(g_r.maxBlade, blade.y);
    // GoW 2018 D-315 (v0.3.0; owner 2018: "make manual rowing actually fun - rowing in ANY direction makes you go further
    // with the motion controls, and whether you go right or left is the left joystick, like in the flat game"). Replaces
    // D-308e .. D-308k's rules (pull-back-only strokes, sweep turns, the rudder, the stop): two simple systems now -
    //  - GO (motion): the blade under the water (either side, > 0.15 m out from the boat's middle) moving through it
    //    faster than row_stroke_speed (0.3 m/s) in ANY horizontal direction - back, forward, out, in - pushes the boat
    //    ahead. Each stroke: row_stroke_boost (0.3) once it has gone row_stroke_min (0.10 m), then row_drive_per_m (0.6)
    //    per metre more, times its speed (x0.5 slow .. x1.5 fast, 0.8 m/s = x1). A stroke that turns round in the water
    //    (back then forward) is a new stroke. Push fades over row_glide_s (3 s): steady rowing = full speed, one stroke
    //    a glide. Measured in the view base's frame (the hands' own motion - a turning boat moves nothing).
    //  - TURN (stick): the player's left stick sideways = the boat's turn, as the flat game's stick (row_steer 1.0);
    //    its up / down is ignored (the speed is the rowing's).
    const bool inWater = blade.y < water && fabsf(Dot(blade - root, right)) > 0.15f;
    if (inWater && !g_r.inWater) { vr::XrHaptic(0, 0.3f, 0.04f); vr::XrHaptic(1, 0.3f, 0.04f); }  // the blade bites the water
    static const float minV = Cfg("row_stroke_speed", 0.3f), strokeMin = Cfg("row_stroke_min", 0.10f),
                       boost = Cfg("row_stroke_boost", 0.3f), kDrive = Cfg("row_drive_per_m", 0.6f),
                       steer = Cfg("row_steer", 1.0f);
    const V3 bladeLocal = ToBase(blade, base);
    if (g_r.haveLast && dt > 1e-4f && inWater) {
        V3 dl = bladeLocal - g_r.lastBladeLocal;
        dl.y = 0.f;  // horizontal only: dipping in / lifting out is not a stroke
        const float step = fminf(Len(dl), 0.1f);  // a lever jump is not a stroke
        const float v = step / dt;
        g_r.bladeSpeed += (v - g_r.bladeSpeed) * (1.f - expf(-dt / 0.2f));
        if (v > minV && step > 1e-4f) {
            const V3 dir = dl * (1.f / Len(dl));
            if (g_r.haveStrokeDir && Dot(dir, g_r.strokeDir) < -0.3f) { g_r.dipBack = 0.f; g_r.dipBoosted = false; }
            g_r.strokeDir = dir;
            g_r.haveStrokeDir = true;
            g_r.dipBack += step;
            const float speedK = fminf(fmaxf(v / 0.8f, 0.5f), 1.5f);
            if (!g_r.dipBoosted && g_r.dipBack >= strokeMin) {
                g_r.dipBoosted = true;
                g_r.drive += boost;
                ++g_r.strokes;
                vr::XrHaptic(0, 0.8f, 0.08f);
                vr::XrHaptic(1, 0.8f, 0.08f);
                static int logs = 0;
                if (logs++ < 60)
                    Log("manual row: stroke on the %s (%.1f m/s) -> push %.2f (water %.2f, blade %.2f) (D-315)", side > 0 ? "right" : "left",
                        v, fminf(g_r.drive, 1.f), water, blade.y);
            } else if (g_r.dipBoosted) {
                g_r.drive += kDrive * step * speedK;
            }
            const float amp = fminf(fmaxf(v * 0.35f, 0.2f), 0.9f);  // feel the water's resistance
            vr::XrHaptic(0, amp, 0.03f);
            vr::XrHaptic(1, amp, 0.03f);
        }
    }
    if (!inWater) { g_r.dipBack = 0.f; g_r.dipBoosted = false; g_r.haveStrokeDir = false; }
    g_r.inWater = inWater;
    g_r.lastBlade = blade;
    g_r.lastBladeLocal = bladeLocal;
    g_r.lastBase = basePos;
    g_r.haveLast = true;
    static const float tauDrive = fmaxf(Cfg("row_glide_s", 3.0f), 0.1f);
    g_r.drive = fminf(fmaxf(g_r.drive, 0.f), 1.f) * expf(-dt / tauDrive);
    if (g_r.drive < 0.01f) g_r.drive = 0.f;
    // D-315: the player's left stick sideways (pad thread), past a 0.15 dead zone, rescaled to 0..1
    {
        const float sx = g_padStick[0].load();
        g_r.turn = fabsf(sx) < 0.15f ? 0.f : Clamp1((sx - copysignf(0.15f, sx)) / 0.85f * steer);
    }
    // the boat's stick: the wanted direction in the world through the game camera's frame
    const V3 want = fwd * g_r.drive + right * g_r.turn;
    const float cy = f.camYaw;
    const V3 camR{cosf(cy), 0.f, -sinf(cy)}, camF{-sinf(cy), 0.f, -cosf(cy)};
    float x = Dot(want, camR), y = Dot(want, camF);
    const float m = sqrtf(x * x + y * y);
    static const float rowMax = fminf(fmaxf(Cfg("row_max", 1.0f), 0.1f), 1.f);  // D-315: 1.0 (was 0.85)
    if (m > rowMax) { x *= rowMax / m; y *= rowMax / m; }
    if (m < 0.05f) x = y = 0.f;
    g_rowX = x;
    g_rowY = y;
    static ULONGLONG tLog = 0;
    if (now - tLog >= 5000) {
        tLog = now;
        Log("manual row: paddle %s, %d strokes (5 s), drive %.2f turn %.2f -> stick %.2f %.2f | water %.2f (view %.2f - %.2f), "
            "blade %.2f .. %.2f (5 s), Kratos' root %.2f, hands %.2f m apart", side > 0 ? "right" : "left", g_r.strokes, g_r.drive,
            g_r.turn, x, y, water, basePos.y, belowEye, g_r.minBlade, g_r.maxBlade, root.y, Len(lowP - topP));
        g_r.strokes = 0;
        g_r.minBlade = 1e9f;
        g_r.maxBlade = -1e9f;
    }
}

}  // namespace

bool ManualClimbActive() { return g_climbActive.load(); }
bool ManualRowActive() { return g_rowActive.load(); }
bool ManualRowShaft(float dir[3], int* side) {
    if (!g_rowActive.load() || !g_rowDirOk.load()) return false;
    for (int i = 0; i < 3; ++i) dir[i] = g_rowDir[i].load();
    *side = g_rowSide.load() >= 0 ? 1 : 0;
    return true;
}
bool ManualRowMode() { return g_rowMode.load(); }
bool ManualBodyOffset(float out[3]) {
    if (!g_bodyOffOn.load()) return false;
    for (int i = 0; i < 3; ++i) out[i] = g_bodyOff[i].load();
    return true;
}
bool ManualViewPush(float out[3]) {
    if (!g_viewPushOn.load()) return false;
    for (int i = 0; i < 3; ++i) out[i] = g_viewPush[i].load();
    return true;
}
float ManualPoseWeight() { return g_poseW.load(); }
int ManualPoseKind() { return g_poseKind.load(); }
bool ManualStandingCalm() { return g_standCalm.load(); }
float ManualHook(int h) { return h >= 0 && h < 2 && (g_climbActive.load() || g_rowActive.load()) ? g_hook[h].load() : 0.f; }
float ManualFist(int h) { return h >= 0 && h < 2 && (g_climbActive.load() || g_rowActive.load()) ? g_fist[h].load() : 0.f; }
bool ManualClimbAnim(const char* anim) {
    if (Cfg("manual_climb", 0.f) < 0.5f) return false;
    return ClimbByHand(ClassifyAnim(anim));
}

void ManualHands(Mat4 hands[2], const bool valid[2], bool wallsSkip[2], const Mat4& base, const Mat4& head, const ManualFrame& f) {
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    const float dt = last ? fminf((float)(now - last) * 0.001f, 0.1f) : 1.f / 90.f;
    last = now;
    // the standing pose for the straight body (owner 2018: "while holding on make the body straight - the normal
    // position"): taken while Kratos stands still on the ground
    {
        static V3 lastRoot{};
        static bool have = false;
        const V3 r = Pos(f.root);
        const bool still = have && Len(r - lastRoot) / fmaxf(dt, 1e-3f) < 0.3f;
        lastRoot = r;
        have = true;
        g_standCalm = Cfg("manual_climb", 0.f) > 0.5f && CombatHeroIdle() && !CombatBusy() && !InBoat() && still &&
                      ClassifyAnim(f.prim) == Climb::None;
    }
    ClimbTick(hands, valid, wallsSkip, base, head, dt, now, f);
    RowTick(hands, valid, base, dt, now, f);
    // the held body: standing while climbing by hand, seated while rowing by hand (eased 0.15 s)
    const int kind = g_climbActive.load() ? 1 : g_rowActive.load() ? 2 : 0;
    static int lastKind = 0;
    if (kind) lastKind = kind;
    g_poseKind = lastKind;
    const bool straight = kind == 1 ? Cfg("climb_body_straight", 1.f) > 0.5f : kind == 2 ? Cfg("row_body_still", 1.f) > 0.5f : false;
    float w = g_poseW.load();
    w += ((straight ? 1.f : 0.f) - w) * (1.f - expf(-dt / 0.15f));
    if (!straight && w < 0.01f) w = 0.f;
    g_poseW = w;
}

void ManualIdle() {
    if (g_climbActive.load() || g_c.engaged) Log("manual climb: OFF (not in first person gameplay)");
    if (g_c.engaged) ClimbReset();
    g_climbActive = false;
    g_climbX = g_climbY = 0.f;
    g_c.haveChoiceIn = false;
    g_c.bodyOff = g_c.push = g_c.backV = g_c.bodyBack = V3{0.f, 0.f, 0.f};
    g_bodyOffOn = g_viewPushOn = false;
    for (auto& o : g_bodyOff) o = 0.f;
    for (auto& o : g_viewPush) o = 0.f;
    if (g_enterBoost) { CombatTimeScaleWish(2, 0.f); g_enterBoost = false; }
    if (g_r.active) Log("manual row: OFF (not in first person gameplay) - the fists open");
    g_rowActive = false;
    g_rowDirOk = false;
    g_rowMode = false;
    g_r.active = false;
    g_rowX = g_rowY = 0.f;
    g_poseW = 0.f;
    g_standCalm = false;
    for (int h = 0; h < 2; ++h) { g_hook[h] = 0.f; g_fist[h] = 0.f; }
}

void ManualPad(const vr::InputSnapshot& s, XINPUT_GAMEPAD* g, unsigned short climbButton) {
    const ULONGLONG now = GetTickCount64();
    const vr::HandState& L = s.hand[0];
    const bool phys = L.active && (fabsf(L.stick[0]) > 0.35f || fabsf(L.stick[1]) > 0.35f);  // the player's own stick wins
    g_padStick[0] = L.active ? L.stick[0] : 0.f;
    g_padStick[1] = L.active ? L.stick[1] : 0.f;
    if (now < g_entryPulseUntil.load()) g->wButtons |= climbButton ? climbButton : XINPUT_GAMEPAD_A;
    // GoW 2018 D-314 (v0.3.0; owner 2018: "during manual rowing I can't press R1 in the menu"): a menu / 2D screen keeps the
    // game thread's last climbing / rowing state (ManualIdle comes only from the gameplay view), so the R1 / L1 strip, the
    // boat's stick and the swallowed Y went on in the menu. On a 2D screen (GoWR: r1gowr's last kick was a flat 2D frame)
    // the pad is the plain mapping's alone
    if (stereo::R1Flat2DNow()) return;
    if (g_climbActive.load()) {
        g->wButtons &= (WORD)~(XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER);  // the grips hold on, no R1 / L1
        if (!phys) {
            g->sThumbLX = AxisS(g_climbX.load());
            g->sThumbLY = AxisS(g_climbY.load());
        }
    }
    static bool yPrev = false;
    const bool yNow = L.active && L.b;
    if (g_rowMode.load()) {
        if (yNow && !yPrev) {  // D-308: Y / triangle flips the paddle - the side it rows on
            const int side = -g_rowSide.load();
            g_rowSide = side;
            vr::XrHaptic(0, 0.4f, 0.05f);
            vr::XrHaptic(1, 0.4f, 0.05f);
            Log("manual row: paddle flipped to the %s", side > 0 ? "right" : "left");
        }
        g->wButtons &= (WORD)~XINPUT_GAMEPAD_Y;
        if (g_rowActive.load()) {
            g->wButtons &= (WORD)~(XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER);  // the grips hold the paddle
            // D-308d: the boat's stick is the rowing's; D-315: the player's left stick sideways is in it as the boat's turn
            // (RowTick reads g_padStick), its up / down is not
            g->sThumbLX = AxisS(g_rowX.load());
            g->sThumbLY = AxisS(g_rowY.load());
        }
    }
    yPrev = yNow;
}

}  // namespace gowvr::fp
