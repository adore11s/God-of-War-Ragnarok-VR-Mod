// gowrvr entry point (God of War Ragnarok). Loaded as an xinput1_4.dll proxy from the game directory: GoWR.exe imports
// XINPUT1_4.dll ordinals 2/3 statically.
// First log line is the RE-03 identity packet; a session without it is invalid.
#include <windows.h>
#include <ctime>
#include <cstring>
#include "core/log.h"
#include "core/config.h"
#include "core/target.h"
#include "core/addr.h"
#include "core/patch.h"
#include "core/detour.h"
#include "frame/d3d12_hooks.h"
#include "diag/cmd.h"
#include "stereo/rvseam.h"
#include "stereo/r1gowr.h"
#include "diag/crash_gowr.h"
#include "diag/loaddiag.h"
#include "stereo/postfx_gowr.h"
#include "stereo/sleyes.h"
#include "stereo/skinprev.h"
#include "stereo/audio_gowr.h"
#include "stereo/framealloc.h"
#include "fp/fp_gowr.h"
#include "fp/cheats_gowr.h"
#include "frame/rendersize_gowr.h"
#include "input/vpad_gowr.h"
#include "input/hapticsfwd.h"

#ifndef GOWVR_VERSION
#define GOWVR_VERSION "dev"
#endif

namespace proxy { bool LoadReal(); }

namespace {
HMODULE g_self = nullptr;
bool g_armed = false;

// GoW 2018 D-330: a local developer plugin, <game folder>\gowrvr_dev.dll (the owner's test tools - never part of a
// release: tools/make_release.ps1 stops a publish that holds any of it), loaded only with gowrvr.ini dev_plugin=1, a key
// the release's gowrvr.ini never has: a player's copy never loads a gowrvr_dev.dll, wherever it came from. Its own
// thread: it waits until this DllMain has returned (the loader lock) before loading.
DWORD WINAPI DevPluginThread(void*) {
    if (gowvr::config::GetFloat("dev_plugin", 0.f) < 0.5f) return 0;
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    if (wchar_t* s = wcsrchr(p, L'\\')) *s = 0;
    wcscat_s(p, L"\\gowrvr_dev.dll");
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) return 0;
    const HMODULE m = LoadLibraryW(p);
    gowvr::Log("dev plugin: %ls %s", p, m ? "loaded" : "could NOT be loaded");
    return 0;
}

// every hook of the mod. `early`: no thread can run game code yet, so none is suspended while patching
void InstallAll(bool early) {
    gowvr::diag::InstallCrashLog();
    gowvr::DetourEarlyInstall(early);
    gowvr::d3d::Install();
    gowvr::stereo::RvSeamInstall();
    gowvr::stereo::R1Install();
    gowvr::stereo::PostFxInstall();
    gowvr::stereo::SlEyesInstall();
    gowvr::stereo::SkinPrevInstall();
    gowvr::stereo::AudioInstall();  // GoW 2018 D-159 / D-162
    gowvr::stereo::FrameAllocInstall();
    gowvr::fp::FpInstall();
    gowvr::fp::CheatsInstall();  // GoWR owner 2026-12-09: the ENABLE CHEATS window's meter-setter hook (before the dev plugin)
    gowvr::frame::InstallRenderSize();
    gowvr::input::VpadInstall();
    gowvr::input::HapticsFwdInstall();  // the game's DualSense haptics -> PS VR2 (PSVR2Toolkit)
    gowvr::DetourEarlyInstall(false);
    gowvr::diag::StartCommandChannel();
    if (HANDLE h = CreateThread(nullptr, 0, DevPluginThread, nullptr, 0, nullptr)) CloseHandle(h);
    g_armed = true;
}

