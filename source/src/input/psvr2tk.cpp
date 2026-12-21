// The game's DualSense adaptive-trigger effects on PS VR2 Sense controllers (see psvr2tk.h).
//
// PSVR2Toolkit (BnuuySolutions, MIT) replaces Sony's SteamVR driver for the PS VR2 with one that drives the Sense
// controllers' adaptive triggers on PC; apps reach it through its C API DLL (projects/psvr2_toolkit_capi):
//   int  psvr2_toolkit_init()                      claims a slot in the driver's shared memory (0 = OK)
//   bool psvr2_toolkit_get_driver_active()
//   int  psvr2_toolkit_set_trigger_effect(VRControllerType (uint8: 0 Left, 1 Right, 2 Both),
//                                         const ScePadTriggerEffectCommand&)   - blocks until the driver takes it
// The loader (psvr2_toolkit_capi_loader) finds the DLL from GetTempPathA() + "psvr2tk_capi_path.txt" (a folder) +
// "psvr2_toolkit_capi.dll"; the same here. ScePadTriggerEffectCommand is the PlayStation SDK's (common/pad_trigger_effect.h):
// mode (uint32) + 4 padding + 48 parameter bytes = 56 - exactly what the game hands scePadSetTriggerEffect, per trigger.
// If that path file is missing, the DLL is also looked for where the toolkit's guide puts it: the PlayStation VR2 App's
// SteamVR_Plug-In\bin\win64 (Steam's folder from the registry).
//
// GoWR owner 2026-11-17 ("psvr2 toolkit should be installed"): the owner's PS VR2 App folder holds a toolkit driver from
// before v1.0.0 (one driver_playstation_vr2.dll, no psvr2_toolkit_capi.dll; strings "PlayStation VR2 Toolkit (DriverEx)",
// "[IPC_SERVER] ..."). Those releases (v0.1.x - v0.2.x) reach apps only through a TCP server in the driver on port 3364
// (`mov ecx, 3364` before its bind; protocol = the repo's psvr2_toolkit_legacy_ipc_server/ipc_protocol.h): header
// {uint16 type, (2 padding), int32 dataLen}, handshake type 2 {uint16 ipcVersion, (2), uint32 pid} -> type 3 {uint8 result
// (1 = success), (1), uint16 serverVersion}, and the trigger effects as types 6..12 (off, feedback, weapon, vibration,
// multiple-position feedback, slope feedback, multiple-position vibration) of {uint8 controller (0 L, 1 R, 2 both),
// parameters}. The server handles ONE command per recv, so each is one send, spaced out. There is no haptics (PCM) command
// before v1.0.0: with such a toolkit the adaptive triggers work, the motor haptics need v1.0.0 Experimental or newer.
#include "psvr2tk.h"
#include "triggerrules.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../vr/xr.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "Ws2_32.lib")
#include <atomic>
#include <cstdio>
#include <cmath>
#include <cstring>

