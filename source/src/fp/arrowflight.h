#pragma once
// GoWR owner 2026-11-30 12:41, PORT_STATUS handoff item (5): the shot arrow does not fly where the game sends it (its effects
// do) - the owner's earlier rule (fp/bowrules.h): the shot's trajectory is the game's. And 14:00: "when i shoot from the bow,
// the arrow gets stuck on the left off me ... i think there are two copies of the arrow cuz i seen the left one and the one i
// shot at the ground where i was aiming ... make it dissapear the fake motion controlled arrow after shooting". Which of
// Atreus' Arrow00 objects the mod may touch, and when the one it draws is hidden - pure logic shared by fp/drawbody_gowr.cpp
// (ArrowWatch / Correct / ArrowVisApply / ItemCopy) and tools/atreustest.
//
// The owner's 13:57 log (`fp: shot diag` lines, the arrow objects' lines) settles what the 12:50 handoff could not:
//  - the SHOT is an Arrow00 of its own that hangs on no joint of his (attachment::ThrowModeProjectile; 000001D7AB6CE430: "NOT
//    on him, joint -1", parked ~204 m away until it is shot) - free;
//  - the arrow the mod draws in the VR hand / on the drawn string is the GAME's arrow on his holsters (000001D7AB6CE210: the
//    quiver 91, the left-wrist arrow holster 1091 - the game's bow hand: its nocked arrow -, the right one 1109). It never flies:
//    ~1.2 s after each shot the game's own re-nock carries it from the quiver to the hand ("0.30 .. 0.38 m from joint 91"), and
//    in the game's aim it lies on 1091. The 13:44 rule took that carry for a shot and left it where the game's animation has
//    it; the older rules put it back in the quiver or carried it with the drawn LEFT hand (1091 is under the left wrist) - the
//    "fake" arrow left in the owner's left hand after a shot.
// Now: a free arrow is the game's (never carried by a hand it passes); an arrow on his joint is the mod's, near its joint or
// not; the one the mod draws, while the VR hands hold no arrow, stays only where it rests in the quiver (on the quiver joint,
// within kHeldMax of it) - anywhere else it is hidden on the drawn copy (fp/arrowshow.h Hide).
namespace gowvr::fp::arrowflight {

constexpr float kHeldMax = 0.30f;  // m: the arrow's root from its link joint's game world

enum Decision : int {
    kHeld = 0,        // on its joint
    kAway = 1,        // on his joint, away from it - the game carrying it (its re-nock), not a shot
    kFree = 2,        // on no joint of his - the game's (the shot, an arrow stuck somewhere), never carried by a hand
    kUnknown = 3      // on his joint, the joint's place not known (no hero copy yet)
};
// linked: the object hangs on one of the player's joints; off: its root (the game's world) to that joint's game world (m),
// < 0 not known
inline int Decide(bool linked, float off) {
    if (!linked) return kFree;
    if (!(off >= 0.f)) return kUnknown;
    return off > kHeldMax ? kAway : kHeld;
}
// the mod may track / place / carry it: every arrow on his joints
inline bool Mods(int d) { return d != kFree; }
inline const char* Name(int d) {
    static const char* k[4] = {"HELD on its joint", "on his joint but AWAY from it (the game carrying it)",
                               "free (on no joint of his) - the game's", "on a joint whose place is not known yet"};
    return d >= 0 && d < 4 ? k[d] : "?";
}
// the arrow the mod draws, the VR hands holding NO arrow (no arrow in the hand / on the string - after a shot, before the next
// is taken): true = hide it on the drawn copy; false = leave it where the game rests it (in the quiver)
inline bool HideWhenEmpty(int joint, int quiverJoint, int decision) {
    return !(quiverJoint > 0 && joint == quiverJoint && decision != kAway);
}

}  // namespace gowvr::fp::arrowflight
