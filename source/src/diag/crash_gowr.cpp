// GoWR crash log (port of GoW 2018 diag/crashlog.cpp, D-099 / D-108 / D-112 / D-117 / D-220b; GoWR owner: "update
// the crash log to be the same as GoW 2018").
// - A vectored handler logs the first exceptions whose instruction is inside GoWR.exe (6), the mod's own DLL (4), one of
//   the mod's detour pages (relays / trampolines / stubs) or the D3D12 runtime (3): code, where (module + offset and the
//   static VA), the address read / written, every general register, the GoWR.exe / mod return addresses on the stack,
//   the thread, the first-person mode and where the main thread was in the stereo frame (r1 kick phase). It never
//   handles anything (EXCEPTION_CONTINUE_SEARCH): the game / its crash reporter see the exception as before.
// - D-112 crash reports: a real crash (the unhandled-exception filter, ours first) writes
//   gowrvr_logs\crash_reports\crash_<date>.txt - PC / GPU / headset, mod and game build, the mod's state, the crash
//   address, registers, stack and the last log lines, without the user name. Players send that file. The game's own
//   SetUnhandledExceptionFilter (its crash handler) is chained behind ours; another one that replaces ours later is put
//   behind it again by the command thread (CrashKeepFilter). Command `crashreport` writes a sample report (no crash).
// (2018's engine crash guards - D-105 / D-109 / D-220 / D-224 - are fixes for GoW 2018's renderer at its addresses;
// GoWR has no such crash on record, so none is ported.)
#include "crash_gowr.h"
#include "../core/addr.h"
#include "../core/detour.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/target.h"
#include "../fp/fp_gowr.h"
#include "../input/vpad_gowr.h"
#include "../vr/xr.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>

#ifndef GOWVR_VERSION
#define GOWVR_VERSION "dev"
#endif

