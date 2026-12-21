#pragma once
// GoW 2018 D-308b .. D-308e (gowvr src/fp/manual.cpp: ManualPaddlePlace and RowTick's fists on the shaft) for GoWR - the paddle
// in the VR hands while rowing by hand (GoWR owner 2026-12-10: "Do visualisations of the stick paddle in hands cuz rn it bugs out
// sometimes it is in hands, but most of the time its not and its stay at the game boat position").
//
// Why it stayed at the boat: the paddle (gopaddle00, rig paddle00 - 8 joints at one point, a rigid piece) hangs on Kratos' joint
// 109 JOMeleeWeapon2, a child of the top-level joint 5 - not of a hand (tools/re/paddle_gowr.py). The game's boat clips move
// that joint into his animated hands; drawbody carries every item with the DRAWN joint it hangs on, and while rowing by hand the
// drawn body is the seated pose held from the row's start (2018 D-308 row_body_still) - so the paddle stayed where that pose
// had it, in the hands only when the VR hands happened to be where the game's were.
//
// 2018's rules, with GoWR's own data instead of 2018's learned grips (fp/paddlegrips.h, decoded from the game's idle clips -
// the right side's are 2018's built-in grips to the millimetre: the same paddle00):
//  - D-308b: the paddle is FIXED in the top fist (the axe's way): the top hand's wrist exactly on the game's T-grip hold, the
//    shaft along the smoothed direction to the other hand, its blade turned toward the boat's bow the way the game holds it
//    (kBow); nothing of the game's animated paddle is used but its scale;
//  - D-308c / D-308d: both hands are LOCKED on the paddle - each wrist held the way the game's own fist holds this paddle (2018
//    built the fists from Kratos' hand bones, FistOnBar; GoWR takes the game's hold itself, decoded): the controllers only aim
//    the shaft, twisting one does nothing; a Y flip just swaps the hold;
//  - D-308e: the lower fist row_low_in (0.10 m) up the shaft from the game's lower grip (owner 2018: "make the far hand about
//    10 cm closer to the body");
//  - the drawn paddle rides on the DRAWN top wrist (the IK's result), so it never lags or leaves the top fist.
// Pure (core/vec3.h only), shared with tools/rowtest. Row vectors: world = local x parent.
#include "../core/vec3.h"
#include "paddlegrips.h"

namespace gowvr::fp::paddle {

// side: 1 the paddle on his right (the left hand on the T-grip), 0 on his left (the right hand on it)
inline int TopHand(int side) { return paddlegrips::kTopHand[side ? 1 : 0]; }
inline int LowHand(int side) { return 1 - TopHand(side); }
// the game's hold of hand h on the paddle: its wrist in the paddle's frame
inline Mat4 Hold(int side, int h) {
    const float(&k)[4][3] = paddlegrips::kWrist[side ? 1 : 0][h & 1];
    Mat4 m = Identity();
    for (int r = 0; r < 4; ++r) SetRow(m, r, V3{k[r][0], k[r][1], k[r][2]});
    return m;
}
// the hold with D-308e's move: the lower hand lowIn metres up the shaft (toward the T-grip, the paddle's +z)
inline Mat4 HoldMoved(int side, int h, float lowIn) {
    Mat4 m = Hold(side, h);
    if (h == LowHand(side)) m.m[3][2] += lowIn;
    return m;
}
inline V3 BowLocal(int side) {
    const float* b = paddlegrips::kBow[side ? 1 : 0];
    return V3{b[0], b[1], b[2]};
}
// where the hand's palm meets the shaft (the paddle's z of the hold's wrist - every hold's palm is 4 - 7 cm off the line)
inline float GripZ(int side, int h) { return paddlegrips::kWrist[side ? 1 : 0][h & 1][3][2]; }
// the blade's middle along the shaft from the top hand's wrist (m)
inline float TopToBladeMid(int side) { return GripZ(side, TopHand(side)) - paddlegrips::kBladeMidZ; }

// The paddle's world frame (unit scale): its +z (the shaft toward the T-grip) along -dir (dir: the top hand -> the lower hand,
// world, unit), its bow side (BowLocal) toward bowW made square to the shaft, and placed so that the top hand's hold puts that
// wrist at topWrist. false (out untouched) when the directions are unusable
inline bool Frame(int side, V3 topWrist, V3 dir, V3 bowW, Mat4* out) {
    const V3 aW = Norm(dir * -1.f, V3{0, 0, 0});
    if (Len(aW) < 0.5f) return false;
    V3 rW = bowW - aW * Dot(bowW, aW);
    if (Len(rW) < 1e-3f) rW = V3{0, 1, 0} - aW * aW.y;  // (the shaft along the bow: the world's up instead)
    rW = Norm(rW, V3{0, 0, 0});
    if (Len(rW) < 0.5f) return false;
    const V3 aL{0.f, 0.f, 1.f};
    V3 rL = BowLocal(side);
    rL = Norm(rL - aL * Dot(rL, aL), V3{1, 0, 0});
    const V3 cL = Cross(aL, rL), cW = Cross(aW, rW);
    // local axes (aL, rL, cL) -> world (aW, rW, cW): row i of the rotation = sum_k L[k][i] * W[k] (2018 ManualPaddlePlace)
    const V3 L[3] = {aL, rL, cL}, Wd[3] = {aW, rW, cW};
    const float Lm[3][3] = {{L[0].x, L[0].y, L[0].z}, {L[1].x, L[1].y, L[1].z}, {L[2].x, L[2].y, L[2].z}};
    Mat4 P = Identity();
    for (int i = 0; i < 3; ++i) SetRow(P, i, Wd[0] * Lm[0][i] + Wd[1] * Lm[1][i] + Wd[2] * Lm[2][i]);
    const V3 hold = Pos(Hold(side, TopHand(side)));
    SetPos(P, topWrist - XformDir(hold, P));
    *out = P;
    return Finite(P);
}
// a hand's wrist on the placed paddle (world), the lower one moved lowIn up the shaft
inline Mat4 WristOn(int side, int h, const Mat4& P, float lowIn) { return Mul(HoldMoved(side, h, lowIn), P); }
// the paddle carried by the DRAWN top wrist (rigid in that fist, D-308b): hold^-1 x wrist (the wrist unscaled)
inline Mat4 FromTopWrist(int side, const Mat4& topWrist) {
    return Mul(AffineInverse(Hold(side, TopHand(side))), Unscaled(topWrist));
}
// the game's own scale of the paddle kept (2018: "nothing of the game's animated paddle pose is used except its scale")
inline Mat4 WithScaleOf(Mat4 P, const Mat4& game) {
    for (int r = 0; r < 3; ++r) {
        const float s = Len(Row(game, r));
        if (s > 0.05f && s < 20.f) SetRow(P, r, Row(P, r) * s);
    }
    return P;
}
inline V3 BladeMid(const Mat4& P) { return XformPoint(V3{0.f, 0.f, paddlegrips::kBladeMidZ}, P); }

}  // namespace gowvr::fp::paddle
