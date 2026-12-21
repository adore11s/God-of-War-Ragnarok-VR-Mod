#pragma once
// GoWR owner 2026-11-30 (the 30 Nov log: two caught faults at mod+0xa7c2a "reading 0x41", rbx 0x321 = context 1, id 0).
// STATIC (decompile FUN_1403d6750): the game's object table DAT_143b3a420[ctx * 0x321 + id] is a free list - a free entry
// holds the INDEX of the next free one (popped from the head DAT_143b3bd20), not a pointer. An object whose +0xe id is 0 and
// entry 0 free: the entry held 1, and the name lookup read 1 + 0x40. A pointer is above 64 KB; an index is at most 0x321.
// Shared by drawbody_gowr ObjNameSeh and tools/fixtest
#include <cstdint>

namespace gowvr::fp {

constexpr uint64_t kObjTableEntries = 0x321;
inline bool ObjEntryIsPointer(uint64_t entry) { return entry >= 0x10000 && entry < 0x7fffffff0000ull; }

}  // namespace gowvr::fp
