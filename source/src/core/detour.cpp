#include "detour.h"
#include "addr.h"
#include "log.h"
#include "prologue.h"
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace gowvr {
namespace {

struct Installed {
    const HookSite* site;
    uint8_t* target;
    uint8_t* block;  // [relay 16][trampoline 32]
    int stolen;
    uint8_t was[16];  // the game's own bytes there (put back by DetourRemove)
};
std::vector<Installed> g_installed;
// D-110: installs come from several threads (DllMain, the render thread's device creation, the command thread, the
// game thread) - one at a time; g_installed is shared
std::mutex g_mu;
std::atomic<bool> g_early{false};  // DllMain: no other thread can run game code - patch without suspending

// every block page handed out (the crash logger names a fault inside one as "a mod detour stub"); lock-free reads
constexpr int kMaxPages = 256;
std::atomic<uintptr_t> g_pages[kMaxPages];
std::atomic<int> g_nPages{0};
uint8_t* NotePage(void* p) {
    const int i = g_nPages.fetch_add(1);
    if (p && i < kMaxPages) g_pages[i] = (uintptr_t)p;
    return (uint8_t*)p;
}

// Allocate one page within +-1.5 GB of `near`, so a rel32 jump from the target reaches it.
uint8_t* AllocNear(uint8_t* nearAddr) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    const uintptr_t lo = (uintptr_t)nearAddr > 0x60000000ull ? (uintptr_t)nearAddr - 0x60000000ull : gran;
    const uintptr_t hi = (uintptr_t)nearAddr + 0x60000000ull;
    for (uintptr_t a = ((uintptr_t)nearAddr & ~(gran - 1)) - gran; a > lo; a -= gran)
        if (void* p = VirtualAlloc((void*)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return NotePage(p);
    for (uintptr_t a = ((uintptr_t)nearAddr & ~(gran - 1)) + gran; a < hi; a += gran)
        if (void* p = VirtualAlloc((void*)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return NotePage(p);
    return nullptr;
}

void WriteAbsJmp(uint8_t* at, const void* dest) {
    at[0] = 0xFF;
    at[1] = 0x25;
    memset(at + 2, 0, 4);
    memcpy(at + 6, &dest, 8);
}

// Suspends every other thread; returns false (and resumes all) if any is executing inside [lo, hi).
bool SuspendOthers(std::vector<HANDLE>& out, uintptr_t lo, uintptr_t hi) {
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    // D-110: no heap allocation once threads are suspended (one of them may hold the heap lock)
    out.reserve(1024);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 te{sizeof(te)};
    bool clear = true;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) == (DWORD)-1) { CloseHandle(t); continue; }
        out.push_back(t);
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(t, &c) && c.Rip >= lo && c.Rip < hi) clear = false;
    }
    CloseHandle(snap);
    return clear;
}

// D-187: the image laid out as recorded: exactly the recorded bytes, as always
bool GuardOk(const HookSite& site, const uint8_t* target) { return memcmp(target, site.guard, 16) == 0; }

// How many bytes of the function's start the hook takes; 0 = not this function. On any other build the address was found by
// its signatures (addr.h), so the first bytes may differ (another frame size, other registers saved): they must be whole
// instructions that work anywhere (prologue.h)
int StolenBytes(const HookSite& site, const uint8_t* target) {
    if (!AddrHave({site.staticVa})) return 0;
    if (AddrAsRecorded()) return GuardOk(site, target) ? site.stolen : 0;
    if (memcmp(target, site.guard, site.stolen) == 0) return site.stolen;
    const int n = prologue::Movable(target, 5);
    if (n) Log("detour: %s starts with other instructions here - %d bytes taken (recorded %d)", site.name, n, site.stolen);
    return n;
}

// A call the mod takes over: `call rel32` (5 bytes, its target compared with the recorded callee) or an indirect call
// (its bytes as recorded)
bool CallOk(const HookSite& site, const uint8_t* target, uint64_t callee) {
    if (!AddrHave({site.staticVa})) return false;
    if (AddrAsRecorded() && !GuardOk(site, target)) return false;
    if (site.guard[0] != 0xe8) return memcmp(target, site.guard, site.stolen) == 0;
    if (target[0] != 0xe8) return false;
    int32_t rel;
    memcpy(&rel, target + 1, 4);
    return !callee || AddrConfirm(callee, (uintptr_t)target + 5 + rel);
}

void ResumeAll(std::vector<HANDLE>& ts) {
    for (HANDLE t : ts) {
        ResumeThread(t);
        CloseHandle(t);
    }
    ts.clear();
}

}  // namespace

