#include "perf.h"
#include "config.h"
#include "log.h"
#include <windows.h>
#include <atomic>
#include <cstdio>

namespace gowvr::perf {
namespace {

// ("+game": the hook's time includes the game's own function it wraps)
const char* const kNames[kCount] = {
    "JointWorldA", "JointWorldB", "LinkWorld", "SkinDrawSubmit", "RenderPoseCopy", "VolTest",
    "SkelPaletteRing(+game)", "SkinPalette(+game)", "MeshBuffers", "ViewUpdate", "RenderViewBuild(+game)",
    "CommandListHooks", "ExecuteCommandLists", "Present (the mod's VR frame, without xrWaitFrame)", "xrWaitFrame",
    "ConfigGetFloat",
    // GoWR owner 2026-11-29 ("the lag in vr even in mono"): the main thread's own share of a frame - the mod's work in the
    // kick before the game renders (first person, the head, the hands, the chains), and the wait between the two eyes'
    // kicks (the game finishing eye 0's recording - its tail, frame end and submit - before eye 1 starts)
    "KickMod (main thread, before the render)", "BetweenEyes(+game: eye 0's recording waited for)",
};

struct alignas(64) Global {
    std::atomic<uint64_t> ticks{0}, calls{0}, maxTicks{0};
};
Global g_slots[kCount];

struct Local {
    uint64_t ticks = 0, maxTicks = 0;
    uint32_t calls = 0;
};
thread_local Local t_local[kCount];

void Flush(int s, Local& l) {
    Global& g = g_slots[s];
    g.ticks.fetch_add(l.ticks, std::memory_order_relaxed);
    g.calls.fetch_add(l.calls, std::memory_order_relaxed);
    uint64_t m = g.maxTicks.load(std::memory_order_relaxed);
    while (l.maxTicks > m && !g.maxTicks.compare_exchange_weak(m, l.maxTicks, std::memory_order_relaxed)) {}
    l.ticks = l.maxTicks = 0;
    l.calls = 0;
}

}  // namespace

void Add(int s, uint64_t ticks) {
    if (s < 0 || s >= kCount) return;
    Local& l = t_local[s];
    l.ticks += ticks;
    if (ticks > l.maxTicks) l.maxTicks = ticks;
    ++l.calls;
    // batched: every 64 calls, or once ~5 ms (2^24 ticks) were measured - a slow call is flushed at once
    if (l.calls >= 64 || l.ticks >= (1ull << 24)) Flush(s, l);
}

void OnPresent() {
    static LARGE_INTEGER q0{}, qf{};
    static uint64_t tsc0 = 0, frames = 0;
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    const uint64_t tsc = __rdtsc();
    if (!tsc0) {
        QueryPerformanceFrequency(&qf);
        q0 = q;
        tsc0 = tsc;
        frames = 0;
        return;
    }
    ++frames;
    const double sec = double(q.QuadPart - q0.QuadPart) / double(qf.QuadPart);
    if (sec < 10.0) return;
    const double tscPerMs = double(tsc - tsc0) / (sec * 1000.0);
    q0 = q;
    tsc0 = tsc;
    const uint64_t n = frames ? frames : 1;
    frames = 0;
    static const bool on = config::GetFloat("perf_log", 1.f) > 0.5f;
    char line[2048];
    int len = sprintf_s(line, "perf: the mod's CPU time, %.0f s, %llu frames (ms per frame summed over threads / calls per "
                        "frame / longest call ms):", sec, (unsigned long long)n);
    double total = 0;
    int shown = 0;
    uint64_t t[kCount], c[kCount], mx[kCount];
    for (int s = 0; s < kCount; ++s) {
        t[s] = g_slots[s].ticks.exchange(0, std::memory_order_relaxed);
        c[s] = g_slots[s].calls.exchange(0, std::memory_order_relaxed);
        mx[s] = g_slots[s].maxTicks.exchange(0, std::memory_order_relaxed);
    }
    // (the Present slot holds the xrWaitFrame it calls: shown without it)
    t[kPresentMod] = t[kPresentMod] > t[kXrWait] ? t[kPresentMod] - t[kXrWait] : 0;
    for (int s = 0; s < kCount; ++s) {
        if (!c[s] || tscPerMs <= 0) continue;
        const double ms = double(t[s]) / tscPerMs / double(n), mxMs = double(mx[s]) / tscPerMs;
        if (s != kXrWait && s != kBetweenEyes) total += ms;  // (BetweenEyes is the game's own work, waited for)
        if (ms < 0.05 && mxMs < 2.0) continue;
        if (len < (int)sizeof(line) - 96)
            len += sprintf_s(line + len, sizeof(line) - len, " | %s %.2f / %.0f / %.1f", kNames[s], ms,
                             double(c[s]) / double(n), mxMs);
        ++shown;
    }
    if (on) Log("%s%s | total (without xrWaitFrame) %.2f ms/frame", line, shown ? "" : " (nothing above 0.05 ms)", total);
}

}  // namespace gowvr::perf
