#pragma once
#include <cstdint>

namespace gowvr {

// A hook site validated offline by tools/re/hookgen.py: `stolen` bytes are whole instructions with no RIP-relative operand
// or branch, and `guard` is the first 16 live bytes as recorded. They must match when the game is laid out as recorded; on
// any other build the site was found by its signatures and the bytes to take are read from the code itself (D-187).
struct HookSite {
    const char* name;
    uint64_t staticVa;  // 0x140000000-based
    int stolen;
    uint8_t guard[16];
};

// Installs `hook` at the site; *original receives a trampoline that runs the stolen bytes and continues the original.
// Fails closed (returns false, patches nothing) on guard mismatch, allocation failure, or a thread executing inside
// the patched bytes.
bool DetourInstall(const HookSite& site, void* hook, void** original);
bool DetourRemove(const HookSite& site);

// Replaces an indirect call instruction at the site (e.g. `call qword ptr [r10+0x180]`, `stolen` = its length >= 5)
// with `call rel32` to a relay that jumps to `fn`, padding with NOPs. `fn` must have the callee's exact signature and
// forward to the original target itself. Same guard/fail-closed rules as DetourInstall.
// `callee` = the recorded address of the called function: the call must lead there - or tells where it is, if its own
// signatures were not found (GameVa(callee) is then right from here on).
bool DetourCallSite(const HookSite& site, void* fn, uint64_t callee = 0);

// For a switch case "<argument setup><indirect call><jmp rel32>" whose call is too short for DetourCallSite: the case's
// first whole instructions (`site.stolen` >= 5 bytes, inside the setup) become a jmp to a stub that runs the setup
// (copied - it must be position-independent), calls `fn` (the callee's exact signature, forwarding itself) and jumps
// where the case's jmp goes. A thread returning from the original callee lands on the untouched jmp. `call` = the
// expected call bytes at `callOffset` (verified with the guard and the jmp after it).
bool DetourCaseCall(const HookSite& site, int callOffset, const uint8_t* call, int callLen, void* fn);

// D-110 (code audit M5): DllMain only. version.dll is a static import of GoW.exe, so while the loader runs its DllMain
// no thread can be executing game code yet, and suspending threads (loader workers that may hold the heap lock) under
// the loader lock could hang the launch. While on, installs patch without suspending other threads.
void DetourEarlyInstall(bool on);

// D-220b: the address lies in one of the mod's relay / trampoline / stub pages (the crash logger names such a fault)
bool DetourOwnsAddress(uintptr_t a);

}  // namespace gowvr
