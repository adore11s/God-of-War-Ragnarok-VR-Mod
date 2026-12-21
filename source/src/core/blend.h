#pragma once
// GoWR owner 2026-11-28 ("when i throw the blades ... it comes back ... and sometimes shrinks down really small"): the
// owner's 20:19 Blades trace (gowrvr_logs bladetrace.bin, 8760 frames) has the GAME's wrists at scale 1.000 in every
// frame, the DRAWN wrists at 0.24 .. 1.35 (rows of different lengths, still at right angles) in 5465 of them. Two causes,
// both the same pattern: a frame blended entry by entry, then OrthonormalizeKeepScale (D-090), which removes the shear
// but KEEPS the blend's shortened rows (two frames 60 deg apart average to rows 0.87 long, 150 deg apart to 0.26):
//  - short bursts (0.1 .. 0.2 s, down to 0.24) where the arm blends between the animated arm and the motion-controlled
//    one (armW, ANIMATE moves - run starts, turns, sheathing) or the held pose blends in / out (FreezeLocal);
//  - a slow 1 .. 3 % shrink that never went away: the shoulder pin's running average of the clavicle (0.005 a frame) -
//    an average of rotations has shorter rows; the arm rides that clavicle, the IK keeps the joints' scale (WithScaleOf),
//    so the whole drawn arm, the hand, the fingers and what the hand holds shrank with it.
// BlendPose blends a frame the way a joint moves: the rotation slerped (quaternions), each row's length (the joint's own
// scale along that axis) and the position lerped - never shorter than the two ends. Mirrored joints (negative
// determinant) are blended as mirrored frames; two frames of opposite handedness fall back to the old blend with the
// lengths lerped.
#include "vec3.h"

