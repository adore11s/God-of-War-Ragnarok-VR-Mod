#pragma once
// GoWR owner 2026-12-09 - moves that play as a scene ("F3": the cutscene setting - first person at the eyes with the body
// from the animation when First person (cutscenes) is on, else third person; the controller is the plain pad there: grip =
// R1, trigger = R2), all decoded from the heroes' move data (wad_r_heroa.dcb Kratos, wad_r_atreus00.dcb Atreus, read with
// tools/re/finishers_gowr.py's MoveData; the clip names from r_heroa00.as / r_atreus00.as):
//  - "carrying freyr animation should be f3 and r1/r2 should work as buttons": the ambulance run - envFreyrAmbulanceRunEnter
//    -> navAmbRun (F / L / R), the axe swings attAmbRunKratosAxeSwingL / R (his R1 / R2 there), the hits hitAmbRunKratosLightL /
//    R / hitAmbRunLight, the button prompts envAmbRunQTE01 .. 03 (+ Fail), envAmbRunQTEsFullSequence, envAmbRunQTEsDeath,
//    envAmbRunTransition01 / 02. A hit inside the carry stays the scene (the rule is asked before the hit exception)
//  - "make thor jumping with atreus animations should be f3": Atreus' envThorBuddyJumpDown / DownB / envThorBuddyJumpUp_Motion
//    (no branch leads to them: the level starts them)
//  - "make animation where atreus have to shoot up a wall with bow and an prompt shows up R2 HOLD make that F3 with no motion
//    controls and make R2 work": Atreus' own shooting set that only scripted moves lead into - the Asgard bar brawl's
//    barBrawlGetQuiver and the narrative scene narAsgDominoFalls010 -> attBowAimNewFB -> attBowShootNewFB (R1 0x1e / R2 0x1f)
//    and its held R2 path BowChargeShotEnterRunic_Turret -> BowAimIdleChargedRunic_Turret -> BowAimShot_Turret (the "R2
//    HOLD": the runic charge). Not BowAimUpDown / attBowShootNew: the ordinary shots BowAimShot / BowAimChargedShot /
//    BowAimRunicChargedShot lead there too (none of the owner's Atreus logs played them). His ordinary combat aim (BowAimIdle
//    / BowAimShot / BowChargeShotEnter ...) is not in it
//  - "make picking worlds where to teleport (... kratos is holding rock and moves it with left joystick to choose) make it f3
//    with no motion controls": the realm travel - envFastTravelEnter_int9 -> envFastTravelSelectionBlend (the choice, the left
//    stick) -> envFastTravelExit_int9 / envFastTravelCompanionJoinsParty / FastTravelPushDoorOpen, envFastTravelStepThrough-
//    WarpDoorWithCompanion, envFastTravelWalkForward (_DLC); Atreus' envFastTravelEnter / SelectionBlend / LoopExit / ...
//  - "the animation when you get down (health drops to zero i think) and someone comes to revive you ... make it f3": the
//    Resurrection Stone (r_lang_en 4468: "Press [CompanionActionButton] when downed to allow your companion to RESURRECT the
//    fallen"). Kratos falls with DeathF01 and gets up with DeathReSpawn (its timeline posts SND_UX_Health_Kratos_Death_Save_Rise,
//    _Revived_STNG, the revive roar; Atreus' DeathReSpawn posts _Revived_byAtreus) - both death*, scenes since D-233 - and
//    the crushed death's way back ReSpawnF01 (hitDeathFlattenFront names it) was not: every *respawn* move. fp_gowr AnimTick
//    adds the downed state itself (the hero's health at 0) whatever plays
//  - (owner 2026-12-26) "there is animation where you are in a cable car, and it should be f3 especially since there is a section
//    where you have to press r1 and R2 buttons, and those break when its not f3" - two of them in the game, both decoded
//    (a branch's button = its command through FUN_140b334b0's mask: 0x1d L2, 0x1e R1, 0x1f R2, 0x32 L2 + R2 together):
//    the cable-hauled TRAIN of Svartalfheim (sva_frg100 / 300 / 400): the ride envTrainRide* -> csSvartTrain_Intro -> the fight
//    navSvartTrain_L / R_Idle -> attSvartTrain_* on R1 and R2, hitSvartTrain_* -> the brake navSvartTrain_Derail (R2). Only its
//    cs* parts were scenes (BossScriptName): in between the idle was "walking" - the grip and the trigger were swing gestures,
//    no R1 / R2 - and the view changed at every part. Asked before the hit exception: a hit in the fight stays the scene.
//    The cable FERRY out of the Applecore (sva_aplc800_exit, with Tyr): envCableFerryPull_Slow01 (L2 + R2 together - the only
//    moves in the game that use 0x32) -> envCableFerryEinherjarReact -> _FranticIdle / _Fast01 (O, mashed) -> _Exit.
//    Not envSvartTrainLift* (the derailed train's puzzle beside the track: no branch from or to the ride), nor TrainAlign* /
//    envTrainDetach* (that puzzle's levers)
// Pure (any case in), shared with tools/scenetest.
#include <cstring>

