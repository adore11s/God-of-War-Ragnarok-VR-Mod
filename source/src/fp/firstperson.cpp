// First-person camera (see firstperson.h). Joints by name hash (body.cpp):
//   head af26b97f3448d61a (joint 243 on Kratos' 529-joint rig), neck f14d9a553fdad7cc, spine 75bab1a8dd0cb354.
// Orientation policy (playbook ch.01 "yield to authored cameras" + comfort): the head bone supplies POSITION only;
// yaw comes from the game camera in gameplay (right stick still turns, stick-forward walks where you face) and from
// the character's facing in cutscenes; pitch/roll come only from the headset.
#include "firstperson.h"
#include "body.h"
#include "combat.h"
#include "movelog.h"
#include "../stereo/headcam.h"
#include "../stereo/eyes.h"
#include "../core/log.h"
#include "../core/config.h"
#include <windows.h>
#include <atomic>
#include <cmath>

namespace gowvr::fp {
namespace {

constexpr uint64_t kHeadHash = 0xaf26b97f3448d61aull;
constexpr uint64_t kHeadParentHash = 0xf2648c102f472469ull;  // joint 411 on Kratos
std::atomic<bool> g_gameplay{false}, g_cutscene{false};
float g_eyeFwd = 0.f, g_eyeUp = 0.f;  // extra adjustment on top of the fitted eye offset
float g_fwd = -100.f;                  // view forward of the eye point, metres (gowrvr.ini fp_forward)
float g_right = -100.f;                // view right of the eye point, metres (gowrvr.ini fp_right, D-067)
float g_down = -100.f;                 // view below the eye point, metres (gowrvr.ini fp_down, D-079)
bool g_headHidden = false;
int g_lastMode = -1;  // 0 third person, 1 gameplay FP, 2 cutscene FP
int calibMode = -1;   // gameplay FP eye calibration: recalibrate whenever gameplay first person (re)starts
uint64_t g_frames = 0;

uint8_t* Base() { return (uint8_t*)GetModuleHandleW(nullptr); }
using PFN_SetJointVisible = void(__fastcall*)(uint8_t* skel, uint64_t joint, char visible);  // sub_140591990

void SetHeadVisible(bool visible) {
    // The engine's joint visibility (sub_140591990) only stops a joint updating - the face mesh stayed, frozen where
    // F3 was pressed, and stretched as the body moved (owner report). The body pass collapses the head joints instead.
    if (!HeroObject()) return;
    SetHeadCollapsed(!visible);
    static int logged = 0;
    if (logged++ < 4) Log("fp: head %s (collapse)", visible ? "shown" : "hidden");
    g_headHidden = !visible;
}

// The world cache holds the anchor COLLAPSED while the head is hidden (body.cpp); only the published copy is the real
// pose. A cache read with a shrunken rotation is a failed lookup, not a camera.
bool Unscaled(const Mat4& m) {
    return m.m[1][0] * m.m[1][0] + m.m[1][1] * m.m[1][1] + m.m[1][2] * m.m[1][2] > 0.25f;
}

// Yaw-only frame (rows X, Y=up, Z=back) from a "back" direction.
Mat4 YawFrame(float bx, float bz, const float* pos) {
    float n = sqrtf(bx * bx + bz * bz);
    if (n < 1e-4f) { bx = 0.f; bz = 1.f; } else { bx /= n; bz /= n; }
    Mat4 m{};
    m.m[0][0] = bz;  m.m[0][2] = -bx;
    m.m[1][1] = 1.f;
    m.m[2][0] = bx;  m.m[2][2] = bz;
    m.m[3][0] = pos[0]; m.m[3][1] = pos[1]; m.m[3][2] = pos[2];
    m.m[3][3] = 1.f;
    return m;
}

}  // namespace

static float g_lastEye[3] = {0.f, 0.f, 0.f};
void FpEye(float out[3]) { out[0] = g_lastEye[0]; out[1] = g_lastEye[1]; out[2] = g_lastEye[2]; }

bool FirstPersonBase(const Mat4& gameCam, Mat4* base) {
    const bool cine = InCinematic();
    const bool want = cine ? g_cutscene.load() : g_gameplay.load();
    const int mode = !want ? 0 : (cine ? 2 : 1);
    int head = want ? FindJointByHash(kHeadHash) : -1;
    Mat4 h{};
    // Anchor = the head's PARENT joint (411). The hidden head joint stops being updated by some of the engine's world
    // passes once its visibility bit is cleared (LIVE: frozen at the value it had when F1 turned on), which froze or
    // flashed the camera (owner report). Its parent stays visible and is published from completed passes.
    const int anchor = want ? FindJointByHash(kHeadParentHash) : -1;
    bool ok = want && anchor >= 0 && (StableJoint(kHeadParentHash, &h) || (JointWorld(anchor, &h) && Unscaled(h)));
    // A single failed lookup must not drop the frame to third person (owner report: F1 flashing between first and
    // third person; both eyes of the same frames). Hold the last good base for up to ~0.5 s, count the reasons.
    static Mat4 lastBase;
    static int lastGoodAge = 1 << 20;
    static uint64_t failNoHead = 0, failWorld = 0, held = 0;
    if (want && !ok) {
        if (head < 0) ++failNoHead; else ++failWorld;
        if (lastGoodAge < 45 && mode == g_lastMode) {
            ++lastGoodAge;
            ++held;
            *base = lastBase;
            if (held <= 5 || held % 600 == 0)
                Log("fp: head lookup failed (noHead=%llu world=%llu) - holding last first-person base (%llu held)",
                    (unsigned long long)failNoHead, (unsigned long long)failWorld, (unsigned long long)held);
            return true;
        }
    }
    static uint8_t* lastHero = nullptr;
    uint8_t* hero = HeroObject();
    if (mode != g_lastMode || (ok != g_headHidden) || hero != lastHero) {  // new hero (level/save load): re-hide
        lastHero = hero;
        SetHeadVisible(!ok);
        if (mode != g_lastMode) calibMode = -1;
        if (mode != g_lastMode)
            Log("fp: mode %s (cinematic=%d head joint=%d)", mode == 0 ? "third person" : mode == 1 ? "first person (gameplay)"
                : "first person (cutscene)", cine, head);
        g_lastMode = mode;
    }
    if (mode != 1) SetBodyEyeShift(0.f, 0.f);  // D-114: the body follows the view only in gameplay first person
    if (!ok) return false;
    // eye point in the anchor's frame (LIVE fit on Kratos: eye = head + 0.09 fwd - 0.07 up = (0.002, 0.105, -0.089)
    // in joint 411's frame); fpeye adjusts forward (-Z) / up (Y) on top
    float eye[3];
    for (int j = 0; j < 3; ++j)
        eye[j] = h.m[3][j] + h.m[0][j] * 0.0018f + h.m[1][j] * (0.1053f + g_eyeUp) + h.m[2][j] * (-0.0885f - g_eyeFwd);
    if (mode == 1) {
        // VRIK / Cyberpunk-port / RE9VR model: the camera is the headset, the body follows it. The base eye point is
        // Kratos' eye measured relative to the game object when F1 turns on (averaged over 30 frames), not per frame:
        // steady (no animation bob), never fed by our own arm IK. NOT re-measured on a recenter (owner: height wrong
        // after a SteamVR recenter; LIVE log: the eye height re-measured at each recenter varied 1.61..1.77 m with the
        // animation). The rendered body turns about this eye point (body.cpp), so Kratos' head stays at the view
        // whichever way he faces (owner: "f1 mode makes me be on the right shoulder").
        // D-114 (owner: "with the axe in hand F1 starts good, with just fists it puts the body too much forward"): the eye
        // was measured over the first 30 frames after F1 turned on and then kept - so it depended on the stance of that
        // moment (owner logs: 0.04 .. 0.45 m in front of the object; the fists stance leans ~0.17 m further forward than
        // the relaxed axe stance, walking / turning more). Now:
        //  - the VIEW sits at a fixed eye point on the game object (fp_eye_right / _up / _back: Kratos' eye in the relaxed
        //    stance, the median of the owner's axe-in-hand starts) - the same whatever F1 was started in;
        //  - the drawn BODY follows: its eye, measured live in the object frame (filtered ~0.35 s, only while standing /
        //    walking normally - D-110), is the pivot it turns about, and it is moved so that eye stays under the view
        //    (horizontally) - in the fists stance, walking, after a weapon switch.
        static const float camOff[3] = {config::GetFloat("fp_eye_right", 0.05f), config::GetFloat("fp_eye_up", 1.68f),
                                        config::GetFloat("fp_eye_back", -0.20f)};
        static uint8_t* liveHero = nullptr;
        static bool liveHave = false;
        static float live[3] = {0.f, 0.f, 0.f};  // the drawn eye in the object frame (right, up, back), filtered
        static LARGE_INTEGER qf{}, qLast{};
        if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
        LARGE_INTEGER qNow;
        QueryPerformanceCounter(&qNow);
        float dt = qLast.QuadPart ? (float)(qNow.QuadPart - qLast.QuadPart) / (float)qf.QuadPart : 0.f;
        if (dt <= 0.f || dt > 0.1f) dt = 1.f / 90.f;
        qLast = qNow;
        // D-125 (owner: "when I start moving make it move the camera or something - I can't see the body hunched over
        // when I run forward"): the view stayed at the standing eye point while the run animation bent Kratos forward
        // and down; the body was dragged back under it. Moving, the view follows the body's lean since it stood
        // (drawn eye now - drawn eye standing) and the body keeps its standing shift: weight from the game object's
        // speed, x gowrvr.ini fp_move_follow (0 = off); held during attacks (D-065 / D-066: attacks never move the view);
        // 0 in the boat.
        // D-127 (owner after D-125: "in F1 when I start running Kratos' body gets hunched over forward and I can see the
        // back of Kratos' body"): the lean was read from `live`, which only updates while the drawn eye is 1.45 .. 2.1 m
        // above the root (the D-110 calibration gate) - the fists stance already stands at 1.59 m (owner log), the run
        // hunch takes the eye below 1.45: `live` froze at an upright value and the view stayed above the hunched head,
        // looking down onto the back. The lean now has its own per-frame reading `cur` (0.9 .. 2.2 m; frozen in attacks,
        // sync moves, interactions, the boat), filtered 0.06 s; the weight starts at 0.5 m/s (full at 2 m/s, eased
        // 0.15 s) and the view height follows in 0.15 s - the camera reaches the hunch while it forms.
        static const float follow = config::GetFloat("fp_move_follow", 1.f);
        static float moveW = 0.f, speedF = 0.f, viewY = 0.f, lastGp[2] = {0.f, 0.f};
        static float stand[3] = {0.f, 0.f, 0.f};  // the drawn eye while standing (object frame): the lean is cur - stand
        static float cur[3] = {0.f, 0.f, 0.f};    // D-127: the drawn eye this frame (lightly filtered, object frame)
        static bool haveLastGp = false, curHave = false;
        float view[3] = {camOff[0], camOff[1], camOff[2]};
        const float* off = view;  // eye relative to the game object, object frame (right, up, back)
        float gp[3], gy, rp[3], ry;
        if (GameRoot(gp, &gy) && RenderRoot(rp, &ry)) {
            if (calibMode != 1 || hero != liveHero) {  // F1 (re)started / new hero: no body shift until measured
                liveHave = false;
                curHave = false;
                liveHero = hero;
                moveW = 0.f;
                speedF = 0.f;
                haveLastGp = false;
                viewY = camOff[1];
                Log("fp: view at the fixed eye point (right %.3f up %.3f back %.3f); the body follows it", camOff[0], camOff[1],
                    camOff[2]);
            }
            // rendered eye relative to the rendered object in its frame (independent of the shift below)
            const float sr = sinf(ry), cr = cosf(ry);
            const float edx = eye[0] - rp[0], edy = eye[1] - rp[1], edz = eye[2] - rp[2];
            const float m[3] = {edx * cr - edz * sr, edy, edx * sr + edz * cr};  // right = (cos, 0, -sin), back = (sin, 0, cos)
            // D-110 (code audit M11): only frames where Kratos stands / walks normally count (no attack, sync move, boat,
            // climbing / interaction, eye 1.45 .. 2.1 m above the root)
            const float calibDy = edy;
            const bool plain = !HeroInSyncMove() && !InBoat() && !ContextBodyLocked() && !ContextHandAuthored(0) &&
                               !ContextHandAuthored(1);
            const bool calibPose = !CombatBusy() && plain && calibDy > 1.45f && calibDy < 2.1f;
            if (calibPose) {
                const float k = liveHave ? 1.f - expf(-dt / 0.35f) : 1.f;
                for (int j = 0; j < 3; ++j) live[j] += (m[j] - live[j]) * k;
                if (!liveHave) {
                    Log("fp: drawn eye on the body (right %.3f up %.3f back %.3f)", live[0], live[1], live[2]);
                    for (int j = 0; j < 3; ++j) stand[j] = live[j];
                }
                liveHave = true;
                if (moveW < 0.05f) for (int j = 0; j < 3; ++j) stand[j] = live[j];  // standing: the reference
            }
            // D-127: the lean reading - every plain frame, any height a run / sprint hunch reaches
            if (!CombatBusy() && plain && calibDy > 0.9f && calibDy < 2.2f) {
                const float k = curHave ? 1.f - expf(-dt / 0.06f) : 1.f;
                for (int j = 0; j < 3; ++j) cur[j] += (m[j] - cur[j]) * k;
                curHave = true;
            }
            if (!curHave && liveHave) for (int j = 0; j < 3; ++j) cur[j] = live[j];
            // movement weight from the game object's horizontal speed (before any attack hold replaces gp)
            {
                float sp = 0.f;
                if (haveLastGp) {
                    const float vx = gp[0] - lastGp[0], vz = gp[2] - lastGp[1];
                    sp = sqrtf(vx * vx + vz * vz) / dt;
                    if (sp > 15.f) sp = 0.f;  // a teleport / respawn, not movement
                }
                lastGp[0] = gp[0];
                lastGp[1] = gp[2];
                haveLastGp = true;
                speedF += (sp - speedF) * (1.f - expf(-dt / 0.15f));
                if (!CombatBusy()) {  // held through attacks: an attack never moves the view
                    const float x = fminf(fmaxf((speedF - 0.5f) / 1.5f, 0.f), 1.f);
                    const float target = InBoat() || !liveHave || !curHave
                                             ? 0.f
                                             : x * x * (3.f - 2.f * x) * fminf(fmaxf(follow, 0.f), 1.f);
                    moveW += (target - moveW) * (1.f - expf(-dt / 0.15f));
                }
                // D-126 diagnostic: while moving, the lean numbers once a second; once per F1 session after 1 s of
                // running, both eyes saved (shots/f1_run_eye0 / _eye1.png) from a worker thread (EyesShot waits for
                // the render thread)
                static ULONGLONG movingSince = 0, lastLeanLog = 0;
                static uint8_t* shotFor = nullptr;
                const ULONGLONG nowMs = GetTickCount64();
                if (moveW > 0.9f && liveHave) {
                    if (!movingSince) movingSince = nowMs;
                    if (nowMs - lastLeanLog > 1000) {
                        lastLeanLog = nowMs;
                        Log("fp: moving %.1f m/s - drawn eye now (right %.3f up %.3f back %.3f, %.2f m above the root), "
                            "standing (%.3f %.3f %.3f), view height %.3f", speedF, cur[0], cur[1], cur[2], calibDy, stand[0],
                            stand[1], stand[2], viewY);
                    }
                    if (nowMs - movingSince > 1000 && shotFor != hero) {
                        shotFor = hero;
                        Log("fp: running - saving both eyes as shots/f1_run (one per F1 session)");
                        HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD { stereo::EyesShot("f1_run", 2); return 0; },
                                                nullptr, 0, nullptr);
                        if (t) CloseHandle(t);
                    }
                } else {
                    movingSince = 0;
                }
                if (calibMode != 1) shotFor = nullptr;  // a new F1 session may save again
                static float loggedW = 0.f;
                if (fabsf(moveW - loggedW) > 0.5f) {
                    loggedW = moveW > 0.5f ? 1.f : 0.f;
                    Log("fp: view %s the body's lean while moving (speed %.1f m/s)", moveW > 0.5f ? "follows" : "back from",
                        speedF);
                }
            }
            if (liveHave) {
                // the view: the standing eye point plus the body's lean since it stood (cur - stand), by the movement
                // weight (horizontal at once, height in 0.15 s) - standing still it is exactly the fixed point (D-114)
                view[0] = camOff[0] + (cur[0] - stand[0]) * moveW;
                view[2] = camOff[2] + (cur[2] - stand[2]) * moveW;
                const float yT = camOff[1] + (cur[1] - stand[1]) * moveW;
                viewY += (yT - viewY) * (1.f - expf(-dt / 0.15f));
                view[1] = viewY;
                // the drawn eye the body is placed by: the slow standing reading at rest (no idle-bob shuffle, D-114),
                // the current one while moving; horizontal shift that puts it under the view, at most 0.5 m
                const float eR = live[0] + (cur[0] - live[0]) * moveW, eB = live[2] + (cur[2] - live[2]) * moveW;
                float sR = view[0] - eR, sB = view[2] - eB;
                const float sl = sqrtf(sR * sR + sB * sB);
                if (sl > 0.5f) { sR *= 0.5f / sl; sB *= 0.5f / sl; }
                SetBodyPivot(eR, eB);
                SetBodyEyeShift(sR, sB);
            } else {
                viewY = camOff[1];
                SetBodyPivot(camOff[0], camOff[2]);
                SetBodyEyeShift(0.f, 0.f);
            }
            // D-066 (owner: "every attack moves my head a little and it comes back"): the eye came from the GAME root and
            // facing, which a held attack still moves / turns for a frame; while an attack holds them the view uses the
            // held spot, height and facing
            {
                float hx, hz, hy, hyaw;
                if (CombatHeldRoot(&hx, &hz, &hy)) {
                    gp[0] = hx;
                    gp[2] = hz;
                    if (!isnan(hy)) gp[1] = hy;
                    if (CombatHeldYaw(&hyaw)) gy = hyaw;
                } else if (CombatReleaseOffset(&hx, &hz)) {  // D-077: eased onto the game's position after the hold
                    gp[0] += hx;
                    gp[2] += hz;
                }
                float vh;  // D-084: walking during a held attack - the view's height without the attack's own bob
                if (CombatViewHeight(gp[1], &vh)) gp[1] = vh;
            }
            const float sg = sinf(gy), cg = cosf(gy);
            float co[3];
            CombatCameraOffset(co);  // leaps under HOLD (vertical) / ANIMATE moves (filtered head translation)
            eye[0] = gp[0] + cg * off[0] + sg * off[2] + co[0];
            eye[1] = gp[1] + off[1] + co[1];
            eye[2] = gp[2] - sg * off[0] + cg * off[2] + co[2];
        }
        calibMode = 1;
        *base = YawFrame(gameCam.m[2][0], gameCam.m[2][2], eye);  // view yaw (detached, see mutate.cpp CamSync)
    } else {
        calibMode = -1;
        SetBodyEyeShift(0.f, 0.f);  // D-114: the body follows the view only in gameplay first person
        Mat4 root{};
        if (!StableJoint(0xfe57caacf699afe4ull, &root) && !JointWorld(0, &root)) root = h;
        // D-126 (owner: "in F3 I want it to know which way Kratos' head is facing - what he is seeing"): the cutscene
        // view turns with the HEAD (anchor 411's back axis, m[2]: the eye sits at -0.0885 along it = forward), not the
        // character root. Smoothed 0.08 s, snapped on a cut (> 60 deg); the root's facing while the head looks nearly
        // straight up / down (horizontal part < 0.3). Pitch: gowrvr.ini fp_f3_pitch (0 = level, the default - forced
        // pitch in VR is the usual sickness trigger; 1 = the head's full up / down)
        static const float f3Pitch = config::GetFloat("fp_f3_pitch", 0.f);
        static float hb[2] = {0.f, 1.f}, hp = 0.f;
        float bx = h.m[2][0], by = h.m[2][1], bz = h.m[2][2];
        const float bl = sqrtf(bx * bx + by * by + bz * bz);
        if (bl > 1e-4f) { bx /= bl; by /= bl; bz /= bl; }
        const float hl = sqrtf(bx * bx + bz * bz);
        if (hl < 0.3f || bl <= 1e-4f) { bx = root.m[2][0]; bz = root.m[2][2]; by = 0.f; }
        {
            const float n = sqrtf(bx * bx + bz * bz);
            if (n > 1e-4f) { bx /= n; bz /= n; }
        }
        static LARGE_INTEGER qf3{}, ql3{};
        if (!qf3.QuadPart) QueryPerformanceFrequency(&qf3);
        LARGE_INTEGER qn3;
        QueryPerformanceCounter(&qn3);
        float dt3 = ql3.QuadPart ? (float)(qn3.QuadPart - ql3.QuadPart) / (float)qf3.QuadPart : 1.f;
        const bool entered = dt3 <= 0.f || dt3 > 0.25f;  // first F3 frame after a gap (F3 / a cutscene started)
        if (entered) dt3 = 1.f / 90.f;
        ql3 = qn3;
        const bool fresh = entered || hb[0] * bx + hb[1] * bz < 0.5f;  // entered / a cut (> 60 deg)
        const float k3 = fresh ? 1.f : 1.f - expf(-dt3 / 0.08f);
        hb[0] += (bx - hb[0]) * k3;
        hb[1] += (bz - hb[1]) * k3;
        // pitch of the head's forward (-back): up > 0
        const float pitch = asinf(fminf(fmaxf(-by, -1.f), 1.f)) * fminf(fmaxf(f3Pitch, 0.f), 1.f);
        hp += (pitch - hp) * k3;
        *base = YawFrame(hb[0], hb[1], eye);
        if (hp != 0.f) {  // tilt about the base's right axis: forward' = forward cos + up sin (back' = back cos - up sin)
            const float c = cosf(hp), s = sinf(hp);
            float up[3], bk[3];
            for (int j = 0; j < 3; ++j) {
                up[j] = base->m[1][j] * c + base->m[2][j] * s;
                bk[j] = base->m[2][j] * c - base->m[1][j] * s;
            }
            for (int j = 0; j < 3; ++j) { base->m[1][j] = up[j]; base->m[2][j] = bk[j]; }
        }
    }
    // Owner: the view a little in front of the eyes (~0.25 m or a bit less) so it never overlaps Kratos' body. Along
    // the base's own forward (it looks down -Z), in F1 and F3; gowrvr.ini fp_forward, command "fpfwd <m>".
    // D-104 (owner: "move the F1 / F3 camera a bit backward, like 0.25 m"): -0.05 (was 0.20)
    if (g_fwd < -99.f) g_fwd = config::GetFloat("fp_forward", -0.05f);
    for (int j = 0; j < 3; ++j) base->m[3][j] -= base->m[2][j] * g_fwd;
    // D-067 (owner: "move the default F1 head position a bit to the right"): along the base's right axis, F1 gameplay;
    // gowrvr.ini fp_right, command "fpright <m>"
    if (g_right < -99.f) g_right = config::GetFloat("fp_right", 0.04f);
    if (mode == 1)
        for (int j = 0; j < 3; ++j) base->m[3][j] += base->m[0][j] * g_right;
    // D-079 (owner: "make the default camera a bit more south"): lower, F1 gameplay; gowrvr.ini fp_down, command "fpdown <m>"
    // D-080 (owner, after trying 5 cm lower: "make the default F1 head position way higher"): 10 cm ABOVE the eye
    if (g_down < -99.f) g_down = config::GetFloat("fp_down", -0.10f);
    if (mode == 1) base->m[3][1] -= g_down;
    lastBase = *base;
    lastGoodAge = 0;
    g_lastEye[0] = base->m[3][0]; g_lastEye[1] = base->m[3][1]; g_lastEye[2] = base->m[3][2];
    if (++g_frames <= 3 || g_frames % 1800 == 0)
        Log("fp: frame %llu eye(%.3f %.3f %.3f) head(%.3f %.3f %.3f) camBack(%.2f %.2f) rootBack(%.2f %.2f)",
            (unsigned long long)g_frames, eye[0], eye[1], eye[2], h.m[3][0], h.m[3][1], h.m[3][2], gameCam.m[2][0],
            gameCam.m[2][2], base->m[2][0], base->m[2][2]);
    return true;
}

