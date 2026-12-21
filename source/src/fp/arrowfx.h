// GoWR owner 2026-11-30 14:45 ("decompile and find out what effects show up when you hold the r2 and r1 attacks, and then make
// visualisations to make sure those effects will show up on the bow, cuz right now the effects just turn with my body"):
// which effect link reads drawbody_gowr ArrowFxLinkSeh carries from the game's arrow onto the drawn one - apart from the
// game's memory, so tools/atreustest (F) runs the very same choice.
//  kOnArrow         a link whose parent is the game's arrow object (or its skeleton): the charge's goenergychargeup00 / 01,
//                   gochargeup_lv2 / lv3_hand, gochargeupsonic_1, gochargeuphex_1 .. 3 on Arrow00 joint 12 (the tip)
//  kOnHisArrowJoint a link on his JOArrowWeapon1 (66) or an arrow holster (1091 / 1109): the shots' gohex_arrow /
//                   goarrow_shoot_notrail (ArrowFxLinkSeh moves it only while the game's arrow is within 0.15 m of it)
#pragma once

namespace gowvr::fp::arrowfx {

enum Which : int { kNone = 0, kOnArrow = 1, kOnHisArrowJoint = 2 };

// owner: the object whose link is read (link - 0xa0); parent / parentSkel: what it hangs on; onHero: parentSkel is his;
// j: the joint; arrowObj / arrowSkel: the game's arrow (drawbody g_arrowObj) and its skeleton; jWeapon / jHolsterL /
// jHolsterR: his JOArrowWeapon1 and arrow holsters (-1 = not found)
inline int Choose(const void* owner, const void* parent, const void* parentSkel, bool onHero, int j, const void* arrowObj,
                  const void* arrowSkel, int jWeapon, int jHolsterL, int jHolsterR) {
    if (!arrowObj || !arrowSkel) return kNone;
    // (GoWR owner 2026-11-30 15:57: "it crashed when i pulled the string with arrow more than 80%". The game's arrow itself
    // hangs on his JOArrowWeapon1 / an arrow holster: its OWN link was taken for an effect there, whose answer reads the
    // arrow's root - with its skeleton stale that read asks for this very link again: 1143 times in GoWR.exe.1560.dmp, the
    // main thread's stack exhausted. The arrow's own place stays the game's - only what hangs on it / at it is carried)
    if (owner == arrowObj) return kNone;
    if (parent == arrowObj || (parentSkel && parentSkel == arrowSkel)) return kOnArrow;
    if (onHero && j > 0 && (j == jWeapon || j == jHolsterL || j == jHolsterR)) return kOnHisArrowJoint;
    return kNone;
}

}  // namespace gowvr::fp::arrowfx
