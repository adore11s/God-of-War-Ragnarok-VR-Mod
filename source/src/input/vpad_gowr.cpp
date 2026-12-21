// GoWR virtual pad: the mod IS the game's xinput1_4.dll, so XInputGetState / XInputSetState (the two ordinals the game
// imports) are implemented here instead of forwarded by the asm stubs. User 0 = the real pad (if any) merged with the
// VR controllers. Port of gowvr input/vpad.cpp + input/vrmap.cpp (GoW 2018).
//
// Plain mapping (third person, cutscenes, the 2D screen - D-031 / D-164):
//   sticks -> sticks (radial deadzone)      triggers -> LT / RT        grips -> LB / RB
//   right A / B -> A / B, left X / Y -> X / Y (lower / upper face button)      stick clicks -> L3 / R3
//   D-pad (D-035 / D-205): hold the right stick click (started with the stick centred) and push; alone = R3
//   four face buttons (D-237): tap = Start (Options / the three lines), hold chord_hold_ms (600) = Back (the game menu:
//   map, skills, inventory); the face buttons are not sent while the chord is on
//   the controller's own menu button (D-236: Quest left) = Start
// Gameplay first person (F1, D-031 / D-062 / D-064 / D-068 / D-079 / D-080 / D-084 / D-085 / D-144 / D-204 / D-240):
//   swings / punches are the light attack (R1): >= swing_speed 2.8 m/s over swing_travel 0.32 m, cooldown 300 ms, not
//   the arm coming back (700 ms); bare hands need a fist (finger sensing or the grip; D-240 Y on controllers without
//   finger sensing) and no mostly vertical motion. While aiming (LT, on > 0.45 / off < 0.30, D-204) the same right-hand
//   swing forward along the view throws (L2 + R1). The right trigger = R2 (kick / heavy). The grips make fists, not
//   R1 / L1: the left grip squeezed firmly is the shield (L1) - 150 ms after the squeeze and not within 400 ms of a left
//   punch. A grip pressed with the hand over a shoulder (behind the head plane, above shoulder height) = the weapon
//   draw / switch: right shoulder grab_right_button (D-pad right), left shoulder grab_left_button (D-pad left) - gowrvr.ini
//   (XInput button masks). Turning: smooth (turn_speed) or snap (turn_snap, the game camera steered behind the view).
// Head gesture (D-097): the right trigger pulled with the right hand at the head - tap = F1, hold 700 ms = F3; never
// reaches the game.
// Rumble (D-111): XInputSetState's motors -> vr::XrRumble. The VR side is neutral unless the OpenXR session is FOCUSED.
// Pad mode (D-111 / D-217, the VR settings panel's "Controller buttons"): Xbox = the merged pad is XInput user 0 (as
// always); PlayStation = the same merged pad is the game's own PlayStation pad (libScePad: the game shows PlayStation
// button prompts) and XInput user 0 reads connected and neutral. STATIC (GoWR sm::JediPad, decompile 2026-10-20): the
// game loads libScePad.dll itself and looks every scePad* function up with GetProcAddress (FUN_140694xxx wrappers);
// JediPad opens users once at startup (scePadOpen(user, 0, 0, 0)) and reads each valid handle with scePadRead(handle,
// buf, 64) into 120-byte samples - the GoW 2018 layout. The lookups of scePadOpen / Read / GetControllerType /
// SetVibration / SetVibrationMode / SetLightBar / ResetLightBar return the mod's functions; with no PlayStation pad the
// first opened user gets a handle of ours.
#include "vpad_gowr.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/addr.h"
#include "../vr/xr.h"
#include "../vr/panel_gowr.h"
#include "../fp/fp_gowr.h"
#include "../fp/drawplan.h"
#include "../fp/combat_gowr.h"
#include "vrmap_gowr.h"
#include "psvr2tk.h"
#include <windows.h>
#include <xinput.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

extern "C" void* g_real_XInputGetState;
extern "C" void* g_real_XInputSetState;
extern "C" void* g_real_XInputGetCapabilities;
extern "C" void* g_real_ord100;  // XInputGetStateEx (the undocumented one with the Guide button)

