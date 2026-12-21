#pragma once
#include <cstdint>

namespace gowvr::input {

// GoWR owner 2026-11-17 ("import the ps5 dualsense haptics and make it apply if the mod knows that you're playing on psvr2
// sense controllers"; "if you can also apply the adaptive triggers to psvr2 controllers please do that"): the game's
// DualSense adaptive-trigger effects (scePadSetTriggerEffect, PlayStation pad mode) on the PS VR2 Sense controllers.
//  - With PSVR2Toolkit installed (github.com/BnuuySolutions/PSVR2Toolkit, MIT - Sony's PC driver alone has no adaptive
//    triggers): the real triggers, through the toolkit's C API (psvr2_toolkit_capi.dll, found the toolkit's own way:
//    %TEMP%\psvr2tk_capi_path.txt names its folder) - psvr2_toolkit_set_trigger_effect(Left / Right, command).
//  - Without it: felt through the controllers' vibration (vr::XrTriggerEffect).
// Only on PS VR2 Sense controllers (vr::XrIsPsvr2). gowrvr.ini trigger_haptics (1, 0 = off), psvr2_toolkit (1, 0 = never
// load it).
// `cmd` = one 56-byte ScePadTriggerEffectCommand (mode uint32, 4 padding, 48 data bytes), nullptr = off. Any thread
// (the game's pad thread: nothing blocks - a worker thread talks to the toolkit).
void Psvr2TriggerEffect(int hand, const uint8_t* cmd);
bool Psvr2ToolkitActive();  // the toolkit's driver answered (the real adaptive triggers are in use)
void Psvr2TriggerTest();    // command `triggertest`: a strong weapon effect on both triggers for 6 s (any thread)
void Psvr2Start();          // start the toolkit worker (it connects to the toolkit on PS VR2) - any thread

// The game's DualSense haptics as PCM on the Sense controllers' actuators (input/hapticsfwd): PSVR2Toolkit's
// psvr2_toolkit_write_pcm (32 signed 8-bit samples at 3000 Hz per chunk, per controller), paced by
// psvr2_toolkit_wait_for_pcm on the toolkit's own thread. Push: 3 kHz samples, -1..1, left / right actuator, from one of the
// game's two haptics sources (each has its own queue; the PCM thread sums them). Any thread
enum PcmSource { kPcmHapticsEngine = 0, kPcmWwiseMotion = 1, kPcmSources = 2 };
void Psvr2PcmPush(int source, const float* left, const float* right, int n);
bool Psvr2PcmReady();  // the toolkit's driver is active and has the PCM functions

}  // namespace gowvr::input