bool DetourInstall(const HookSite& site, void* hook, void** original) {
    std::lock_guard<std::mutex> lk(g_mu);  // D-110
    uint8_t* target = (uint8_t*)GameVa(site.staticVa);
    const int stolen = StolenBytes(site, target);
    if (!stolen) {
        Log("detour: %s %s at %p -> not installed", site.name, AddrHave({site.staticVa}) ? "guard mismatch" : "not found", target);
        return false;
    }
    uint8_t* block = AllocNear(target);
    if (!block) {
        Log("detour: %s no near memory", site.name);
        return false;
    }
    uint8_t* relay = block;        // jmp [rip] -> hook
    uint8_t* tramp = block + 16;   // stolen bytes; jmp [rip] -> target + stolen
    WriteAbsJmp(relay, hook);
    memcpy(tramp, target, stolen);
    WriteAbsJmp(tramp + stolen, target + stolen);
    FlushInstructionCache(GetCurrentProcess(), block, 64);

    std::vector<HANDLE> threads;
    for (int attempt = 0; !g_early.load(); ++attempt) {
        if (SuspendOthers(threads, (uintptr_t)target, (uintptr_t)target + stolen)) break;
        ResumeAll(threads);
        if (attempt == 20) {
            Log("detour: %s a thread kept executing the patch window -> not installed", site.name);
            VirtualFree(block, 0, MEM_RELEASE);
            return false;
        }
        Sleep(1);
    }
    *original = tramp;
    DWORD old;
    VirtualProtect(target, stolen, PAGE_EXECUTE_READWRITE, &old);
    uint8_t patch[16];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xE9;
    int32_t rel = (int32_t)(relay - (target + 5));
    memcpy(patch + 1, &rel, 4);
    memcpy(target, patch, stolen);
    VirtualProtect(target, stolen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, stolen);
    ResumeAll(threads);
    Installed in{&site, target, block, stolen, {}};
    memcpy(in.was, tramp, stolen);
    g_installed.push_back(in);
    Log("detour: %s installed at %p (stolen %d, relay %p)", site.name, target, stolen, relay);
    return true;
}

bool DetourCallSite(const HookSite& site, void* fn, uint64_t callee) {
    std::lock_guard<std::mutex> lk(g_mu);  // D-110
    uint8_t* target = (uint8_t*)GameVa(site.staticVa);
    if (!target || site.stolen < 5 || !CallOk(site, target, callee)) {
        Log("detour: call site %s %s at %p -> not installed", site.name, AddrHave({site.staticVa}) ? "guard mismatch" : "not found", target);
        return false;
    }
    uint8_t* block = AllocNear(target);
    if (!block) return false;
    WriteAbsJmp(block, fn);
    FlushInstructionCache(GetCurrentProcess(), block, 16);
    std::vector<HANDLE> threads;
    for (int attempt = 0; !g_early.load(); ++attempt) {
        if (SuspendOthers(threads, (uintptr_t)target, (uintptr_t)target + site.stolen)) break;
        ResumeAll(threads);
        if (attempt == 20) {
            Log("detour: call site %s busy -> not installed", site.name);
            VirtualFree(block, 0, MEM_RELEASE);  // D-110 (was leaked)
            return false;
        }
        Sleep(1);
    }
    uint8_t patch[16];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xE8;
    int32_t rel = (int32_t)(block - (target + 5));
    memcpy(patch + 1, &rel, 4);
    DWORD old;
    Installed in{&site, target, block, site.stolen, {}};
    memcpy(in.was, target, site.stolen);
    VirtualProtect(target, site.stolen, PAGE_EXECUTE_READWRITE, &old);
    memcpy(target, patch, site.stolen);
    VirtualProtect(target, site.stolen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, site.stolen);
    ResumeAll(threads);
    g_installed.push_back(in);
    Log("detour: call site %s patched at %p (relay %p)", site.name, target, block);
    return true;
}

