#pragma once
// GoWR owner 2026-11-30 12:41 ("make a custom finger pose for when pulling the bow string"; "please do as much decompilation
// and visualisations ... no more guessing"): Atreus' string hand while the string is in it (input/archery.h states 2 nocked /
// 3 drawing / 5 aiming / 6 the bare string) - the archer's hook, one finger above the arrow (index) and two below (middle,
// ring), the string in each finger's last crease, the thumb and the little finger tucked off the string.
//
// MEASURED (tools/re/hookpose_gowr.py; the fit itself in the 2026-11-30 round's scratchpad hookfit*.py): Atreus' real hand
// mesh (MESH_atreus00_0 record 25) posed by drawbody's finger rule (tools/re/handpose_gowr.py, finger_own_hinge 1) on the
// drawn wrists of tools/bowtest's 28 frames with the hand on the string's middle (GrabStep: the arrow hold ON the nock),
// against the drawn string (its two halves from the limb tips to the nock). The string makes a V at the fingers that opens
// with the draw (its halves 8 .. 33 deg off the hand's index - little line at rest, 41 .. 53 deg at a full draw), so one pose
// cannot fit them all: the pose is blended by the draw over three knots (each fitted on its frames, the in-between frames
// checked with the blend). The hand before (fp_gowr's curl 0.62 / thumb 0.55 on every finger: a pinch ring with the thumb)
// had the string up to 7.6 / 9.4 mm INSIDE the index / middle fingers (median 3.9 / 5.9), at their middle joints; with these
// the index / middle / ring keep it on their palm side touching the skin - median 2.3 / 2.8 / 3.3 mm from it, at worst
// 1.1 / 0.5 / 1.8 mm into it (the string's own radius is ~2 mm) - from the last crease to the pad (1.54 .. 2.42 along the
// index, 1.65 .. 2.25 the middle; 2 = the last crease).
// Per finger: deg per segment from the hand out (A the knuckle, B the middle joint, C the last joint) - the phi of drawbody's
// finger pass (0 = the bind's straight finger; the curl rule's own range is 4 .. 80 / 95 / 65). The thumb's A follows the
// hand (drawbody), its value is not used.
namespace gowvr::fp::hookpose {

constexpr int kKnots = 3;
constexpr float kKnot[kKnots] = {0.f, 0.6f, 0.95f};  // the draw (pull / maxPull) of each pose
// [knot][finger: thumb, index, middle, ring, little][segment A, B, C]
constexpr float kPose[kKnots][5][3] = {
    // at rest (nocked, the string only touched)
    {{0.f, 15.f, 30.f}, {6.f, 83.f, 59.f}, {25.f, 78.f, 36.f}, {24.f, 57.f, 30.f}, {45.f, 90.f, 60.f}},
    // drawn 60 %
    {{0.f, 15.f, 30.f}, {2.f, 76.f, 46.f}, {19.f, 68.f, 31.f}, {12.f, 36.f, 30.f}, {45.f, 90.f, 60.f}},
    // a full draw
    {{0.f, 15.f, 30.f}, {0.f, 58.f, 52.f}, {15.f, 61.f, 41.f}, {1.f, 36.f, 30.f}, {45.f, 90.f, 60.f}},
};

// the pose at a draw (0 .. 1): piecewise linear between the knots, held past the last
inline void At(float draw, float out[5][3]) {
    draw = draw < 0.f ? 0.f : draw > 1.f ? 1.f : draw;
    int k = 0;
    while (k + 2 < kKnots && draw > kKnot[k + 1]) ++k;
    float u = (draw - kKnot[k]) / (kKnot[k + 1] - kKnot[k]);
    u = u < 0.f ? 0.f : u > 1.f ? 1.f : u;
    for (int f = 0; f < 5; ++f)
        for (int g = 0; g < 3; ++g) out[f][g] = kPose[k][f][g] + (kPose[k + 1][f][g] - kPose[k][f][g]) * u;
}

}  // namespace gowvr::fp::hookpose
