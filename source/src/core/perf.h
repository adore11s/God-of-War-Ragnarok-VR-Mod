#pragma once
// GoWR owner 2026-11-29 ("im very laggy in vr even in mono", "there are lot of things that update every frame"): the
// mod's own CPU time in its hot hooks, measured (rdtsc, per thread, flushed in batches) and logged every 10 s on the
// Present thread - ms per frame summed over all threads, calls per frame and the longest single call per hook. One line
// ("perf:"), only the hooks that cost something. gowrvr.ini perf_log 0 = no line (the counting stays: a few ns a call)
#include <cstdint>
#include <intrin.h>

namespace gowvr::perf {

enum Slot : int {
    kJointA, kJointB, kLink, kSkinSubmit, kPoseCopy, kVolTest,
    kSkelRing, kPalette, kMeshBuf, kViewUpdate, kRVBuild,
    kCmdList, kExecLists, kPresentMod, kXrWait, kConfig,
    kKickMod, kBetweenEyes,
    kCount
};

void Add(int slot, uint64_t ticks);
void OnPresent();  // (the Present thread, once a frame: the 10 s line)

struct Scope {
    int s;
    uint64_t t0;
    explicit Scope(int slot) : s(slot), t0(__rdtsc()) {}
    ~Scope() { Add(s, __rdtsc() - t0); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

}  // namespace gowvr::perf

#define GOWVR_PERF_CAT2(a, b) a##b
#define GOWVR_PERF_CAT(a, b) GOWVR_PERF_CAT2(a, b)
// times the rest of the enclosing block into the slot
#define GOWVR_PERF(slot) ::gowvr::perf::Scope GOWVR_PERF_CAT(perfScope_, __LINE__)(::gowvr::perf::slot)