namespace gowvr {

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

// the rotation of unit rows r (row vectors: v' = v x R; the column form is R^T)
inline Quat QuatOfRows(const float r[3][3]) {
    const float c00 = r[0][0], c11 = r[1][1], c22 = r[2][2];
    const float c01 = r[1][0], c10 = r[0][1], c02 = r[2][0], c20 = r[0][2], c12 = r[2][1], c21 = r[1][2];
    Quat q;
    const float tr = c00 + c11 + c22;
    if (tr > 0.f) {
        const float s = sqrtf(tr + 1.f) * 2.f;
        q.w = 0.25f * s; q.x = (c21 - c12) / s; q.y = (c02 - c20) / s; q.z = (c10 - c01) / s;
    } else if (c00 > c11 && c00 > c22) {
        const float s = sqrtf(fmaxf(1.f + c00 - c11 - c22, 1e-12f)) * 2.f;
        q.w = (c21 - c12) / s; q.x = 0.25f * s; q.y = (c01 + c10) / s; q.z = (c02 + c20) / s;
    } else if (c11 > c22) {
        const float s = sqrtf(fmaxf(1.f + c11 - c00 - c22, 1e-12f)) * 2.f;
        q.w = (c02 - c20) / s; q.x = (c01 + c10) / s; q.y = 0.25f * s; q.z = (c12 + c21) / s;
    } else {
        const float s = sqrtf(fmaxf(1.f + c22 - c00 - c11, 1e-12f)) * 2.f;
        q.w = (c10 - c01) / s; q.x = (c02 + c20) / s; q.y = (c12 + c21) / s; q.z = 0.25f * s;
    }
    return q;
}
// the unit rows of rotation q (the transpose of the column rotation)
inline void RowsOfQuat(const Quat& q0, float out[3][3]) {
    float n = sqrtf(q0.x * q0.x + q0.y * q0.y + q0.z * q0.z + q0.w * q0.w);
    if (!(n > 1e-9f)) n = 1.f;
    const float x = q0.x / n, y = q0.y / n, z = q0.z / n, w = q0.w / n;
    const float c[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                           {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                           {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out[i][j] = c[j][i];
}
inline Quat Slerp(Quat a, Quat b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0.f) { b.x = -b.x; b.y = -b.y; b.z = -b.z; b.w = -b.w; d = -d; }
    float wa = 1.f - t, wb = t;
    if (d < 0.9995f) {
        const float th = acosf(fminf(d, 1.f)), sn = sinf(th);
        wa = sinf((1.f - t) * th) / sn;
        wb = sinf(t * th) / sn;
    }
    return Quat{a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

inline float Det3(const Mat4& m) {
    return m.m[0][0] * (m.m[1][1] * m.m[2][2] - m.m[1][2] * m.m[2][1]) -
           m.m[0][1] * (m.m[1][0] * m.m[2][2] - m.m[1][2] * m.m[2][0]) +
           m.m[0][2] * (m.m[1][0] * m.m[2][1] - m.m[1][1] * m.m[2][0]);
}

// each basis row scaled to `len` (its direction kept)
inline void SetRowLengths(Mat4& m, const float len[3]) {
    for (int i = 0; i < 3; ++i) {
        const float l = sqrtf(m.m[i][0] * m.m[i][0] + m.m[i][1] * m.m[i][1] + m.m[i][2] * m.m[i][2]);
        if (!(l > 1e-8f)) continue;
        const float k = len[i] / l;
        for (int j = 0; j < 3; ++j) m.m[i][j] *= k;
    }
}
// each basis row of m as long as the same row of ref (a filter's state kept at its input's scale)
inline void RowLengthsLike(Mat4& m, const Mat4& ref) {
    float len[3];
    for (int i = 0; i < 3; ++i)
        len[i] = sqrtf(ref.m[i][0] * ref.m[i][0] + ref.m[i][1] * ref.m[i][1] + ref.m[i][2] * ref.m[i][2]);
    SetRowLengths(m, len);
}

// a -> b by w (0 = a, 1 = b): rotation slerped, row lengths and position lerped (see the top of this file)
inline Mat4 BlendPose(const Mat4& a, const Mat4& b, float w) {
    if (!(w > 0.f)) return a;
    if (w >= 1.f) return b;
    float la[3], lb[3], len[3];
    for (int i = 0; i < 3; ++i) {
        la[i] = sqrtf(a.m[i][0] * a.m[i][0] + a.m[i][1] * a.m[i][1] + a.m[i][2] * a.m[i][2]);
        lb[i] = sqrtf(b.m[i][0] * b.m[i][0] + b.m[i][1] * b.m[i][1] + b.m[i][2] * b.m[i][2]);
        len[i] = la[i] + (lb[i] - la[i]) * w;
    }
    Mat4 o = a;
    for (int j = 0; j < 3; ++j) o.m[3][j] = a.m[3][j] + (b.m[3][j] - a.m[3][j]) * w;
    o.m[0][3] = a.m[0][3]; o.m[1][3] = a.m[1][3]; o.m[2][3] = a.m[2][3]; o.m[3][3] = a.m[3][3];
    const bool degenerate = !(la[0] > 1e-8f && la[1] > 1e-8f && la[2] > 1e-8f && lb[0] > 1e-8f && lb[1] > 1e-8f &&
                              lb[2] > 1e-8f);
    const float da = Det3(a), db = Det3(b);
    if (degenerate || (da < 0.f) != (db < 0.f)) {  // (no rotation to slerp: the old blend, lengths lerped)
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) o.m[i][j] = a.m[i][j] + (b.m[i][j] - a.m[i][j]) * w;
        OrthonormalizeKeepScale(o);
        SetRowLengths(o, len);
        return o;
    }
    float ra[3][3], rb[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) { ra[i][j] = a.m[i][j] / la[i]; rb[i][j] = b.m[i][j] / lb[i]; }
    const bool mirrored = da < 0.f;
    if (mirrored)  // (a mirrored frame = a rotation with its last row turned round)
        for (int j = 0; j < 3; ++j) { ra[2][j] = -ra[2][j]; rb[2][j] = -rb[2][j]; }
    float r[3][3];
    RowsOfQuat(Slerp(QuatOfRows(ra), QuatOfRows(rb), w), r);
    if (mirrored)
        for (int j = 0; j < 3; ++j) r[2][j] = -r[2][j];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) o.m[i][j] = r[i][j] * len[i];
    return o;
}

}  // namespace gowvr