namespace gowvr::input {
namespace {

constexpr int kCmd = 56;
SRWLOCK g_lock = SRWLOCK_INIT;
uint8_t g_cmd[2][kCmd] = {};    // the newest effect per trigger (0 = L2 / left, 1 = R2 / right)
bool g_dirty[2] = {false, false};
HANDLE g_wake = nullptr;
std::atomic<bool> g_started{false};
std::atomic<bool> g_active{false};

using PFN_Init = int (*)();
using PFN_Active = bool (*)();
using PFN_SetTrigger = int (*)(uint8_t, const void*);
using PFN_WritePcm = int (*)(uint8_t, const unsigned char*);
HMODULE g_dll = nullptr;
PFN_Init p_init = nullptr;
PFN_Active p_active = nullptr;
PFN_SetTrigger p_set = nullptr;
PFN_Init p_waitPcm = nullptr;  // int psvr2_toolkit_wait_for_pcm(): blocks until the driver wants the next 32 samples
PFN_WritePcm p_writePcm = nullptr;
bool g_inited = false;
ULONGLONG g_nextTry = 0;

const char* ModeName(uint32_t m) {
    static const char* k[] = {"off", "feedback", "weapon", "vibration", "multiple-position feedback", "slope feedback",
                              "multiple-position vibration"};
    return m <= 6 ? k[m] : "?";
}

// The C API DLL: the toolkit's own path file (its loader's way), else the PlayStation VR2 App's driver folder under Steam
bool FileExists(const char* p) {
    const DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool FindCapiDll(char* out, size_t cap) {
    char tmp[MAX_PATH], file[MAX_PATH * 2];
    const DWORD n = GetTempPathA(MAX_PATH, tmp);
    if (n && n < MAX_PATH) {
        sprintf_s(file, "%spsvr2tk_capi_path.txt", tmp);
        FILE* f = nullptr;
        if (!fopen_s(&f, file, "rb") && f) {
            char dir[MAX_PATH] = {};
            if (!fgets(dir, sizeof(dir), f)) dir[0] = 0;
            fclose(f);
            size_t len = strlen(dir);
            while (len && (dir[len - 1] == '\r' || dir[len - 1] == '\n' || dir[len - 1] == ' ')) dir[--len] = 0;
            if (len) {
                sprintf_s(out, cap, "%s\\psvr2_toolkit_capi.dll", dir);
                if (FileExists(out)) return true;
            }
        }
    }
    char steam[MAX_PATH] = "C:\\Program Files (x86)\\Steam";
    DWORD sz = sizeof(steam), type = 0;
    char reg[MAX_PATH] = {};
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath", RRF_RT_REG_SZ, &type, reg, &sz) == ERROR_SUCCESS &&
        reg[0])
        strcpy_s(steam, reg);
    sprintf_s(out, cap, "%s\\steamapps\\common\\PlayStation VR2 App\\SteamVR_Plug-In\\bin\\win64\\psvr2_toolkit_capi.dll", steam);
    return FileExists(out);
}

// ---- PSVR2Toolkit before v1.0.0: its driver's TCP IPC server (127.0.0.1:3364) - adaptive triggers only -----------------
namespace legacy {
SOCKET g_sock = INVALID_SOCKET;
ULONGLONG g_nextTry = 0;
bool g_wsa = false;
int g_serverVersion = 0;

void Close() {
    if (g_sock != INVALID_SOCKET) closesocket(g_sock);
    g_sock = INVALID_SOCKET;
}
bool SendCmd(uint16_t type, const void* data, int32_t len) {
    if (g_sock == INVALID_SOCKET || len < 0 || len > 48) return false;
    uint8_t buf[8 + 48] = {};
    memcpy(buf, &type, 2);  // (2 padding bytes: the header is not packed)
    memcpy(buf + 4, &len, 4);
    if (len) memcpy(buf + 8, data, (size_t)len);
    const int total = 8 + len;
    if (send(g_sock, (const char*)buf, total, 0) != total) {
        Log("psvr2tk: the toolkit's IPC connection was lost (send error %d) - reconnecting in 10 s", WSAGetLastError());
        Close();
        return false;
    }
    Sleep(8);  // (the server reads one command per recv: never two in one packet)
    return true;
}
bool RecvAll(uint8_t* p, int n) {
    while (n > 0) {
        const int r = recv(g_sock, (char*)p, n, 0);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}
// Worker thread: connected and handshaken (retried every 10 s)
bool Ready() {
    if (g_sock != INVALID_SOCKET) return true;
    const ULONGLONG now = GetTickCount64();
    if (now < g_nextTry) return false;
    g_nextTry = now + 10000;
    if (!g_wsa) {
        WSADATA w{};
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return false;
        g_wsa = true;
    }
    g_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_sock == INVALID_SOCKET) return false;
    BOOL noDelay = TRUE;
    setsockopt(g_sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&noDelay, sizeof(noDelay));
    DWORD timeout = 1000;
    setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(3364);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(g_sock, (const sockaddr*)&a, sizeof(a)) != 0) {  // (refused at once when nothing listens)
        static bool told = false;
        if (!told) {
            told = true;
            Log("psvr2tk: no PSVR2Toolkit IPC server on 127.0.0.1:3364 (error %d) - an older toolkit is not running either "
                "(SteamVR with the toolkit's driver must be running)", WSAGetLastError());
        }
        Close();
        return false;
    }
    uint8_t hs[8] = {};
    const uint16_t version = 1;  // (the oldest: the server accepts any client version up to its own; triggers are unversioned)
    const uint32_t pid = GetCurrentProcessId();
    memcpy(hs, &version, 2);
    memcpy(hs + 4, &pid, 4);
    uint8_t resp[12] = {};
    if (!SendCmd(2, hs, 8) || !RecvAll(resp, 12)) {
        Log("psvr2tk: the toolkit's IPC server on port 3364 did not answer the handshake");
        Close();
        return false;
    }
    uint16_t rtype = 0, sver = 0;
    memcpy(&rtype, resp, 2);
    memcpy(&sver, resp + 10, 2);
    if (rtype != 3 || resp[8] != 1) {
        Log("psvr2tk: the toolkit's IPC handshake failed (reply type %u, result %u, server IPC version %u)", rtype, resp[8], sver);
        Close();
        return false;
    }
    g_serverVersion = sver;
    Log("psvr2tk: connected to an older PSVR2Toolkit (before v1.0.0, IPC version %u on 127.0.0.1:3364) - the game's "
        "adaptive-trigger effects go to the real triggers; the motor haptics need PSVR2Toolkit v1.0.0 Experimental or newer",
        sver);
    return true;
}
// One trigger's ScePadTriggerEffectCommand (56 bytes) as the legacy command for that controller
bool SetTrigger(int hand, const uint8_t* cmd) {
    uint8_t b[12];
    int n = 1;
    const int type = LegacyTriggerMessage(hand, cmd, b, &n);  // (triggerrules.h, checked against the toolkit's source)
    return SendCmd((uint16_t)type, b, n);
}
}  // namespace legacy

// Worker thread: load the toolkit (once it is there), claim a slot. False: not usable now (retried every 10 s)
bool ToolkitReady() {
    if (g_inited) return true;
    const ULONGLONG now = GetTickCount64();
    if (now < g_nextTry) return false;
    g_nextTry = now + 10000;
    if (config::GetFloat("psvr2_toolkit", 1.f) < 0.5f) return false;
    if (!g_dll) {
        char path[MAX_PATH * 2];
        if (!FindCapiDll(path, sizeof(path))) {
            static bool told = false;
            if (!told) {
                told = true;
                Log("psvr2tk: no PSVR2Toolkit C API (v1.0.0+: %%TEMP%%\\psvr2tk_capi_path.txt, or psvr2_toolkit_capi.dll in the "
                    "PlayStation VR2 App's SteamVR_Plug-In\\bin\\win64) - an older toolkit's IPC (port 3364) is tried for "
                    "the adaptive triggers; without one they are felt as vibration");
            }
            return false;
        }
        g_dll = LoadLibraryExA(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!g_dll) {
            Log("psvr2tk: %s did not load (error %lu) - vibration instead", path, GetLastError());
            return false;
        }
        p_init = (PFN_Init)GetProcAddress(g_dll, "psvr2_toolkit_init");
        p_active = (PFN_Active)GetProcAddress(g_dll, "psvr2_toolkit_get_driver_active");
        p_set = (PFN_SetTrigger)GetProcAddress(g_dll, "psvr2_toolkit_set_trigger_effect");
        p_waitPcm = (PFN_Init)GetProcAddress(g_dll, "psvr2_toolkit_wait_for_pcm");
        p_writePcm = (PFN_WritePcm)GetProcAddress(g_dll, "psvr2_toolkit_write_pcm");
        Log("psvr2tk: PSVR2Toolkit C API loaded (%s): init %s, driver_active %s, set_trigger_effect %s, PCM haptics %s",
            path, p_init ? "yes" : "MISSING", p_active ? "yes" : "MISSING", p_set ? "yes" : "MISSING",
            p_waitPcm && p_writePcm ? "yes" : "MISSING");
        if (!p_init || !p_active || !p_set) { g_nextTry = ~0ull; return false; }  // another API version: never again
    }
    const int r = p_init();
    if (r != 0) {
        Log("psvr2tk: psvr2_toolkit_init = %d (-1 driver inactive, -2 no slot) - retried in 10 s, vibration meanwhile", r);
        return false;
    }
    g_inited = true;
    Log("psvr2tk: connected to the PSVR2Toolkit driver - the game's adaptive-trigger effects go to the Sense controllers' "
        "real triggers");
    return true;
}

// ---- PCM haptics: a ring of 3 kHz samples (pushed by hapticsfwd), sent 32 at a time when the driver asks ----------------
constexpr int kRing = 4096, kChunk = 32;
SRWLOCK g_pcmLock = SRWLOCK_INIT;
struct PcmRing {
    float l[kRing], r[kRing];
    uint64_t head = 0, tail = 0;  // written / read sample counts
};
PcmRing g_ring[kPcmSources];  // one per haptics source (the game's own engine, Wwise Motion) - summed when sent
std::atomic<bool> g_pcmThread{false};
std::atomic<uint64_t> g_pcmChunks{0}, g_pcmDropped{0};

DWORD WINAPI PcmThread(void*) {
    static const float gain = fminf(fmaxf(config::GetFloat("haptics_pcm_gain", 1.f), 0.f), 4.f);
    Log("psvr2tk: PCM haptics thread running (3000 Hz, %d-sample chunks, gain %.2f)", kChunk, gain);
    for (;;) {
        if (!g_active.load()) { Sleep(50); continue; }
        if (p_waitPcm() != 0) { Sleep(5); continue; }  // (driver inactive / timeout)
        float l[kChunk] = {}, r[kChunk] = {};
        int n = 0;
        AcquireSRWLockExclusive(&g_pcmLock);
        for (PcmRing& q : g_ring) {
            int k = 0;
            for (; k < kChunk && q.tail < q.head; ++k, ++q.tail) {
                l[k] += q.l[q.tail % kRing];
                r[k] += q.r[q.tail % kRing];
            }
            if (k > n) n = k;
        }
        ReleaseSRWLockExclusive(&g_pcmLock);
        if (!n) continue;  // nothing to play: the actuators stay still
        unsigned char bl[kChunk], br[kChunk];
        bool any = false;
        for (int i = 0; i < kChunk; ++i) {
            auto s8 = [&](float v) {
                const int q = (int)lrintf(fminf(fmaxf(v * gain, -1.f), 1.f) * 127.f);
                return (unsigned char)(int8_t)q;
            };
            bl[i] = s8(l[i]);
            br[i] = s8(r[i]);
            any = any || bl[i] || br[i];
        }
        if (!any) continue;
        p_writePcm(0, bl);  // VRControllerType Left
        p_writePcm(1, br);  // Right
        if (g_pcmChunks.fetch_add(1) < 3) Log("psvr2tk: PCM haptics chunk sent to the Sense controllers");
    }
}

// GoWR owner 2026-11-28 ("when i have the adaptive triggers idk why but it gets stuck and always on, and also i think only
// on the left one"; owner log: every effect the game set was L2 only (mask 0x01) - VIBRATION from position 8 of 9, amplitude
// 6, 10 Hz: on a DualSense it buzzes only while L2 is pulled past ~90 %). The older PSVR2Toolkit's IPC played it whatever
// the trigger did - always on. Now a vibration effect (VIBRATION, MULTIPLE_POSITION_VIBRATION) goes to the real trigger
// only while that trigger is pulled into its zone (the DualSense rule, as the mod's own fallback in vr/xr.cpp already
// does) and "off" otherwise, re-checked every 15 ms while such an effect is set. gowrvr.ini trigger_vibration_gate 0 = off
bool VibrationOpen(int h, const uint8_t* cmd, bool wasOpen) {
    uint32_t mode = 0;
    memcpy(&mode, cmd, 4);
    const vr::InputSnapshot in = vr::XrInput();
    const float t = in.focused && in.hand[h].active ? in.hand[h].trigger : 0.f;
    const uint8_t* d = cmd + 8;
    if (mode == 3) {
        if (!d[1] || !d[2]) return false;
        const float thr = fmaxf((float)(d[0] > 9 ? 9 : d[0]) / 9.f, 0.03f);
        return wasOpen ? t >= thr - 0.04f : t >= thr;
    }
    if (mode == 6) {
        const int z = (int)(t * 9.999f);
        return d[0] && t > 0.02f && d[1 + (z < 0 ? 0 : z > 9 ? 9 : z)] != 0;
    }
    return true;
}
bool IsVibrationMode(const uint8_t* cmd) {
    uint32_t mode = 0;
    memcpy(&mode, cmd, 4);
    return mode == 3 || mode == 6;
}

// GoWR owner 2026-11-30 ("make adaptive triggers work on the psvr2 controllers i think they work but im not sure"): the
// command `triggertest` (gowrvr_logs\cmd.txt) - for 6 s both triggers get a weapon effect (a hard stop, then the break), so
// the real triggers can be felt without waiting for the game's own effect; then the game's effects are back
std::atomic<ULONGLONG> g_testUntil{0};

DWORD WINAPI Worker(void*) {
    static const bool on = config::GetFloat("trigger_haptics", 1.f) > 0.5f;
    static const bool gateOn = config::GetFloat("trigger_vibration_gate", 1.f) > 0.5f;
    bool gateOpen[2] = {false, false};
    bool gating = false, testWas = false, allowedWas = false;
    for (;;) {
        WaitForSingleObject(g_wake, gating ? 15 : allowedWas ? 250 : 1000);
        uint8_t cmd[2][kCmd], orig[2][kCmd];
        bool dirty[2];
        AcquireSRWLockExclusive(&g_lock);
        memcpy(cmd, g_cmd, sizeof(cmd));
        memcpy(dirty, g_dirty, sizeof(dirty));
        ReleaseSRWLockExclusive(&g_lock);
        memcpy(orig, cmd, sizeof(orig));
        const bool test = GetTickCount64() < g_testUntil.load();
        if (test)  // (before the rule below: nothing on other controllers)
            for (int h = 0; h < 2; ++h) {
                memset(cmd[h], 0, kCmd);
                cmd[h][0] = 2;  // weapon: start 2, end 6, strength 8
                cmd[h][8] = 2;
                cmd[h][9] = 6;
                cmd[h][10] = 8;
            }
        // GoWR owner 2026-11-30 ("make sure if people are not playing on psvr2 they will not have the haptics and adaptive
        // triggers enabled, unless playing on ps5 controller"): only PS VR2 Sense controllers, the trigger effects only while
        // the game has the headset (triggerrules.h); no other headset's player ever reaches the toolkit, and a PS5 controller
        // gets its own effects from the game's libScePad (vpad_gowr). When that ends (the SteamVR dashboard, VR off, other
        // controllers) both triggers are let go first - before, an effect set at that moment stayed on them. (The toolkit's
        // connection and its haptics follow the controllers only, not the focus)
        const bool isPsvr2 = vr::XrIsPsvr2();
        const bool allowed = SenseEffectsAllowed(isPsvr2, vr::XrInput().focused);
        if (!allowed) memset(cmd, 0, sizeof(cmd));  // (what the game sets meanwhile waits)
        if (allowed != allowedWas) {
            allowedWas = allowed;
            dirty[0] = dirty[1] = true;  // (allowed again: what the game has set now)
            if (!allowed) {
                const uint8_t off[kCmd] = {};
                for (int h = 0; h < 2; ++h) {
                    if (g_inited && p_set && p_active && p_active()) p_set((uint8_t)h, off);
                    else if (legacy::g_sock != INVALID_SOCKET) legacy::SetTrigger(h, off);
                    vr::XrTriggerEffect(h, 0, nullptr);
                }
            }
            static int logs = 0;
            if (logs++ < 40)
                Log("psvr2tk: DualSense effects on the Sense controllers %s", allowed ? "ON (PS VR2, the game has the headset)"
                    : "off - not PS VR2 Sense controllers, or the game does not have the headset (both triggers let go)");
        }
        if (test != testWas) {
            testWas = test;
            dirty[0] = dirty[1] = true;
            if (!test) Log("psvr2tk: triggertest over - the game's own effects are back");
        }
        gating = false;
        for (int h = 0; h < 2; ++h) {
            if (!gateOn || !IsVibrationMode(cmd[h])) { gateOpen[h] = false; continue; }
            gating = true;
            const bool open = VibrationOpen(h, cmd[h], gateOpen[h]);
            if (open != gateOpen[h]) { gateOpen[h] = open; dirty[h] = true; }
        }
        const bool psvr2 = on && isPsvr2;
        const bool tk = isPsvr2 && ToolkitReady() && p_active();
        if (tk && p_waitPcm && p_writePcm && !g_pcmThread.exchange(true))
            if (HANDLE t = CreateThread(nullptr, 0, PcmThread, nullptr, 0, nullptr)) CloseHandle(t);
        if (tk != g_active.load()) {
            g_active = tk;
            dirty[0] = dirty[1] = true;  // (re)send both - to the toolkit, or to the vibration fallback
            if (g_inited) Log("psvr2tk: driver %s", tk ? "active - real adaptive triggers" : "not active - vibration instead");
        }
        // an older toolkit (no C API): its IPC server, for the triggers only
        static const bool legacyOn = config::GetFloat("psvr2_toolkit", 1.f) > 0.5f;
        const bool lg = legacyOn && isPsvr2 && !tk && legacy::Ready();
        static bool lgWas = false;
        if (lg != lgWas) {
            lgWas = lg;
            dirty[0] = dirty[1] = true;
        }
        for (int h = 0; h < 2; ++h) {
            if (!dirty[h]) continue;
            uint32_t mode = 0;
            memcpy(&mode, cmd[h], 4);
            if (mode > 6) mode = 0;
            bool sent = false;
            // the real trigger: a vibration only while it is pulled into its zone (above); the game's effect stays as set
            uint8_t real[kCmd];
            memcpy(real, cmd[h], kCmd);
            const bool gatedOff = gateOn && IsVibrationMode(cmd[h]) && !gateOpen[h];
            if (gatedOff) memset(real, 0, kCmd);
            if (lg && on) {
                sent = legacy::SetTrigger(h, real);
                static std::atomic<int> logs{0};
                if (gatedOff || (gateOn && IsVibrationMode(cmd[h]))) {
                    static std::atomic<int> gl{0};
                    if (gl.fetch_add(1) < 40)
                        Log("psvr2tk: %s trigger vibration %s (pulled %s its zone)", h ? "right (R2)" : "left (L2)",
                            gatedOff ? "held off" : "on", gatedOff ? "outside" : "into");
                } else if (logs.fetch_add(1) < 60)
                    Log("psvr2tk: %s trigger -> %s (%u %u %u %u ...) via the toolkit's IPC%s", h ? "right (R2)" : "left (L2)",
                        ModeName(mode), cmd[h][8], cmd[h][9], cmd[h][10], cmd[h][11], sent ? "" : " - FAILED");
                if (sent) vr::XrTriggerEffect(h, 0, nullptr);
            }
            if (tk && on) {
                if (mode == 0 || gatedOff) memset(real, 0, kCmd);
                const int r = p_set((uint8_t)h, real);
                sent = r == 0;
                static std::atomic<int> logs{0};
                if (logs.fetch_add(1) < 12)
                    Log("psvr2tk: %s trigger -> %s (%u %u %u %u ...) = %d", h ? "right (R2)" : "left (L2)", ModeName(mode),
                        cmd[h][8], cmd[h][9], cmd[h][10], cmd[h][11], r);
                vr::XrTriggerEffect(h, 0, nullptr);  // (no vibration copy while the real trigger plays it)
            }
            if (!sent) vr::XrTriggerEffect(h, psvr2 ? (int)mode : 0, psvr2 && mode ? cmd[h] + 8 : nullptr);
            AcquireSRWLockExclusive(&g_lock);
            if (!test && !memcmp(g_cmd[h], orig[h], kCmd)) g_dirty[h] = false;  // (a newer one waits for the next pass)
            ReleaseSRWLockExclusive(&g_lock);
        }
    }
}

}  // namespace

