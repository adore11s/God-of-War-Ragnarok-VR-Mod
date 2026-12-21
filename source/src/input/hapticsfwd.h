#pragma once

namespace gowvr::input {

// GoWR owner 2026-11-17 ("import the ps5 dualsense haptics ... psvr2 sense controllers" -> "ok do the 'not done' part"):
// the game's own DualSense haptics engine (haptics::PulseGenerator / TurbulenceGenerator / WaveDataGenerator / Envelope /
// Repeater) played on the PS VR2 Sense controllers' actuators through PSVR2Toolkit's PCM API. DllMain (detour install).
void HapticsFwdInstall();

}  // namespace gowvr::input