namespace gowvr::input {
namespace {

using PFN_GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using PFN_SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

std::atomic<bool> g_enabled{true};
std::atomic<uint64_t> g_polls{0};
std::atomic<uint64_t> g_pollsUser[4];  // per XInput user (the `pad` line shows them: does the game poll user 0?)
DWORD g_packet = 1;
XINPUT_GAMEPAD g_last{};
SRWLOCK g_lock = SRWLOCK_INIT;

// chord state (poll thread, under g_lock)
bool g_rsClickDown = false, g_rsPushed = false, g_r3Pulse = false, g_rsChord = false;
uint64_t g_r3PulseUntil = 0;
// D-237 four face buttons
bool g_chord = false, g_chordHoldSent = false;
ULONGLONG g_chordSince = 0, g_pulseStartUntil = 0, g_pulseBackUntil = 0;
// first person (fp_gowr)
std::atomic<float> g_locoYaw{0.f};
std::atomic<float> g_rightX{0.f};
std::atomic<bool> g_steerOn{false};
std::atomic<float> g_steerX{0.f}, g_steerY{0.f};
std::atomic<bool> g_turnF1{false}, g_turnSnap{false};
std::atomic<float> g_turnSpeed{1.f};
// D-245 (owner 2018: "when using mouse or gamepad I can't do head-based aiming"): the aim / look state of the devices the
// VR mapping does not see
std::atomic<ULONGLONG> g_extLookAt{0};   // a physical pad's right stick or the mouse turned the camera
std::atomic<uint8_t> g_realPsL2{0};      // a real PlayStation pad's L2 (0..255)
std::atomic<ULONGLONG> g_realPsAt{0};
void NoteLook(float deflection) { if (deflection > 0.25f) g_extLookAt = GetTickCount64(); }


SHORT Axis(float v) {
    v = v > 1.f ? 1.f : v < -1.f ? -1.f : v;
    return (SHORT)lrintf(v * 32767.f);
}
BYTE Trig(float v) { return (BYTE)lrintf((v < 0 ? 0 : v > 1 ? 1 : v) * 255.f); }
SHORT AddAxis(SHORT a, SHORT b) {
    const int s = (int)a + (int)b;
    return (SHORT)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}
void Deadzone(float& x, float& y, float dz) {
    const float m = sqrtf(x * x + y * y);
    if (m < dz) { x = y = 0.f; return; }
    const float k = fminf((m - dz) / (1.f - dz), 1.f) / m;
    x *= k;
    y *= k;
}

// ---- the F1 motion controls: GoW 2018's vrmap.cpp, 1:1 (vrmap_gowr.cpp) ---------------------------------------------
// The VR controllers as a pad. False when the session is not focused / no controller is active.
bool VrPad(XINPUT_GAMEPAD& p);

// ---- the PlayStation pad (libScePad) ----------------------------------------------------------------------------------
std::atomic<int> g_padMode{0};             // 0 Xbox, 1 PlayStation
std::atomic<bool> g_psEverOn{false};
std::atomic<int> g_psHandle{-1};           // the game's handle of its first PlayStation pad (real, or the mod's virtual one)
std::atomic<int> g_psUser{-1};
std::atomic<bool> g_psFake{false};
std::atomic<int> g_psHooks{0};             // scePad* lookups answered with the mod's functions (7 = all)
constexpr int kFakePsHandle = 0x7a0001;
constexpr int kPsSample = 0x78;
bool PsMode() { return g_padMode.load(std::memory_order_relaxed) == 1; }
bool PsActive() { return PsMode() && g_psHandle.load() >= 0 && g_psHooks.load() >= 7; }
using PFN_scePadOpen = int (*)(int, int, int, const void*);
using PFN_scePadRead = int (*)(int, void*, int);
using PFN_scePadGetControllerType = int (*)(int, int*);
using PFN_scePadHandleCall = int (*)(int, void*, void*, void*);
PFN_scePadOpen o_scePadOpen = nullptr;
PFN_scePadRead o_scePadRead = nullptr;
PFN_scePadGetControllerType o_scePadGetControllerType = nullptr;
PFN_scePadHandleCall o_scePadSetVibration = nullptr, o_scePadSetVibrationMode = nullptr, o_scePadSetLightBar = nullptr,
                     o_scePadResetLightBar = nullptr, o_scePadSetTriggerEffect = nullptr;
// GoWR owner 2026-11-17 ("fix playstation input like rn its not doing anything"): what the PlayStation pad reads gave the
// game (the minute line in ImportWatch). STATIC (GoWR sm::JediPad vfunc_1 / vfunc_3, FUN_140604c70): JediPad opens users
// 1..4 (scePadOpen(user, 0, 0, 0); the slot mask 0x1425165a0 is 0xffffffff - every handle is kept), reads each with
// scePadRead(handle, buf, 64) and drops a sample whose connected byte (+0x4c) is 0 ("A pad with handle %d has
// disconnected") or whose buttons word is negative - bit 31, the SDK's "intercepted" (state 3: the sample is not used).
// The PC libScePad hands out a handle for user 1 with NO DualSense attached (owner logs: scePadOpen(user 1) = 257), so the
// mod took it for a real pad and merged the VR controllers into its samples - into disconnected / intercepted ones the
// game then threw away, and the old merge also kept a disconnected sample's sticks (not centred) as the larger deflection.
// Now a disconnected real sample is replaced by the virtual pad's, and bit 31 is cleared while the PlayStation mode is on
std::atomic<uint64_t> g_psReads{0}, g_psRealOn{0}, g_psRealOff{0}, g_psIntercepted{0}, g_psTouches{0};
// GoWR owner 2026-11-17 ("make it a live switch between xbox and playstation controls"). STATIC: the game's pad devices are
// [DxPad, JediPad] (the pad setup in decompile unattributed_140300000_120 registers DxPad, then JediPad when libScePad loads) and every frame FUN_1403aecb0 makes the
// LAST one whose update (vfunc_3) returns true the active pad DAT_143ac5eb8 - the one the UI's Lua GetControllerType asks
// for its button icons (its vfunc_19: DxPad "Xbox", JediPad "PS5" when scePadGetControllerType says 2). DxPad's update is
// always true; JediPad's is true for any processed sample, also a DISCONNECTED one (state 0 != 3) - so with the PC SDK's
// pad-less handle 257 JediPad won in both modes and the icons depended only on the type the real call gave for that
// handle. Now: in the Xbox mode a handle with no real DualSense reads as an error (JediPad's update false -> DxPad active ->
// Xbox icons), and its type comes from the mode (PlayStation 2, Xbox 0) unless a real DualSense is delivering samples
std::atomic<bool> g_realPsConnected{false};
bool AnyConnected(const void* data, int n) {
    for (int i = 0; i < n; ++i)
        if (((const uint8_t*)data)[(size_t)i * kPsSample + 0x4c]) return true;
    return false;
}
bool IsPsHandle(int h) { return h >= 0 && h == g_psHandle.load(); }

int hk_scePadOpen(int user, int type, int index, const void* param) {
    int h = o_scePadOpen ? o_scePadOpen(user, type, index, param) : -1;
    int expect = -1;
    if (g_psUser.compare_exchange_strong(expect, user)) {  // the game's first pad carries the virtual one
        if (h < 0) {
            Log("vpad: scePadOpen(user %d) = 0x%x (no PlayStation pad): the mod's virtual one is handle 0x%x", user,
                (unsigned)h, (unsigned)kFakePsHandle);
            h = kFakePsHandle;
            g_psFake = true;
        } else {
            Log("vpad: scePadOpen(user %d) = %d (a PlayStation pad): the virtual pad merges into it", user, h);
        }
        g_psHandle = h;
    }
    return h;
}

uint8_t StickByte(SHORT v, bool invert) {
    float f = (float)v / 32767.f;
    if (invert) f = -f;
    const int b = (int)lrintf(f * 127.5f + 127.5f);
    return (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
}

// XInput gamepad -> the PlayStation sample's buttons (Back = touchpad click, the game menu, as on PlayStation)
uint32_t PsButtons(const XINPUT_GAMEPAD& g) {
    uint32_t b = 0;
    const WORD w = g.wButtons;
    if (w & XINPUT_GAMEPAD_A) b |= 0x4000;               // Cross
    if (w & XINPUT_GAMEPAD_B) b |= 0x2000;               // Circle
    if (w & XINPUT_GAMEPAD_X) b |= 0x8000;               // Square
    if (w & XINPUT_GAMEPAD_Y) b |= 0x1000;               // Triangle
    if (w & XINPUT_GAMEPAD_LEFT_SHOULDER) b |= 0x400;    // L1
    if (w & XINPUT_GAMEPAD_RIGHT_SHOULDER) b |= 0x800;   // R1
    if (g.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) b |= 0x100;   // L2
    if (g.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) b |= 0x200;  // R2
    if (w & XINPUT_GAMEPAD_LEFT_THUMB) b |= 0x2;         // L3
    if (w & XINPUT_GAMEPAD_RIGHT_THUMB) b |= 0x4;        // R3
    if (w & XINPUT_GAMEPAD_START) b |= 0x8;              // Options
    if (w & XINPUT_GAMEPAD_BACK) b |= 0x100000;          // touchpad click
    if (w & XINPUT_GAMEPAD_DPAD_UP) b |= 0x10;
    if (w & XINPUT_GAMEPAD_DPAD_RIGHT) b |= 0x20;
    if (w & XINPUT_GAMEPAD_DPAD_DOWN) b |= 0x40;
    if (w & XINPUT_GAMEPAD_DPAD_LEFT) b |= 0x80;
    return b;
}

void PsNeutral(uint8_t* smp, bool connected) {
    memset(smp, 0, kPsSample);
    smp[4] = smp[5] = smp[6] = smp[7] = 0x80;
    *(float*)(smp + 0x18) = 1.f;  // orientation w
    smp[0x4c] = connected ? 1 : 0;
    *(uint64_t*)(smp + 0x50) = (uint64_t)GetTickCount64() * 1000ull;
    smp[0x68] = connected ? 1 : 0;
}

void PsMerge(uint8_t* smp, const XINPUT_GAMEPAD& g) {
    *(uint32_t*)smp |= PsButtons(g);
    const uint8_t v[4] = {StickByte(g.sThumbLX, false), StickByte(g.sThumbLY, true), StickByte(g.sThumbRX, false),
                          StickByte(g.sThumbRY, true)};
    for (int i = 0; i < 4; ++i)
        if (abs((int)v[i] - 128) > abs((int)smp[4 + i] - 128)) smp[4 + i] = v[i];
    smp[8] = std::max(smp[8], g.bLeftTrigger);
    smp[9] = std::max(smp[9], g.bRightTrigger);
    smp[0x4c] = 1;
    if (!smp[0x68]) smp[0x68] = 1;
}

DWORD MergedState(XINPUT_STATE* st, void* real = nullptr);  // the real XInput user 0 + the VR controllers (below)

// GoW 2018 D-331 (v0.3.0): the real PlayStation pad's own buttons (the last sample read, before anything is merged in) -
// Cross 0x4000 (the 2018 sample layout, GoWR's JediPad reads the same 120-byte samples)
std::atomic<uint32_t> g_realPsBtn{0};
std::atomic<ULONGLONG> g_realPsBtnAt{0};
void NotePsButtons(void* data, int n) {
    if (n <= 0 || !data) return;
    g_realPsBtn = *(const uint32_t*)((const uint8_t*)data + (size_t)(n - 1) * kPsSample);
    g_realPsBtnAt = GetTickCount64();
    // Cross closes the welcome window and is not the game's - until released (as A in MergedState)
    static bool swallow = false;
    if (!(g_realPsBtn.load() & 0x4000)) swallow = false;
    else if (vr::WelcomeActive()) swallow = true;
    if (vr::WelcomeActive() || swallow)
        for (int i = 0; i < n; ++i) *(uint32_t*)((uint8_t*)data + (size_t)i * kPsSample) &= ~0x4000u;
}

// GoWR owner 2026-11-28 ("when i switch in vr panel to playstation my controllers dont react and idk if it switched the
// button prompts"; owner log: the PlayStation pad read and merged, the game did nothing). STATIC (decompile 2026-11-28): the
// game's pad devices are the list DAT_143ac6c70 (count DAT_143ac6c4c); every frame FUN_1403aecb0 makes the LAST device
// whose update (vfunc_3) is true the active pad DAT_143ac5eb8 - the one every player slot reads and the UI asks for its
// button icons. DxPad's update is always true; the list is reordered by FUN_1403aed60 (the device found active is moved to
// the END) when the active pad's "connected" (vfunc_9: DxPad XInput user connected +0x260, JediPad state +0x4c08 == 1) is
// false. Once DxPad stands last (e.g. after a moment with JediPad active but not connected), it is the active pad for good:
// it is always updated, and the mod keeps XInput user 0 connected in the PlayStation mode (D-111, no "controller
// disconnected") - JediPad never becomes active, its merged samples are read and dropped, the icons stay Xbox.
// Now in the PlayStation mode JediPad is kept last in the list (gowrvr.ini ps_pad_last 0 = off), and the devices, the
// active pad and JediPad's slot 0 are logged 1 s and 3 s after the switch and every 30 s (once a minute in the Xbox mode)
// from ImportWatch - never from inside a pad update: the game picks the active pad WHILE it updates the devices in turn
// (a flat run read "active DxPad" from inside JediPad's own update, half-way through the pick).
constexpr uint64_t kVaActivePad = 0x143ac5eb8, kVaPadCount = 0x143ac6c4c, kVaPadList = 0x143ac6c70,
                   kVaDxPadVt = 0x141d94500, kVaJediPadVt = 0x141d96940;
std::atomic<ULONGLONG> g_padModeAt{0};
const char* PadName(uintptr_t vt, uintptr_t dx, uintptr_t jedi) { return vt == dx ? "DxPad (Xbox)" : vt == jedi ? "JediPad (PlayStation)" : "other"; }
void PadDevicesSeh(bool enforce, bool log) {
    const uintptr_t aActive = GameVa(kVaActivePad), aCount = GameVa(kVaPadCount), aList = GameVa(kVaPadList);
    const uintptr_t vDx = GameVa(kVaDxPadVt), vJedi = GameVa(kVaJediPadVt);
    if (!aActive || !aCount || !aList || !vDx || !vJedi) return;
    __try {
        const int n = *(volatile int*)aCount;
        if (n < 1 || n > 8) return;
        uintptr_t* list = (uintptr_t*)aList;
        int jedi = -1;
        for (int i = 0; i < n; ++i)
            if (list[i] && *(uintptr_t*)list[i] == vJedi) jedi = i;
        if (enforce && jedi >= 0 && jedi != n - 1) {
            const uintptr_t j = list[jedi];
            for (int i = jedi; i < n - 1; ++i) list[i] = list[i + 1];
            list[n - 1] = j;
            static std::atomic<int> logs{0};
            if (logs.fetch_add(1) < 20)
                Log("vpad: the PlayStation pad was #%d of the game's %d pad devices - moved last, so the game makes it the "
                    "active pad (its update reads the VR controllers)", jedi + 1, n);
            jedi = n - 1;
        }
        if (!log) return;
        char order[160] = "";
        for (int i = 0; i < n; ++i) {
            const uintptr_t vt = list[i] ? *(uintptr_t*)list[i] : 0;
            strcat_s(order, i ? ", " : "");
            strcat_s(order, PadName(vt, vDx, vJedi));
        }
        const uintptr_t act = *(volatile uintptr_t*)aActive;
        const uintptr_t actVt = act ? *(uintptr_t*)act : 0;
        Sleep(3);
        const uintptr_t act2 = *(volatile uintptr_t*)aActive;
        const uintptr_t actVt2 = act2 ? *(uintptr_t*)act2 : 0;
        int jState = -9, jCount = -9, jHandle = -9;
        uint32_t jBtn = 0;
        if (jedi >= 0) {
            const uint8_t* d = *(uint8_t**)(list[jedi] + 8);
            if (d) {
                jCount = *(const int*)(d + 0x4c00);
                jState = *(const int*)(d + 0x4c08);
                jHandle = *(const int*)(d + 0x4c0c);
                jBtn = *(const uint32_t*)(d + 0x4c18);
            }
        }
        int dxConn = -9;
        for (int i = 0; i < n; ++i)
            if (list[i] && *(uintptr_t*)list[i] == vDx) {
                const uint8_t* d = *(uint8_t**)(list[i] + 8);
                if (d) dxConn = *(const int*)(d + 0x260);
            }
        Log("vpad: pad devices (%s mode): %s | the game's active pad %s%s%s | JediPad slot 0: handle 0x%x, state %d (1 = "
            "connected, 3 = intercepted), samples %d, last buttons 0x%08x | DxPad user 0 connected %d",
            PsMode() ? "PlayStation" : "Xbox", order, PadName(actVt, vDx, vJedi), actVt2 != actVt ? " (3 ms later: " : "",
            actVt2 != actVt ? PadName(actVt2, vDx, vJedi) : "", (unsigned)jHandle, jState, jCount, jBtn,
            dxConn);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool told = false;
        if (!told) { told = true; Log("vpad: reading the game's pad devices failed (exception) - left alone"); }
    }
}

int hk_scePadRead(int h, void* data, int count) {
    if (!IsPsHandle(h) || !data || count < 1) return o_scePadRead ? o_scePadRead(h, data, count) : -1;
    const bool fake = g_psFake.load();
    if (!PsMode()) {
        if (!fake) {  // a real PlayStation pad, as it is
            const int r = o_scePadRead(h, data, count);
            NotePsButtons(data, r);  // D-331
            g_realPsConnected = r > 0 && AnyConnected(data, r);
            if (r > 0 && !g_realPsConnected.load()) return -1;  // no DualSense: not the active pad (Xbox icons)
            return r;
        }
        return -1;  // the virtual PlayStation pad in the Xbox mode: not the active pad
    }
    g_psEverOn = true;
    {
        static const bool keepLast = config::GetFloat("ps_pad_last", 1.f) > 0.5f;
        if (keepLast) PadDevicesSeh(true, false);
    }
    int n = fake ? 0 : o_scePadRead(h, data, count);
    NotePsButtons(data, n);  // D-331 (before the virtual pad is merged in)
    g_realPsConnected = !fake && n > 0 && AnyConnected(data, n);
    if (n > 0) {  // D-245: the real PlayStation pad's own right stick (+6 / +7, 128 centre) and L2 (+8)
        const uint8_t* smp = (const uint8_t*)data + (size_t)(n - 1) * kPsSample;
        NoteLook(fmaxf(fabsf(smp[6] - 128.f), fabsf(smp[7] - 128.f)) / 127.f);
        g_realPsL2 = smp[8];
        g_realPsAt = GetTickCount64();
    }
    XINPUT_STATE xs{};
    MergedState(&xs);
    const bool readFailed = !fake && n <= 0;  // (the real handle gave nothing: no DualSense)
    if (n <= 0) {
        PsNeutral((uint8_t*)data, true);
        n = 1;
    }
    ++g_psReads;
    for (int i = 0; i < n; ++i) {
        uint8_t* smp = (uint8_t*)data + (size_t)i * kPsSample;
        if (readFailed) {
            ++g_psRealOff;
        } else if (!fake && !smp[0x4c]) {  // a handle without a pad behind it: the virtual pad stands in
            ++g_psRealOff;
            static bool told = false;
            if (!told) {
                told = true;
                Log("vpad: the PlayStation pad handle 0x%x reads DISCONNECTED (no DualSense attached) - the virtual pad "
                    "stands in for it", (unsigned)h);
            }
            PsNeutral(smp, true);
        } else if (!fake) {
            ++g_psRealOn;
        }
        if (*(const uint32_t*)smp & 0x80000000u) {  // "intercepted" (the game window not in front): the game drops it
            ++g_psIntercepted;
            static bool told = false;
            if (!told) {
                told = true;
                Log("vpad: libScePad marks the PlayStation pad samples intercepted (bit 31: the game window is not in "
                    "front) - cleared, the game would drop them");
            }
            *(uint32_t*)smp &= 0x7fffffffu;
        }
    }
    // GoWR owner 2026-11-17 ("make touchpad work when playstation is selected (i only need emulated touchpad touch for like
    // right joystick press)"): the right controller's stick pressed = a finger on the touchpad (its middle: 1920 x 943 is
    // JediPad's default touchpad size, GoW 2018 D-262's layout - +0x34 count, +0x3c / +0x3e x / y, +0x40 id), which the
    // game reads as FingerOnTouchpad (the Combat HUD's "Touch" setting shows the bars). gowrvr.ini ps_touch_r3: 1 (default)
    // = the touch and R3 (lock-on / Spartan Rage with L3) as before, 2 = the touch only (no R3), 0 = off
    static const int touchMode = (int)config::GetFloat("ps_touch_r3", 1.f);
    bool touch = false;
    if (touchMode > 0 && !vr::WelcomeActive()) {
        const vr::InputSnapshot in = vr::XrInput();
        touch = in.focused && in.hand[1].active && in.hand[1].stickClick;
    }
    if (touch && touchMode == 2) xs.Gamepad.wButtons &= (WORD)~XINPUT_GAMEPAD_RIGHT_THUMB;
    static bool touchWas = false;
    static uint8_t touchId = 0;
    if (touch && !touchWas) {
        touchId = (uint8_t)((touchId + 1) & 0x7f);
        if (g_psTouches.fetch_add(1) < 3) Log("vpad: right stick pressed -> a finger on the PlayStation touchpad (ps_touch_r3 %d)", touchMode);
    }
    touchWas = touch;
    for (int i = 0; i < n; ++i) {
        uint8_t* smp = (uint8_t*)data + (size_t)i * kPsSample;
        PsMerge(smp, xs.Gamepad);
        if (touch && !smp[0x34]) {
            smp[0x34] = 1;
            *(uint16_t*)(smp + 0x3c) = 960;
            *(uint16_t*)(smp + 0x3e) = 471;
            smp[0x40] = touchId;
        }
    }
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 3)
        Log("vpad: PlayStation pad read (handle 0x%x, %d sample(s), %s)", (unsigned)h, n, fake ? "virtual" : "real + virtual");
    return n;
}

int hk_scePadGetControllerType(int h, int* type) {
    if (!IsPsHandle(h) || !type) return o_scePadGetControllerType ? o_scePadGetControllerType(h, type) : -1;
    if (!g_psFake.load() && g_realPsConnected.load()) {  // a real DualSense delivering samples: its own type
        const int rc = o_scePadGetControllerType(h, type);
        if (rc >= 0 && *type != 0) return rc;
    }
    *type = PsMode() ? 2 : 0;  // 2 = DualSense (the PlayStation mode), 0 = none (the Xbox mode)
    return 0;
}

int hk_scePadSetVibration(int h, void* param, void* a, void* b) {
    if (IsPsHandle(h) && PsMode() && param) {
        const uint8_t* m = (const uint8_t*)param;
        vr::XrRumble(m[0] / 255.f, m[1] / 255.f);
        static std::atomic<int> logs{0};
        if ((m[0] || m[1]) && logs.fetch_add(1) < 20)
            Log("vpad: rumble from PlayStation pad heavy %.2f light %.2f", m[0] / 255.f, m[1] / 255.f);
    }
    if (IsPsHandle(h) && g_psFake.load()) return 0;
    return o_scePadSetVibration ? o_scePadSetVibration(h, param, a, b) : 0;
}
int hk_scePadSetVibrationMode(int h, void* a, void* b, void* c) {
    return IsPsHandle(h) && g_psFake.load() ? 0 : o_scePadSetVibrationMode ? o_scePadSetVibrationMode(h, a, b, c) : 0;
}
int hk_scePadSetLightBar(int h, void* a, void* b, void* c) {
    return IsPsHandle(h) && g_psFake.load() ? 0 : o_scePadSetLightBar ? o_scePadSetLightBar(h, a, b, c) : 0;
}
int hk_scePadResetLightBar(int h, void* a, void* b, void* c) {
    return IsPsHandle(h) && g_psFake.load() ? 0 : o_scePadResetLightBar ? o_scePadResetLightBar(h, a, b, c) : 0;
}
// GoWR owner 2026-11-17 ("import the ps5 dualsense haptics ... psvr2 sense controllers"; "apply the adaptive triggers to
// psvr2 controllers"): scePadSetTriggerEffect(handle, const ScePadTriggerEffectParam*) - the PlayStation SDK's layout
// (PSVR2Toolkit common/pad_trigger_effect.h): triggerMask (0x01 L2, 0x02 R2), 7 padding, command[2] (L2, R2) of 56 bytes
// each (mode uint32 0..6, 4 padding, 48 parameter bytes). In the PlayStation mode each set trigger's command goes to the
// PS VR2 controllers (input/psvr2tk: the real triggers with PSVR2Toolkit, else vibration).
// GoWR owner 2026-11-28 ("i didnt notice any adaptive triggers" - every session in the Xbox mode). STATIC (GoWR): the one
// sender FUN_140473830 (SCR_AdaptiveTrigger::FUN_140ccb770, the resets FUN_1404736c0 / FUN_140473c40 / FUN_140473cf0) is
// gated only by the game's "Adaptive triggers" setting byte DAT_1424c427a (FUN_140384c30), then hands the ACTIVE pad's
// handle (DAT_143ac5eb8 vfunc 0x70) to the scePadSetTriggerEffect wrapper FUN_140695570 - in the Xbox mode that is the Xbox
// pad's (DxPad), not the PlayStation handle, so the old "PlayStation handle + PlayStation mode" test dropped every effect.
// Now every call's effect goes to the PS VR2 triggers, in either mode; only a real DualSense's own handle also gets it
int hk_scePadSetTriggerEffect(int h, void* param, void* a, void* b) {
    if (param) {
        const uint8_t* p = (const uint8_t*)param;
        // (GoWR owner 2026-11-28, the stuck trigger: every CHANGE is logged now, up to 80 - was the first 8 calls)
        static uint8_t last[2][56] = {};
        bool changed = false;
        for (int t = 0; t < 2; ++t)
            if (p[0] & (1 << t)) {  // (the mode and its data: the padding after the mode holds leftover stack bytes)
                uint8_t cur[56] = {};
                uint32_t mode = 0;
                memcpy(&mode, p + 8 + t * 56, 4);
                static const int kLen[7] = {0, 2, 3, 3, 10, 4, 11};
                memcpy(cur, &mode, 4);
                if (mode <= 6) memcpy(cur + 8, p + 8 + t * 56 + 8, kLen[mode]);
                if (memcmp(last[t], cur, 56) != 0) {
                    memcpy(last[t], cur, 56);
                    changed = true;
                }
            }
        static std::atomic<int> logs{0};
        if (changed && logs.fetch_add(1) < 80) {
            char hex[3 * 32 + 1] = {};
            for (int i = 0; i < 32; ++i) sprintf_s(hex + 3 * i, 4, "%02x ", p[i]);
            Log("vpad: scePadSetTriggerEffect (handle 0x%x = %s, %s mode; mask 0x%02x, mode L2 %u R2 %u) %s... -> the PS VR2 "
                "triggers", (unsigned)h, IsPsHandle(h) ? "the PlayStation pad" : "the active pad (Xbox)",
                PsMode() ? "PlayStation" : "Xbox", p[0], *(const uint32_t*)(p + 8), *(const uint32_t*)(p + 64), hex);
        }
        for (int t = 0; t < 2; ++t)
            if (p[0] & (1 << t)) Psvr2TriggerEffect(t, p + 8 + t * 56);
    }
    if (!IsPsHandle(h) || g_psFake.load()) return 0;  // (not a PlayStation pad's handle: nothing for libScePad)
    return o_scePadSetTriggerEffect ? o_scePadSetTriggerEffect(h, param, a, b) : 0;
}

struct PsFn { const char* name; void* hook; void** orig; bool required; };
PsFn g_psFns[] = {
    {"scePadOpen", (void*)&hk_scePadOpen, (void**)&o_scePadOpen, true},
    {"scePadRead", (void*)&hk_scePadRead, (void**)&o_scePadRead, true},
    {"scePadGetControllerType", (void*)&hk_scePadGetControllerType, (void**)&o_scePadGetControllerType, true},
    {"scePadSetVibration", (void*)&hk_scePadSetVibration, (void**)&o_scePadSetVibration, true},
    {"scePadSetVibrationMode", (void*)&hk_scePadSetVibrationMode, (void**)&o_scePadSetVibrationMode, true},
    {"scePadSetLightBar", (void*)&hk_scePadSetLightBar, (void**)&o_scePadSetLightBar, true},
    {"scePadResetLightBar", (void*)&hk_scePadResetLightBar, (void**)&o_scePadResetLightBar, true},
    {"scePadSetTriggerEffect", (void*)&hk_scePadSetTriggerEffect, (void**)&o_scePadSetTriggerEffect, false},  // (optional)
};
using PFN_GetProcAddress = FARPROC(WINAPI*)(HMODULE, LPCSTR);
PFN_GetProcAddress o_GetProcAddress = nullptr;
bool IsScePadModule(HMODULE m) {
    char path[MAX_PATH];
    if (!m || !GetModuleFileNameA(m, path, MAX_PATH)) return false;
    const char* b = strrchr(path, '\\');
    return _stricmp(b ? b + 1 : path, "libScePad.dll") == 0;
}
FARPROC WINAPI hk_GetProcAddress(HMODULE m, LPCSTR n) {
    FARPROC r = o_GetProcAddress(m, n);
    if (!r || !n || IS_INTRESOURCE(n) || !IsScePadModule(m)) return r;
    for (PsFn& f : g_psFns) {
        if (strcmp(n, f.name) != 0) continue;
        *f.orig = (void*)r;
        if (f.required) Log("vpad: the game looked up libScePad %s - hooked (%d of 7)", f.name, ++g_psHooks);
        else Log("vpad: the game looked up libScePad %s - hooked (DualSense adaptive triggers -> PS VR2)", f.name);
        return (FARPROC)f.hook;
    }
    return r;
}

bool VrPad(XINPUT_GAMEPAD& p) {
    ZeroMemory(&p, sizeof(p));
    return VrGamepad(&p);
}


// The real XInput user 0 merged with the VR controllers (the Xbox pad, and the PlayStation pad's content)
// diagnostic `pad`: a gamepad state held for some time (the test harness drives menus / gameplay with it)
SRWLOCK g_injLock = SRWLOCK_INIT;
XINPUT_GAMEPAD g_inj{};
ULONGLONG g_injUntil = 0;
// after the first injection XInput user 0 stays a connected (idle) pad: the game checks a disconnected slot only every
// few seconds, so a 150 ms press on an absent pad was never seen (harness only - nothing changes without `pad`)
std::atomic<bool> g_injConnected{false};

// 2018 vpad: what the game received last - the player's stick (combat_gowr: walking on after an attack) and the block
// button (drawbody: the shield fold)
std::atomic<int> g_playerLX{0}, g_playerLY{0};
std::atomic<unsigned> g_gameButtons{0};
std::atomic<int> g_gameLT{0};  // D-078: the left trigger (aim) the game last received
DWORD Noted(XINPUT_STATE* st, DWORD rc, bool vpadOn = false) {
    if (rc == ERROR_SUCCESS && st) {
        XINPUT_GAMEPAD& g = st->Gamepad;
        // D-064: the player's own stick (before the recovery nudge) for the held-attack movement (combat)
        g_playerLX = g.sThumbLX;
        g_playerLY = g.sThumbLY;
        if (vpadOn) {
            if (fp::CombatBlockMove()) { g.sThumbLX = 0; g.sThumbLY = 0; }  // D-200 (the mod still sees the player's stick)
            // D-064: F1 attack recovery -> locomotion like walking (no post-attack "delay stance" and its sound): a small
            // forward push while the player's stick rests (the position is held meanwhile, so Kratos does not step)
            if (const float nudge = fp::CombatStickNudge(); nudge > 0.f && abs(g.sThumbLX) < 8000 && abs(g.sThumbLY) < 8000)
                g.sThumbLY = Axis(nudge);
        }
        g_gameButtons = g.wButtons;
        g_gameLT = g.bLeftTrigger;
    }
    return rc;
}

// GoW 2018 D-287 (a Valve Index player: "with Xbox controls nothing works in game - the hands move, the panel pointer works;
// PlayStation fixes it"): the Xbox path reaches the game only through its import slots of this DLL. Another module can write
// its own hook over them later - Steam Input does for a controller it knows (Index controllers are Steam Input devices; PS
// VR2 / Quest controllers are not) - and its virtual pad, idle while the controllers serve the VR session, is all the game
// reads. ImportWatch (1 Hz) takes such a slot back and calls that hook from ours: the game still gets what that module gives,
// then the VR pad merged in. A call coming back into our export from it goes straight to the real function (t_xiDepth)
std::atomic<void*> g_aboveGet{nullptr}, g_aboveSet{nullptr};
thread_local int t_xiDepth = 0;
DWORD ReadPadAbove(DWORD user, XINPUT_STATE* st, void* real) {
    if (void* above = g_aboveGet.load(std::memory_order_relaxed)) {
        ++t_xiDepth;
        const DWORD r = ((PFN_GetState)above)(user, st);
        --t_xiDepth;
        return r;
    }
    return ((PFN_GetState)real)(user, st);
}

std::atomic<bool> g_padA{false};  // GoW 2018 D-331: the pads' own A as it arrived (before a welcome window takes it)
std::atomic<bool> g_vrDrove{false};  // the VR controllers drove the game's pad at least once this session

DWORD MergedState(XINPUT_STATE* st, void* real) {
    DWORD rc = ReadPadAbove(0, st, real ? real : g_real_XInputGetState);
    if (rc == ERROR_SUCCESS)  // D-245: a real pad's right stick, before the VR pad is merged in
        NoteLook(fmaxf(fabsf(st->Gamepad.sThumbRX / 32767.f), fabsf(st->Gamepad.sThumbRY / 32767.f)));
    // D-331: a real pad's / Steam Input's A, before anything is merged. While a welcome window is up, A closes it
    // (vr/panel_gowr.cpp) and is not the game's (jump / interact) - as the VR controllers send the game nothing then -
    // and until it is released (the press that closed the last window does not reach the game afterwards as a new one)
    {
        g_padA = rc == ERROR_SUCCESS && (st->Gamepad.wButtons & XINPUT_GAMEPAD_A);
        static bool swallowA = false;
        if (!g_padA.load()) swallowA = false;
        else if (vr::WelcomeActive()) swallowA = true;
        if (rc == ERROR_SUCCESS && (vr::WelcomeActive() || swallowA)) st->Gamepad.wButtons &= (WORD)~XINPUT_GAMEPAD_A;
    }
    {
        AcquireSRWLockShared(&g_injLock);
        const bool on = GetTickCount64() < g_injUntil;
        const XINPUT_GAMEPAD inj = g_inj;
        ReleaseSRWLockShared(&g_injLock);
        if (!on && g_injConnected.load() && rc != ERROR_SUCCESS) {
            ZeroMemory(st, sizeof(*st));
            st->dwPacketNumber = g_packet;
            rc = ERROR_SUCCESS;
        }
        if (on) {
            if (rc != ERROR_SUCCESS) { ZeroMemory(st, sizeof(*st)); rc = ERROR_SUCCESS; }
            st->Gamepad.wButtons |= inj.wButtons;
            st->Gamepad.bLeftTrigger = std::max(st->Gamepad.bLeftTrigger, inj.bLeftTrigger);
            st->Gamepad.bRightTrigger = std::max(st->Gamepad.bRightTrigger, inj.bRightTrigger);
            st->Gamepad.sThumbLX = AddAxis(st->Gamepad.sThumbLX, inj.sThumbLX);
            st->Gamepad.sThumbLY = AddAxis(st->Gamepad.sThumbLY, inj.sThumbLY);
            st->Gamepad.sThumbRX = AddAxis(st->Gamepad.sThumbRX, inj.sThumbRX);
            st->Gamepad.sThumbRY = AddAxis(st->Gamepad.sThumbRY, inj.sThumbRY);
            st->dwPacketNumber = ++g_packet;
        }
    }
    if (!g_enabled.load()) return Noted(st, rc);
    AcquireSRWLockExclusive(&g_lock);
    XINPUT_GAMEPAD v;
    const bool vrOn = VrPad(v);
    static bool wasOn = false;
    if (vrOn != wasOn) {
        wasOn = vrOn;
        Log("vpad: VR controllers %s the game's pad (real pad %s, polls %llu)", vrOn ? "now drive" : "no longer drive",
            rc == ERROR_SUCCESS ? "connected" : "absent", (unsigned long long)g_polls.load());
    }
    if (vrOn) g_vrDrove = true;
    // GoWR owner 2026-11-17 ("it keeps disconnecting my controller during the game it shows like a message"; owner log:
    // "VR controllers no longer drive the game's pad (real pad absent)" whenever the session left FOCUSED - the SteamVR
    // dashboard - or the controller input went stale for 250 ms during a load): with no real pad, XInput user 0 then read
    // ERROR_DEVICE_NOT_CONNECTED and the game showed its "controller disconnected" message. As GoW 2018 D-111 did for a pad
    // switch, the pad stays connected and idle instead - while VR runs, once the VR controllers drove it this session
    if (!vrOn && rc != ERROR_SUCCESS && g_vrDrove.load() && vr::XrRunning()) {
        ZeroMemory(st, sizeof(*st));
        st->dwPacketNumber = g_packet;
        rc = ERROR_SUCCESS;
        static bool told = false;
        if (!told) {
            told = true;
            Log("vpad: VR controllers paused (dashboard / headset off / a stall) - the game's pad stays connected and idle "
                "(no \"controller disconnected\")");
        }
    }
    if (vrOn) {
        if (rc != ERROR_SUCCESS) ZeroMemory(st, sizeof(*st));
        XINPUT_GAMEPAD& g = st->Gamepad;
        g.wButtons |= v.wButtons;
        g.bLeftTrigger = g.bLeftTrigger > v.bLeftTrigger ? g.bLeftTrigger : v.bLeftTrigger;
        g.bRightTrigger = g.bRightTrigger > v.bRightTrigger ? g.bRightTrigger : v.bRightTrigger;
        g.sThumbLX = AddAxis(g.sThumbLX, v.sThumbLX);
        g.sThumbLY = AddAxis(g.sThumbLY, v.sThumbLY);
        g.sThumbRX = AddAxis(g.sThumbRX, v.sThumbRX);
        g.sThumbRY = AddAxis(g.sThumbRY, v.sThumbRY);
        g_rightX = g.sThumbRX / 32767.f;
        // (first person: the left stick is turned to the view by vrmap_gowr, 2018 D-235 rule)
        if (memcmp(&g, &g_last, sizeof(g)) != 0) {
            g_last = g;
            ++g_packet;
        }
        st->dwPacketNumber = rc == ERROR_SUCCESS ? st->dwPacketNumber + g_packet : g_packet;
        rc = ERROR_SUCCESS;  // the VR controllers are a connected pad
    }
    ReleaseSRWLockExclusive(&g_lock);
    return Noted(st, rc, true);
}

}  // namespace

extern "C" DWORD WINAPI gowrvr_XInputGetState(DWORD user, XINPUT_STATE* st) {
    if (t_xiDepth) return ((PFN_GetState)g_real_XInputGetState)(user, st);  // D-287: back from the hook above ours
    if (user < 4) ++g_pollsUser[user];
    if (++g_polls <= 3)
        Log("vpad: XInputGetState polled user=%lu thread=%lu (poll %llu)", user, GetCurrentThreadId(),
            (unsigned long long)g_polls.load());
    if (user != 0 || !st) return ((PFN_GetState)g_real_XInputGetState)(user, st);
    if (PsActive() && g_enabled.load()) {
        // D-111: the pads go to the game through its PlayStation pad; XInput user 0 stays connected but neutral, so
        // switching modes never shows the game's "controller disconnected" message
        ZeroMemory(st, sizeof(*st));
        st->dwPacketNumber = g_packet;
        return ERROR_SUCCESS;
    }
    return MergedState(st);
}

// D-216 (owner 2018: "make the Epic Games version work"): another build of the game may read the pad through
// XInputGetStateEx (ordinal 100) or ask XInputGetCapabilities first - the virtual pad answers there too (the Steam GoWR.exe
// imports ordinals 2 and 3 only)
extern "C" DWORD WINAPI gowrvr_XInputGetStateEx(DWORD user, XINPUT_STATE* st) {
    if (!g_real_ord100) return ERROR_DEVICE_NOT_CONNECTED;
    if (user != 0 || !st) return ((PFN_GetState)g_real_ord100)(user, st);
    if (PsActive() && g_enabled.load()) {
        ZeroMemory(st, sizeof(*st));
        st->dwPacketNumber = g_packet;
        return ERROR_SUCCESS;
    }
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 3) Log("vpad: the game reads XInputGetStateEx - the virtual pad merges there too (D-216)");
    return MergedState(st, g_real_ord100);
}
extern "C" DWORD WINAPI gowrvr_XInputGetCapabilities(DWORD user, DWORD flags, XINPUT_CAPABILITIES* c) {
    using PFN_Caps = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);
    const DWORD rc = g_real_XInputGetCapabilities ? ((PFN_Caps)g_real_XInputGetCapabilities)(user, flags, c)
                                                  : ERROR_DEVICE_NOT_CONNECTED;
    if (user != 0 || rc == ERROR_SUCCESS || !c || !g_enabled.load() || PsActive()) return rc;
    ZeroMemory(c, sizeof(*c));  // the virtual pad: a standard gamepad on user 0
    c->Type = XINPUT_DEVTYPE_GAMEPAD;
    c->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
    c->Gamepad.wButtons = 0xF3FF;
    c->Gamepad.bLeftTrigger = c->Gamepad.bRightTrigger = 0xFF;
    c->Gamepad.sThumbLX = c->Gamepad.sThumbLY = c->Gamepad.sThumbRX = c->Gamepad.sThumbRY = 0x7FFF;
    return ERROR_SUCCESS;
}

