#pragma once
// GoWR owner 2026-11-30 23:00 ("the sky image on bow when aiming isnt fixed, you wrote its fixed in port status"): which
// objects that hang on no joint of the player are CARRIED by a hand (drawn with the VR hand). Pure rules, shared by
// fp/drawbody_gowr.cpp CarryJoint and the offline test tools/handcarrytest.
//
// What it was (his logs): "drawbody: carried item 'WAD_Jot_Iron075_Lighting' (held still at the hand, 1 joints) in the right
// hand - 0.2x m from the game wrist, drawn with the VR hand", 184 times in 85 logs, always while aiming - and nothing else was
// ever carried. That package's one model is MDL_skylafternoon, the level's SKY: a dome of radius 223 m whose object's origin
// is the camera. In his aim clips (attBowAimIdle, BowAimIdleCharged) the eyes are 0.25 m from the drawing (right) wrist - and
// 0.44 .. 0.55 m from the other -, inside hand_carry_item_dist (0.30 m): the sky stood still at the hand for 30 frames, had
// one joint, and was turned and moved with the VR hand - "the sky image on the bow when aiming". (The 22:40 round's diagnosis,
// the bow's distortion particles, was wrong: its mute never fired in 72 shots.)
//
// The rules: an object within the carry distance of a game wrist at full size is carried
//  - when the game names it a weapon (kind > 0) and its model is not larger than kMaxWeapon: the game's hand weapons have
//    radii 0.20 (knife) .. 1.37 m (Blade of Olympus); tools/handcarrytest/models.txt has them;
//  - unnamed: when it stayed at one place on that wrist for kStill frames, has few joints, its size is KNOWN and not larger
//    than kMaxItem, and it is not of a lighting package (the skies: 37 of the game's 38 sky models have a radius of 202 ..
//    3612 m, the one small one is a 1.6 m effect of van075_lights).
// The size = the model record's bounding radius (render component +0x170 -> +0x20: the sphere the game culls with,
// FUN_1403cf810), metres.
#include <cctype>
#include <cstring>

namespace gowvr::fp::handcarry {

constexpr float kMaxWeapon = 2.0f;
constexpr float kMaxItem = 1.0f;
constexpr int kStill = 30;
constexpr int kMaxJoints = 64;

inline bool HasI(const char* s, const char* sub) {
    for (; s && *s; ++s) {
        int i = 0;
        while (sub[i] && s[i] && tolower((unsigned char)s[i]) == sub[i]) ++i;
        if (!sub[i]) return true;
    }
    return false;
}
// a level's lighting package (sky, sun, god rays): WAD_Jot_Iron075_Lighting, WAD_Van075_Lights ...
inline bool IsLightingPackage(const char* name) { return HasI(name, "_lighting") || HasI(name, "_lights") || HasI(name, "sky"); }

enum Verdict : int {
    kNo = 0,          // not at rest there, too many joints
    kWeapon = 1,      // carried: a weapon by its name
    kHeldStill = 2,   // carried: an unnamed small item held still at the hand
    kTooBig = -1,     // refused: larger than a hand item (logged once)
    kNoSize = -2,     // refused: unnamed and its size is not known
    kLighting = -3    // refused: of a lighting package
};
inline const char* VerdictName(int v) {
    switch (v) {
    case kWeapon: return "a weapon";
    case kHeldStill: return "held still at the hand";
    case kTooBig: return "NOT carried: larger than anything a hand holds";
    case kNoSize: return "NOT carried: its size is not known";
    case kLighting: return "NOT carried: a level's sky / lights";
    default: return "not carried";
    }
}
// kind: a weapon by its name (1 axe, 2 shield, 3 another; 0 none), joints: its skeleton's, stable: frames at one place on the
// wrist, radius: its model's bounding radius (m; < 0 not known), name: its package
inline int Judge(int kind, int joints, int stable, float radius, const char* name) {
    if (kind > 0) return radius > kMaxWeapon ? kTooBig : kWeapon;
    if (stable < kStill || joints <= 0 || joints > kMaxJoints) return kNo;
    if (IsLightingPackage(name)) return kLighting;
    if (radius < 0.f) return kNoSize;
    return radius > kMaxItem ? kTooBig : kHeldStill;
}

}  // namespace gowvr::fp::handcarry
