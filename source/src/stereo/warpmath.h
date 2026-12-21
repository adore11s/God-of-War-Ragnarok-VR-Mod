#pragma once
// GoWR owner 2026-11-30 23:00 ("make the native rendering actually smooth idk look at playbook mds ... or look at how the god
// of war 2018vr mod does it"). The pure part of the native mode's space warp (stereo/warp12.cpp), shared with the offline test
// tools/warptest: the matrices, the base's half step, when it runs.
//
// Why native was not smooth (his 2248 log): a VR frame needs TWO game pictures (one per eye), 7.2 .. 7.9 ms of GPU work each -
// 14.5 .. 16.7 ms a pair, so SteamVR held the game at every second refresh (frame period 22.2 ms, 45 Hz), and the first eye's
// Present was no OpenXR frame at all. Between two pairs the headset can only turn the old picture: every step sideways,
// every hand, every enemy moved 45 times a second. (GoW 2018's native has the same double kick and the same limit; AFR there
// and here is one picture = one frame = 90 Hz, but each eye is a frame older than the other.) The picture's cost hardly
// depends on its resolution (2560 -> 1728 with DLSS: 9.0 -> 8.3 ms), so a lower one does not get a pair under 11.1 ms.
//
// The space warp (the idea of the headsets' own "space warp" modes, done here because SteamVR has none for this headset):
// every Present is an OpenXR frame, 90 a second.
//  - the Present of the first eye's picture (pair N + 1's) shows pair N once more, moved on by half a pair: each eye's picture
//    is redrawn from where the eye is NOW (the head pose located for this very frame) with the game's own depth, the player's
//    base (stick walking / turning) half a step further, and every moving object half of its own motion further (the game's
//    motion vectors minus the camera's part of them);
//  - the Present of the second eye's picture shows the real pair N + 1 - with native_smooth 2 also redrawn from the head
//    pose located now (no half steps): the pair's own pose was predicted ~40 ms ahead, the in-between frame's ~11 ms - near
//    things (the hands) would shake by the difference at every second frame.
// Both eyes are always of the same moment (unlike AFR).
#include "../core/mat.h"
#include <cmath>
#include <cstdint>
#include <cstring>

namespace gowvr::stereo::warp {

struct D4 { double m[4][4]; };
inline D4 ToD(const Mat4& a) {
    D4 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r.m[i][j] = a.m[i][j];
    return r;
}
inline D4 MulD(const D4& a, const D4& b) {
    D4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
    return r;
}
inline D4 RigidInvD(const D4& c) {  // rotation rows + translation row 3 (row vectors)
    D4 v{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) v.m[i][j] = c.m[j][i];
    for (int j = 0; j < 3; ++j) v.m[3][j] = -(c.m[3][0] * v.m[0][j] + c.m[3][1] * v.m[1][j] + c.m[3][2] * v.m[2][j]);
    v.m[3][3] = 1.0;
    return v;
}
inline bool InvD(const D4& a, D4* out) {  // Gauss-Jordan with partial pivoting
    double w[4][8];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            w[i][j] = a.m[i][j];
            w[i][j + 4] = i == j ? 1.0 : 0.0;
        }
    for (int c = 0; c < 4; ++c) {
        int p = c;
        for (int r = c + 1; r < 4; ++r)
            if (fabs(w[r][c]) > fabs(w[p][c])) p = r;
        if (fabs(w[p][c]) < 1e-12) return false;
        if (p != c)
            for (int j = 0; j < 8; ++j) { const double t = w[c][j]; w[c][j] = w[p][j]; w[p][j] = t; }
        const double s = 1.0 / w[c][c];
        for (int j = 0; j < 8; ++j) w[c][j] *= s;
        for (int r = 0; r < 4; ++r)
            if (r != c) {
                const double f = w[r][c];
                for (int j = 0; j < 8; ++j) w[r][j] -= f * w[c][j];
            }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) out->m[i][j] = w[i][j + 4];
    return true;
}
// clip of camera `from` -> clip of camera `to` (the same projection P): inv(P) * from camera->world * inv(to) * P
inline bool ClipToClip(const Mat4& P, const Mat4& from, const Mat4& to, float out[16]) {
    D4 invP;
    if (!InvD(ToD(P), &invP)) return false;
    const D4 m = MulD(MulD(MulD(invP, ToD(from)), RigidInvD(ToD(to))), ToD(P));
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = (float)m.m[i][j];
    return true;
}
// the inverse of that map for points infinitely far away (reverse-Z: depth 0): rows of the 3x3 with (x y 1) = (X Y 1) * H up to
// scale. False: not invertible (the cameras look opposite ways)
inline bool FarInverse(const float T[16], float H[9]) {
    const double a = T[0], b = T[1], c = T[3], d = T[4], e = T[5], f = T[7], g = T[12], h = T[13], i = T[15];
    const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const double det = a * A + b * B + c * C;
    if (fabs(det) < 1e-12) return false;
    const double s = 1.0 / det;
    H[0] = (float)(A * s);
    H[1] = (float)(-(b * i - c * h) * s);
    H[2] = (float)((b * f - c * e) * s);
    H[3] = (float)(B * s);
    H[4] = (float)((a * i - c * g) * s);
    H[5] = (float)(-(a * f - c * d) * s);
    H[6] = (float)(C * s);
    H[7] = (float)(-(a * h - b * g) * s);
    H[8] = (float)((a * e - b * d) * s);
    return true;
}