extern "C" DWORD WINAPI gowrvr_XInputSetState(DWORD user, XINPUT_VIBRATION* vib) {
    if (t_xiDepth) return ((PFN_SetState)g_real_XInputSetState)(user, vib);  // D-287
    DWORD rc;
    if (void* above = g_aboveSet.load(std::memory_order_relaxed)) {
        ++t_xiDepth;
        rc = ((PFN_SetState)above)(user, vib);
        --t_xiDepth;
    } else {
        rc = ((PFN_SetState)g_real_XInputSetState)(user, vib);
    }
    if (user == 0 && vib) {
        const float heavy = vib->wLeftMotorSpeed / 65535.f, light = vib->wRightMotorSpeed / 65535.f;
        vr::XrRumble(heavy, light);
        static std::atomic<int> logs{0};
        if ((heavy > 0.f || light > 0.f) && logs.fetch_add(1) < 20)
            Log("vpad: rumble from the Xbox pad heavy %.2f light %.2f", heavy, light);
        if (rc != ERROR_SUCCESS) return ERROR_SUCCESS;  // no real pad: the VR controllers took it
    }
    return rc;
}

// GoWR owner 2026-11-28 ("make the log say if the controller isn't working and what is the possible fix"): once a second
// (ImportWatch), while VR runs, the controllers' path checked end to end - the runtime's session, each controller as the
// runtime reports it, its tracking, and whether the game really reads the pad the VR controllers feed. A problem is logged
// once it has lasted 10 s ("controllers: PROBLEM - ... Possible fix: ..."), again every 5 minutes while it lasts, and
// "controllers: OK again" when it clears. STATIC (GoWR FUN_1405e26e0, the Xbox pad reader): it calls GetForegroundWindow
// first and drops the pad - returning before XInputGetState - while another window is in front (flag 0x144e6b964 set), so
// in the Xbox mode a window in front of the game's stops every controller input; the PlayStation reader has no such test.
namespace {
struct CtrlProblem {
    const char* id;
    ULONGLONG since = 0;   // first second it was seen (0 = not now)
    ULONGLONG lastLog = 0; // last PROBLEM line
    bool reported = false;
};
CtrlProblem g_ctrl[7] = {{"session"}, {"left"}, {"right"}, {"track-left"}, {"track-right"}, {"game-xbox"}, {"game-ps"}};
std::atomic<int> g_ctrlLines{0};

const char* SystemFamily(const char* sys) {
    char low[128] = {};
    for (int i = 0; sys && sys[i] && i < 127; ++i) low[i] = (char)tolower((unsigned char)sys[i]);
    if (strstr(low, "playstation") || strstr(low, "psvr") || strstr(low, "sony") || strstr(low, "vr2")) return "psvr2";
    if (strstr(low, "quest") || strstr(low, "oculus") || strstr(low, "meta")) return "quest";
    if (strstr(low, "index") || strstr(low, "valve")) return "index";
    return "other";
}

// one problem: present now or not; logs on the transitions (10 s debounce, 5 min repeat)
void CtrlTick(int k, bool present, ULONGLONG now, const char* what, const char* fix) {
    CtrlProblem& p = g_ctrl[k];
    if (!present) {
        if (p.reported && g_ctrlLines.fetch_add(1) < 200)
            Log("controllers: OK again - %s (was a problem for %llu s)", p.id, (unsigned long long)((now - p.since) / 1000));
        p.since = 0;
        p.reported = false;
        return;
    }
    if (!p.since) p.since = now;
    if (now - p.since < 10000) return;
    if (!p.reported || now - p.lastLog >= 300000) {
        p.reported = true;
        p.lastLog = now;
        if (g_ctrlLines.fetch_add(1) < 200)
            Log("controllers: PROBLEM - %s (%llu s so far). Possible fix: %s", what, (unsigned long long)((now - p.since) / 1000), fix);
    }
}

void ControllerCheck() {
    static ULONGLONG lastTick = 0;
    static uint64_t polls0 = 0, ps0 = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - lastTick < 1000) return;
    lastTick = now;
    const uint64_t polls = g_polls.load(), psr = g_psReads.load();
    // the game's reads in the last ~10 s (a ring of 10 one-second samples)
    static uint64_t ringX[10] = {}, ringP[10] = {};
    static int ri = 0;
    ringX[ri] = polls - polls0;
    ringP[ri] = psr - ps0;
    ri = (ri + 1) % 10;
    polls0 = polls;
    ps0 = psr;
    uint64_t readsX = 0, readsP = 0;
    for (int i = 0; i < 10; ++i) { readsX += ringX[i]; readsP += ringP[i]; }