namespace gowvr::diag {
namespace {

std::atomic<int> g_logged{0}, g_loggedMod{0}, g_loggedD3d{0};
std::atomic<int> g_phase{0};  // r1gowr: 1 eye 0 kick, 2 between the eyes, 3 eye 1 kick, 4 other kick work, 0 outside
uintptr_t g_base = 0, g_size = 0;        // GoWR.exe
uintptr_t g_modBase = 0, g_modSize = 0;  // the mod (xinput1_4.dll)

bool ModuleRange(const wchar_t* name, uintptr_t* base, uintptr_t* size) {
    HMODULE h = GetModuleHandleW(name);
    if (!h) return false;
    const auto* dd = (const IMAGE_DOS_HEADER*)h;
    *size = ((const IMAGE_NT_HEADERS*)((const uint8_t*)h + dd->e_lfanew))->OptionalHeader.SizeOfImage;
    *base = (uintptr_t)h;
    return true;
}

LONG CALLBACK CrashVeh(EXCEPTION_POINTERS* ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t rip = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    const bool inGame = g_base && rip >= g_base && rip < g_base + g_size;
    const bool inMod = g_modBase && rip >= g_modBase && rip < g_modBase + g_modSize;
    // D-220b: the mod's detour pages next to GoWR.exe (relays / stubs) - a fault there is in no module
    const bool inStub = !inGame && !inMod && DetourOwnsAddress(rip);
    // D-117: the D3D12 runtime too (its faults left no report in 2018 with D3D11) - the first few, with the GoWR.exe /
    // mod return addresses on the stack
    static uintptr_t d3dBase = 0, d3dSize = 0, coreBase = 0, coreSize = 0;
    if (!d3dBase) ModuleRange(L"d3d12.dll", &d3dBase, &d3dSize);
    if (!coreBase) ModuleRange(L"D3D12Core.dll", &coreBase, &coreSize);
    const bool inD3d12 = d3dBase && rip >= d3dBase && rip < d3dBase + d3dSize;
    const bool inCore = coreBase && rip >= coreBase && rip < coreBase + coreSize;
    const bool inD3d = !inGame && !inMod && !inStub && (inD3d12 || inCore);
    if (!inGame && !inMod && !inD3d && !inStub) return EXCEPTION_CONTINUE_SEARCH;  // drivers / Windows: not here
    // (the mod's own guarded reads - __try in probes / SEH readers - raise first-chance exceptions too: own budget)
    if ((inD3d ? g_loggedD3d : inMod ? g_loggedMod : g_logged).fetch_add(1) >= (inD3d ? 3 : inMod ? 4 : 6))
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t modB = inStub ? (rip & ~(uintptr_t)0xfff) : inD3d ? (inCore ? coreBase : d3dBase) : inMod ? g_modBase : g_base;
    const CONTEXT* c = ep->ContextRecord;
    const ULONG_PTR* info = ep->ExceptionRecord->ExceptionInformation;
    const bool av = code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2;
    Log("CRASH (first-chance) 0x%08lx at %s+0x%llx (VA 0x%llx) %s 0x%llx | thread %lu | first-person mode %d, stereo "
        "kick phase %d (1 eye 0, 2 between, 3 eye 1, 4 other kick work, 0 outside)%s",
        code, inStub ? "a mod detour stub" : inD3d ? (inCore ? "D3D12Core.dll" : "d3d12.dll") : inMod ? "XINPUT1_4.dll (mod)" : "GoWR.exe",
        (unsigned long long)(rip - modB),
        (unsigned long long)(inStub ? rip : inD3d ? rip - modB + 0x180000000ull : inMod ? rip - g_modBase + 0x180000000ull
                                                                             : rip - g_base + 0x140000000ull),
        av ? (info[0] == 0 ? "reading" : info[0] == 1 ? "writing" : "executing") : "-", av ? (unsigned long long)info[1] : 0ull,
        GetCurrentThreadId(), fp::FpMode(), g_phase.load(), inMod ? " - may be a guarded read the mod handles itself" : "");
    Log("CRASH regs rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx", c->Rax, c->Rbx, c->Rcx, c->Rdx,
        c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    Log("CRASH regs r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx", c->R8, c->R9, c->R10, c->R11,
        c->R12, c->R13, c->R14, c->R15);
    // return addresses: stack values pointing into GoWR.exe / the mod (the first 12 within 512 qwords, up to the
    // thread's stack base - reading past it faults)
    char buf[600];
    int n = 0, found = 0;
    const uintptr_t* sp = (const uintptr_t*)c->Rsp;
    const uintptr_t* top = (const uintptr_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
    for (int i = 0; i < 512 && found < 12 && sp + i < top; ++i) {
        uintptr_t v = 0;
        __try {
            v = sp[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        if (v > g_base + 0x1000 && v < g_base + g_size) {
            n += sprintf_s(buf + n, sizeof(buf) - n, " +0x%llx", (unsigned long long)(v - g_base));
            ++found;
        } else if (g_modBase && v > g_modBase + 0x1000 && v < g_modBase + g_modSize) {
            n += sprintf_s(buf + n, sizeof(buf) - n, " mod+0x%llx", (unsigned long long)(v - g_modBase));
            ++found;
        }
    }
    Log("CRASH stack (GoWR.exe / mod return candidates):%s", found ? buf : " none");
    return EXCEPTION_CONTINUE_SEARCH;
}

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
        if ((uintptr_t)m == g_base)
            sprintf_s(out, cap, "%ls+0x%llx (VA 0x%llx)", n ? n + 1 : p, (unsigned long long)(a - (uintptr_t)m),
                      (unsigned long long)(a - g_base + 0x140000000ull));
        else
            sprintf_s(out, cap, "%ls+0x%llx", n ? n + 1 : p, (unsigned long long)(a - (uintptr_t)m));
    } else if (a && DetourOwnsAddress(a)) {
        sprintf_s(out, cap, "a mod detour stub+0x%llx (0x%llx)", (unsigned long long)(a & 0xfff), (unsigned long long)a);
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
        case 0x80000003: return "breakpoint (the game's own check)";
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
    char where[192];
    AddrName(rip, where, sizeof(where));
    const bool inGame = g_base && rip >= g_base && rip < g_base + g_size;
    const bool inMod = g_modBase && rip >= g_modBase && rip < g_modBase + g_modSize;
    const TargetInfo ti = InspectTarget();
    const int mode = fp::FpMode();
    g_repLen = 0;
    Add("God of War Ragnarok VR mod - crash report\r\n");
    Add("Please send this file to the mod's author with a few words on what you were doing.\r\n");
    Add("It holds no personal data: no user name, no files or folders outside the game.\r\n\r\n");
    Add("When:        %04u-%02u-%02u %02u:%02u:%02u\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    Add("Mod:         gowrvr %s\r\n", GOWVR_VERSION);
    Add("Game:        GoWR.exe stamp 0x%08x (%s)\r\n", ti.timeDateStamp, AddrBuildText());
    Add("Windows:     %s\r\n", g_os);
    Add("CPU:         %s, %s RAM\r\n", g_cpu, g_ram);
    Add("GPU:         %s\r\n", g_gpu);
    Add("Headset:     %s\r\n", vr::XrSystemName()[0] ? vr::XrSystemName() : "(no OpenXR session yet)");
    Add("VR:          %s; first person %s; pad %s; stereo phase %d\r\n", vr::XrRunning() ? "running" : "off",
        mode == 1 ? "F1 (gameplay)" : mode == 3 ? "F3 (cutscene)" : "off", input::PadMode() ? "PlayStation" : "Xbox",
        g_phase.load());
    Add("\r\nCrash:       0x%08lx %s at %s (%s)\r\n", er->ExceptionCode, ExceptionName(er->ExceptionCode), where,
        inMod ? "inside the VR mod" : inGame ? "inside the game" : DetourOwnsAddress(rip) ? "inside a mod detour stub"
                                                                                       : "inside another module");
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
    const uintptr_t* top = (const uintptr_t*)((NT_TIB*)NtCurrentTeb())->StackBase;
    int found = 0;
    for (int i = 0; i < 1024 && found < 24 && sp + i < top; ++i) {
        uintptr_t v = 0;
        __try {
            v = sp[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        const bool code = (v > g_base + 0x1000 && v < g_base + g_size) ||
                          (g_modBase && v > g_modBase + 0x1000 && v < g_modBase + g_modSize);
        if (!code) continue;
        char nm[192];
        AddrName(v, nm, sizeof(nm));
        Add("  %s\r\n", nm);
        ++found;
    }
    Add("\r\nLast lines of the mod's log:\r\n");
    LogRecent(&AddClean, nullptr);
    // gowrvr_logs\crash_reports\crash_<date>.txt next to GoWR.exe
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
// GoWR.exe's own SetUnhandledExceptionFilter (its crash handler): kept behind ours instead of replacing it
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI hk_SetUEF(LPTOP_LEVEL_EXCEPTION_FILTER f) {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = g_gameFilter;
    if (f != CrashFilter) g_gameFilter = f;
    Log("crashlog: the game installed its crash handler %p - chained behind the mod's crash report", (void*)f);
    return prev;
}

}  // namespace

void InstallCrashLog() {
    static bool done = false;
    if (done) return;
    done = true;
    ModuleRange(nullptr, &g_base, &g_size);
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&CrashVeh, &self) && self) {
        const auto* mdos = (const IMAGE_DOS_HEADER*)self;
        const auto* mnt = (const IMAGE_NT_HEADERS*)((const uint8_t*)self + mdos->e_lfanew);
        g_modBase = (uintptr_t)self;
        g_modSize = mnt->OptionalHeader.SizeOfImage;
    }
    AddVectoredExceptionHandler(0, CrashVeh);
    Log("crashlog: exceptions inside GoWR.exe and the mod are logged (code, address, registers, stack, mode, stereo phase)");
    // D-112: a real crash (unhandled) writes gowrvr_logs\crash_reports\crash_<date>.txt; the game's own crash handler is
    // chained behind ours (its SetUnhandledExceptionFilter goes through the hook)
    g_otherFilter = SetUnhandledExceptionFilter(CrashFilter);
    if (g_otherFilter == CrashFilter) g_otherFilter = nullptr;
    void* unused = nullptr;
    const bool uef = PatchImport(GetModuleHandleW(nullptr), "KERNEL32.dll", "SetUnhandledExceptionFilter", (void*)&hk_SetUEF, &unused);
    Log("crashlog: crash reports on (gowrvr_logs\\crash_reports), game crash handler chained %d", uef);
}

void CrashNoteDevice(ID3D12Device* dev) {
    if (!dev) return;
    IDXGIFactory4* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&f))) return;
    IDXGIAdapter1* ad = nullptr;
    if (SUCCEEDED(f->EnumAdapterByLuid(dev->GetAdapterLuid(), __uuidof(IDXGIAdapter1), (void**)&ad))) {
        DXGI_ADAPTER_DESC1 d{};
        LARGE_INTEGER umd{};
        ad->GetDesc1(&d);
        char drv[48] = "?";
        if (SUCCEEDED(ad->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
            sprintf_s(drv, "%u.%u.%u.%u", (unsigned)HIWORD(umd.HighPart), (unsigned)LOWORD(umd.HighPart),
                      (unsigned)HIWORD(umd.LowPart), (unsigned)LOWORD(umd.LowPart));
        sprintf_s(g_gpu, "%ls, %.1f GB, driver %s", d.Description, d.DedicatedVideoMemory / (1024.0 * 1024.0 * 1024.0), drv);
        Log("crashlog: GPU %s", g_gpu);
        ad->Release();
    }
    f->Release();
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

void CrashKeepFilter() {
    CollectInfo();
    // something else replaced the top-level filter: ours goes back in front, theirs is chained behind it
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(CrashFilter);
    if (prev && prev != CrashFilter && prev != g_gameFilter && prev != g_otherFilter) {
        g_otherFilter = prev;
        Log("crashlog: another crash handler (%p) was installed - chained behind the mod's crash report", (void*)prev);
    }
}

void CrashSetPhase(int phase) { g_phase = phase; }
int CrashPhase() { return g_phase.load(); }

}  // namespace gowvr::diag
