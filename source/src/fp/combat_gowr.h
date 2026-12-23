#pragma once
#include <cstdint>

namespace gowvr::fp {

// The GoW 2018 combat state the motion controls read (fp/body.cpp, fp/combat.cpp there), from GoWR's own state:
// GoWR owner: "copy the combat logic that is in GoW 2018 VR mod 1:1". input/vrmap_gowr.cpp is 2018's vrmap.cpp; these
// are its fp:: calls.
//
// The current weapon: the game's GetCurrentWeapon (Lua binding FUN_140c7bdf0 -> FUN_14098aa30): the first non-empty
// name among the active weapon slots of the creature's weapon manager (creature +0x6660: count +0x310, slots +0x210,
// 0x10 apart, slot -> +8 -> +0xa0 name), "Bare" when none. 0 bare, 1 axe, 2 Blades, 3 spear, 4 the Blade of Olympus (the
// Rage of Olympus' "BOO", fp/boorules.h - GoWR 2026-12-09) (2018: 2 = Blades).
int CurrentWeapon();
const char* CurrentWeaponName();
bool AxeInHand();   // the axe is the weapon and not thrown
bool AxeThrown();   // the axe object (81 joints, root hash 0101a84cc6162d14) seen off Kratos, the axe or no weapon out
// From Kratos' primary animation, by 2018's rules (combat.cpp): Rage = a name with "rage" (until "rageexit" / a nav*
// move), sprint = BrutalRun* (2018 navbrutalrun*), the delay / combat stance, busy = an attack (att* / def* / spartan*),
// a sync move or the stance; idle = the time since busy ended
bool CombatInRage();
bool CombatBusy();
bool HeldAttackOn();  // a held attack is on (any thread, cheap)
bool CombatSprinting();
bool CombatInStance();
unsigned long long CombatIdleMs();
// 2018 combat.cpp on GoWR (owner: "not playing the animation, speeding up"): HOLD (attacks att* / defevade*, the delay
// stance, Kratos' hit reactions) = the drawn body keeps the pose from just before the move (CombatFreezeWeight, the
// drawing and the view's eye point), the arms stay on the controllers; ANIMATE (sync moves, the Rage entries, the bare
// R2 kick attSpartanKick, button moves) = the game's animation, arms included. A held attack plays at attack_timescale
// (2x), its wind-up at attack_windup_boost (4x, until attack_windup_max_s game time - GoWR has no hit-volume hook yet), a
// swing queued during it fast-forwards the rest (20x after 0.5 s game time), the post-attack stance too; Kratos' own
// attack follow-ups (cs*) 2x, the put-aways 15x, an axe throw 4x until the axe leaves the hand. Kratos' time scale =
// GoWR's SetTimeScaleMultiplier slot (creature +0x2b0c slot 4, FUN_1409ce9a0), one arbiter (D-203).
// Not in GoWR yet (logged once): the attack position hold / aim / recovery nudge (the game's character controller), the
// Blade flip, the Blades following their throw, the Rage meter, contexts.
void CombatFastForward();        // D-067: a new swing queued while a held attack plays
void CombatStanceFastForward();  // D-076: a swing waiting on the post-attack stance
void CombatRequestAnimate();     // D-062: the next attack move plays in full (button moves)
float CombatHoldWeight();        // the HOLD weight (0 .. 1: on at once, 300 ms grace, 250 ms fade)
float CombatFreezeWeight();      // the drawn body's weight of the held pose: max(HOLD, the throw's D-028)
bool CombatArmsFromAnimation();  // ANIMATE: both arms from the game's animation
void CombatTest(bool on);        // diagnostic `combattest on|off`: the F1 rules in the flat game (time scale, logs)
bool CombatTesting();
bool CombatMotionControls();  // D-244: VR settings "Motion controls" (gowrvr.ini motion_controls, live)
void CombatInstall();  // DllMain (FpInstall): the character controller hooks (GoW 2018 G1)
// 2018 combat.cpp: the held attack's spot for the view and the drawn body (x / z, y = NAN when not held), its facing, the
// view's ease from the held spot after the release, its height while walking (D-084), the recovery nudge for the stick
// (D-064) and the D-200 stick block
bool CombatHeldRoot(float* x, float* z, float* y);
bool CombatHeldYaw(float* yaw);
bool CombatReleaseOffset(float rootX, float rootZ, float* dx, float* dz);
bool CombatViewHeight(float gameY, float* y);
float CombatStickNudge();
bool CombatBlockMove();
bool CombatHeroIdle();          // 2018 g_heroIdle: an idle animation that is not the post-attack stance
bool ContextHandAuthored(int h);  // D-097: that hand follows the animation (an interaction / carry)
bool ContextBodyLocked();         // D-097: the body keeps the game's facing
void CombatPosHold(int base, int ptrOff, int off, int frames);  // diagnostic `poshold base ptrOff off frames`
void CombatTsDump(int n);        // diagnostic `tsdump N`: Kratos' time-scale slots for N frames
void CombatFinisherPressed();
void CombatFinisherCancel();
bool CombatRageMeter(float* value, float* max);
bool CombatRageReady();
float CombatHealthFraction();  // D-267: Kratos' health / its max (0 .. 1), -1 = not read (the low-health ring)
bool ContextPlainButtons();
bool ContextThrowable();
bool ContextNoAttack();  // GoWR owner 2026-11-28: a traversal jump / log vault plays - no swings, no attack presses
// GoWR owner 2026-11-28: Atreus rides (combat_gowr RideTick) - 0 no, 1 Angrboda's yak, 2 the wolf sled, 3 the summoned ibex,
// 4 Kratos' Kelpie (2026-12-09). Any thread
int RideMount();
const char* RideMountText();
void AxeRequest(bool toHand);
void ThrowStart();
// GoWR owner 2026-10-28 (fist light attacks: "the shield unfolds - maybe they are called shield something, but in my VR
// mod they should just be regular fist attacks"): the game's bare-handed R1 combo is attShieldComboLight* (the shield
// deploys in it). Any thread: asks the game thread to start Kratos' own named move instead (the script call
// ForceMoveCrt's way); false = not available (the move is not in his move set / the code is not the expected build)
bool CombatForceMove(const char* move);
const char* WwiseEventName(uint32_t id);  // from gowrvr_sounds.txt (the game's event table) / gowrvr_movenames.txt; nullptr when not there
unsigned long long CombatLastHitMs();  // GetTickCount64 of the last hit Kratos' attack landed (0 = none)
const char* SoundNameFromKey(uint64_t key);  // a sound record's +0x38, if it is a name's hash (hash, or hash + 1)
// GoWR owner 2026-10-26 ("the throw of the axe after walking / running still moves me forward"): from the throw press
// until throw_still_ms (250) after the release - the time boost (x throw_timescale) also ran the walk / run 4x as far
bool CombatThrowStill();
void BladeThrowStart();
void BladeAimHeld();
bool CombatBladesFree();  // D-073: one of the Blades' aimed moves plays (the game's pose)
bool BladesFreeRaw();     // D-077: the Blades are on the game's L2 move by the input (the move, the throw, L2 + R2 held)
// GoWR owner 2026-11-28 ("when mashing the Y button its suppose to spin the blade, but instead it just stay in my hand"):
// a Blades move that whirls the Blades round on their chains plays (Y = attBladesGroundSlashSpinning, the runic / heavy
// spins and twirls; gowrvr.ini blades_follow_moves) - the Blades follow the game's move from the drawn hands
bool CombatBladesSpin();
bool BladesThrowRaw();    // a throw (gesture window / attBladeToss*, elemental tosses) - not the L2 + R2 hold
bool CombatHeroCaught();  // a hit / trap / struggle / sync move plays (the face buttons stay the game's)
// (drawbody_gowr) Atreus' bow in his left hand (Bow00 on a left-hand joint / at the left hand)
bool AtreusBowInHand();
// (drawbody_gowr) GoWR owner 2026-11-28 late ("find the function not touchpad. you know the same way the axe equping
// works"): Atreus' bow drawn / put away by the game's own functions - since 2026-12-23 his weapon modes "Bow" / "Bare", as
// Kratos' (SCR_UseWeapon / SCR_StowWeapon on the bow if that does not do it). Request: any thread; the game thread does it
// (AtreusBowWeaponTick, from CombatTick). Result: 0 not answered yet (he may be busy: up to 1.6 s for a draw, 10 s for a
// put-away - drawn on his back meanwhile), 1 done (or nothing to do), 2 left to the game (he stayed busy), -1 not possible
// (the pad then). GameDrawn: the bow among the game's drawn weapons (-1 unknown)
void AtreusBowRequest(bool draw);
int AtreusBowRequestResult();
int AtreusBowGameDrawn();
void AtreusBowWeaponTick(uint8_t* hero);
// (drawbody_gowr) GoWR owner 2026-11-29 ("when getting the arrow from left shoulder it just wouldnt show up in my hand ...
// make it so that the mod allows it to draw the bow and arrow even if they arent on the game logic yet"): the VR bow -
// out by the right-shoulder draw, an arrow or the string taken; put away by the right shoulder. While out the bow object is
// drawn in the VR hand (the arrow on it / in the other hand) whether or not the game has drawn its bow yet. Out: false
// outside gameplay first person with motion controls, as Kratos, in a cutscene
void AtreusVrBow(bool out, const char* why);
bool AtreusVrBowOut();
// (combat_gowr) GoWR owner 2026-11-30 23:00 ("when i get under 80 percent it will shoot"): the move of the hero's current
// action (brain +0x1108 -> +0x160 -> +0x68; 0 = none - standing / walking), read every game tick. false: not known (no tick
// for 250 ms). Charge / charged: one of the bow's charge moves / its charged end (fp/chargeexit.h); exit: the exit is in all
// of them now
bool CombatActionMove(unsigned long long* moveHash);
bool AtreusCharge(bool* charge, bool* charged, bool* exit);
bool AtreusBowGameInHand();  // the GAME's bow in his hand (AtreusBowInHand also counts the VR bow drawn from his back)
// (drawbody_gowr) the drawn string's pull (m behind its rest) of the last hero copy while the arrow hand holds it, < 0 when
// not drawn / stale (input/archery.h: the 90 % aim point is the string's 90 % the player sees)
float AtreusBowVisualPull();
// (drawbody_gowr) GoWR owner 2026-11-30 ("the bow starts shaking ... just touching the string"): the archery takes the arrow
// / the string by the DRAWN hand and the drawn string (not the controllers' distance): the held arrow's nock -> the string's
// nock at rest, and the drawn arrow hand -> the string at rest (m) of the last hero copy; < 0 when the bow is not drawn in
// the VR hand / stale
float AtreusBowVisualNock();
float AtreusBowVisualString();
// (drawbody_gowr) GoWR owner 2026-11-29 ("i dont want touchpad sends"): Kratos' weapon mode ("Spear", "Bare", "Axe",
// "Blades") by the game's own switch - SCR_SetWeaponMode's FUN_1409c5d60 with the mode's name hash. Request: any thread;
// the game thread does it (KratosWeaponModeTick, from CombatTick; waits out an attack / a hit up to 1.6 s). Result: 0
// waiting, 1 called, -1 not possible (the button then)
void KratosWeaponMode(const char* mode);
int KratosWeaponModeResult();
void KratosWeaponModeTick(uint8_t* hero);
// (drawbody_gowr) GoWR owner 2026-11-29: the left hand is at the spear's cloth or holds it - the left grip takes the cloth
// then, it raises no shield. Any thread
bool SpearClothHandBusy();
// (drawbody_gowr) the Blades' rule (gowrvr.ini blades_rule): 3 the learned grips, the Y spin = the right arm's animation
// (default, owner 2026-11-29); 2 the 2026-11-28 rules; 1 GoW 2018's
int BladesRuleNow();
bool BladesOutRaw();      // BladesFreeRaw() or CombatBladesSpin(): the Blades leave the hands (the hit test uses the game's)
// (drawbody_gowr, any thread) the Blades are out of the drawn hands now / because of a throw or an L2 move (fists open)
bool BladesFollowing();
bool BladesThrownOut();
// (drawbody_gowr, any thread) GoWR owner 2026-12-23 ("the left blade stays in hand and right hand still goes out of my hand
// like it should"): hand 0 (left) keeps its Blade - grip, chain, closed fist, weight - while a throw / L2 move has the right
// one out (gowrvr.ini blades_throw_left_stays 0 = both go out, as before). Always false for hand 1
bool BladeStaysHeld(int hand);
// (drawbody_gowr, any thread) GoWR owner 2026-11-29 ("the y mashing is not motion controls off on right arm you know where
// the blade spins"): the Blades' Y twirl plays now - found from the game's right Blade point circling its wrist (the
// twirl plays on a layer the mod cannot read; bladerules.h TwirlStep)
bool BladesTwirlNow();
void ArmsBladeFlip(int hand);
void ArmsBladeFlipReset();
// 2018 names for the F1 / F3 switches
bool GameplayFP();
bool CutsceneFP();
void SetGameplayFP(bool on);
void SetCutsceneFP(bool on);

// fp_gowr AnimTick (game thread, every tick with Kratos): his object, primary animation, sync-move flag (1 / 0 / -1)
void CombatTick(uint8_t* hero, const char* prim, int sync);
// drawbody (render jobs): the axe object's copy - linked to Kratos (and on which joint) or not
void CombatAxeSeen(bool onKratos, int joint);
void CombatLogWeaponNow();  // `weapon`: the game's current weapon read now (any thread)

}  // namespace gowvr::fp
