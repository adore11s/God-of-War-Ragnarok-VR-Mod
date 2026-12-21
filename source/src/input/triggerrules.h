#pragma once
// GoWR owner 2026-11-30 ("make adaptive triggers work on the psvr2 controllers ... make sure if people are not playing on
// psvr2 they will not have the haptics and adaptive triggers enabled, unless playing on ps5 controller"): who gets the
// DualSense effects, and the older PSVR2Toolkit's IPC messages. Shared by input/psvr2tk, vr/xr and tools/fixtest. Pure.
#include <cstdint>
#include <cstring>

namespace gowvr::input {

// PS VR2 Sense controllers: a 'playstation_vr2' system whose controllers report the Touch profile (SteamVR)
inline bool SenseControllers(const char* system, const char* profileL, const char* profileR) {
    if (!system || !strstr(system, "playstation")) return false;
    return (profileL && strstr(profileL, "touch_controller")) || (profileR && strstr(profileR, "touch_controller"));
}
// the effects play on them only while the game has the headset (session FOCUSED: not in the SteamVR dashboard, not after
// VR went off) - else the triggers are let go
inline bool SenseEffectsAllowed(bool sense, bool focused) { return sense && focused; }

// PSVR2Toolkit before v1.0.0: one ScePadTriggerEffectCommand (mode uint32, 4 padding, data) as its IPC message for a
// controller (0 left, 1 right): the message type, the data bytes in b[12] and their count. Checked against the toolkit's
// source (v0.2.1 projects/shared/ipc_protocol.h): types 6 .. 12, sizes 1, 3, 4, 4, 11, 5, 12 - a message of another size is
// dropped by its server. Its type 12 (multiple-position vibration) is WRONG there: trigger_effect_manager.cpp sets the mode
// MULTIPLE_POSITION_FEEDBACK, so the frequency would be felt as a resistance - sent as a plain vibration instead (type 9:
// from the first zone with an amplitude, the strongest amplitude; the mod's gate follows the zones)
inline int LegacyTriggerMessage(int hand, const uint8_t* cmd, uint8_t b[12], int* n) {
    uint32_t mode = 0;
    memcpy(&mode, cmd, 4);
    const uint8_t* d = cmd + 8;
    memset(b, 0, 12);
    b[0] = (uint8_t)hand;
    switch (mode) {
        case 1: b[1] = d[0]; b[2] = d[1]; *n = 3; return 7;                            // feedback: position, strength
        case 2: b[1] = d[0]; b[2] = d[1]; b[3] = d[2]; *n = 4; return 8;               // weapon: start, end, strength
        case 3: b[1] = d[0]; b[2] = d[1]; b[3] = d[2]; *n = 4; return 9;               // vibration: position, amplitude, Hz
        case 4: memcpy(b + 1, d, 10); *n = 11; return 10;                              // multiple-position feedback
        case 5: memcpy(b + 1, d, 4); *n = 5; return 11;                                // slope: start, end, strengths
        case 6: {                                                                      // multiple-position vibration
            int first = -1;
            uint8_t amp = 0;
            for (int i = 0; i < 10; ++i) {
                if (d[1 + i] && first < 0) first = i;
                if (d[1 + i] > amp) amp = d[1 + i];
            }
            if (first < 0 || !d[0]) { *n = 1; return 6; }
            b[1] = (uint8_t)first;
            b[2] = amp;
            b[3] = d[0];
            *n = 4;
            return 9;
        }
        default: *n = 1; return 6;                                                     // off
    }
}

}  // namespace gowvr::input
