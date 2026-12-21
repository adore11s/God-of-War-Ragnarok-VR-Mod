// D-099 crash log (owner: "find out why it crashed"; the 2026-10-04 crash was an access violation at GoW.exe+0x9a0d61,
// sub_1409a0cd0 - a draw's texture table read while recording render commands - known only from the Windows event log,
// without the bad address, the registers or the mod's state). A vectored handler logs the first exceptions whose
// instruction is inside GoW.exe: code, instruction RVA, the address read / written, every general register, the
// return addresses on the stack, the thread, the first-person mode and where the main thread was in the stereo
// frame (R1KickPhase). It never handles anything (EXCEPTION_CONTINUE_SEARCH): the game / its crash reporter see the
// exception as before. "first-chance": an exception the game catches itself would also be logged (at most 6 lines).
#include "crashlog.h"
#include "../core/log.h"
#include "../core/detour.h"
#include "../core/patch.h"
#include "../core/target.h"
#include "../core/addr.h"
#include "../fp/body.h"
#include "../fp/firstperson.h"
#include "../input/vpad.h"
#include "../stereo/r1.h"
#include "../vr/xr.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <intrin.h>

#ifndef GOWVR_VERSION
#define GOWVR_VERSION "dev"
#endif

#pragma intrinsic(_ReturnAddress)

