#pragma once
#include <cstdint>

namespace gowvr {

// D-187 (GoW 2018 owner: "make the mod work for any build of the game - Steam, Epic"; GoWR owner 2026-10-20: "any build
// of the game works, just like the GoW VR mod"): every GoWR.exe address the mod uses is recorded (0x140000000-based, as
// written in the source) together with a byte signature (tools/re/sigs.py -> core/addrsigs.inc). At start the mod finds
// each one by its signature (one pass over .text) and runs only when EVERY one was found unambiguously. When all of them
// sit at their recorded places the image has the recorded layout and the recorded addresses are used as written.

// DllMain, before any hook: the signature pass. Logs the outcome.
void AddrInit();
// true when the mod may run: every signature resolved to exactly one place
bool AddrUsable();
// the runtime address of a recorded one (0 = not resolved - only when the layout differs, for an address outside the table)
uintptr_t GameVa(uint64_t staticVa);
// a moved layout: may the hook guard at `target` differ from the recorded bytes at position i (a moving field)?
bool AddrGuardMayDiffer(uint64_t staticVa, int i);
// the address check's outcome in one line (the address counts) - for the log's VR summary and the crash report
const char* AddrBuildText();
// tools/addrtest only: the signature scan over a mapped GoWR.exe image; differences from the recorded addresses (-1 = not all found)
int AddrSelfTest(uintptr_t imageBase);

}  // namespace gowvr
