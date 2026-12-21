#pragma once
// GoWR owner 2026-12-09 ("make compass work for first person and third person, based off where i look with my head it will
// show in the compass ui"). STATIC (GoWR.exe decompile): the HUD compass' layout FUN_140b002f0 - run every frame by the
// compass system's tick FUN_140a2edd0 (the bar's letters N / E / S / W are its "CompassText" objects, FUN_140b01de0) - takes
// its heading from the game camera: `mov rcx, [DAT_144025928]; call FUN_140503d10` at 0x140b00400 / 0x140b00407, where
// FUN_140503d10 is `lea rax, [rcx + 0xec0]; ret` - the active camera's world matrix (16 floats, rows right / up / back /
// place; the camera looks down -Z). The layout copies the four rows (movups [rax] .. [rax + 0x30]) and lays the bar and its
// markers out by -(row 2's x, z) normalised = the direction the camera looks. In VR that camera is not where the player
// looks: in first person it swings behind Kratos on its own, in third person the head looks around inside it.
//
// CompassHeadMatrix: the matrix that call returns instead - the head camera's direction kept level (no pitch, no roll: the
// compass is a horizontal bearing), at the head camera's place. Rows 0 .. 2 orthonormal, row 3 = the head's place (w 1).
// When the head looks (almost) straight up or down its forward has no horizontal part: the top of the head points the way
// the face turns then (looking down: up's horizontal part = forward's; looking up: -up's), so the bearing never jumps.
// Pure (rows as float[16], row-major like the game's), shared with tools/scenetest.
#include <cmath>

namespace gowvr::stereo {

// the compass' own heading (the layout's maths): -(row 2's x, z) normalised; false when it has no length
inline bool CompassHeading(const float m[16], float* fx, float* fz) {
    const float x = -m[8], z = -m[10], n = sqrtf(x * x + z * z);
    if (!(n > 1e-6f)) return false;
    *fx = x / n;
    *fz = z / n;
    return true;
}

// game: the camera's matrix (cam + 0xec0); head: the head camera (rvseam view 0, the same world and row convention).
// out = the level head matrix at the head's place. False (out = game) when the head has no usable direction.
inline bool CompassHeadMatrix(const float game[16], const float head[16], float out[16]) {
    for (int i = 0; i < 16; ++i) out[i] = game[i];
    // the head's forward = -row 2, its up = row 1 (both normalised: the rows may carry a scale)
    float f[3] = {-head[8], -head[9], -head[10]}, u[3] = {head[4], head[5], head[6]};
    const float fl = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]), ul = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (!(fl > 1e-6f) || !(ul > 1e-6f) || !std::isfinite(fl) || !std::isfinite(ul)) return false;
    for (int i = 0; i < 3; ++i) { f[i] /= fl; u[i] /= ul; }
    float hx = f[0], hz = f[2];
    float hn = sqrtf(hx * hx + hz * hz);
    if (hn < 0.05f) {  // (within ~3 deg of straight up / down: the top of the head shows the way the face turns)
        const float s = f[1] < 0.f ? 1.f : -1.f;  // looking down: up's horizontal part points forward; looking up: back
        const float ux = s * u[0], uz = s * u[2], un = sqrtf(ux * ux + uz * uz);
        // blend: the forward's own bearing while it still has one, the head's top's as it vanishes
        const float w = hn / 0.05f;
        if (un > 1e-6f) {
            hx = hx / fmaxf(hn, 1e-6f) * w + ux / un * (1.f - w);
            hz = hz / fmaxf(hn, 1e-6f) * w + uz / un * (1.f - w);
        }
        hn = sqrtf(hx * hx + hz * hz);
    }
    if (!(hn > 1e-6f)) return false;
    hx /= hn;
    hz /= hn;
    // rows: right = up x back, up = +Y, back = -forward (level)
    const float bx = -hx, bz = -hz;
    out[0] = bz;  out[1] = 0.f; out[2] = -bx; out[3] = 0.f;  // (0,1,0) x (bx,0,bz) = (bz, 0, -bx)
    out[4] = 0.f; out[5] = 1.f; out[6] = 0.f;  out[7] = 0.f;
    out[8] = bx;  out[9] = 0.f; out[10] = bz;  out[11] = 0.f;
    out[12] = head[12];
    out[13] = head[13];
    out[14] = head[14];
    out[15] = 1.f;
    return std::isfinite(out[12]) && std::isfinite(out[13]) && std::isfinite(out[14]);
}

}  // namespace gowvr::stereo
