#pragma once

struct ID3D12Device;

namespace gowvr::diag {

// GoWR crash log (port of GoW 2018 diag/crashlog, D-099 / D-112): a vectored exception LOGGER for exceptions inside
// GoWR.exe, the mod, its detour pages and the D3D12 runtime (never handles them), and crash reports -
// gowrvr_logs\crash_reports\crash_<date>.txt written when the game really crashes (the unhandled-exception filter, ours
// first, the game's own crash handler chained behind it): PC / GPU / headset, mod and game build, the mod's state, the
// crash address, registers, stack and the last log lines - without the user name. Players send that file.
void InstallCrashLog();
void CrashNoteDevice(ID3D12Device* dev);  // device creation: the GPU and its driver for the report
// Command thread (1 Hz): our filter stays first (a newer one is chained behind it).
void CrashKeepFilter();
void CrashReportTest();  // command "crashreport": a sample report (no crash)
// Where the main thread is in the stereo frame (1 eye 0 kick, 2 between, 3 eye 1 kick, 4 other kick work, 0 outside).
void CrashSetPhase(int phase);
int CrashPhase();

}  // namespace gowvr::diag
