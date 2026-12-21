#pragma once
// GoWR owner 2026-12-09 evening ("make the hit distance or hit radius bigger for spears cuz it shouldnt be like hit raduis like
// axe, spear is longer"): the hit re-test along the drawn weapon (GoW 2018 D-153 / D-185 - combat_gowr hk_VolTest lays the
// attack volume's spheres along the drawn weapon's segment, radius hit_radius 1.0 m for every weapon). STATIC (r_heroa00.wad
// KratosSpear00, tools/re/boomoves_gowr.py): the held spear's point runs along its -Z - hitSurfaceJoint (joint 4) at 1.556 m
// from the grip, the model's point to 1.715 m; D-153's segment head (the farthest joint within 1.5 m) was joint 39 at 1.426 m.
// Now the spear (and the Blade of Olympus, 2.401 m) take their head by name - the joint hashed kHitSurfaceHash ("hitSurfaceJoint",
// the game's own hit surface point).
//
// GoWR owner 2026-12-09 night ("make spear and blade of olympus have range of up to 2.5 meters, dont do hit radius only at the
// top (or atleast thats what it feels like rn), it should be the whole radius"). The owner's logs: Kratos' attack volumes carry
// 1, 4, 10 or 12 spheres ("combat: Kratos' attack volume ...: N spheres"), and D-153's layout puts sphere k of K at k / (K - 1)
// of the segment - with K = 1 at k / 0 -> the HEAD only: one ball at the top of the weapon. The spear's 1.3 m spheres reached
// 2.86 m from the grip, the sword's 1.0 m ones 3.40 m.
// Now (CapsuleLayout) the spear and the sword are a CAPSULE round the whole weapon, whatever the volume's sphere count: sphere k
// of K at the middle of its K-th of the segment (grip -> hitSurfaceJoint), each the smallest ball holding its piece of the
// capsule of radius rc = max(reach - L, kCapsuleMinRadius): r = sqrt(rc^2 + (L / 2K)^2). Every point within rc of the weapon,
// grip to head, is inside a sphere, and no sphere reaches farther than L + rc = reach from the grip (L - L / 2K + r <=
// L + rc). reach = gowrvr.ini spear_hit_reach / boo_hit_reach (2.5 m): the spear rc 0.94 m round its whole length (L 1.556),
// the sword rc 0.10 m round its 2.40 m blade (its own length is the reach). Pure, shared with tools/bootest.
#include "boorules.h"
#include <cmath>
#include <cstdint>

namespace gowvr::fp::hitreach {

constexpr uint64_t kHitSurfaceHash = 0xb501ce129e0e9d56ull;  // the rig files' hash of "hitSurfaceJoint"
constexpr uint64_t kSpearRoot = 0x452decab7e3b6d57ull;       // KratosSpear00 (the held spear)
constexpr int kSpearJoints = 130;
constexpr float kSpearReach = 2.5f;          // gowrvr.ini spear_hit_reach: the farthest hit from the grip (m)
constexpr float kBooReach = 2.5f;            // gowrvr.ini boo_hit_reach
constexpr float kCapsuleMinRadius = 0.10f;   // the capsule's least radius round the weapon (2018 D-231's hit_radius_fist)

inline bool IsSpearSkeleton(int joints, uint64_t rootHash) { return joints == kSpearJoints && rootHash == kSpearRoot; }
// the weapons whose hit segment ends at their hitSurfaceJoint (found by its hash), not at D-153's farthest joint within 1.5 m
inline bool TipByName(int joints, uint64_t rootHash) {
    return IsSpearSkeleton(joints, rootHash) || boo::IsBooSkeleton(joints, rootHash);
}
// the weapons hit as a capsule round their whole length (combat_gowr CurrentWeapon: 3 the spear, 4 the Blade of Olympus)
inline bool CapsuleWeapon(int weapon) { return weapon == 3 || weapon == boo::kWeapon; }

// the capsule's radius round a weapon of length L (grip -> head) whose hits reach `reach` from the grip
inline float CapsuleRadius(float L, float reach) {
    if (!std::isfinite(L) || !std::isfinite(reach)) return kCapsuleMinRadius;
    return std::fmax(reach - L, kCapsuleMinRadius);
}
// sphere k of K along the segment: *t its place (0 the grip .. 1 the head), *r its radius; false on bad input
inline bool CapsuleSphere(int k, int K, float L, float reach, float* t, float* r) {
    if (K < 1 || k < 0 || k >= K || !(L > 0.f) || !std::isfinite(L)) return false;
    const float rc = CapsuleRadius(L, reach), h = 0.5f * L / (float)K;
    *t = ((float)k + 0.5f) / (float)K;
    *r = std::sqrt(rc * rc + h * h);
    return true;
}
// the farthest point of the K spheres from the grip (the last one's centre + its radius)
inline float CapsuleReach(int K, float L, float reach) {
    float t = 0.f, r = 0.f;
    return CapsuleSphere(K - 1, K, L, reach, &t, &r) ? t * L + r : 0.f;
}

}  // namespace gowvr::fp::hitreach
