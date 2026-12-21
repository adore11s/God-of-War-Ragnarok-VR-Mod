#pragma once
// GoWR owner 2026-11-30 ("decompile how atreus blocking works (holding L1) cuz rn the 'magic force' shield isnt tracked based
// off his left hand motion controlled, and theres also two parts of that shield magic force and they both like are orineted
// wrong so maybe do some visualisations for this as well to make sure its good"). Atreus' block shield in first person,
// pure math shared by fp/drawbody_gowr.cpp (Correct: the shield's mesh; LinkFixSeh: the effects hung on the shield objects'
// joints) and tools/atreustest (the same code on the game's data; pictures: tools/re/atreusshield_gowr.py).
//
// STATIC (exec/dc/pc_le/wad_r_atreus00.dcb 0x1cd440 .., the block's SCR_ nodes; r_atreus00.wad rigs / meshes):
//  - SCR_PlayFX goatreus_shield on zeroJoint (Atreus00 2), scale 1.25, at (0.19, 1.0, -0.65) - the disc (its own object:
//    3 joints, root hash 87676f167488df45; its mesh's rim in its XY plane, radius 0.634 (x 1.25 = 0.79 m), the dome bulging to
//    its -Z: the character's forward); goatreus_shield_idle_wisps on joint 73 (= zeroJoint), the same place; the parry at z
//    -0.75 (and -1.25, scale 0.35), the break / the end scale 0.5, one at y 0.85 (crouched) - all in front of his chest;
//  - goatreus_shield_magicarm on Atreus00 1116 and _magichand on 1112: frames on his RIGHT lower arm / wrist (bind
//    (0.352 1.121 0.045) / (0.465 1.031 -0.144), the mirror images of JOLeftLowerArm1 266 / JOLeftWrist1 358);
//  - the game's block idle (201 frames of its clip, decoded offline): the disc rigid on the game's LEFT wrist (its centre
//    (-0.043 0.0695 0.0372) +- 1 cm in wrist axes, its outward normal (-0.118 0.8275 0.549)).
// In first person the disc mesh was carried with the drawn body's turn (Correct: its joint, zeroJoint), the effects hung on
// the shield objects' own joints stayed at the game's facing (a skinned owner's link reads were left the game's), and the
// rings stayed on the game's right arm - none of it on the motion-controlled left hand. Now (only while the left arm is on
// the controller at full weight; else every part is the game's place x the drawn body, mesh and effects together):
//  - the shield parts (disc, wisps, parry, break, end): carried from the GAME's shield frame (the disc's SCR place on the
//    joint they hang on) onto a shield frame on the DRAWN left hand - their own offsets from the disc (the parry 0.1 m
//    further out ...) and their scale kept. The drawn frame: the outward normal along the hand (wrist +Y) tilted toward the
//    thumb (shield_tilt deg; the wrist's -Z is the thumb's side), the disc's centre shield_fwd m out along it, its up as
//    near the world's up as the normal allows. (The game's own relation to the wrist would face the disc ~55 deg down with
//    a controller pointing forward: the block animation holds the wrist bent - so the hand's own direction instead);
//  - the rings: their place on the game's right-arm frame mirrored onto the drawn left lower arm / wrist (Atreus' right and
//    left frames are mirror images with X turned round - bowrules::MirrorWrist).
#include "../core/vec3.h"
#include "bowrules.h"
#include <cmath>
#include <cstdint>