namespace gowvr::fp::scene {

inline bool Has(const char* s, const char* k) {
    if (!s) return false;
    for (; *s; ++s) {
        size_t i = 0;
        while (k[i] && s[i] && (s[i] | 0x20) == (k[i] | 0x20)) ++i;
        if (!k[i]) return true;
    }
    return false;
}
inline bool Starts(const char* s, const char* k) {
    if (!s) return false;
    size_t i = 0;
    while (k[i] && s[i] && (s[i] | 0x20) == (k[i] | 0x20)) ++i;
    return !k[i];
}

enum Kind { kNone = 0, kFreyrCarry, kThorJump, kAtreusTurret, kRealmTravel, kRespawn, kCableFerry, kCableTrain };
inline const char* KindName(int k) {
    switch (k) {
        case kFreyrCarry: return "carrying Freyr (the ambulance run)";
        case kThorJump: return "Thor's jump with Atreus";
        case kAtreusTurret: return "Atreus' level shot (the R2 HOLD)";
        case kRealmTravel: return "the realm travel (choosing the realm)";
        case kRespawn: return "getting up again (respawn / revive)";
        case kCableFerry: return "the cable ferry (hauled along its cable, L2 + R2)";
        case kCableTrain: return "the cable-hauled train (the ride and its R1 / R2 fight)";
        default: return "none";
    }
}
// the scene this move belongs to (0 none); kratos = the player is Kratos (Atreus' level shots only as Atreus)
inline int SceneMoveKind(const char* a, bool kratos) {
    if (!a || !a[0]) return kNone;
    if (Has(a, "ambrun") || Has(a, "ambulancerun")) return kFreyrCarry;
    if (Has(a, "thorbuddy")) return kThorJump;
    if (!kratos && (Has(a, "attbowaimnewfb") || Has(a, "attbowshootnewfb") || Has(a, "_turret"))) return kAtreusTurret;
    if (Has(a, "envfasttravel") || Has(a, "fasttravelpushdooropen")) return kRealmTravel;
    if (Has(a, "cableferry")) return kCableFerry;
    if (Has(a, "trainride") || (Has(a, "svarttrain") && !Has(a, "svarttrainlift"))) return kCableTrain;
    // (a move named so - ReSpawnF01, DeathReSpawn*, a blend's ...#ReSpawnF01 - not the script command SCR_ThrowAndRespawnWeapon)
    if (Starts(a, "respawn") || Has(a, "#respawn") || Has(a, "deathrespawn")) return kRespawn;
    return kNone;
}

// the game aims Atreus' bow now (his combat aim and charge BowAim* / BowChargeShot*, the level's shots above) - the head
// camera is the camera the game shoots through then (stereo/rvseam: GoW 2018 D-106 / D-107)
inline bool AtreusGameAimName(const char* a) {
    if (!a || !a[0]) return false;
    return Starts(a, "bowaim") || Starts(a, "bowchargeshot") || Has(a, "attbowaimnew") || Has(a, "attbowshootnew") ||
           Has(a, "_turret");
}

}  // namespace gowvr::fp::scene