namespace gowvr::diag {
namespace {

std::atomic<int> g_logged{0}, g_loggedMod{0};
uintptr_t g_base = 0, g_size = 0;
uintptr_t g_modBase = 0, g_modSize = 0;  // D-108: the mod's own DLL (its crash 2026-10-04 23:35 was not logged)

LONG CALLBACK CrashVeh(EXCEPTION_POINTERS* ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t rip = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    const bool inGame = g_base && rip >= g_base && rip < g_base + g_size;
    const bool inMod = g_modBase && rip >= g_modBase && rip < g_modBase + g_modSize;
    // D-117: the D3D11 runtime too (owner crash 2026-10-05 19:24 in d3d11.dll+0x193fe4 left no report: neither the
    // log line nor the top-level filter saw it) - its first few, with the GoW.exe / mod return addresses on the stack
    static uintptr_t d3dBase = 0, d3dSize = 0;
    if (!d3dBase) {
        if (HMODULE h = GetModuleHandleW(L"d3d11.dll")) {
            const auto* dd = (const IMAGE_DOS_HEADER*)h;
            d3dSize = ((const IMAGE_NT_HEADERS*)((const uint8_t*)h + dd->e_lfanew))->OptionalHeader.SizeOfImage;
            d3dBase = (uintptr_t)h;
        }
    }
    const bool inD3d = !inGame && !inMod && d3dBase && rip >= d3dBase && rip < d3dBase + d3dSize;
    if (!inGame && !inMod && !inD3d) return EXCEPTION_CONTINUE_SEARCH;  // drivers / Windows: not here
    static std::atomic<int> loggedD3d{0};
    // (the mod's own guarded reads - __try in probes / SEH readers - raise first-chance exceptions too: own budget)
    if ((inD3d ? loggedD3d : inMod ? g_loggedMod : g_logged).fetch_add(1) >= (inD3d ? 3 : inMod ? 4 : 6))
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t modB = inD3d ? d3dBase : inMod ? g_modBase : g_base;
    const CONTEXT* c = ep->ContextRecord;
    const ULONG_PTR* info = ep->ExceptionRecord->ExceptionInformation;
    const bool av = code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2;
    Log("CRASH (first-chance) 0x%08lx at %s+0x%llx (VA 0x%llx) %s 0x%llx | thread %lu | first-person mode %d, stereo "
        "kick phase %d (1 eye 0, 2 between, 3 eye 1, 4 other kick work, 0 outside)%s",
        code, inD3d ? "d3d11.dll" : inMod ? "VERSION.dll (mod)" : "GoW.exe", (unsigned long long)(rip - modB),
        (unsigned long long)(inD3d ? rip - d3dBase + 0x180000000ull : inMod ? rip - g_modBase + 0x180000000ull
                                                                       : rip - g_base + 0x140000000ull),
        av ? (info[0] == 0 ? "reading" : info[0] == 1 ? "writing" : "executing") : "-", av ? (unsigned long long)info[1] : 0ull,
        GetCurrentThreadId(), fp::FpMode(), stereo::R1KickPhase(),
        inMod ? " - may be a guarded read the mod handles itself" : "");
    Log("CRASH regs rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx", c->Rax, c->Rbx, c->Rcx, c->Rdx,
        c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    Log("CRASH regs r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx", c->R8, c->R9, c->R10, c->R11,
        c->R12, c->R13, c->R14, c->R15);
    // return addresses: stack values pointing into GoW.exe (the first 12 within 512 qwords)
    char buf[600];
    int n = 0, found = 0;
    const uintptr_t* sp = (const uintptr_t*)c->Rsp;
    for (int i = 0; i < 512 && found < 12; ++i) {
        uintptr_t v = 0;
        __try {
            v = sp[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        if (v > g_base + 0x1000 && v < g_base + g_size) {
            n += sprintf_s(buf + n, sizeof(buf) - n, " +0x%llx", (unsigned long long)(v - g_base));
            ++found;
        } else if (v > g_modBase + 0x1000 && v < g_modBase + g_modSize) {
            n += sprintf_s(buf + n, sizeof(buf) - n, " mod+0x%llx", (unsigned long long)(v - g_modBase));
            ++found;
        }
    }
    Log("CRASH stack (GoW.exe / mod return candidates):%s", found ? buf : " none");
    return EXCEPTION_CONTINUE_SEARCH;
}

// D-105 guard: sub_1409a0cd0(recorder, stageDesc, srvTable) records a draw's 16-slot shader-resource binding
// (command 0xff0f) when the stage descriptor says "type 2"; it reads the table without a null check. Crashes 2026-10-04
// 02:52 (D-099) and 22:44 (crash log: rbx = r15 + 4, r15 = 0 -> the table was NULL, not freed) - both in a cutscene a
// few seconds after F3 (cutscene first person) was switched on: a draw item whose material pass (+0xa8) has no table
// while its shader wants one. A null table now skips that one bind (that draw keeps the previous draw's textures for
// one frame) and is logged, instead of an access violation.
using PFN_BindSrvTable = void(__fastcall*)(int64_t recorder, char* stage, int64_t table);
PFN_BindSrvTable o_BindSrvTable = nullptr;
std::atomic<uint64_t> g_nullTables{0};
void __fastcall hk_BindSrvTable(int64_t recorder, char* stage, int64_t table) {
    if (table == 0 && stage && *stage == 2) {
        const uint64_t n = ++g_nullTables;
        if (n <= 5 || n % 1000 == 0)
            Log("guard: draw with a NULL texture table skipped (#%llu) - caller GoW+0x%llx, recorder %p, first-person mode %d, "
                "cinematic %d, stereo kick phase %d",
                (unsigned long long)n, (unsigned long long)((uintptr_t)_ReturnAddress() - g_base), (void*)recorder,
                fp::FpMode(), fp::InCinematic() ? 1 : 0, stereo::R1KickPhase());
        return;
    }
    o_BindSrvTable(recorder, stage, table);
}
const HookSite kBindSrvTable = {"BindSrvTable_guard", 0x1409a0cd0, 5,  // mov r11,rsp (3) + push r14 (2)
                                {0x4c, 0x8b, 0xdc, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xec, 0x58, 0x02, 0x00, 0x00, 0x48, 0x8b}};

// D-109: the 2026-10-05 crash went one field further: after two D-105 skips, sub_1401789f0 + 0x358 read the same draw
// item's pass +0xb8 table (r12 + 0x28 = param_3[5] -> [rbx], rbx = 0) - the item's material pass is not built at all
// (+0xa8 and +0xb8 null), again in a cutscene with F3 on. sub_1401789f0 dereferences pass+0xb8 unconditionally, so in
// the game's own frames no drawn item has it null. sub_1405b55b0(state, item, cache) sets up a draw item and returns
// whether its draw is recorded (caller sub_14060f070: `if (sub_1405b55b0(..)) sub_1405b53d0(..)`): an item whose pass
// (*item) has no +0xb8 table is now skipped whole - not drawn that frame - and logged.
using PFN_DrawState = uint64_t(__fastcall*)(int64_t* state, int64_t* item, int64_t cache);
PFN_DrawState o_DrawState = nullptr;
std::atomic<uint64_t> g_emptyPasses{0};
uint64_t __fastcall hk_DrawState(int64_t* state, int64_t* item, int64_t cache) {
    const uint8_t* pass = item ? (const uint8_t*)item[0] : nullptr;
    if (pass && *(const int64_t*)(pass + 0xb8) == 0) {
        const uint64_t n = ++g_emptyPasses;
        if (n <= 5 || n % 1000 == 0)
            Log("guard: draw item with an unbuilt material pass skipped (#%llu) - pass %p (+0xa8 %p), first-person mode %d, "
                "cinematic %d, stereo kick phase %d",
                (unsigned long long)n, (void*)pass, *(void* const*)(pass + 0xa8), fp::FpMode(), fp::InCinematic() ? 1 : 0,
                stereo::R1KickPhase());
        return 0;
    }
    return o_DrawState(state, item, cache);
}
const HookSite kDrawState = {"DrawState_guard", 0x1405b55b0, 5,  // mov [rsp+10h], rbx (5)
                             {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7c, 0x24, 0x20, 0x55}};

// ---- D-112 crash reports ------------------------------------------------------------------------------------------
// Collected ahead of time (a crashed process should do as little as possible): PC, GPU, user name (to remove it).
char g_os[96] = "?", g_cpu[96] = "?", g_ram[32] = "?", g_gpu[192] = "not created yet", g_user[64] = "";
std::atomic<bool> g_infoDone{false};

void CollectInfo() {
    if (g_infoDone.exchange(true)) return;
    using PFN_RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (auto rgv = (PFN_RtlGetVersion)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) {
        OSVERSIONINFOW v{sizeof(v)};
        if (rgv(&v) == 0) sprintf_s(g_os, "Windows %lu.%lu build %lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    }
    wchar_t cpu[96] = L"";
    DWORD sz = sizeof(cpu);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, cpu, &sz) == ERROR_SUCCESS)
        sprintf_s(g_cpu, "%ls", cpu);
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms)) sprintf_s(g_ram, "%.0f GB", ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0));
    GetEnvironmentVariableA("USERNAME", g_user, sizeof(g_user));
}

// the report text (static: no heap in a crashed process)
char g_rep[128 * 1024];
size_t g_repLen = 0;
void Add(const char* fmt, ...) {
    if (g_repLen >= sizeof(g_rep) - 1) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = _vsnprintf_s(g_rep + g_repLen, sizeof(g_rep) - g_repLen, _TRUNCATE, fmt, ap);
    va_end(ap);
    g_repLen = n < 0 ? sizeof(g_rep) - 1 : g_repLen + (size_t)n;
}
// a log line without the user name (paths like C:\Users\<name>\...)
void AddClean(const char* line, void*) {
    char out[400];
    size_t o = 0;
    const size_t ul = strlen(g_user);
    for (const char* p = line; *p && o < sizeof(out) - 8;) {
        if (ul > 1 && _strnicmp(p, g_user, ul) == 0) {
            memcpy(out + o, "<user>", 6);
            o += 6;
            p += ul;
        } else {
            out[o++] = *p++;
        }
    }
    out[o] = 0;
    Add("  %s\r\n", out);
}

// "Module.dll+0x1234" for an address (file name only - no folders)
void AddrName(uintptr_t a, char* out, size_t cap) {
    HMODULE m = nullptr;
    if (a && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCWSTR)a, &m) && m) {
        wchar_t p[MAX_PATH] = L"?";
        GetModuleFileNameW(m, p, MAX_PATH);
        const wchar_t* n = wcsrchr(p, L'\\');
        sprintf_s(out, cap, "%ls+0x%llx", n ? n + 1 : p, (unsigned long long)(a - (uintptr_t)m));
    } else {
        sprintf_s(out, cap, "0x%llx", (unsigned long long)a);
    }
}