namespace gowvr::fp::atreusshield {

constexpr uint64_t kDisc = 0x87676f167488df45ull, kParry = 0x399347caf79339ccull, kBreak = 0x03cd833fc930437full,
                   kEnd = 0xaa24b803c323da68ull, kWisps = 0xe7d12cc6cb4555ffull, kArmRing = 0x0a23d007cff45d08ull,
                   kHandRing = 0x9b065938dc21afeeull;
constexpr uint64_t kRightArmFrame = 0x9fb84d1f57205e4full;    // Atreus00 1116 (under JORightLowerArm1)
constexpr uint64_t kRightWristFrame = 0x6ebe1a794e6e85e4ull;  // Atreus00 1112 (under JORightWrist1)

enum Kind : int { kNone = 0, kShieldPart = 1, kRing = 2 };
inline int KindOf(uint64_t rootHash) {
    switch (rootHash) {
    case kDisc: case kParry: case kBreak: case kEnd: case kWisps: return kShieldPart;
    case kArmRing: case kHandRing: return kRing;
    default: return kNone;
    }
}

struct Params {
    float tiltDeg = 15.f;                // the outward normal: the hand's direction turned this far toward the thumb
    float fwd = 0.08f;                   // the disc's centre this far out along it from the wrist joint (m)
    V3 base{0.19f, 1.0f, -0.65f};        // the disc's SCR place on its joint (the game's shield frame)
};

// the shield frame on the drawn left wrist (world, unit scale): rows X Y Z, its -Z the outward normal
inline Mat4 ShieldFrame(const Mat4& wristW, const Params& p) {
    const V3 y = Norm(Row(wristW, 1), V3{0, 0, -1}), z = Norm(Row(wristW, 2), V3{1, 0, 0});
    const float t = p.tiltDeg * 0.0174533f;
    const V3 n = Norm(y * cosf(t) + z * -sinf(t), y);  // (the thumb is the wrist's -Z side)
    const V3 Z = n * -1.f;
    V3 up = V3{0, 1, 0} - n * Dot(V3{0, 1, 0}, n);
    if (Len(up) < 0.2f) up = z * -1.f - n * Dot(z * -1.f, n);  // (the normal straight up / down: the thumb's side is up)
    const V3 Y = Norm(up, V3{0, 1, 0});
    const V3 X = Cross(Y, Z);
    Mat4 m = Identity();
    SetRow(m, 0, X);
    SetRow(m, 1, Y);
    SetRow(m, 2, Z);
    SetPos(m, Pos(wristW) + n * p.fwd);
    return m;
}
// the game's shield frame: the disc's SCR place on the joint it hangs on (unit scale)
inline Mat4 GameFrame(const Mat4& joint, const Params& p) {
    Mat4 t = Identity();
    SetPos(t, p.base);
    return Mul(t, Unscaled(joint));
}
// a shield part's drawn place: its game place G carried from the game's shield frame onto the drawn one
inline Mat4 PlacePart(const Mat4& G, const Mat4& jointGame, const Mat4& wristDrawn, const Params& p) {
    return Mul(G, Mul(AffineInverse(GameFrame(jointGame, p)), ShieldFrame(wristDrawn, p)));
}
// a ring's drawn place: its place G on the game's right-arm frame, mirrored onto the drawn left one
inline Mat4 PlaceRing(const Mat4& G, const Mat4& rightGame, const Mat4& leftDrawn) {
    return Mul(bowrules::MirrorWrist(Mul(G, AffineInverse(Unscaled(rightGame)))), Unscaled(leftDrawn));
}

// GoWR owner 2026-11-30 12:41 ("fire / magic shaders coming out of Atreus" while he blocks - hide the block's magic in first
// person, keep the disc). STATIC (the 2026-11-30 decompile): SCR_PlayFX -> SCR_PlayEffect FUN_140d07980 (and the other two
// spawn helpers FUN_140d046f0 / FUN_140d047d0) -> FUN_140d04a10 -> the spawner FUN_140d05150(handle, ...): handle[0] = the
// effect record (the SCR node's data: the file record + 0x20 - its flags o+0x94 are the runtime +0x74 the code tests), whose
// +0x28 is the prototype's NAME HASH (the file's o+0x48), handle[1] the owner. The spawner's first step looks the prototype
// up (FUN_140d04b90) and returns at once - nothing spawned, handle[2] left 0 - when there is none: the game's own "effect
// missing" path, after which FUN_140d04880 still runs the owner's side of the record (its creature items) and skips the
// object's. A record with flag 4 (+0x74) is sent to the creature's listeners instead (message 0x21 on its +0x66d8 list) and
// never reaches the spawner - one of the four parry records (wad_r_atreus00.dcb 0x1d6c70) is such.
// The block's prototype names (r_atreus00 SCR_PlayFX nodes; each hashed with the game's own name hash - NameHash below,
// FUN_140d05150's "SCR_LeaveEffectMonitor" loop - equals the record's): hidden = every one but the disc.
constexpr uint64_t kFxDisc = 0x9a1b069c3aa20844ull;  // goatreus_shield - the disc itself: kept
constexpr int kFxHiddenCount = 6;
constexpr uint64_t kFxHidden[kFxHiddenCount] = {0x4eb50bc122eda16bull, 0x1eb64089bbf98e4bull, 0xf4674cdde70c12bdull,
                                                0x40b39dd68c270573ull, 0x435fc8e6e6942d50ull, 0xc6132b6fc4d0c1d9ull};
constexpr const char* kFxHiddenName[kFxHiddenCount] = {"goatreus_shield_idle_wisps", "goatreus_shield_magicarm",
                                                       "goatreus_shield_magichand", "goatreus_shield_parry",
                                                       "goatreus_shield_break", "goatreus_shield_end"};
// the game's name hash: a .. z upper-cased, h = (c + h) * 0x401, h ^= h >> 6
inline uint64_t NameHash(const char* s) {
    uint64_t h = 0;
    for (; *s; ++s) {
        uint64_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c -= 0x20;
        h = (c + h) * 0x401ull;
        h ^= h >> 6;
    }
    return h;
}
// which hidden block effect a prototype name hash is (0 .. 5), -1 none (the disc, anything else)
inline int HiddenFx(uint64_t nameHash) {
    for (int i = 0; i < kFxHiddenCount; ++i)
        if (kFxHidden[i] == nameHash) return i;
    return -1;
}

}  // namespace gowvr::fp::atreusshield