    if (!vr::XrRunning() || !g_enabled.load()) {  // VR off / the virtual pad off: nothing to judge, every timer reset
        for (int k = 0; k < 7; ++k) CtrlTick(k, false, now, "", "");
        return;
    }
    const vr::InputSnapshot in = vr::XrInput();
    const char* fam = SystemFamily(vr::XrSystemName());
    // 1. the session: not FOCUSED = the runtime's own menu has the input (every value neutral)
    CtrlTick(0, !in.focused, now,
             "the headset's own menu has the controllers (SteamVR dashboard / Quest menu open, or the headset is off "
             "your face) - the game gets no controller input meanwhile",
             "close the dashboard / menu (the controller's system button), put the headset on");
    const bool focused = in.focused;
    // 2. each controller as the runtime reports it (only judged while focused: unfocused, every value is neutral)
    static const char* kNoCtrlFix[4] = {
        "turn the controller on (hold its PlayStation button) and check it shows in SteamVR; in the PlayStation VR2 App "
        "re-pair it if needed; then restart the game with SteamVR already running",
        "turn the controller on / wake it, check the Meta Quest Link app (Settings > General > OpenXR Runtime: Meta Quest "
        "Link) or, with Virtual Desktop, that VDXR is selected in the Streamer; then restart the game",
        "turn the controller on (system button) and check it shows in SteamVR; re-pair it in SteamVR > Devices if needed",
        "turn the controller on and check your VR runtime (SteamVR / Meta Quest Link / Virtual Desktop) shows it; then "
        "restart the game with the runtime already running"};
    const int fi = !strcmp(fam, "psvr2") ? 0 : !strcmp(fam, "quest") ? 1 : !strcmp(fam, "index") ? 2 : 3;
    for (int h = 0; h < 2; ++h) {
        const bool none = focused && (!in.hand[h].active || !in.profile[h][0]);
        char what[160];
        sprintf_s(what, "the VR runtime reports no %s controller (headset '%s')", h ? "right" : "left", vr::XrSystemName());
        CtrlTick(1 + h, none, now, what, kNoCtrlFix[fi]);
        // 3. connected but not tracked (no grip pose)
        const bool lost = focused && in.hand[h].active && in.profile[h][0] && !in.hand[h].gripValid;
        sprintf_s(what, "the %s controller is connected but not tracked (no position from the runtime)", h ? "right" : "left");
        CtrlTick(3 + h, lost, now, what,
                 !strcmp(fam, "index") ? "keep it in view of the base stations; check its battery; F8 re-centres the view"
                                       : "keep it in view of the headset's cameras (in front of you, not behind your back); "
                                         "check its battery; F8 re-centres the view");
    }
    // 4. the game reads the pad the VR controllers feed (only while at least one controller is usable)
    const bool usable = focused && ((in.hand[0].active && in.profile[0][0]) || (in.hand[1].active && in.profile[1][0]));
    const bool ps = PsActive();
    bool xboxDead = false;
    const char* xboxWhat = "";
    const char* xboxFix = "";
    if (usable && !ps && readsX == 0) {
        xboxDead = true;
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        if (pid != GetCurrentProcessId()) {
            xboxWhat = "the game reads no controller input: another window is in front of the game's window (in the Xbox "
                       "mode the game ignores every pad while it is not the active window)";
            xboxFix = "click the game's window on your desktop (or Alt+Tab to it) once; or switch Controller buttons to "
                      "PlayStation in the VR panel / F12 (that mode works in the background)";
        } else {
            xboxWhat = "the game reads no controller input in the Xbox mode although its window is in front (something "
                       "else may have taken the game's XInput, e.g. Steam Input or a controller tool)";
            xboxFix = "in Steam: God of War Ragnarok > Properties > Controller > Disable Steam Input; close controller tools "
                      "(DS4Windows, reWASD, ...); or switch Controller buttons to PlayStation in the VR panel / F12";
        }
    }
    CtrlTick(5, xboxDead, now, xboxWhat, xboxFix);
    bool psDead = false;
    const char* psWhat = "";
    if (usable && PsMode() && !ps) {
        psDead = true;
        psWhat = "PlayStation buttons are selected but the game's PlayStation pad is not available to the mod (libScePad "
                 "not hooked, or the game opened no PlayStation pad)";
    } else if (usable && ps && readsP == 0) {
        psDead = true;
        psWhat = "PlayStation buttons are selected but the game reads no PlayStation pad input";
    }
    CtrlTick(6, psDead, now, psWhat, "switch Controller buttons to Xbox in the VR panel / F11");
    // once: the first healthy state, so a log shows the path worked
    static bool okOnce = false;
    if (!okOnce && usable && !xboxDead && !psDead && in.hand[0].gripValid && in.hand[1].gripValid) {
        okOnce = true;
        Log("controllers: OK - left '%s', right '%s', headset '%s' (%s); the game reads the %s pad (%llu reads in 10 s)",
            in.profile[0], in.profile[1], vr::XrSystemName(), fam, ps ? "PlayStation" : "Xbox",
            (unsigned long long)(ps ? readsP : readsX));
    }
}
}  // namespace

