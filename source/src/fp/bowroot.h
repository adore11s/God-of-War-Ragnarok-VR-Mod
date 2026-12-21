// GoWR owner 2026-11-30 (after playing e2994d98: "make chraged effects appear on motion controlled bow ... you didnt look what
// effects spawn when the bow gets charged with r1 and r2 yk, they are body based rn and not on the bow"; "during the charges,
// its like particles or like magic effects around the bow"): the bow's own place for its effects - shared with
// tools/atreustest (G), which models the game's functions below with these very rules.
//
// STATIC (r_atreus00 move data, every SCR_PlayFX sub-action of the bow's aim / charge / shot moves - tools/re
// bowfx_decode.py): each R1 charge level (BowChargeShotEnter / BowAimIdleCharged / BowAimEnter, conditions on the blackboard
// value AimedFocusValue) and each R2 level (BowChargeShotEnterRunic / BowAimIdleChargedRunic, + RunicCharge) plays, besides
// its arrow-tip effects (Arrow00 joint 12 - drawbody ArrowFxLinkSeh carries those), gobowtrail_sparks on object selector 0x11
// (Atreus' weapon manager +0x6660, FUN_140989fb0: the bow) with joint hash 0; so do both charged shots (53 uses in the wad).
// gobowtrail_sparks (add_atreusshared00: goProtoBowTrail_Sparks) = emitters PEM_emit_Bow_Sparks .. Sparks6 and
// PEM_emit_Bow_Glow .. Glow6 on part_Bow_GlowShape - the particles / magic around the bow while it charges.
//  - SCR_PlayEffect -> FUN_140d04a10 -> FUN_140d05150 -> FUN_140d055c0: payload flags 0x51 (0x10 = follow), joint hash 0 ->
//    FUN_14060f9b0(link, bow, -1): type = ((joint >> 15) & 1) + 2 = 3 - a link to the bow ITSELF;
//  - FUN_14060e870 type 3 -> FUN_14058b850 / FUN_14058b590(bow) = the root joint's animated local (skel +0x90 slot 0) x
//    the rig's root (FUN_140656380) x the bow's world (FUN_1405f2fe0 / df0: its local x ITS OWN link - Atreus' joint 1089,
//    JOBowHolster1_JOLeftWrist1_0) = the bow's root transform, computed fresh on every read;
//  - drawbody LinkFixSeh never touched type 3 (only type 2); the bow's own link IS re-answered (HeroLinkFix ->
//    BowCarrierAnswer: W x G^-1 x D) - but G was read through the joint getter FUN_140601220(skel, 0), which returns the
//    skeleton's root CACHE (FUN_140600930: slot n of skel +0x90, refilled with FUN_14058b590(owner) whenever dirty - by
//    whichever read comes first, so also by the game's own reads while the mod's link fix runs: then it holds the DRAWN
//    root). With G == D the move is W x D^-1 x D = W: nothing moved, and the type-3 read gave the GAME's bow root - the
//    glow / sparks stayed where his animated left hand holds the game's bow (in front of his body, turning with it).
//    Effects on the bow's joints (type 2) read the same cache for both W and G and so stayed right either way.
#pragma once
#include "../core/vec3.h"

namespace gowvr::fp::bowroot {

// BowCarrierAnswer's move: an answer W on the joint the bow hangs on (or its weapon point) carried from the game's bow root
// G onto the drawn bow root D. G must be the game's root transform computed FRESH (FUN_14058b590 with the mod's hooks
// passed through) - never the skeleton's root cache
inline Mat4 Carry(const Mat4& W, const Mat4& G, const Mat4& D) { return Mul(Mul(W, AffineInverse(G)), D); }

// a type-3 link on the bow (an effect played with no joint): its world IS the bow's root transform - on the drawn bow, D
inline Mat4 RootLink(const Mat4& D) { return D; }

}  // namespace gowvr::fp::bowroot