void Psvr2TriggerEffect(int hand, const uint8_t* cmd) {
    if (hand < 0 || hand > 1) return;
    // only the mode and its data (at most 11 bytes, MULTIPLE_POSITION_VIBRATION): the rest of the game's command holds
    // leftover stack bytes (flat run 2026-11-28), which made every identical call a "new" effect
    uint8_t c[kCmd] = {};
    if (cmd) {
        uint32_t mode = 0;
        memcpy(&mode, cmd, 4);
        // the data each mode uses: feedback 2, weapon 3, vibration 3, multi-position feedback 10, slope 4, multi-position
        // vibration 11 bytes (off: none - its data is leftover memory too)
        static const int kLen[7] = {0, 2, 3, 3, 10, 4, 11};
        if (mode <= 6) {
            memcpy(c, &mode, 4);
            memcpy(c + 8, cmd + 8, kLen[mode]);
        }
    }
    AcquireSRWLockExclusive(&g_lock);
    const bool same = !memcmp(g_cmd[hand], c, kCmd);
    memcpy(g_cmd[hand], c, kCmd);
    if (!same) g_dirty[hand] = true;
    ReleaseSRWLockExclusive(&g_lock);
    Psvr2Start();
    if (g_wake) SetEvent(g_wake);
}

bool Psvr2ToolkitActive() { return g_active.load(); }