// D-187 (2026-12-27): a copy of the game whose code is still packed when this dll is loaded has nothing to find yet. It is
// unpacked before the game's own first instruction; what that start-up code (the C runtime) asks for first is _initterm_e,
// before any constructor of the game: that is the moment - one thread, nothing of the game run yet. (The runtime's question
// for the time, for its security cookie, is skipped when Windows has set the cookie; it is only the second chance, for a
// game that brings its own runtime.)
constexpr char kRuntime[] = "api-ms-win-crt-runtime-l1-1-0.dll", kKernel[] = "KERNEL32.dll";
using PFN_Initterm = int(__cdecl*)(void*, void*);
using PFN_GetTime = void(WINAPI*)(LPFILETIME);
PFN_Initterm o_Initterm = nullptr;
PFN_GetTime o_GetTime = nullptr;
int g_lateAsked = 0;  // (-1 = answered)
void LateStart(const char* who) {
    if (g_lateAsked < 0) return;
    const int ask = ++g_lateAsked;
    g_lateAsked = -1;  // (the search itself may ask for the time)
    gowvr::Log("addr: the game starts now (%s) - its code is searched again", who);
    const gowvr::AddrState st = gowvr::AddrInit();
    if (st == gowvr::AddrState::kNotReadable && ask < 8) {  // (the unpacker's own question)
        g_lateAsked = ask;
        return;
    }
    void* unused = nullptr;
    HMODULE game = GetModuleHandleW(nullptr);
    if (o_Initterm) gowvr::PatchImport(game, kRuntime, "_initterm_e", (void*)o_Initterm, &unused);
    if (o_GetTime) gowvr::PatchImport(game, kKernel, "GetSystemTimeAsFileTime", (void*)o_GetTime, &unused);
    if (st == gowvr::AddrState::kOn) InstallAll(true);
    else gowvr::Log("guard: %s -> fail closed, no hooks installed (flat game untouched)", gowvr::AddrBuildText());
}
int __cdecl hk_Initterm(void* first, void* last) {
    LateStart("_initterm_e");
    return o_Initterm(first, last);
}
void WINAPI hk_GetTime(LPFILETIME t) {
    o_GetTime(t);
    LateStart("GetSystemTimeAsFileTime");
}
bool WaitForStart() {
    HMODULE game = GetModuleHandleW(nullptr);
    const bool a = gowvr::PatchImport(game, kRuntime, "_initterm_e", (void*)&hk_Initterm, (void**)&o_Initterm);
    const bool b = gowvr::PatchImport(game, kKernel, "GetSystemTimeAsFileTime", (void*)&hk_GetTime, (void**)&o_GetTime);
    return a || b;
}

void OnAttach(bool staticLoad) {
    gowvr::LogOpen();
    {   // the release's default gowrvr.ini, written next to GoWR.exe on the first start (no launcher needed)
        static const char kDefaultIni[] =
#include "default_ini.inc"
            ;
        gowvr::config::CreateIfMissing(kDefaultIni);
    }
    wchar_t self[MAX_PATH], exe[MAX_PATH];
    GetModuleFileNameW(g_self, self, MAX_PATH);
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    // link time of THIS dll (PE header): __DATE__/__TIME__ only changed when this file was recompiled
    char linked[32] = "?";
    {
        const auto* dos = (const IMAGE_DOS_HEADER*)g_self;
        const auto* nt = (const IMAGE_NT_HEADERS*)((const uint8_t*)g_self + dos->e_lfanew);
        __time64_t ts = nt->FileHeader.TimeDateStamp;
        tm lt{};
        if (_localtime64_s(&lt, &ts) == 0) strftime(linked, sizeof(linked), "%Y-%m-%d %H:%M:%S", &lt);
    }
    gowvr::Log("gowrvr %s linked %s | dll=%ls | exe=%ls | pid=%lu | arch=x64 | static=%d", GOWVR_VERSION, linked, self,
               exe, GetCurrentProcessId(), staticLoad);

    if (!proxy::LoadReal()) gowvr::Log("proxy: FAILED to load the real xinput1_4.dll; XInput calls will crash");

    gowvr::TargetInfo t = gowvr::InspectTarget();
    gowvr::Log("identity: base=%p timestamp=0x%08x sizeOfImage=0x%08x entry=0x%08x", (void*)t.base, t.timeDateStamp,
               t.sizeOfImage, t.entryRva);

    gowvr::diag::InstallLoadDiag();  // before the guard and before vpad (its GetProcAddress hook chains onto this one)
    // D-187: every game address is found by its byte signatures; the mod runs when each one it needs was found (core/addr.h)
    // (addr_test is a test: 1 = start late as with packed code, 2 / 4 see AddrPretend)
    const int test = (int)gowvr::config::GetFloat("addr_test", 0.f);
    gowvr::AddrPretend(test);
    const gowvr::AddrState st = test & 1 ? gowvr::AddrState::kNotReadable : gowvr::AddrInit();
    if (st == gowvr::AddrState::kNotReadable && staticLoad && WaitForStart()) {
        gowvr::Log("addr: waiting for the game's first instruction");
        return;
    }
    if (st != gowvr::AddrState::kOn) {
        gowvr::Log("guard: %s -> fail closed, no hooks installed (flat game untouched)", gowvr::AddrBuildText());
        return;
    }
    // xinput1_4.dll is a static import of GoWR.exe: its DllMain runs before the game's entry point, so no game thread
    // exists yet (D-110: patch without suspending loader threads under the loader lock)
    InstallAll(staticLoad);
}
}  // namespace

BOOL WINAPI DllMain(HMODULE mod, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = mod;
        DisableThreadLibraryCalls(mod);
        OnAttach(reserved != nullptr);  // lpReserved non-null: loaded as a static import
    } else if (reason == DLL_PROCESS_DETACH) {
        gowvr::Log("detach: processTerminating=%d armed=%d presents=%llu", reserved != nullptr, g_armed,
                   (unsigned long long)gowvr::d3d::PresentCount());
        gowvr::LogClose();
    }
    return TRUE;
}
