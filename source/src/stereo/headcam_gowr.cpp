// GoWR head camera: see headcam_gowr.h. Port of gowvr src/stereo/headcam.cpp (HeadcamPrepare / Recenter / FromPose);
// the first-person, hand and diagnostic parts are ported with the modules that use them.
#include "headcam_gowr.h"
#include "warp12.h"
#include "weaponweight.h"
#include "../fp/walls.h"
#include "../core/blend.h"
#include "../core/config.h"
#include "../core/log.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace gowvr::stereo {
namespace {

std::atomic<bool> g_recenter{true};
SRWLOCK g_recenterLock = SRWLOCK_INIT;
vr::EyeViews g_recenterAt;  // D-085: the head pose at the request
float g_marginRad = 5.f * 0.0174533f;  // D-009: frustum margin beyond the headset FoV (no black edges on fast turns)
int g_predictFrames = 1;               // locate the head for the display time of the frame being prepared
bool g_prepValid = false;
Mat4 g_prepE[2];
float g_prepTx = 0, g_prepTy = 0;
vr::EyeViews g_prepUsed;
Mat4 g_originInv;
uint64_t g_lastSerial = 0, g_prepared = 0, g_stale = 0;
std::atomic<int> g_recenterCount{0};
float g_lookPitch = 0.f, g_lookYaw = 0.f;  // diagnostic `fplook` (radians)
// D-110: the hands located for the same predicted display time as the eyes
vr::Pose g_prepGrip[2];
bool g_prepGripValid[2] = {false, false};

Mat4 FromPose(const vr::Pose& p) {
    const float x = p.q[0], y = p.q[1], z = p.q[2], w = p.q[3];
    // column-vector rotation R; row-vector matrix rows = columns of R (images of the local axes)
    const float R[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
        {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
        {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)},
    };
    Mat4 m{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m.m[i][j] = R[j][i];
    m.m[3][0] = p.p[0];
    m.m[3][1] = p.p[1];
    m.m[3][2] = p.p[2];
    m.m[3][3] = 1.f;
    return m;
}

// D-275 (GoW 2018 owner, a Pimax Crystal Light player: "when the main menu shows up everything looks doubled ... I can only
// play with one eye closed"): Pimax headsets report each eye's view turned outward (canted displays). The game builds
// part of each frame once, from the head camera (eye 0's orientation), so the other eye's lighting / shadows / screen-space
// passes disagree with it. When the two eye views are turned more than 0.5 deg apart, both are rendered along the HEAD's
// orientation (the two averaged) with each eye's frustum widened to cover its own turned one, and submitted that way - the
// runtime maps them onto the turned displays (Pimax's "Parallel Projections"). Headsets with parallel views (PS VR2,
// Quest, Index) are untouched. gowrvr.ini parallel_eyes: 1 auto (default), 2 always, 0 off
void QMul(const float a[4], const float b[4], float o[4]) {  // (x, y, z, w)
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
void QRot(const float q[4], const float v[3], float o[3]) {
    const float t[3] = {2.f * (q[1] * v[2] - q[2] * v[1]), 2.f * (q[2] * v[0] - q[0] * v[2]), 2.f * (q[0] * v[1] - q[1] * v[0])};
    o[0] = v[0] + q[3] * t[0] + (q[1] * t[2] - q[2] * t[1]);
    o[1] = v[1] + q[3] * t[1] + (q[2] * t[0] - q[0] * t[2]);
    o[2] = v[2] + q[3] * t[2] + (q[0] * t[1] - q[1] * t[0]);
}
void ParallelViews(vr::EyeViews& v) {
    static const int mode = (int)config::GetFloat("parallel_eyes", 1.f);
    float a[4], b[4];
    memcpy(a, v.pose[0].q, sizeof(a));
    memcpy(b, v.pose[1].q, sizeof(b));
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (dot < 0.f) { for (float& x : b) x = -x; dot = -dot; }
    const float apart = 2.f * acosf(fminf(dot, 1.f));
    static bool logged = false;
    if (!logged) {
        logged = true;
        Log("headcam: the eye views are turned %.1f deg apart%s (D-275, parallel_eyes %d)", apart * 57.2958f,
            apart > 0.0087f ? " (canted displays) - rendered parallel, along the head" : "", mode);
    }
    if (mode <= 0 || (mode == 1 && apart <= 0.0087f)) return;
    float h[4] = {a[0] + b[0], a[1] + b[1], a[2] + b[2], a[3] + b[3]};
    const float n = sqrtf(h[0] * h[0] + h[1] * h[1] + h[2] * h[2] + h[3] * h[3]);
    if (n < 1e-6f) return;
    for (float& x : h) x /= n;
    const float hc[4] = {-h[0], -h[1], -h[2], h[3]};
    for (int e = 0; e < 2; ++e) {
        float r[4];  // eye frame -> head frame
        QMul(hc, v.pose[e].q, r);
        const vr::Fov f = v.fov[e];
        const float xs[3] = {tanf(f.left), 0.f, tanf(f.right)}, ys[3] = {tanf(f.down), 0.f, tanf(f.up)};
        float lo = 1e9f, hi = -1e9f, dn = 1e9f, up = -1e9f;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                if (i == 1 && j == 1) continue;  // the edges' corners and middles
                const float d[3] = {xs[i], ys[j], -1.f};
                float o[3];
                QRot(r, d, o);
                if (o[2] > -1e-3f) continue;  // (never for real frustums)
                const float tx = o[0] / -o[2], ty = o[1] / -o[2];
                lo = fminf(lo, tx); hi = fmaxf(hi, tx); dn = fminf(dn, ty); up = fmaxf(up, ty);
            }
        if (!(lo < hi) || !(dn < up)) continue;
        v.fov[e] = {atanf(lo), atanf(hi), atanf(up), atanf(dn)};
        memcpy(v.pose[e].q, h, sizeof(h));
    }
}

void Recenter(const vr::EyeViews& v) {
    Mat4 e0 = FromPose(v.pose[0]);
    // head yaw from the back (+Z image) axis projected on the horizontal plane; head position = eye midpoint
    float bx = e0.m[2][0], bz = e0.m[2][2], n = sqrtf(bx * bx + bz * bz);
    if (n < 1e-4f) { bx = 0; bz = 1; } else { bx /= n; bz /= n; }
    Mat4 o{};
    o.m[0][0] = bz;  o.m[0][2] = -bx;
    o.m[1][1] = 1.f;
    o.m[2][0] = bx;  o.m[2][2] = bz;
    for (int j = 0; j < 3; ++j) o.m[3][j] = 0.5f * (v.pose[0].p[j] + v.pose[1].p[j]);
    o.m[3][3] = 1.f;
    g_originInv = RigidInverse(o);
    ++g_recenterCount;
    Log("headcam: re-centered at head (%.3f %.3f %.3f) yaw back=(%.3f, %.3f)", o.m[3][0], o.m[3][1], o.m[3][2], bx, bz);
}

}  // namespace

bool HeadcamPrepare() {
    vr::EyeViews v = vr::XrLatestViews();
    if (!v.valid) return false;
    if (g_predictFrames > 0 && v.period > 0) {  // the frame prepared now is displayed after the one being begun
        vr::EyeViews p;
        // (native with the space warp: every Present is a frame, a pair is shown several frames after the latest views - the
        // measured distance, warp12)
        const int64_t lead = WarpLead(v.period);
        const int64_t latest = v.displayTime;
        if (vr::XrLocateAt(v.displayTime + (lead > 0 ? lead : v.period * g_predictFrames), &p)) {
            p.serial = v.serial;
            p.period = v.period;
            v = p;
        }
        v.latestTime = latest;
    }
    ParallelViews(v);  // D-275 (canted displays: both eyes along the head)
    if (v.serial == g_lastSerial) ++g_stale;
    g_lastSerial = v.serial;
    if (g_recenter.exchange(false)) {
        vr::EyeViews at = v;
        AcquireSRWLockExclusive(&g_recenterLock);
        if (g_recenterAt.valid) at = g_recenterAt;
        g_recenterAt = vr::EyeViews{};
        ReleaseSRWLockExclusive(&g_recenterLock);
        ParallelViews(at);  // D-275: the head's yaw, not eye 0's turned one
        Recenter(at);
    }
    for (int e = 0; e < 2; ++e) g_prepE[e] = Mul(FromPose(v.pose[e]), g_originInv);
    if (g_lookPitch != 0.f || g_lookYaw != 0.f) {  // diagnostic `fplook`: the head turned about the eye midpoint
        float mid[3];
        for (int j = 0; j < 3; ++j) mid[j] = 0.5f * (g_prepE[0].m[3][j] + g_prepE[1].m[3][j]);
        const float cp = cosf(g_lookPitch), sp = sinf(g_lookPitch), cy = cosf(g_lookYaw), sy = sinf(g_lookYaw);
        Mat4 r{};  // yaw (about +Y) after pitch (about the head's own +X), row vectors: v' = v * Rp * Ry
        Mat4 rp{}, ry{};
        rp.m[0][0] = 1; rp.m[1][1] = cp; rp.m[1][2] = sp; rp.m[2][1] = -sp; rp.m[2][2] = cp; rp.m[3][3] = 1;
        ry.m[0][0] = cy; ry.m[0][2] = -sy; ry.m[1][1] = 1; ry.m[2][0] = sy; ry.m[2][2] = cy; ry.m[3][3] = 1;
        r = Mul(rp, ry);
        for (int e = 0; e < 2; ++e) {
            Mat4 rel = g_prepE[e];
            for (int j = 0; j < 3; ++j) rel.m[3][j] -= mid[j];
            rel = Mul(rel, r);
            for (int j = 0; j < 3; ++j) rel.m[3][j] += mid[j];
            g_prepE[e] = rel;
        }
    }
    {
        vr::Pose grip[2];
        bool gv[2] = {false, false};
        vr::XrLocateHandsAt(v.displayTime, grip, gv);
        for (int h = 0; h < 2; ++h) {
            g_prepGripValid[h] = gv[h];
            if (gv[h]) g_prepGrip[h] = grip[h];
        }
    }
    // Symmetric frustum covering both eyes' (asymmetric) FoV: screen-space passes keep their symmetric assumptions; the
    // submitted layer reports exactly this FoV and the compositor maps it onto the display (D-007).
    float tx = 0.f, ty = 0.f;
    for (int e = 0; e < 2; ++e) {
        tx = fmaxf(tx, fmaxf(tanf(-v.fov[e].left), tanf(v.fov[e].right)));
        ty = fmaxf(ty, fmaxf(tanf(v.fov[e].up), tanf(-v.fov[e].down)));
    }
    tx = tanf(fminf(atanf(tx) + g_marginRad, 1.45f));
    ty = tanf(fminf(atanf(ty) + g_marginRad, 1.45f));
    g_prepTx = tx;
    g_prepTy = ty;
    g_prepUsed = v;
    g_prepUsed.hasOwnFov = true;
    for (int e = 0; e < 2; ++e) {
        g_prepUsed.ownFov[e] = v.fov[e];
        g_prepUsed.fov[e] = {-atanf(tx), atanf(tx), atanf(ty), -atanf(ty)};
    }
    g_prepValid = true;
    const uint64_t k = ++g_prepared;
    if (k <= 2 || k % 900 == 0)
        Log("headcam: frame %llu serial=%llu stale=%llu tan=(%.3f %.3f) eye0 T(%.3f %.3f %.3f) eye1 T(%.3f %.3f %.3f)",
            (unsigned long long)k, (unsigned long long)v.serial, (unsigned long long)g_stale, tx, ty,
            g_prepE[0].m[3][0], g_prepE[0].m[3][1], g_prepE[0].m[3][2], g_prepE[1].m[3][0], g_prepE[1].m[3][1],
            g_prepE[1].m[3][2]);
    return true;
}

bool HeadcamEye(int eye, Mat4* eyeFromOrigin, float* tanX, float* tanY) {
    if (!g_prepValid) return false;
    *eyeFromOrigin = g_prepE[eye & 1];
    fp::WallsEyeShift(*eyeFromOrigin);  // GoW 2018 D-161: the head's wall shift on both rendered eyes
    *tanX = g_prepTx;
    *tanY = g_prepTy;
    return true;
}

bool HeadcamEyeRaw(int eye, Mat4* rawEyeFromOrigin, Mat4* originInv) {
    if (!g_prepValid) return false;
    *rawEyeFromOrigin = g_prepE[eye & 1];
    *originInv = g_originInv;
    return true;
}
void HeadcamParallel(vr::EyeViews& v) { ParallelViews(v); }

bool HeadcamCenter(Mat4* centerFromOrigin) {
    if (!g_prepValid) return false;
    *centerFromOrigin = g_prepE[0];  // the eyes share the orientation; the head = their midpoint
    for (int j = 0; j < 3; ++j) centerFromOrigin->m[3][j] = 0.5f * (g_prepE[0].m[3][j] + g_prepE[1].m[3][j]);
    return true;
}

bool HeadcamUsed(vr::EyeViews* used) {
    if (!g_prepValid) return false;
    *used = g_prepUsed;
    return true;
}

void HeadcamRecenter() {
    const vr::EyeViews now = vr::XrLatestViews();  // runtime recenter: called once its new space is in effect
    AcquireSRWLockExclusive(&g_recenterLock);
    g_recenterAt = now;
    ReleaseSRWLockExclusive(&g_recenterLock);
    g_recenter = true;
    vr::XrScreenRecenter();  // D-085: the 2D screen too
}

int HeadcamRecenterCount() { return g_recenterCount.load(); }

void HeadcamLook(float pitchDeg, float yawDeg) {
    g_lookPitch = pitchDeg * 0.0174533f;
    g_lookYaw = yawDeg * 0.0174533f;
    Log("headcam: diagnostic look offset pitch %.0f yaw %.0f deg", pitchDeg, yawDeg);
}

Mat4 HeadcamFromPose(const vr::Pose& p) { return FromPose(p); }

// The head's yaw ("back" axis convention). The back row's horizontal part shrinks to nothing as the head looks straight
// down (or up) and its direction then flips with tracking noise - the body following the head spun away (GoWR owner:
// "sometimes when I lower my head it disappears"). The up row leans the same way the face turns when the head pitches,
// so back_h - back_y * up_h has a length of cos(pitch) + sin^2(pitch) >= 1 at every pitch, and is the back row's
// own direction while the head is level.
float HeadcamHeadYaw() {
    if (!g_prepValid) return 0.f;
    const Mat4& e = g_prepE[0];
    const float by = e.m[2][1];
    const float x = e.m[2][0] - by * e.m[1][0], z = e.m[2][2] - by * e.m[1][2];
    return x * x + z * z > 1e-8f ? atan2f(x, z) : atan2f(e.m[2][0], e.m[2][2]);
}

float HeadcamHeadPitch() {  // looking up > 0 (the back row points down when the head looks up)
    if (!g_prepValid) return 0.f;
    const float by = g_prepE[0].m[2][1];
    return asinf(-(by > 1.f ? 1.f : by < -1.f ? -1.f : by));
}

namespace {
// D-239 (GoW 2018 owner: "someone said I should add hand smoothing - the hands jitter a little"): the controller pose
// (tracking space, before it is put on Kratos) through a One Euro filter per hand - rest jitter smoothed, fast motion
// nearly unfiltered (the cutoff rises with speed), so swings keep their timing. gowvr.ini hand_smoothing (1 = on, the
// D-243 default, not in the panel), hand_smooth_cutoff (Hz at rest, 3) / hand_smooth_beta (cutoff added per m/s, 6).
void SmoothHand(int h, Mat4& e) {
    static bool have[2] = {false, false};
    static Mat4 f[2];
    static LARGE_INTEGER last[2] = {};
    static LARGE_INTEGER qf{};
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    if (config::GetFloat("hand_smoothing", 1.f) < 0.5f) { have[h] = false; return; }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const float dt = last[h].QuadPart ? (float)(now.QuadPart - last[h].QuadPart) / (float)qf.QuadPart : 0.f;
    last[h] = now;
    if (!have[h] || dt <= 0.f || dt > 0.1f) { f[h] = e; have[h] = true; return; }
    static const float minCut = config::GetFloat("hand_smooth_cutoff", 3.f), beta = config::GetFloat("hand_smooth_beta", 6.f);
    const float dx = e.m[3][0] - f[h].m[3][0], dy = e.m[3][1] - f[h].m[3][1], dz = e.m[3][2] - f[h].m[3][2];
    float rot = 0.f;  // the rotation's change (rows' difference ~ angle) at a 0.15 m lever
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) rot += (e.m[r][c] - f[h].m[r][c]) * (e.m[r][c] - f[h].m[r][c]);
    const float speed = (sqrtf(dx * dx + dy * dy + dz * dz) + 0.15f * sqrtf(rot * 0.5f)) / dt;
    const float cutoff = minCut + beta * speed;
    const float tau = 1.f / (6.2831853f * cutoff);
    const float a = 1.f / (1.f + tau / dt);
    // GoWR 2026-11-28: slerped (core/blend.h) - the entry-wise lerp + OrthonormalizeKeepScale kept a turning controller's
    // shortened rows, and D-295's weight spring below took that short frame as its start and kept it
    f[h] = BlendPose(f[h], e, a);
    RowLengthsLike(f[h], e);
    e = f[h];
}
}  // namespace