// the player's base moved on by `f` of its last step (0 = as it is): the position by the step, the turn by its axis and
// angle. A cut (more than 0.5 m or 15 degrees in one step: a camera cut, a teleport, a recenter) is not carried on
struct BaseStep { float move = 0.f, turn = 0.f; bool cut = false; };  // of the last step (m, rad)
inline Mat4 BaseOn(const Mat4& prev, const Mat4& cur, float f, BaseStep* info = nullptr) {
    float d[3], W[3][3];
    for (int j = 0; j < 3; ++j) d[j] = cur.m[3][j] - prev.m[3][j];
    for (int i = 0; i < 3; ++i)  // cur = prev * W (row vectors): W = transpose(prev) * cur
        for (int j = 0; j < 3; ++j) W[i][j] = prev.m[0][i] * cur.m[0][j] + prev.m[1][i] * cur.m[1][j] + prev.m[2][i] * cur.m[2][j];
    const float v[3] = {0.5f * (W[1][2] - W[2][1]), 0.5f * (W[2][0] - W[0][2]), 0.5f * (W[0][1] - W[1][0])};
    const float sn = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), cs = 0.5f * (W[0][0] + W[1][1] + W[2][2] - 1.f);
    const float ang = atan2f(sn, cs), len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const bool cut = !(len <= 0.5f) || !(ang <= 0.2618f);
    if (info) *info = BaseStep{len, ang, cut};
    Mat4 r = cur;
    if (cut || f == 0.f) return r;
    if (sn > 1e-7f) {
        const float k[3] = {v[0] / sn, v[1] / sn, v[2] / sn}, a = ang * f;
        const float c = cosf(a), s = sinf(a), t = 1.f - c, x = k[0], y = k[1], z = k[2];
        const float R[3][3] = {{t * x * x + c, t * x * y + s * z, t * x * z - s * y},
                               {t * x * y - s * z, t * y * y + c, t * y * z + s * x},
                               {t * x * z + s * y, t * y * z - s * x, t * z * z + c}};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) r.m[i][j] = cur.m[i][0] * R[0][j] + cur.m[i][1] * R[1][j] + cur.m[i][2] * R[2][j];
    }
    for (int j = 0; j < 3; ++j) r.m[3][j] = cur.m[3][j] + d[j] * f;
    return r;
}

// what stereo/rvseam hands over per eye picture, and the pair made of two of them
struct EyeRec {
    bool valid = false;
    Mat4 P{};        // projection (the RenderView's: reverse-Z, infinite far)
    Mat4 cam{};      // the eye's camera->world, as built
    Mat4 E{};        // the eye relative to the base, with the walls' shift (cam = E * base)
    Mat4 rawE{};     // ... without the shift (the head pose alone)
    Mat4 originInv{};  // the recenter origin of that frame (E = pose * originInv)
};
inline Mat4 BaseOf(const EyeRec& r) { return Mul(RigidInverse(r.E), r.cam); }
// the eye at the pose `fromPose` (OpenXR pose as a row-vector transform) on `base`, with that frame's shift
inline Mat4 CamAt(const EyeRec& r, const Mat4& fromPose, const Mat4& base) {
    Mat4 e = Mul(fromPose, r.originInv);
    for (int j = 0; j < 3; ++j) e.m[3][j] += r.E.m[3][j] - r.rawE.m[3][j];
    return Mul(e, base);
}

