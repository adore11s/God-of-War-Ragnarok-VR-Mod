#pragma once
// The right eye's skinned previous pose table (stereo/skinprev.cpp), the pure part - shared with the offline test tools/axeghosttest.
//
// GoWR 2026-12-01 (the axe's ghost round, PORT_STATUS H1): eye 0's palette build of an object keeps the previous pose the game gave it,
// eye 1's build of the same object in the same frame takes it (skinprev.cpp). The table was direct mapped - (ro >> 4) % 8192, one
// object a place: two objects drawn in one frame whose places met lost the earlier one's entry, and its eye-1 build got the game's
// own previous pose = eye 0's CURRENT one: no motion of its own in the right eye for as long as both were drawn. Now an open table
// (linear probing): an entry belongs to its frame (epoch), one of an older frame is free; within a frame nothing is taken out, so a
// search ends at the first free place. The old table is kept as a shadow, only to count what it would have missed.
#include <cstdint>

namespace gowvr::stereo::prevtable {

constexpr unsigned kSlots = 8192, kProbe = 64;
struct Prev { const void* ro; int64_t palette; uint32_t epoch; };
struct Old { const void* ro; uint32_t epoch; };
struct Table {
    Prev e[kSlots];
    Old old[kSlots];
};
inline unsigned Slot(const void* ro) { return (unsigned)(((uintptr_t)ro >> 4) % kSlots); }
// eye 0's build (the first this frame): its entry, made if there is none, the palette stored; false = no free place within kProbe steps.
// `steps` = how many places were looked at. The shadow: the old table's place taken (the last writer wins)
inline bool Keep(Table& t, const void* ro, int64_t palette, uint32_t epoch, unsigned* steps) {
    t.old[Slot(ro)] = {ro, epoch};
    unsigned s = Slot(ro);
    for (unsigned k = 0; k < kProbe; ++k, s = (s + 1) % kSlots) {
        Prev& p = t.e[s];
        *steps = k + 1;
        if (!p.ro || p.epoch != epoch) { p = {ro, palette, epoch}; return true; }  // (free, or of an older frame)
        if (p.ro == ro) { p.palette = palette; return true; }
    }
    return false;
}
// eye 1's build (again this frame): the entry eye 0 kept (null: none); *oldHad = the old direct-mapped table still had it
inline const Prev* Find(const Table& t, const void* ro, uint32_t epoch, bool* oldHad) {
    const Old& o = t.old[Slot(ro)];
    *oldHad = o.ro == ro && o.epoch == epoch;
    unsigned s = Slot(ro);
    for (unsigned k = 0; k < kProbe; ++k, s = (s + 1) % kSlots) {
        const Prev& p = t.e[s];
        if (!p.ro || p.epoch != epoch) return nullptr;
        if (p.ro == ro) return &p;
    }
    return nullptr;
}

}  // namespace gowvr::stereo::prevtable
