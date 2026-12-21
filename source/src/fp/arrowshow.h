#pragma once
// GoWR owner 2026-11-30 ("the arrow still doesnt show in my hand when i take it out of left shoulder and it still doesnt show
// up in the bow when i pull the string, only shows up when i pull the string 90 percent"). Atreus' arrow shown on the
// render's pose copy while the mod holds it in the VR hand / on the drawn string - pure logic shared by fp/drawbody_gowr.cpp
// (ArrowJointsShowSeh) and tools/atreustest.
//
// STATIC (decompile): the game hides its arrow while it does not aim - goWeaponBehavior FUN_140b5d400 / FUN_140b5f930 (the
// weapon definition's +0xd4 "hide when stowed") -> SetJointVis FUN_140602140(the arrow's skeleton, joint 0, off, bit 0x01).
// A joint's flag byte (skeleton +0x98): 0x01 its own "shown", 0x02 inherited (FUN_140656190: set when its parent's byte holds
// all of 0x23 - the root always), 0x20 set up. The render's pose copy FUN_140542920 copies the bytes (inst[4]) and every
// sub-mesh's draw submission FUN_140489570 returns at once unless its visibility joint's copied byte holds 0x23
// (FUN_1405428f0) - the owner's 30 Nov log: 859 of 859 submissions "returned early" except exactly the aiming frames. The
// game's pose update FUN_140601570 skips hidden joints, so the copy's joints 1 .. 14 are stale while it is hidden.
// Arrow00 (r_atreus00.wad, 15 joints): the root (the nock) -> zeroJoint 1, SynchJoint 2, 3, arrow00_stream 4 (the arrow
// kind shown by default), 5 / 6 (other kinds, rig flag 0x08: hidden); zeroJoint -> JOPelvis1 7 / linkJoint 8, JOPelvis1 ->
// JORigScale1 9 -> 10 .. 14 (the head joint 11 at z -0.386, the tip 12 at -0.651); the sub-meshes (MG_arrow00_0) on the
// visibility joints 6 6 5 5 4 4 3, skinned to 9 (the fletching) / 12 (the shaft, in its tip joint's space).
#include "../core/vec3.h"
#include <cstdint>

namespace gowvr::fp::arrowshow {

constexpr int kJoints = 15;
constexpr int kKind[3] = {4, 5, 6};  // arrow00_stream and the two other arrow kinds
// the rig file's bind (identity frames): z of joints 0 .. 14; joint 3 at (0.0287 0 0.0846)
constexpr float kBindZ[kJoints] = {0.f, -0.011f, 0.f, 0.0846f, 0.f, 0.f, 0.f, -0.011f, -0.011f, -0.011f, -0.011f,
                                   -0.386f, -0.6509f, -0.011f, -0.011f};
inline Mat4 BindJoint(int j) {
    Mat4 b = Identity();
    SetPos(b, j == 3 ? V3{0.0287f, 0.f, 0.0846f} : V3{0.f, 0.f, j >= 0 && j < kJoints ? kBindZ[j] : 0.f});
    return b;
}
inline bool Shown(uint8_t f) { return (f & 0x23) == 0x23; }
// FUN_140656190 over the whole arrow (its parents come first: index order); a parent at or after its joint (not this rig's
// table) leaves the joint hidden
inline void Derive(uint8_t* fl, const int16_t* parent, int n) {
    for (int j = 0; j < n; ++j) {
        const int p = parent[j];
        bool inh;
        if (p < 0) inh = true;
        else if (p >= j) inh = false;
        else inh = Shown(fl[p]);
        fl[j] = inh ? (uint8_t)(fl[j] | 0x02) : (uint8_t)(fl[j] & ~0x02);
    }
}
struct Res {
    bool wasShown = false;    // the game had the arrow shown (its root)
    bool kindForced = false;  // no arrow kind was shown: arrow00_stream forced
    uint8_t root = 0;         // the root's byte as the game had it
};
// the arrow's bytes of the COPY (fl, n = kJoints) made shown: its root's own + set-up bits, the inherited bits derived anew;
// arrow00_stream if no kind shows. The other joints' own bits stay the game's (a kind it hides stays hidden)
inline Res Show(uint8_t* fl, const int16_t* parent, int n) {
    Res r;
    if (n != kJoints) return r;
    r.root = fl[0];
    r.wasShown = Shown(fl[0]);
    fl[0] |= 0x21;
    Derive(fl, parent, n);
    if (!Shown(fl[kKind[0]]) && !Shown(fl[kKind[1]]) && !Shown(fl[kKind[2]])) {
        fl[kKind[0]] |= 0x21;
        Derive(fl, parent, n);
        r.kindForced = true;
    }
    return r;
}
// GoWR owner 2026-11-30 14:00 ("when i shoot from the bow, the arrow gets stuck on the left off me ... make it dissapear the fake
// motion controlled arrow after shooting"): the arrow's bytes of the COPY made hidden as the game hides it - its root's own
// "shown" bit off (SetJointVis(joint 0, off, 0x01)) and the inherited bits derived anew (FUN_140656190): no visibility joint
// of a sub-mesh holds 0x23, every submission returns early. True: the game had it shown
inline bool Hide(uint8_t* fl, const int16_t* parent, int n) {
    if (n != kJoints) return false;
    const bool was = Shown(fl[0]);
    fl[0] &= (uint8_t)~0x01;
    Derive(fl, parent, n);
    return was;
}
// any joint of the copy still shown (a sub-mesh's visibility joint passing FUN_1405428f0's test)
inline bool AnyShown(const uint8_t* fl, int n) {
    for (int j = 0; j < n; ++j)
        if (Shown(fl[j])) return true;
    return false;
}

}  // namespace gowvr::fp::arrowshow