bool HeadcamHandsOrigin(Mat4 out[2], bool valid[2]) {
    const vr::InputSnapshot s = vr::XrInput();
    for (int h = 0; h < 2; ++h) {
        valid[h] = s.focused && s.hand[h].active && (g_prepGripValid[h] || s.hand[h].gripValid);
        if (valid[h]) out[h] = Mul(FromPose(g_prepGripValid[h] ? g_prepGrip[h] : s.hand[h].grip), g_originInv);
    }
    return valid[0] || valid[1];
}

namespace {
// GoW 2018 D-295 / D-297, 1:1 (owner: "a VR settings option to turn on weight for the axe - when you equip the axe in
// first person motion controls it has some weight, like Blade & Sorcery"; then "add a bit more weight to the axe"): there a
// held weapon is a physics body joined to the hand - a heavy one trails a fast move, keeps going a little when the hand
// stops, and turns slower than the wrist. Here the drawn right hand (the axe rides it) follows its controller through a
// damped spring on position (axe_weight_hz, 3.8 Hz) and on rotation (axe_weight_rot_hz, 3 Hz - the head's leverage), damping
// axe_weight_damping (0.6: a small swing past the stop). In tracking space, after D-239's smoothing: walking with the
// stick or turning does not drag it, the room does. The trail is held to axe_weight_max_lag (0.35 m) / axe_weight_max_deg
// (75); a jump beyond 0.6 m (a recenter) starts it again from the controller. Fades in / out over 150 ms (the axe caught /
// thrown, the setting switched). Only the drawn hand: swings, throws and gestures still read the raw controller (vrmap).
// GoWR owner 2026-11-28 ("remove from vr panel the axe weight option and just make it on by default? Also add weight to
// blades, spear, and bow"): always on (the panel row is gone; gowrvr.ini weapon_weight 0 = off, the old axe_weight key is
// no longer read), per hand and per weapon - the axe as 2018 (3.8 / 3 Hz, the heaviest), the spear a long shaft (4.5 Hz,
// turning 3.4 Hz - its leverage), each Blade a short blade on its own hand (5.5 / 4.6 Hz), Atreus' bow the lightest (6.5 /
// 5.5 Hz) on the bow hand. Per weapon gowrvr.ini <axe|spear|blades|bow>_weight_hz / _rot_hz; the damping and the limits
// are the axe's keys for all
Mat4 RowRotation(const float k[3], float angle) {  // row-vector rotation about the unit world axis k
    const float c = cosf(angle), s = sinf(angle), t = 1.f - c, x = k[0], y = k[1], z = k[2];
    Mat4 m{};
    m.m[0][0] = t * x * x + c;     m.m[0][1] = t * x * y + s * z; m.m[0][2] = t * x * z - s * y;
    m.m[1][0] = t * x * y - s * z; m.m[1][1] = t * y * y + c;     m.m[1][2] = t * y * z + s * x;
    m.m[2][0] = t * x * z + s * y; m.m[2][1] = t * y * z - s * x; m.m[2][2] = t * z * z + c;
    m.m[3][3] = 1.f;
    return m;
}
// the world rotation vector (axis x angle) that turns basis `from` onto basis `to` (row vectors: to = from x W)
void RotationError(const Mat4& from, const Mat4& to, float r[3]) {
    float W[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) W[i][j] = from.m[0][i] * to.m[0][j] + from.m[1][i] * to.m[1][j] + from.m[2][i] * to.m[2][j];
    const float v[3] = {0.5f * (W[1][2] - W[2][1]), 0.5f * (W[2][0] - W[0][2]), 0.5f * (W[0][1] - W[1][0])};  // sin x axis
    const float sn = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    const float cs = 0.5f * (W[0][0] + W[1][1] + W[2][2] - 1.f);
    const float ang = atan2f(sn, cs);
    const float f = sn > 1e-6f ? ang / sn : 1.f;
    for (int i = 0; i < 3; ++i) r[i] = v[i] * f;
}
struct WeightSt {
    bool have = false;
    Mat4 s{};                       // the weighted hand (tracking space)
    float vel[3] = {}, angVel[3] = {};
    float blend = 0.f;              // 0 the controller .. 1 the weighted hand
    int kind = 0;                   // the weapon its spring is for (kept while it fades out)
    LARGE_INTEGER last{};
};
WeightSt g_weight[2];
struct WeightHz { float hz, rotHz; };
WeightHz WeightOf(int kind) {
    // GoWR owner 2026-12-09 (the Blade of Olympus "just like the axe"; "dont forget to add some weight to the olympus"): kind 5,
    // the heaviest - a 2.75 m sword (fp/boorules.h): 2.6 / 2.0 Hz, the axe's springs x 0.87 / x 0.83 - at a steady hand speed it
    // trails 15 % farther than the axe and turns 20 % more slowly (its leverage); the axe's damping, so the same small swing past
    // a stop (gowrvr.ini boo_weight_hz / boo_weight_rot_hz)
    static const char* kKey[6] = {"", "axe", "blades", "spear", "bow", "boo"};
    // D-297 (owner after D-295: "add a bit more weight to the axe"): 3.8 / 3 Hz (were 5 / 4) - about a third more trail
    // GoWR owner 2026-11-30 14:00 ("add more bit more weight to all weapons"): every weapon's springs x 0.8 (2018 D-297's step
    // was x 0.76): the axe 3.0 / 2.4 Hz (were 3.8 / 3), the Blades 4.4 / 3.7 (5.5 / 4.6), the spear 3.6 / 2.7 (4.5 / 3.4), the
    // bow 5.2 / 4.4 (6.5 / 5.5) - at a steady hand speed the drawn hand trails 1.25 x as far (2 zeta v / omega: the axe at 2 m/s
    // 0.13 m, was 0.10), turns 1.25 x as slowly; the overshoot at a stop stays the same share of it (the damping is unchanged)
    // GoWR owner 2026-12-10 ("make the weight of axe 50% less"): the axe 6.0 / 4.8 Hz - half the trail and half the slow turn
    // (stereo/weaponweight.h, shared with tools/bootest D)
    const float* kHz = weaponweight::kHz;
    const float* kRot = weaponweight::kRotHz;
    static WeightHz cache[6];
    static bool read[6] = {};
    if (kind < 1 || kind > 5) kind = 1;
    if (!read[kind]) {
        const std::string k = kKey[kind];
        cache[kind] = {fminf(fmaxf(config::GetFloat((k + "_weight_hz").c_str(), kHz[kind]), 1.f), 30.f),
                       fminf(fmaxf(config::GetFloat((k + "_weight_rot_hz").c_str(), kRot[kind]), 1.f), 30.f)};
        read[kind] = true;
    }
    return cache[kind];
}
void WeaponWeight(int hand, Mat4& e, bool tracked, int kind) {
    WeightSt& W = g_weight[hand & 1];
    bool& have = W.have;
    Mat4& s = W.s;
    float* vel = W.vel;
    float* angVel = W.angVel;
    float& blend = W.blend;
    static LARGE_INTEGER qf{};
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const float gap = W.last.QuadPart ? (float)(now.QuadPart - W.last.QuadPart) / (float)qf.QuadPart : 1.f;
    W.last = now;
    static const bool enabled = config::GetFloat("weapon_weight", 1.f) > 0.5f;
    const bool on = kind > 0 && tracked && enabled;
    if (on && W.kind != kind) {
        if (W.kind != 0 && W.blend > 0.f) Log("headcam: weapon weight, %s hand: %d -> %d", hand ? "right" : "left", W.kind, kind);
        W.kind = kind;
    }
    if (!tracked || gap > 0.1f || gap <= 0.f) { have = false; blend = on ? blend : 0.f; }
    blend = on ? fminf(1.f, blend + gap / 0.15f) : fmaxf(0.f, blend - gap / 0.15f);
    if (blend <= 0.f) { have = false; W.kind = 0; return; }
    const WeightHz wh = WeightOf(W.kind);
    const float hz = wh.hz, rotHz = wh.rotHz;
    static const float zeta = fminf(fmaxf(config::GetFloat("axe_weight_damping", 0.6f), 0.2f), 2.f);
    static const float maxLag = fminf(fmaxf(config::GetFloat("axe_weight_max_lag", 0.35f), 0.02f), 0.6f);
    static const float maxRad = fminf(fmaxf(config::GetFloat("axe_weight_max_deg", 75.f), 5.f), 150.f) * 0.0174533f;
    const float dp[3] = {e.m[3][0] - s.m[3][0], e.m[3][1] - s.m[3][1], e.m[3][2] - s.m[3][2]};
    if (have && dp[0] * dp[0] + dp[1] * dp[1] + dp[2] * dp[2] > 0.36f) have = false;  // a recenter: start again
    if (!have) {
        s = e;
        for (int i = 0; i < 3; ++i) vel[i] = angVel[i] = 0.f;
        have = true;
        static int logs = 0;
        static const char* kName[6] = {"-", "the axe", "a Blade", "the spear", "the bow", "the Blade of Olympus"};
        if (on && logs++ < 16)
            Log("headcam: weapon weight on, %s hand, %s (spring %.1f Hz, turn %.1f Hz, damping %.2f, D-295)", hand ? "right" : "left",
                kName[W.kind >= 0 && W.kind < 6 ? W.kind : 0], hz, rotHz, zeta);
    }
    const float w = 6.2831853f * hz, wr = 6.2831853f * rotHz;
    const int steps = (int)ceilf(gap / 0.004f);  // semi-implicit Euler, 4 ms steps (stable for these springs)
    const float h = gap / (float)steps;
    for (int n = 0; n < steps; ++n) {
        for (int i = 0; i < 3; ++i) {
            vel[i] += (w * w * (e.m[3][i] - s.m[3][i]) - 2.f * zeta * w * vel[i]) * h;
            s.m[3][i] += vel[i] * h;
        }
        float r[3];
        RotationError(s, e, r);
        for (int i = 0; i < 3; ++i) angVel[i] += (wr * wr * r[i] - 2.f * zeta * wr * angVel[i]) * h;
        const float a = sqrtf(angVel[0] * angVel[0] + angVel[1] * angVel[1] + angVel[2] * angVel[2]);
        if (a * h > 1e-7f) {
            const float k[3] = {angVel[0] / a, angVel[1] / a, angVel[2] / a};
            const Mat4 R = RowRotation(k, a * h);
            Mat4 b = s;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) b.m[i][j] = s.m[i][0] * R.m[0][j] + s.m[i][1] * R.m[1][j] + s.m[i][2] * R.m[2][j];
            for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) s.m[i][j] = b.m[i][j];
        }
    }
    OrthonormalizeKeepScale(s);
    RowLengthsLike(s, e);  // GoWR 2026-11-28: never shorter than the controller (it started from a short frame)
    {   // the trail's limits
        float d[3] = {e.m[3][0] - s.m[3][0], e.m[3][1] - s.m[3][1], e.m[3][2] - s.m[3][2]};
        const float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dl > maxLag) {
            for (int i = 0; i < 3; ++i) { s.m[3][i] = e.m[3][i] - d[i] * (maxLag / dl); vel[i] *= 0.5f; }
        }
        float r[3];
        RotationError(s, e, r);
        const float ang = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        if (ang > maxRad) {
            const float k[3] = {r[0] / ang, r[1] / ang, r[2] / ang};
            const Mat4 R = RowRotation(k, ang - maxRad);
            Mat4 b = s;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) b.m[i][j] = s.m[i][0] * R.m[0][j] + s.m[i][1] * R.m[1][j] + s.m[i][2] * R.m[2][j];
            for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) s.m[i][j] = b.m[i][j]; angVel[i] *= 0.5f; }
        }
    }
    if (blend >= 1.f) { e = s; return; }
    e = BlendPose(e, s, blend);  // (core/blend.h: rotation slerped, no shrink)
}
}  // namespace

void HeadcamHandsWorld(const Mat4& base, Mat4 out[2], bool valid[2], bool smooth, const int weapon[2]) {
    Mat4 e[2];
    HeadcamHandsOrigin(e, valid);
    for (int h = 0; h < 2; ++h) {
        if (!valid[h]) { Mat4 none{}; WeaponWeight(h, none, false, 0); }  // D-295: the trail starts again
        if (!valid[h]) continue;
        if (smooth) SmoothHand(h, e[h]);
        if (smooth) WeaponWeight(h, e[h], true, weapon ? weapon[h] : 0);  // D-295
        out[h] = Mul(e[h], base);
    }
}

void HeadcamOverscan(float marginDeg, int predictFrames) {
    g_marginRad = marginDeg * 0.0174533f;
    g_predictFrames = predictFrames;
    Log("headcam: frustum margin %.1f deg, prediction %d frame(s)", marginDeg, predictFrames);
}

}  // namespace gowvr::stereo