void SetGameplayFP(bool on) { g_gameplay = on; Log("fp: gameplay first person %s", on ? "ON" : "off"); }
void SetCutsceneFP(bool on) { g_cutscene = on; Log("fp: cutscene first person %s", on ? "ON" : "off"); }
bool GameplayFP() { return g_gameplay; }
bool CutsceneFP() { return g_cutscene; }

void SetEyeOffset(float forward, float up) {
    g_eyeFwd = forward;
    g_eyeUp = up;
    Log("fp: eye offset forward=%.3f up=%.3f", forward, up);
}

int FpMode() { return g_lastMode; }

float ViewForward() { return g_fwd < -99.f ? config::GetFloat("fp_forward", -0.05f) : g_fwd; }

void SetViewForward(float metres) {
    g_fwd = metres;
    config::SetFloat("fp_forward", metres);
    Log("fp: view %.2f m in front of the eyes", metres);
}
void SetViewRight(float metres) {
    g_right = metres;
    config::SetFloat("fp_right", metres);
    Log("fp: view %.2f m to the right of the eyes", metres);
}
void SetViewDown(float metres) {
    g_down = metres;
    config::SetFloat("fp_down", metres);
    Log("fp: view %.2f m below the eyes", metres);
}

// Diagnostic (no headset needed): Kratos' eye point with the character's facing, whatever the camera mode.
bool DiagBodyBase(Mat4* base) {
    Mat4 h{}, root{};
    int anchor = FindJointByHash(kHeadParentHash);
    if (anchor < 0 || !(StableJoint(kHeadParentHash, &h) || (JointWorld(anchor, &h) && Unscaled(h)))) return false;
    float eye[3];
    for (int j = 0; j < 3; ++j)
        eye[j] = h.m[3][j] + h.m[0][j] * 0.0018f + h.m[1][j] * (0.1053f + g_eyeUp) + h.m[2][j] * (-0.0885f - g_eyeFwd);
    if (!StableJoint(0xfe57caacf699afe4ull, &root) && !JointWorld(0, &root)) root = h;
    *base = YawFrame(root.m[2][0], root.m[2][2], eye);
    return true;
}

void FpStatus() {
    Log("fp: status gameplay=%d cutscene=%d cinematic=%d mode=%d headHidden=%d head=%d", g_gameplay.load(),
        g_cutscene.load(), InCinematic(), g_lastMode, g_headHidden, FindJointByHash(kHeadHash));
}

}  // namespace gowvr::fp