bool DetourCaseCall(const HookSite& site, int callOffset, const uint8_t* call, int callLen, void* fn) {
    std::lock_guard<std::mutex> lk(g_mu);  // D-110
    uint8_t* target = (uint8_t*)GameVa(site.staticVa);
    if (!target || site.stolen < 5 || site.stolen > callOffset || callOffset > 64 || callLen < 2 ||
        !AddrHave({site.staticVa}) || !GuardOk(site, target) || memcmp(target + callOffset, call, callLen) != 0 ||
        target[callOffset + callLen] != 0xE9) {
        Log("detour: case %s guard mismatch at %p -> not installed", site.name, target);
        return false;
    }
    int32_t rel;
    memcpy(&rel, target + callOffset + callLen + 1, 4);
    uint8_t* cont = target + callOffset + callLen + 5 + rel;  // where the case's jmp goes
    uint8_t* block = AllocNear(target);
    if (!block) return false;
    uint8_t* p = block;
    memcpy(p, target, callOffset);  // the argument setup
    p += callOffset;
    p[0] = 0xFF;  // call qword ptr [rip+2]
    p[1] = 0x15;
    const int32_t d = 2;
    memcpy(p + 2, &d, 4);
    p[6] = 0xEB;  // jmp short over the pointer
    p[7] = 0x08;
    memcpy(p + 8, &fn, 8);
    p += 16;
    WriteAbsJmp(p, cont);
    FlushInstructionCache(GetCurrentProcess(), block, 128);
    std::vector<HANDLE> threads;
    for (int attempt = 0; !g_early.load(); ++attempt) {
        if (SuspendOthers(threads, (uintptr_t)target, (uintptr_t)target + site.stolen)) break;
        ResumeAll(threads);
        if (attempt == 20) {
            Log("detour: case %s busy -> not installed", site.name);
            VirtualFree(block, 0, MEM_RELEASE);  // D-110 (was leaked)
            return false;
        }
        Sleep(1);
    }
    uint8_t patch[16];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xE9;
    const int32_t r = (int32_t)(block - (target + 5));
    memcpy(patch + 1, &r, 4);
    DWORD old;
    Installed in{&site, target, block, site.stolen, {}};
    memcpy(in.was, target, site.stolen);
    VirtualProtect(target, site.stolen, PAGE_EXECUTE_READWRITE, &old);
    memcpy(target, patch, site.stolen);
    VirtualProtect(target, site.stolen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, site.stolen);
    ResumeAll(threads);
    g_installed.push_back(in);
    Log("detour: case %s patched at %p (stub %p, continues at %p)", site.name, target, block, cont);
    return true;
}

bool DetourRemove(const HookSite& site) {
    std::lock_guard<std::mutex> lk(g_mu);  // D-110
    for (size_t i = 0; i < g_installed.size(); ++i) {
        if (g_installed[i].site != &site) continue;
        Installed in = g_installed[i];
        std::vector<HANDLE> threads;
        SuspendOthers(threads, 0, 0);
        DWORD old;
        VirtualProtect(in.target, in.stolen, PAGE_EXECUTE_READWRITE, &old);
        memcpy(in.target, in.was, in.stolen);
        VirtualProtect(in.target, in.stolen, old, &old);
        FlushInstructionCache(GetCurrentProcess(), in.target, in.stolen);
        ResumeAll(threads);
        // The relay/trampoline block is leaked on purpose: a thread may still be returning through it.
        g_installed.erase(g_installed.begin() + i);
        Log("detour: %s removed", site.name);
        return true;
    }
    return false;
}

void DetourEarlyInstall(bool on) {
    g_early = on;
    Log("detour: %s", on ? "early install (DllMain: no thread suspension)" : "normal install (threads suspended while patching)");
}

bool DetourOwnsAddress(uintptr_t a) {
    const int n = g_nPages.load() < kMaxPages ? g_nPages.load() : kMaxPages;
    for (int i = 0; i < n; ++i) {
        const uintptr_t p = g_pages[i].load();
        if (p && a >= p && a < p + 4096) return true;
    }
    return false;
}

}  // namespace gowvr