void Psvr2TriggerTest() {
    Log("psvr2tk: triggertest - both triggers get a weapon effect (stop at 2, break at 6, strength 8) for 6 s; PS VR2 Sense "
        "controllers %s, toolkit %s", vr::XrIsPsvr2() ? "yes" : "NO (nothing is sent)",
        g_active.load() ? "v1.0.0+ (C API)" : legacy::g_sock != INVALID_SOCKET ? "before v1.0.0 (IPC)" : "not connected");
    Psvr2Start();
    g_testUntil = GetTickCount64() + 6000;
    if (g_wake) SetEvent(g_wake);
}

void Psvr2Start() {
    if (!g_started.exchange(true)) {
        g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (HANDLE t = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr)) CloseHandle(t);
    }
}

bool Psvr2PcmReady() { return g_active.load() && g_pcmThread.load(); }

void Psvr2PcmPush(int source, const float* left, const float* right, int n) {
    if (n <= 0 || source < 0 || source >= kPcmSources) return;
    AcquireSRWLockExclusive(&g_pcmLock);
    PcmRing& q = g_ring[source];
    for (int i = 0; i < n; ++i) {
        q.l[q.head % kRing] = left[i];
        q.r[q.head % kRing] = right[i];
        ++q.head;
    }
    // at most ~85 ms behind (the game's clock and the controllers' drift apart slowly): the oldest samples go
    if (q.head - q.tail > 256) {
        g_pcmDropped += q.head - q.tail - 96;
        q.tail = q.head - 96;
    }
    ReleaseSRWLockExclusive(&g_pcmLock);
}

}  // namespace gowvr::input
