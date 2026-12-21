#pragma once
// GoWR owner 2026-12-09: the ENABLE CHEATS window's cheats (vr/panel_gowr.cpp draws the window; fp/cheatrules.h the maths).
namespace gowvr::fp {

// DllMain (before the dev plugin): the game's meter setter hooked; the settings read from gowrvr.ini
bool CheatsInstall();
// the steps in percent (fp::cheats::kSteps; -1 = Invincible) - set by the window (saved to gowrvr.ini cheat_damage /
// cheat_health), read back by it; gowrvr.ini edits are taken within a second
int CheatDamagePct();
int CheatHealthPct();
void CheatSetDamagePct(int pct);
void CheatSetHealthPct(int pct);
void CheatsRestoreDefaults();  // both back to the game's 100 %
bool CheatsHooked();           // false = the hook could not be installed: the window says so

}  // namespace gowvr::fp