// D-287: once a second (command thread)
void ImportWatch() {
    ControllerCheck();
    {   // (above, PadDevicesSeh) the game's pad devices: 1 s and 3 s after a mode switch, then every 30 s / 60 s
        static ULONGLONG devAt = 0;
        const ULONGLONG t = GetTickCount64(), sw = g_padModeAt.load();
        const bool due = (sw && t - sw >= 1000 && devAt < sw + 1000) || (sw && t - sw >= 3000 && devAt < sw + 3000) ||
                         t - devAt >= (PsMode() ? 30000ull : 60000ull);
        if (due && g_psHooks.load() >= 7) {
            devAt = t;
            PadDevicesSeh(false, true);
        }
    }
    HMODULE exe = GetModuleHandleW(nullptr), self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&ImportWatch, &self);
    struct W { unsigned short ord; void* hook; std::atomic<void*>* above; const char* what; };
    const W w[] = {{2, (void*)&gowrvr_XInputGetState, &g_aboveGet, "XInputGetState"},
                   {3, (void*)&gowrvr_XInputSetState, &g_aboveSet, "XInputSetState"}};
    for (const W& x : w) {
        if (void* p = x.above->load()) {  // a module whose hook we call was unloaded since: not called any more
            HMODULE m = nullptr;
            if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)p, &m)) {
                *x.above = nullptr;
                Log("vpad: a hook above ours (%p) is gone - not called any more (D-287)", p);
            }
        }
        void* foreign = nullptr;
        const int n = ReclaimImportOrdinal(exe, "xinput", x.ord, x.hook, self, &foreign);
        if (!n || !foreign) continue;
        x.above->store(foreign);
        static std::atomic<int> logs{0};
        if (logs.fetch_add(1) < 20) {
            char mod[MAX_PATH] = "?";
            HMODULE m = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)foreign, &m) && m)
                GetModuleFileNameA(m, mod, MAX_PATH);
            Log("vpad: the game's %s slot was hooked over by %s (%p) - taken back, that hook is called from ours (D-287)", x.what, mod, foreign);
        }
    }
    static ULONGLONG last = 0;
    static uint64_t polls0 = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - last < 60000) return;
    last = now;
    const uint64_t p = g_polls.load(), d = p - polls0;
    polls0 = p;
    if (g_enabled.load() && !PsActive())
        Log("vpad: Xbox pad mode - the game read the pad %llu times in the last minute%s (D-287)", (unsigned long long)d,
            d ? "" : " - NOTHING reaches the game this way");
    static uint64_t ps0 = 0, on0 = 0, off0 = 0, ic0 = 0;
    const uint64_t ps = g_psReads.load(), on = g_psRealOn.load(), off = g_psRealOff.load(), ic = g_psIntercepted.load();
    if (g_enabled.load() && PsActive())
        Log("vpad: PlayStation pad mode - the game read its PlayStation pad %llu times in the last minute%s (%s handle 0x%x: "
            "samples connected %llu, disconnected -> virtual %llu, intercepted -> cleared %llu)", (unsigned long long)(ps - ps0),
            ps - ps0 ? "" : " - NOTHING reaches the game this way", g_psFake.load() ? "virtual" : "real",
            (unsigned)g_psHandle.load(), (unsigned long long)(on - on0), (unsigned long long)(off - off0),
            (unsigned long long)(ic - ic0));
    ps0 = ps; on0 = on; off0 = off; ic0 = ic;
}

