#pragma once
// GoWR owner 2026-11-30 ("Yes, fix both" - the "gpu: 10 s" line): the line took everything between the Present's arrival and
// the mod's last submission for the mod's GPU work - but the mod waits for the headset there (xrWaitFrame, the swapchain
// images), with nothing to do for the GPU: the owner's 30 Nov log read "game 10.67 + mod 11.50 = 22.2 ms, busy 100 %" in a
// session SteamVR held at 45 Hz. Now every submission on the game's queue is timed by itself (gputime12) and this adds them
// up - shared with the offline test tools/fixtest. Pure.
namespace gowvr::frame {

struct GpuSub { double t0 = 0, t1 = 0; bool mod = false; };  // one submission (ms): its start, its end; a marker: t0 = t1
struct GpuPic {
    double game = 0, mod = 0;          // the GPU working on the game's / the mod's submissions
    double idleGame = 0, idleMod = 0;  // the GPU idle before one of the game's (the game's CPU) / of the mod's (the headset's wait)
    double end = 0;                    // the end of the last one
};
// s: one picture's submissions in any order; prevEnd: the end of the picture before (<= 0: none). Overlaps count once.
inline GpuPic GpuAccount(GpuSub* s, int n, double prevEnd) {
    for (int i = 1; i < n; ++i) {  // (nearly sorted already)
        const GpuSub k = s[i];
        int j = i - 1;
        for (; j >= 0 && s[j].t0 > k.t0; --j) s[j + 1] = s[j];
        s[j + 1] = k;
    }
    GpuPic r;
    if (n <= 0) { r.end = prevEnd; return r; }
    double at = prevEnd > 0 ? prevEnd : s[0].t0;
    for (int i = 0; i < n; ++i) {
        if (s[i].t0 > at) {
            (s[i].mod ? r.idleMod : r.idleGame) += s[i].t0 - at;
            at = s[i].t0;
        }
        if (s[i].t1 > at) {
            (s[i].mod ? r.mod : r.game) += s[i].t1 - at;
            at = s[i].t1;
        }
    }
    r.end = at;
    return r;
}

}  // namespace gowvr::frame