const char* ExceptionName(DWORD c) {
    switch (c) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        case 0xE06D7363: return "C++ exception";
        case 0xC0000409: return "stack buffer overrun / fail fast";
        case 0xE0000001: return "TEST REPORT (command crashreport - no crash happened)";
        default: return "exception";
    }
}

void WriteCrashReport(EXCEPTION_POINTERS* ep) {
    CollectInfo();
    SYSTEMTIME t;
    GetLocalTime(&t);
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    const CONTEXT* c = ep->ContextRecord;
    const uintptr_t rip = (uintptr_t)er->ExceptionAddress;
    char where[160];
    AddrName(rip, where, sizeof(where));
    const bool inGame = g_base && rip >= g_base && rip < g_base + g_size;
    const bool inMod = g_modBase && rip >= g_modBase && rip < g_modBase + g_modSize;
    const TargetInfo ti = InspectTarget();
    g_repLen = 0;
    Add("God of War VR mod - crash report\r\n");
    Add("Please send this file to the mod's author with a few words on what you were doing.\r\n");
    Add("It holds no personal data: no user name, no files or folders outside the game.\r\n\r\n");
    Add("When:        %04u-%02u-%02u %02u:%02u:%02u\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    Add("Mod:         gowvr %s\r\n", GOWVR_VERSION);
    Add("Game:        GoW.exe stamp 0x%08x (%s)\r\n", ti.timeDateStamp, AddrBuildText());
    Add("Windows:     %s\r\n", g_os);
    Add("CPU:         %s, %s RAM\r\n", g_cpu, g_ram);
    Add("GPU:         %s\r\n", g_gpu);
    Add("Headset:     %s\r\n", vr::XrSystemName()[0] ? vr::XrSystemName() : "(no OpenXR session yet)");
    Add("VR:          %s; first person %s; pad %s; stereo phase %d\r\n", vr::XrRunning() ? "running" : "off",
        fp::FpMode() == 1 ? "F1 (gameplay)" : fp::FpMode() == 2 ? "F3 (cutscene)" : "off", input::PadMode() ? "PlayStation" : "Xbox",
        stereo::R1KickPhase());
    Add("\r\nCrash:       0x%08lx %s at %s (%s)\r\n", er->ExceptionCode, ExceptionName(er->ExceptionCode), where,
        inMod ? "inside the VR mod" : inGame ? "inside the game" : "inside another module");
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        Add("             %s address 0x%llx\r\n", er->ExceptionInformation[0] == 0 ? "reading" : er->ExceptionInformation[0] == 1 ? "writing" : "executing",
            (unsigned long long)er->ExceptionInformation[1]);
    Add("Thread:      %lu\r\n", GetCurrentThreadId());
    Add("Registers:   rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx\r\n", c->Rax, c->Rbx, c->Rcx,
        c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    Add("             r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx\r\n", c->R8, c->R9, c->R10, c->R11,
        c->R12, c->R13, c->R14, c->R15);
    Add("Stack (return address candidates):\r\n");
    const uintptr_t* sp = (const uintptr_t*)c->Rsp;
    int found = 0;
    for (int i = 0; i < 1024 && found < 24; ++i) {
        uintptr_t v = 0;
        __try {
            v = sp[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        const bool code = (v > g_base + 0x1000 && v < g_base + g_size) || (v > g_modBase + 0x1000 && v < g_modBase + g_modSize);
        if (!code) continue;
        char n[160];
        AddrName(v, n, sizeof(n));
        Add("  %s\r\n", n);
        ++found;
    }
    Add("\r\nLast lines of the mod's log:\r\n");
    LogRecent(&AddClean, nullptr);
    // gowrvr_logs\crash_reports\crash_<date>.txt next to GoW.exe
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (wchar_t* s = wcsrchr(path, L'\\')) *s = 0;
    wcscat_s(path, L"\\gowrvr_logs");
    CreateDirectoryW(path, nullptr);
    wcscat_s(path, L"\\crash_reports");
    CreateDirectoryW(path, nullptr);
    wchar_t file[64];
    swprintf_s(file, L"\\crash_%04u-%02u-%02u_%02u-%02u-%02u.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    wcscat_s(path, file);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(f, g_rep, (DWORD)g_repLen, &w, nullptr);
        FlushFileBuffers(f);
        CloseHandle(f);
    }
    Log("CRASH report written: gowrvr_logs\\crash_reports%ls (%s at %s)", file, ExceptionName(er->ExceptionCode), where);
}

// the top-level filter: ours first, then the game's own crash handler, then any other one that replaced ours
LPTOP_LEVEL_EXCEPTION_FILTER g_gameFilter = nullptr, g_otherFilter = nullptr;
std::atomic<int> g_reported{0};
thread_local bool t_inFilter = false;
LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    if (t_inFilter) return EXCEPTION_CONTINUE_SEARCH;  // a chained filter that calls back into ours
    t_inFilter = true;
    if (g_reported.fetch_add(1) == 0) {
        __try {
            WriteCrashReport(ep);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    LONG r = EXCEPTION_CONTINUE_SEARCH;
    if (LPTOP_LEVEL_EXCEPTION_FILTER g = g_gameFilter; g && g != CrashFilter) r = g(ep);
    if (r == EXCEPTION_CONTINUE_SEARCH)
        if (LPTOP_LEVEL_EXCEPTION_FILTER o = g_otherFilter; o && o != CrashFilter && o != g_gameFilter) r = o(ep);
    t_inFilter = false;
    return r;
}
// GoW.exe's own SetUnhandledExceptionFilter (its crash handler): kept behind ours instead of replacing it
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI hk_SetUEF(LPTOP_LEVEL_EXCEPTION_FILTER f) {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = g_gameFilter;
    if (f != CrashFilter) g_gameFilter = f;
    Log("crashlog: the game installed its crash handler %p - chained behind the mod's crash report", (void*)f);
    return prev;
}

}  // namespace

void CrashNoteDevice(ID3D11Device* dev) {
    if (!dev) return;
    IDXGIDevice* dx = nullptr;
    IDXGIAdapter* ad = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx)) && SUCCEEDED(dx->GetAdapter(&ad))) {
        DXGI_ADAPTER_DESC d{};
        LARGE_INTEGER umd{};
        ad->GetDesc(&d);
        char drv[48] = "?";
        if (SUCCEEDED(ad->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
            sprintf_s(drv, "%u.%u.%u.%u", (unsigned)HIWORD(umd.HighPart), (unsigned)LOWORD(umd.HighPart),
                      (unsigned)HIWORD(umd.LowPart), (unsigned)LOWORD(umd.LowPart));
        sprintf_s(g_gpu, "%ls, %.1f GB, driver %s", d.Description, d.DedicatedVideoMemory / (1024.0 * 1024.0 * 1024.0), drv);
        Log("crashlog: GPU %s", g_gpu);
    }
    if (ad) ad->Release();
    if (dx) dx->Release();
}

void CrashReportTest() {
    CONTEXT c{};
    RtlCaptureContext(&c);
    EXCEPTION_RECORD er{};
    er.ExceptionCode = 0xE0000001;
    er.ExceptionAddress = (void*)c.Rip;
    EXCEPTION_POINTERS ep{&er, &c};
    WriteCrashReport(&ep);
}

void CrashFilterKeep() {
    CollectInfo();
    // something else replaced the top-level filter: ours goes back in front, theirs is chained behind it
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(CrashFilter);
    if (prev && prev != CrashFilter && prev != g_gameFilter && prev != g_otherFilter) {
        g_otherFilter = prev;
        Log("crashlog: another crash handler (%p) was installed - chained behind the mod's crash report", (void*)prev);
    }
}

void InstallCrashGuards() {
    static bool done = false;
    if (done) return;
    done = true;
    const bool ok = DetourInstall(kBindSrvTable, (void*)&hk_BindSrvTable, (void**)&o_BindSrvTable);
    Log("guard: null texture-table guard (sub_1409a0cd0) %s", ok ? "installed" : "NOT installed");
    const bool ok2 = DetourInstall(kDrawState, (void*)&hk_DrawState, (void**)&o_DrawState);
    Log("guard: unbuilt material pass guard (sub_1405b55b0) %s", ok2 ? "installed" : "NOT installed");
}

void InstallCrashLog() {
    static bool done = false;
    if (done) return;
    done = true;
    const auto* base = (const uint8_t*)GetModuleHandleW(nullptr);
    const auto* dos = (const IMAGE_DOS_HEADER*)base;
    const auto* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    g_base = (uintptr_t)base;
    g_size = nt->OptionalHeader.SizeOfImage;
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&CrashVeh, &self) && self) {
        const auto* mdos = (const IMAGE_DOS_HEADER*)self;
        const auto* mnt = (const IMAGE_NT_HEADERS*)((const uint8_t*)self + mdos->e_lfanew);
        g_modBase = (uintptr_t)self;
        g_modSize = mnt->OptionalHeader.SizeOfImage;
    }
    AddVectoredExceptionHandler(0, CrashVeh);
    Log("crashlog: exceptions inside GoW.exe and the mod are logged (code, address, registers, stack, mode, stereo phase)");
    // D-112: a real crash (unhandled) writes gowrvr_logs\crash_reports\crash_<date>.txt; the game's own crash handler is
    // chained behind ours (its SetUnhandledExceptionFilter goes through the hook)
    SetUnhandledExceptionFilter(CrashFilter);
    void* unused = nullptr;
    const bool uef = PatchImport(GetModuleHandleW(nullptr), "KERNEL32.dll", "SetUnhandledExceptionFilter", (void*)&hk_SetUEF, &unused);
    Log("crashlog: crash reports on (gowrvr_logs\\crash_reports), game crash handler chained %d", uef);
}

}  // namespace gowvr::diag
