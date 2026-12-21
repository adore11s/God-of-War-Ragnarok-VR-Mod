#pragma once
// GoWR owner 2026-11-30 ("make climbing with or like rippling with blades no motion controls, its the animation where you
// just press O on psvr2 controller to travarse high"): the Blades' grapple and rappel moves. Owner log 2026-11-28 17:16, 12
// grapples: navChainGrappleRunEnter / navChainGrappleAir (#navChainGrappleRunThrowLayer) -> navChainGrappleWallStop ->
// chainGrappleExit; navRappelGroundShortEnter, navRappel_Detach120L - all "hands , body follows the head, gestures" (no
// rule). Shared by combat_gowr ClassifyContext (the climbing rule, GoW 2018 D-097) and tools/fixtest. Pure; lower case in.
#include <cstring>

namespace gowvr::fp {

inline bool BladesTraverseMove(const char* prim, const char* anim) {
    auto starts = [](const char* s, const char* k) { return s && strncmp(s, k, strlen(k)) == 0; };
    // an attack out of a grapple is an attack; attacks with "grapple" in their names (attBowGrappleShot, attAirGrapple ...)
    // and Kratos' combat follow-ups (csChain*) are not a grapple up a wall
    if (starts(prim, "att") || starts(prim, "def") || starts(anim, "att") || starts(anim, "def")) return false;
    auto one = [&](const char* s) {
        return s && !starts(s, "cs") && (strstr(s, "chaingrapple") || strstr(s, "rappel"));
    };
    return one(prim) || one(anim);
}

// GoWR owner 2026-12-07 ("make sure that pressing "X" to jump across a ledge with chains animation is not motion controlled
// during that animation"): the gap jumps the game starts on ✕ / A at a TraverseLink GapJump (STATIC r_heroa00.as /
// wad_r_heroa.dcb: navBrutalRunGapJump6m / ..6mUp1m, navRunGapJump6m / ..Up1m, navIdleGapJump6m / ..Up1m / ..Land, the
// *_Playable copies Atreus plays; Kratos' moves name the Blades - their chain catches the far ledge) and Atreus' ledge
// grapple across (navLedgeGrapple, ..WallStop, ..Exit / ..ExitLeft / Right; the owner's 2026-12-01 00:41 log: "hands, body
// follows the head" - the arms were on the controllers). Pure; lower case in
// GoWR owner 2026-12-09 (the same request again; "maybe it is already"): the 12-07 names were the plain 6 m gap jumps - the
// Blades' chain is in other moves. STATIC (wad_r_heroa.dcb: these records carry a flag in +0x0c that the move scan skipped;
// tools/re/chainjump_gowr.py): the gap SWING - navGapSwingRunStart -> navGapSwingJump / navGapSwing_To_Strider /
// navGapLaunchFall, started by the level's traversal link (no branch leads to them) - and the climbing walls' chain jumps
// - navStriderJump_L / _R / _Low / _High / 2Hand_* -> navStrider_To_Strider (_Low / _High), navStriderGapSwing_To_Ground /
// _To_Strider, navStriderHangBreachWall, the wall's chain entries navStriderEnter / FromRun / FromAbove /
// navStriderEnterToIdleImpact2f, the wall's chain grapples navStrider_To_GrappleYankExit03 / _To_WallGrapple: their timelines post the Blades' chain sounds (SND_wpn_blade_grapple_throw / _impact /
// _pullback / _retract, SND_WPN_Blades_Blade_ChaosScorpionToss_Throw, SND_WPN_Blades_Chain_Whsh_Unfurl_L), the 6 m gap
// jumps only SND_FOLY_Kratos_Jump. All of them: both hands from the animation, no swings / attacks. The wall's idle and
// its climbing (navStriderIdle, navStriderToCrackClimb*) are not jumps: unchanged
inline bool ChainJumpMove(const char* prim, const char* anim) {
    auto starts = [](const char* s, const char* k) { return s && strncmp(s, k, strlen(k)) == 0; };
    if (starts(prim, "att") || starts(prim, "def") || starts(anim, "att") || starts(anim, "def")) return false;
    auto one = [&](const char* s) {
        return s && (strstr(s, "gapjump") || strstr(s, "ledgegrapple") || strstr(s, "gapswing") || strstr(s, "gaplaunch") ||
                     strstr(s, "striderjump") || strstr(s, "strider_to_strider") || strstr(s, "striderenter") ||
                     strstr(s, "striderhangbreachwall") || strstr(s, "strider_to_grapple") || strstr(s, "strider_to_wallgrapple"));
    };
    return one(prim) || one(anim);
}

// GoWR owner 2026-12-09 ("theres an animation where kratos is hopping on spears that he threw himself while normally being in
// gameplay, please make that animation have no motion controls but keep f1"): the spears thrown into a wall that Kratos swings
// on and jumps between. STATIC (wad_r_heroa.dcb / r_heroa00.wad, the same set in Atreus' wad_r_atreus00.dcb): navSpearJumpSwing
// (its branches: the land navLandRunStart, the fall DeathF01 / DeathReSpawn_Right, the blade-launch warps on R1 / R2),
// navSpearJumpPullUpToLedge (Jump), navSpearJumpToCrackClimbJump, SpearJump_TransTo_CrackClimb, navSpearPullUpToMantle,
// navSpearSwingCrackClimb, navSpearSwingLedge, navDownLedgeToSpearSwing, navClimbWallExitHODJumpBackToSpearSwing. Before: the
// swing / ledge moves were a traversal jump (no attacks, the ARMS ON THE CONTROLLERS), the crack climb / pull-up the climbing
// rule. Now all of them as the chain jumps: F1, both hands from the animation, the body on the game's facing, no swings /
// attacks. Pure; lower case in
inline bool SpearSwingMove(const char* prim, const char* anim) {
    auto starts = [](const char* s, const char* k) { return s && strncmp(s, k, strlen(k)) == 0; };
    if (starts(prim, "att") || starts(prim, "def") || starts(anim, "att") || starts(anim, "def")) return false;
    auto one = [&](const char* s) { return s && (strstr(s, "spearjump") || strstr(s, "spearswing") || strstr(s, "spearpullup")); };
    return one(prim) || one(anim);
}

// GoWR owner 2026-11-28 / 2026-12-07 / 2026-12-09: the mounts by move name (combat_gowr RideTick) - 1 Angrboda's yak
// (Atreus: navYak*), 2 the wolf sled (navSled* - Atreus' -, Kratos' kratos00_WolfSled_* / navSled* / hitSledWall*), 3 the
// summoned ibex (attSummonIbexRide*, attUltimateIbexEnter), 4 the Kelpie (owner 2026-12-09: "check if riding a horse as
// kratos will act as atreus riding a monster" - it did not: STATIC r_heroa00.as / wad_r_heroa.dcb / wad_r_kelpie00.dcb,
// Kratos' Kelpie ride is envKelpieRideStart, envKelpieRideKratosMountEnter (-> envKelpieRideDescend), navKelpieMountLeft /
// Right, navKelpieIdle, envKelpieRideBubbleEnter / Exit, envKelpieRideAscend, envKelpieRideDismount - all env* / nav*
// moves the interaction rule gave to the animation). Any case
inline bool NameHasNoCase(const char* s, const char* k) {
    if (!s) return false;
    for (; *s; ++s) {
        size_t i = 0;
        while (k[i] && s[i] && (s[i] | 0x20) == (k[i] | 0x20)) ++i;
        if (!k[i]) return true;
    }
    return false;
}
inline int RideMountOfName(const char* a) {
    if (!a || !a[0]) return 0;
    if (NameHasNoCase(a, "navyak")) return 1;
    if (NameHasNoCase(a, "navsled") || NameHasNoCase(a, "wolfsled") || NameHasNoCase(a, "hitsledwall")) return 2;
    if (NameHasNoCase(a, "ibexride") || NameHasNoCase(a, "ultimateibex")) return 3;
    if (NameHasNoCase(a, "kelpie")) return 4;
    return 0;
}

}  // namespace gowvr::fp
