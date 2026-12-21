#pragma once
// GoWR owner 2026-11-29 02:08 session ("the blades are pretty good but when doing light attacks the blade gets out of my
// head ... the chains ... need to show on the bottom part its two end chain and both chain are wrongly positioned rn"):
// the Blades' bind places FROM THE RIG FILE (r_heroa00.wad: HeroA00, explosive00 - tools/re/rigcheck_gowr.py load_rig;
// generated 2026-11-29 by the session's genbinds.py, values copied exactly). The skeleton's runtime inverse binds are wrong
// for these unskinned joints (the owner's log: "the right Blade's grip learned ... 0.109 m from the wrist, 137.8 cm /
// 65 deg from the bind place" - the runtime table, not the grip, was off; the same as Atreus' bow holsters, bowrules.h).
// The rig's hand attach is the game's own idle hold: the owner's learned grips (gowrvr.ini grip_blade_r_* / _l_*: rows
// -1 / -1 / 1, 0.0316 0.1043 0.0060) are these within 0.3 mm.
// Row-vector frames relative to the joint named (world = rel x wrist), [0 left, 1 right]; rows 0..2 the axes, row 3 the
// position (m).
#include "../core/vec3.h"

namespace gowvr::fp::bladebinds {

// the hand attach (JOLeft / RightBladeHolster1_JO*Wrist1_0, 1166 / 1212) relative to its wrist, [0 left, 1 right]
constexpr float kAttachRel[2][4][3] = {
    {{-1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {-0.03141369f, 0.1045735f, 0.005755429f}},
    {{-1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.03141369f, 0.1045735f, 0.005755429f}}};
// the thumb pivot (Left / RightBladeThumbPivot1, 1174 / 1220 - the rope's start) relative to its wrist
constexpr float kThumbRel[2][4][3] = {
    {{-1.0f, 6.278329e-07f, 0.0f}, {-6.278329e-07f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {-0.0251026f, 0.09810235f, -0.04045607f}},
    {{-1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.02510267f, 0.09810235f, -0.04045607f}}};
// the 10 chain joints (JOchainJoint<Side>1 .. 10, hand end first) relative to the wrist, in the bind pose
constexpr float kChainRel[2][10][4][3] = {
    {{{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.01790652f, 0.09815071f, -0.04328112f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.01837211f, 0.09837214f, -0.04598615f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.01960645f, 0.09895907f, -0.04398896f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.02138014f, 0.09980242f, -0.03590137f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.02349462f, 0.1008078f, -0.02396335f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.02572321f, 0.1018675f, -0.01073743f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.02783778f, 0.102873f, 0.001200618f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.02961144f, 0.1037163f, 0.009288254f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.03084581f, 0.1043032f, 0.0112854f}},
     {{-0.5567441f, -0.4701488f, -0.6848329f}, {0.773688f, -0.5935995f, -0.2214643f}, {-0.3023953f, -0.653146f, 0.6942315f}, {-0.03131131f, 0.1045246f, 0.008580359f}}},
    {{{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.01790656f, 0.09815079f, -0.04328117f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.01837207f, 0.09837215f, -0.04598622f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.01960644f, 0.09895904f, -0.04398904f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.02138005f, 0.09980244f, -0.0359014f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.02349463f, 0.1008079f, -0.0239634f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.02572323f, 0.1018676f, -0.01073745f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.02783778f, 0.102873f, 0.001200592f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.02961144f, 0.1037164f, 0.009288217f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.0308458f, 0.1043033f, 0.01128538f}},
     {{-0.5567505f, 0.4701455f, 0.68483f}, {-0.7736831f, -0.5936045f, -0.2214682f}, {0.3023959f, -0.6531439f, 0.6942332f}, {0.03131131f, 0.1045247f, 0.008580331f}}}};
// the Blade (explosive00, 74 joints): joint 44 = the pommel ring the rope's end is pinned to, 43 = the tip (the hit cast)
constexpr float kBladePommel[3] = {0.0003660537f, -0.003095439f, 0.09787825f};
constexpr float kBladeTip[3] = {-8.690819e-09f, -0.00274946f, -0.5488584f};
// GoWR 2026-11-29 (owner: "make sure that both ends of the chain go trough the bottom of the blade"): the joint the Blade
// you SEE rides - MESH_explosive00_0's blade records are skinned to 12 / 15, its handles and pommels (rigid records, one
// per Blades handle) ride with them - its bind frame is the root's (identity), so kBladePommel / kBladeTip are relative to
// it too. Every pommel of the model has its ring's hole on kBladePommel (tools/re/bladeschainends_gowr.py: a line through
// it along the Blade's X meets no triangle of any of the 8 handle records, the hole 5 .. 9 mm round)
constexpr int kBladeMeshJoint = 12;

// the joints these belong to (HeroA00): hand attach 1166 / 1212, thumb pivot 1174 / 1220, chain 98 .. 107 / 88 .. 97;
// the Blade's pommel / tip in explosive00's root frame (the Blade mesh is skinned to explosive00 joints 12 / 15 - the
// blade, under JOPelvis1 - not to joint 13 "PhysicsObject", the parent of 43 / 44 / 45: a physics helper)
inline Mat4 RelOf(const float r[4][3]) {
    Mat4 m = Identity();
    for (int i = 0; i < 4; ++i)
        for (int c = 0; c < 3; ++c) m.m[i][c] = r[i][c];
    return m;
}
inline Mat4 AttachRel(int s) { return RelOf(kAttachRel[s & 1]); }
inline Mat4 ThumbRel(int s) { return RelOf(kThumbRel[s & 1]); }
inline Mat4 ChainRel(int s, int k) { return RelOf(kChainRel[s & 1][k < 0 ? 0 : k > 9 ? 9 : k]); }
inline V3 Pommel() { return V3{kBladePommel[0], kBladePommel[1], kBladePommel[2]}; }
inline V3 Tip() { return V3{kBladeTip[0], kBladeTip[1], kBladeTip[2]}; }

}  // namespace gowvr::fp::bladebinds
