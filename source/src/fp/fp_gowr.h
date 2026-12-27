#pragma once
#include "../core/mat.h"
#include <cstdint>

namespace gowvr::fp {

// GoWR first person (port of gowvr fp/firstperson.cpp, v1): F1 = gameplay first person, F3 = cutscene first person
// (GoW 2018 D-010 / D-097 / D-114 / D-126). docs/SKELETON.md has the hero skeleton layout.
bool FpInstall();  // DllMain: the draw-time head hide (render pose copy hook)
// Game thread, every kick before the head camera: decide the mode, compute the eyes' base; sets / clears rvseam's base
// override and the vpad locomotion yaw. Returns the active mode (0 off, 1 F1, 3 F3).
int FpTick(bool vr = true);  // vr false: only the diagnostic head-hide test runs (flat game)
void FpToggle(int which);  // 1 = F1 (gameplay), 3 = F3 (cutscenes)
void FpSet(int which, bool on);
uint8_t* FpHeroObject();  // the player character's game object now - Kratos or Atreus (nullptr when none)
// GoWR owner 2026-11-28 ("when you start playing as atreus the first person camera should switch to him"): who the game's
// player record holds now - 0 none, 1 Kratos (rig root HeroA00), 2 Atreus (Atreus00, the teen), 3 young Atreus (Son00).
// Any thread (one int).
int PlayerCharacter();
// GoWR owner 2026-11-28 ("atreus holding books F1" - no motion controls on both hands): a two-hand carry (the book stack
// navBookCarry, the bucket navBucketCarry, the two-hand carry) on any of the player's animation layers within 300 ms.
// Game thread (AnimTick)
bool BothHandsCarryNow();
// GoWR owner 2026-11-28 ("make the snow animation F1 but no motion controls"): a layer named *snowball* (the snowball
// Atreus throws at Sindri) within 300 ms. Game thread (AnimTick)
bool SnowballNow();
inline bool PlayerIsKratos() { return PlayerCharacter() == 1; }
// playbook 11.5: the player character's root position (world, metres) from the last FpTick (VR); false when none or
// older than 250 ms. Any thread.
bool PlayerRootPos(float out[3]);
const char* PlayerCharacterName(int c);
bool FpEnabled(int which);  // F1 / F3 switched on (the mode itself also needs Kratos and the scene: FpMode)
int FpMode();              // the active mode of the last tick
float FpViewYaw();         // F1: the detached view yaw (world, "back" axis convention)
bool InShop();          // D-257: Kratos is at a shop (the vendor's moves, held 0.5 s) - any thread
bool SceneAnimating();  // a cutscene / scripted scene plays (F3's scenes) - any thread
bool OnCableFerry();    // hauling the cable ferry (scenerules.h kCableFerry, held 0.5 s): L2 is a held button there - any thread
float FpLookYaw();         // F1: where the player looks (view yaw + head yaw) - 2018 ViewYaw
void FpBodyPivot(float* right, float* back);  // F1: the view's eye point in the body frame - 2018 BodyPivot
bool InCinematic();
float HandAngle();                // D-288: the VR settings panel's "Hand angle" (deg)
void HandAngleAdjust(float deg);
const char* FpAnimName();  // Kratos' primary animation name of the last tick ("" unknown)
void FpStatus();
void FpHideTest(bool on);  // diagnostic: draw-time head hide on any Kratos-rig skeleton (title scene)

}  // namespace gowvr::fp