// the capture's matrices for the eye picture `r`: the game's motion vectors are from the camera `prevCam` (camera->world); a
// point resting in the world -> that camera's clip, and a point resting on the player's base, which was at `basePrev` then
inline bool CaptureMatrices(const EyeRec& r, const Mat4& prevCam, const Mat4& basePrev, float world[16], float onBase[16]) {
    D4 invP;
    if (!InvD(ToD(r.P), &invP)) return false;
    const D4 toPrev = MulD(RigidInvD(ToD(prevCam)), ToD(r.P));
    const D4 w = MulD(MulD(invP, ToD(r.cam)), toPrev);
    const D4 b = MulD(MulD(MulD(invP, ToD(r.E)), ToD(basePrev)), toPrev);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) { world[i * 4 + j] = (float)w.m[i][j]; onBase[i * 4 + j] = (float)b.m[i][j]; }
    return true;
}
// the device depth of a point `dist` metres in front of the eye (reverse-Z)
inline float DepthOf(const Mat4& P, float dist) {
    const float z = -dist * P.m[2][2] + P.m[3][2], w = -dist * P.m[2][3] + P.m[3][3];
    return w > 1e-6f ? z / w : 0.f;
}
// the warp's matrices: the picture `r` as seen from the camera `to` (camera->world) with the base at `baseTo` - a point resting in
// the world, and one resting on the base (carried along from r's base to baseTo)
inline bool WarpMatrices(const EyeRec& r, const Mat4& to, const Mat4& baseTo, float T[16], float B[16], float H[9], float K[9]) {
    D4 invP;
    if (!InvD(ToD(r.P), &invP)) return false;
    const D4 out = MulD(RigidInvD(ToD(to)), ToD(r.P));
    const D4 t = MulD(MulD(invP, ToD(r.cam)), out);
    const D4 b = MulD(MulD(MulD(invP, ToD(r.E)), ToD(baseTo)), out);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) { T[i * 4 + j] = (float)t.m[i][j]; B[i * 4 + j] = (float)b.m[i][j]; }
    return FarInverse(T, H) && FarInverse(B, K);
}

