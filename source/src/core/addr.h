#pragma once
#include <cstdint>
#include <initializer_list>

namespace gowvr {

// D-187 (GoW 2018 owner: "make the mod work for any build of the game - Steam, Epic"; GoWR owner 2026-10-20 and
// 2026-12-27: any build of the game works). The addresses in the source are only NAMES (0x140000000-based, as written):
// where each one is in the running game is found at start from the code itself. Every address has several byte signatures
// that do not depend on each other (tools/re/sigs.py -> core/addrsigs.inc); each one that leads to exactly one place gives
// that place a vote, the place must be the right kind (a function's start, a place in the code, data), and the votes must
// agree. A game update that changes some of the code a signature looks at leaves the others.
//
// An address that cannot be found: the ones the VR picture and the first-person body cannot do without keep the whole mod
// off (the flat game untouched); every other one only switches its own feature off (core/addropt.inc). GameVa then answers
// with something harmless of the same kind - a function that returns 0, or zeroed memory of the mod's own.

enum class AddrState {
    kOn,           // every address the mod needs was found
    kOff,          // not - no hook may be installed
    kNotReadable,  // the game's code is not there yet (still packed when this dll is loaded): ask again later
};
// Before any hook: finds everything. Logs the outcome.
AddrState AddrInit();
bool AddrUsable();
// the running game's address for a recorded one (never 0 for an address of the table; see above)
uintptr_t GameVa(uint64_t staticVa);
// all of these were really found
bool AddrHave(std::initializer_list<uint64_t> vas);
// a call the mod takes over leads to `target`: the recorded callee is there. True when that agrees with what was found
// (or nothing was: then it is known from now on)
bool AddrConfirm(uint64_t staticVa, uintptr_t target);
// every address sits at its recorded place: the image is laid out as recorded, byte for byte the same code
bool AddrAsRecorded();
// the outcome in one line - for the log's VR summary and the crash report
const char* AddrBuildText();

// a test (gowrvr.ini addr_test, before AddrInit): bit 2 = as if this were another build (looked up one by one, no exact
// byte guards), bit 4 = as if none of the optional addresses had been found
void AddrPretend(int bits);

// tools/addrtest only
struct AddrResult { uint64_t va; uintptr_t found; int votes, against, sigs; char type; bool optional; };
int AddrCount();
AddrResult AddrResultAt(int i);
AddrState AddrTestImage(uintptr_t imageBase);  // the search over a mapped image, nothing patched

}  // namespace gowvr