void SetLocomotionYaw(float rad) { g_locoYaw = rad; }
float RightStickX() { return g_rightX.load(); }
void SetCameraSteer(bool on, float x, float y) {
    g_steerOn = on;
    g_steerX = x;
    g_steerY = y;
}
void SetTurnMode(bool f1, bool snap, float speed) {
    g_turnF1 = f1;
    g_turnSnap = snap;
    g_turnSpeed = speed;
}
bool Aiming() { return VrAiming(); }
float TurnStickX(float x) {  // (vrmap_gowr: F1 turning) smooth = scaled by turn_speed; snap = the camera steer only
    if (!g_turnF1.load()) return x;
    if (g_turnSnap.load()) return g_steerOn.load() ? g_steerX.load() : 0.f;
    return x * g_turnSpeed.load();
}
float CameraSteerX() { return g_steerOn.load() ? g_steerX.load() : 0.f; }
float CameraSteerY() { return g_steerOn.load() ? g_steerY.load() : 0.f; }
float LocomotionYaw() { return g_locoYaw.load(); }

void SetPadMode(int mode) {
    if (g_padMode.exchange(mode) == mode) return;
    g_padModeAt = GetTickCount64();
    vr::XrRumble(0.f, 0.f);  // a running rumble belongs to the old pad (the trigger effects reach PS VR2 in both modes)
    config::SetFloat("pad_mode", (float)mode);
    Log("vpad: pad mode -> %s (%s) - live: the game's active pad and button icons follow within a frame",
        mode ? "PlayStation (the game's own PlayStation pad)" : "Xbox (XInput user 0)",
        !mode ? "as before"
        : g_psHooks.load() < 7 ? "NOT AVAILABLE - the game has no PlayStation pad this session (it never loaded libScePad: its "
                                 "\"libScePad runtime is missing\" start-up error); the Xbox pad stays in use"
        : g_psFake.load() ? "virtual PlayStation pad" : "merged into the connected PlayStation pad");
}
int PadMode() { return g_padMode.load(); }
void PlayerLeftStick(float* x, float* y) {
    *x = g_playerLX.load() / 32767.f;
    *y = g_playerLY.load() / 32767.f;
}
bool GameBlockHeld() { return (g_gameButtons.load() & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0; }
float GameLeftTrigger() { return g_gameLT.load() / 255.f; }
bool PlayerAimInput() {
    if (GameLeftTrigger() > 0.3f) return true;  // the VR aim trigger (vrmap's latch) or an Xbox pad's LT
    if (g_realPsL2.load() > 76 && GetTickCount64() - g_realPsAt.load() < 250) return true;  // a PlayStation pad's L2
    static const int key = (int)config::GetFloat("aim_key", (float)VK_LCONTROL);  // owner 2018: the keyboard aims with Left Ctrl
    if (key <= 0 || !(GetAsyncKeyState(key) & 0x8000)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
bool ExternalLookActive() { return GetTickCount64() - g_extLookAt.load() < 150; }

// GoW 2018 D-331 (owner: "a way to close the welcome windows without VR controllers - keyboard or gamepad; make it work with
// Steam Input"): a real gamepad's A / Cross held now. Three sources, so every way a pad reaches the game counts:
// - the pads' own A as it reached the game through XInput (g_padA, MergedState): a real Xbox pad, and Steam Input's
//   virtual Xbox pad (Steam Input gives a PlayStation / Switch / other pad to the game as XInput); the VR controllers send
//   nothing while a welcome window is up (vrmap_gowr VrGamepad), so they are not in it then;
// - XInput user 0 read directly (while the PlayStation pad mode keeps the game's XInput neutral), every 50 ms;
// - the real PlayStation pad's own Cross from the game's scePadRead (either pad mode).
// (A keyboard key from Steam Input's keyboard bindings reaches GetAsyncKeyState - vr/panel_gowr.cpp reads Enter.)
bool PadConfirmHeld() {
    if (g_padA.load()) return true;
    const ULONGLONG now = GetTickCount64();
    if ((g_realPsBtn.load() & 0x4000) && now - g_realPsBtnAt.load() < 300) return true;
    static std::atomic<ULONGLONG> lastPoll{0};
    static std::atomic<bool> xiA{false};
    if (g_real_XInputGetState && now - lastPoll.load() >= 50) {
        lastPoll = now;
        XINPUT_STATE xs{};
        xiA = ((PFN_GetState)g_real_XInputGetState)(0, &xs) == ERROR_SUCCESS && (xs.Gamepad.wButtons & XINPUT_GAMEPAD_A);
    }
    return xiA.load();
}

namespace {
// D-245: the mouse's movement as the game reads it (raw input) - turning the camera with the mouse
using PFN_GetRawInputData = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
PFN_GetRawInputData o_GetRawInputData = nullptr;
UINT WINAPI hk_GetRawInputData(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT header) {
    const UINT r = o_GetRawInputData(h, cmd, data, size, header);
    if (cmd == RID_INPUT && data && r != (UINT)-1 && r >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
        const RAWINPUT* in = (const RAWINPUT*)data;
        if (in->header.dwType == RIM_TYPEMOUSE && !(in->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) &&
            labs(in->data.mouse.lLastX) + labs(in->data.mouse.lLastY) >= 2)
            g_extLookAt = GetTickCount64();
    }
    return r;
}
}  // namespace

void VpadInstall() {
    HMODULE exe = GetModuleHandleW(nullptr);
    const bool gpa = PatchImport(exe, "KERNEL32.dll", "GetProcAddress", (void*)&hk_GetProcAddress, (void**)&o_GetProcAddress);
    g_padMode = config::GetFloat("pad_mode", 0.f) > 0.5f ? 1 : 0;
    const bool ri = PatchImport(exe, "USER32.dll", "GetRawInputData", (void*)&hk_GetRawInputData, (void**)&o_GetRawInputData);
    Log("vpad: raw input (mouse look) %s (D-245)", ri ? "watched" : "NOT watched");
    Log("vpad: libScePad look-ups %s; pad mode %s (VR settings panel: Controller buttons; F10 Xbox / F11 PlayStation)",
        gpa ? "watched (PlayStation pad emulation)" : "NOT watched - Xbox only", PsMode() ? "PlayStation" : "Xbox");
}

void PadInject(unsigned buttons, int ms, float lx, float ly, float rx, float ry, float lt, float rt) {
    AcquireSRWLockExclusive(&g_injLock);
    g_inj = XINPUT_GAMEPAD{};
    g_inj.wButtons = (WORD)buttons;
    g_inj.sThumbLX = Axis(lx);
    g_inj.sThumbLY = Axis(ly);
    g_inj.sThumbRX = Axis(rx);
    g_inj.sThumbRY = Axis(ry);
    g_inj.bLeftTrigger = Trig(lt);
    g_inj.bRightTrigger = Trig(rt);
    g_injUntil = GetTickCount64() + (ULONGLONG)(ms > 0 ? ms : 0);
    ReleaseSRWLockExclusive(&g_injLock);
    g_injConnected = true;
    Log("vpad: injected pad 0x%04x for %d ms (sticks %.2f %.2f / %.2f %.2f, triggers %.2f %.2f) | polls user 0 %llu, 1 %llu, "
        "2 %llu, 3 %llu", buttons, ms, lx, ly, rx, ry, lt, rt, (unsigned long long)g_pollsUser[0].load(),
        (unsigned long long)g_pollsUser[1].load(), (unsigned long long)g_pollsUser[2].load(),
        (unsigned long long)g_pollsUser[3].load());
}

void VpadEnable(bool on) {
    g_enabled = on;
    Log("vpad: VR controllers as the game's pad %s", on ? "ON" : "off");
}

uint64_t VpadPolls() { return g_polls.load(); }

}  // namespace gowvr::input