// ---- when it runs ----------------------------------------------------------------------------------------------------
// Fed once per OpenXR frame (the Present thread). Off it costs nothing: one OpenXR frame per pair, as before. It runs where a pair
// does not fit one refresh but each of its pictures does: off, the headset gets every second refresh or less (seen), or the GPU
// work of two pictures says so. Where native alone reaches the headset's rate (a menu, a light place) it would HALVE the real
// pictures - there it is left: when the two pictures' GPU work gets small enough, 0.7 s without it are tried; the headset's rate
// seen then = it stays off, else it is on again and the next try waits (15 s, 30 s ... 120 s)
// GoWR 2026-12-01 (PORT_STATUS (b), his 12:39 session): an off doubled the wait before the next try up to 80 s, and only 20 s without a slow
// frame gave the 5 s back - after five offs in a heavy fight it stayed off 80 s (690.6 .. 770.6 s) while a picture took 6.6 .. 8.4 ms:
// 45 Hz pairs for nothing. The wait now doubles up to 20 s and is 5 s again after 10 s of good frames (tools/warptest replays that part
// of his log with both)
struct Ctl {
    bool on = false, trial = false;
    double basePeriod = 0;   // the shortest frame period seen (ms): the headset's own
    double onSince = 0, offSince = 0, offUntil = 0, backoff = 5000;
    double backoffMax = 20000, goodReset = 10000;  // (ms; until 2026-12-01: 80000, 20000)
    double slow = 0, gpuHigh = 0, gpuRoom = 0, good = 0;  // how long (ms): the frames came at less than 2/3 of the headset's rate /
                                                          // a picture's GPU time too high / low enough / it ran well
    double need = 0, light = 0, nextTrial = 0, trialBackoff = 15000, trialMs = 0, trialFrames = 0;
    const char* why = "not asked yet";
};
struct CtlIn {
    double ms = 0;           // now
    bool want = false;       // native stereo, the game's DLSS data there, gowrvr.ini native_smooth
    double period = 0;       // the runtime's frame period (ms)
    double step = 0;         // this frame's display time - the last one's (ms; 0 = not known)
    double gpuPicture = 0;   // GPU work per game picture, the mod's included (ms; 0 = not known)
    double gpuGame = 0;      // ... the game's alone
};
constexpr double kCtlSlowMs = 700, kCtlGpuOff = 0.97, kCtlGpuOn = 0.88, kCtlLight = 0.80, kCtlTrialMs = 700;
inline bool CtlStep(Ctl& c, const CtlIn& in) {
    if (in.period > 4.0 && (c.basePeriod <= 0 || in.period < c.basePeriod)) c.basePeriod = in.period;
    const double base = c.basePeriod > 0 ? c.basePeriod : 11.11;
    const double dt = in.step > 0 && in.step < 250 ? in.step : base;
    if (!in.want) {
        if (c.on) c.why = "not asked for";
        c.on = c.trial = false;
        c.slow = c.gpuHigh = c.good = c.need = c.light = 0;
        c.offSince = in.ms;
        return false;
    }
    if (in.gpuPicture > 0) {
        c.gpuHigh = in.gpuPicture > kCtlGpuOff * base ? c.gpuHigh + dt : 0;
        c.gpuRoom = in.gpuPicture < kCtlGpuOn * base ? c.gpuRoom + dt : 0;
    } else {
        c.gpuRoom += dt;
    }
    const bool halfRate = (in.step > 0 ? in.step : in.period) > 1.4 * base || in.period > 1.4 * base;
    if (!c.on) {
        if (c.trial) {  // (a try without it: is the headset's rate reached?)
            if (in.ms - c.offSince > 200) { c.trialMs += dt; c.trialFrames += 1; }  // (the first frames are the change itself)
            if (in.ms - c.offSince < kCtlTrialMs) return false;
            c.trial = false;
            if (c.trialFrames > 3 && c.trialMs / c.trialFrames < 1.15 * base) {
                c.why = "not needed: native alone gives the headset every refresh here";
                c.trialBackoff = 15000;
                c.need = 0;
                return false;
            }
            c.on = true;  // (no: on again)
            c.onSince = in.ms;
            c.nextTrial = in.ms + c.trialBackoff;
            c.trialBackoff = c.trialBackoff * 2 > 120000 ? 120000 : c.trialBackoff * 2;
            c.slow = c.gpuHigh = c.good = c.light = 0;
            c.why = "on again: native alone does not reach the headset's rate";
            return true;
        }
        // needed: every second refresh or less seen, or the two pictures' GPU work does not fit one
        const bool need = halfRate || (in.gpuPicture > 0 && 2.0 * in.gpuPicture > 0.98 * base);
        c.need = need ? c.need + dt : (c.need > dt ? c.need - dt : 0);
        if (in.ms < c.offUntil || c.gpuRoom < 1000 || c.need < 700) return false;
        c.on = true;
        c.onSince = in.ms;
        if (c.nextTrial < in.ms + 5000) c.nextTrial = in.ms + 5000;
        c.slow = c.gpuHigh = c.good = c.light = 0;
        c.why = "on";
        return true;
    }
    // on: every frame should come one refresh after the last. Two refreshes apart (the runtime holds the game at half the rate,
    // or the pictures take too long) is worse than without it - a pair would take four
    const bool slow = (in.step > 0 ? in.step : in.period) > 1.5 * base || in.period > 1.5 * base;
    c.slow = slow ? c.slow + dt : (c.slow > 0.5 * dt ? c.slow - 0.5 * dt : 0);
    c.good = slow ? 0 : c.good + dt;
    if (c.good > c.goodReset) c.backoff = 5000;
    const double grace = in.ms - c.onSince < 2500 ? 2.5 : 1.0;  // (the runtime needs a moment to give the full rate back)
    const char* why = nullptr;
    if (c.slow > kCtlSlowMs * grace) why = "the runtime does not give every refresh (held at half the rate / the pictures take too long)";
    else if (c.gpuHigh > 1000) why = "a picture's GPU work does not fit a refresh";
    if (why) {
        c.on = false;
        c.why = why;
        c.offSince = in.ms;
        c.offUntil = in.ms + c.backoff;
        c.backoff = c.backoff * 2 > c.backoffMax ? c.backoffMax : c.backoff * 2;
        c.slow = c.gpuHigh = c.gpuRoom = c.good = c.need = c.light = 0;
        return false;
    }
    // light enough that native alone may do: a try
    const double pair = in.gpuGame > 0 ? 2.0 * in.gpuGame + 0.6 : 0;
    c.light = pair > 0 && pair < kCtlLight * base ? c.light + dt : 0;
    if (c.light > 3000 && in.ms > c.nextTrial) {
        c.on = false;
        c.trial = true;
        c.why = "a try without it (the pictures' GPU work is small here)";
        c.offSince = in.ms;
        c.trialMs = c.trialFrames = 0;
        c.light = c.need = 0;
        return false;
    }
    return true;
}

// the time from the views the pair's head pose was predicted from to the frame the pair is shown in, measured: the median of
// the last kLeads pairs (ns). The frames of the pipeline are whole refreshes, so it is steady
struct Lead {
    static constexpr int kLeads = 9;
    int64_t v[kLeads] = {};
    int n = 0, at = 0;
    void Add(int64_t ns) {
        if (ns < 0 || ns > 200000000) return;
        v[at] = ns;
        at = (at + 1) % kLeads;
        if (n < kLeads) ++n;
    }
    int64_t Median(int64_t none) const {
        if (n < 3) return none;
        int64_t s[kLeads];
        for (int i = 0; i < n; ++i) s[i] = v[i];
        for (int i = 1; i < n; ++i)
            for (int j = i; j > 0 && s[j - 1] > s[j]; --j) { const int64_t t = s[j]; s[j] = s[j - 1]; s[j - 1] = t; }
        return s[n / 2];
    }
};

}  // namespace gowvr::stereo::warp
