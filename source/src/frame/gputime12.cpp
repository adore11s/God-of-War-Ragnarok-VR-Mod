// GoWR owner 2026-11-29 ("read trough the whole code and find out what could be doing the lag in vr even in mono"). The
// owner's 15:04 log: in native stereo the headset ran at a THIRD of its 90 Hz (SteamVR's frame period 33.33 ms; 60 game
// pictures a second = 30 VR frames), in Mono (the 00:50 log) at half (22.22 ms); the mod's own CPU time stayed ~2 ms a
// frame (the perf line) and xrWaitFrame took most of each frame - so the frame is decided by the GPU or by the game's own
// frame on the CPU, and neither line says which. This measures the GPU itself with D3D12 timestamps on the game's queue.
//
// GoWR owner 2026-11-30 ("Yes, fix both"): the first version took three timestamps a picture (its first submission, the
// Present's arrival, the mod's last submission) and called everything between them GPU work - the headset's wait too
// (xrWaitFrame / the swapchain images run between the second and the third): the 30 Nov log read "the mod's 11.50 ms, the
// GPU busy 100 %" in every frame SteamVR held at 45 Hz (game + mod always = 22.2 ms). Now EVERY submission is timed by
// itself - a timestamp list in front of it and one behind it, in the same ExecuteCommandLists call - and gpurules.h adds up
// the time the GPU worked (the game's / the mod's submissions) and the time it stood still (before one of the game's: the
// game's CPU; before one of the mod's: the headset's wait). Not seen: other queues (async compute / copy), SteamVR's
// compositor and whatever else shares the GPU (it makes a submission look longer), the real Present's own work.
// The timestamp lists are recorded once (kPics x kSubs pairs) and submitted again and again; a picture whose slot the GPU
// has not finished is not measured. Read back behind a fence, never waited for. gowrvr.ini gpu_time 0 = off
#include "gputime12.h"
#include "gpurules.h"
#include "../core/config.h"
#include "../core/log.h"
#include <windows.h>
#include <dxgi1_4.h>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace gowvr::frame {
namespace {

constexpr int kPics = 6;    // pictures in flight / waiting to be read
constexpr int kSubs = 64;   // submissions a picture (the game ~20, the mod a few, two markers)
constexpr UINT kQ = kPics * kSubs * 2;
struct Pic {
    uint64_t seq = ~0ull;
    int n = 0;                 // submissions begun
    bool mod[kSubs] = {};
    bool resolved = false;
    UINT64 fence = 0;          // signalled after the resolve
    int missed = 0;            // submissions not timed (too many / too long)
};
SRWLOCK g_lock = SRWLOCK_INIT;
bool g_ready = false, g_failed = false;
ID3D12Device* g_dev = nullptr;
ID3D12CommandQueue* g_q = nullptr;
ID3D12QueryHeap* g_heap = nullptr;
ID3D12Resource* g_rb = nullptr;
const UINT64* g_map = nullptr;
ID3D12Fence* g_fence = nullptr;
UINT64 g_fenceValue = 0, g_freq = 0;
ID3D12CommandAllocator* g_stampAlloc = nullptr;
ID3D12GraphicsCommandList* g_stamp[kQ] = {};  // [pic * kSubs * 2 + sub * 2 + (0 begin, 1 end)], recorded once
ID3D12CommandAllocator* g_resAlloc[kPics] = {};
ID3D12GraphicsCommandList* g_resList[kPics] = {};
Pic g_pic[kPics];
std::atomic<int> g_pending[kPics] = {};  // submissions handed out, their ExecuteCommandLists not back yet
uint64_t g_cur = 0;       // the picture being built
uint64_t g_readNext = 0;  // the oldest picture not read yet
bool g_inPresent = false;  // between the Present's arrival and the mod's end: the submissions are the mod's
bool g_skip = false;       // this picture is not measured (its slot is still in flight)
IDXGIAdapter3* g_adapter = nullptr;
// the 10 s window
struct Sum { double game = 0, mod = 0, idleGame = 0, idleMod = 0, maxGame = 0, maxMod = 0, interval = 0, maxInterval = 0; };
Sum g_sum;
int g_n = 0, g_skipped = 0, g_missed = 0;
double g_lastEnd = 0;
UINT64 g_t0 = 0;  // (the first timestamp: the times are ms after it)
uint64_t g_lastSeq = ~0ull;
ULONGLONG g_windowAt = 0;
std::atomic<double> g_picture{0.0}, g_pictureGame{0.0};
std::atomic<ULONGLONG> g_pictureAt{0};

bool On() {
    static const bool on = config::GetFloat("gpu_time", 1.f) > 0.5f;
    return on;
}

bool Init(ID3D12CommandQueue* q) {
    if (g_ready) return q == g_q;
    if (g_failed || !q) return false;
    g_failed = true;  // (cleared at the end)
    if (FAILED(q->GetDevice(__uuidof(ID3D12Device), (void**)&g_dev)) || !g_dev) return false;
    if (FAILED(q->GetTimestampFrequency(&g_freq)) || !g_freq) { Log("gpu: no timestamp frequency on the game's queue - off"); return false; }
    D3D12_QUERY_HEAP_DESC hd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kQ, 0};
    if (FAILED(g_dev->CreateQueryHeap(&hd, __uuidof(ID3D12QueryHeap), (void**)&g_heap))) { Log("gpu: timestamp heap failed - off"); return false; }
    D3D12_HEAP_PROPERTIES rp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = sizeof(UINT64) * kQ;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(g_dev->CreateCommittedResource(&rp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              __uuidof(ID3D12Resource), (void**)&g_rb))) { Log("gpu: readback failed - off"); return false; }
    void* p = nullptr;
    if (FAILED(g_rb->Map(0, nullptr, &p)) || !p) return false;
    g_map = (const UINT64*)p;
    if (FAILED(g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence))) return false;
    if (FAILED(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&g_stampAlloc)))
        return false;
    for (UINT i = 0; i < kQ; ++i) {  // (one allocator, never reset: the lists are recorded one after the other, once)
        if (FAILED(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_stampAlloc, nullptr,
                                            __uuidof(ID3D12GraphicsCommandList), (void**)&g_stamp[i])))
            return false;
        g_stamp[i]->EndQuery(g_heap, D3D12_QUERY_TYPE_TIMESTAMP, i);
        if (FAILED(g_stamp[i]->Close())) return false;
    }
    for (int i = 0; i < kPics; ++i) {
        if (FAILED(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&g_resAlloc[i])) ||
            FAILED(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_resAlloc[i], nullptr,
                                            __uuidof(ID3D12GraphicsCommandList), (void**)&g_resList[i])))
            return false;
        g_resList[i]->Close();
    }
    {   // the adapter, for the video memory
        IDXGIFactory4* f = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&f)) && f) {
            IDXGIAdapter1* a = nullptr;
            if (SUCCEEDED(f->EnumAdapterByLuid(g_dev->GetAdapterLuid(), __uuidof(IDXGIAdapter1), (void**)&a)) && a) {
                a->QueryInterface(__uuidof(IDXGIAdapter3), (void**)&g_adapter);
                a->Release();
            }
            f->Release();
        }
    }
    g_q = q;
    g_failed = false;
    g_ready = true;
    Log("gpu: timestamps round every submission on the game's queue ready (%llu ticks a second, %d pictures x %d submissions; "
        "gowrvr.ini gpu_time)", (unsigned long long)g_freq, kPics, kSubs);
    return true;
}

// under g_lock: the picture being built, opened by its first submission - nullptr when its slot is still in flight
Pic* Open() {
    if (g_skip) return nullptr;
    Pic& pic = g_pic[g_cur % kPics];
    if (pic.seq != g_cur) {
        if ((pic.fence && g_fence->GetCompletedValue() < pic.fence) || g_pending[g_cur % kPics].load() != 0) {
            g_skip = true;
            ++g_skipped;
            return nullptr;
        }
        pic = Pic{};
        pic.seq = g_cur;
    }
    return &pic;
}
// under g_lock: the next submission's slot (-1 none left)
int Take(Pic* pic, bool mod) {
    if (pic->n >= kSubs) { ++pic->missed; return -1; }
    const int i = pic->n++;
    pic->mod[i] = mod;
    return i;
}
ID3D12CommandList* Stamp(uint64_t seq, int sub, int end) { return g_stamp[(seq % kPics) * kSubs * 2 + sub * 2 + end]; }

// a marker on the queue (no work of its own): where the GPU is when it gets there
void Marker(ID3D12CommandQueue* q, SubmitFn submit, bool mod) {  // under g_lock
    Pic* pic = Open();
    if (!pic) return;
    const int i = Take(pic, mod);
    if (i < 0) return;
    ID3D12CommandList* l[2] = {Stamp(g_cur, i, 0), Stamp(g_cur, i, 1)};
    submit(q, 2, l);
}

}  // namespace

void GpuTimeSubmit(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists, SubmitFn submit) {
    constexpr UINT kMax = 126;
    if (!On() || !n || !lists) { submit(q, n, lists); return; }
    int i = -1;
    uint64_t seq = 0;
    AcquireSRWLockExclusive(&g_lock);
    if (Init(q)) {
        if (Pic* pic = Open()) {
            if (n > kMax) ++pic->missed;
            else i = Take(pic, g_inPresent);
            seq = g_cur;
            if (i >= 0) ++g_pending[seq % kPics];
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (i < 0) { submit(q, n, lists); return; }
    ID3D12CommandList* all[kMax + 2];
    all[0] = Stamp(seq, i, 0);
    memcpy(all + 1, lists, n * sizeof(all[0]));
    all[n + 1] = Stamp(seq, i, 1);
    submit(q, n + 2, all);
    --g_pending[seq % kPics];
}

void GpuTimePresent(ID3D12CommandQueue* q, SubmitFn submit) {
    if (!On() || !submit) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_ready && q == g_q) {
        Marker(q, submit, false);  // (the GPU standing still before it: the game's CPU)
        g_inPresent = true;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void GpuTimeEnd(ID3D12CommandQueue* q, SubmitFn submit) {
    if (!On() || !submit) return;
    AcquireSRWLockExclusive(&g_lock);
    if (g_ready && q == g_q) {
        const int s = (int)(g_cur % kPics);
        Marker(q, submit, true);  // (... before this one: the headset's wait)
        g_inPresent = false;
        Pic& pic = g_pic[s];
        // (a submission of another thread still on its way to the queue: its timestamps would come after the resolve - then
        // this picture is dropped; g_pending keeps its slot closed until it is through)
        const bool whole = !g_skip && pic.seq == g_cur && pic.n > 0 && g_pending[s].load() == 0;
        if (whole && SUCCEEDED(g_resAlloc[s]->Reset()) && SUCCEEDED(g_resList[s]->Reset(g_resAlloc[s], nullptr))) {
            const UINT base = (UINT)s * kSubs * 2;
            g_resList[s]->ResolveQueryData(g_heap, D3D12_QUERY_TYPE_TIMESTAMP, base, (UINT)pic.n * 2, g_rb, (UINT64)base * sizeof(UINT64));
            if (SUCCEEDED(g_resList[s]->Close())) {
                ID3D12CommandList* l[] = {g_resList[s]};
                submit(q, 1, l);
                pic.resolved = true;
            }
        }
        if (!g_skip && pic.seq == g_cur) {
            if (!pic.resolved) ++g_skipped;
            if (SUCCEEDED(q->Signal(g_fence, g_fenceValue + 1))) pic.fence = ++g_fenceValue;
            ++g_cur;
        }
        g_skip = false;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void GpuTimeOnPresent(int picturesPerVrFrame) {
    if (!On() || !g_ready) return;
    AcquireSRWLockExclusive(&g_lock);
    const UINT64 done = g_fence->GetCompletedValue();
    if (g_cur > (uint64_t)kPics && g_readNext + kPics < g_cur) g_readNext = g_cur - kPics;  // (overwritten ones)
    while (g_readNext < g_cur) {
        const Pic& pic = g_pic[g_readNext % kPics];
        if (pic.seq != g_readNext || !pic.resolved) { ++g_readNext; continue; }
        if (pic.fence > done) break;  // (in order: the next ones are later still)
        const UINT64* t = g_map + (g_readNext % kPics) * kSubs * 2;
        GpuSub sub[kSubs];
        int n = 0;
        bool ok = true;
        for (int i = 0; i < pic.n; ++i) {
            const UINT64 a = t[i * 2], b = t[i * 2 + 1];
            if (!a || b < a) { ok = false; continue; }
            if (!g_t0) g_t0 = a > g_freq ? a - g_freq : 1;
            if (a < g_t0) { ok = false; continue; }
            sub[n++] = {(double)(a - g_t0) * 1000.0 / (double)g_freq, (double)(b - g_t0) * 1000.0 / (double)g_freq, pic.mod[i]};
        }
        const bool follows = g_lastSeq != ~0ull && g_lastSeq + 1 == g_readNext;
        const GpuPic r = GpuAccount(sub, n, follows ? g_lastEnd : 0);
        const double iv = follows ? r.end - g_lastEnd : 0;
        if (ok && n > 0 && follows && iv > 0 && iv < 1000.0) {
            g_sum.game += r.game;
            g_sum.mod += r.mod;
            g_sum.idleGame += r.idleGame;
            g_sum.idleMod += r.idleMod;
            g_sum.interval += iv;
            if (r.game > g_sum.maxGame) g_sum.maxGame = r.game;
            if (r.mod > g_sum.maxMod) g_sum.maxMod = r.mod;
            if (iv > g_sum.maxInterval) g_sum.maxInterval = iv;
            g_missed += pic.missed;
            ++g_n;
            const double v = r.game + r.mod, was = g_picture.load();
            g_picture = was > 0 ? was + (v - was) / 30.0 : v;
            g_pictureGame = was > 0 ? g_pictureGame.load() + (r.game - g_pictureGame.load()) / 30.0 : r.game;
            g_pictureAt = GetTickCount64();
        }
        if (ok && n > 0) {
            g_lastEnd = r.end;
            g_lastSeq = g_readNext;
        }
        ++g_readNext;
    }
    const ULONGLONG now = GetTickCount64();
    if (!g_windowAt) g_windowAt = now;
    if (now - g_windowAt >= 10000 && g_n > 0) {
        g_windowAt = now;
        const double k = 1.0 / g_n;
        const double busy = g_sum.interval > 0 ? 100.0 * (g_sum.game + g_sum.mod) / g_sum.interval : 0.0;
        char vram[160] = "video memory: not readable";
        if (g_adapter) {
            DXGI_QUERY_VIDEO_MEMORY_INFO vi{};
            if (SUCCEEDED(g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vi)))
                sprintf_s(vram, "video memory %.2f GB in use of a %.2f GB budget%s", vi.CurrentUsage / 1073741824.0,
                          vi.Budget / 1073741824.0, vi.CurrentUsage > vi.Budget ? " - OVER BUDGET (the driver pages: stutter)" : "");
        }
        const int ppf = picturesPerVrFrame < 1 ? 1 : picturesPerVrFrame;
        Log("gpu: 10 s, %d pictures - working: the game's %.2f ms a picture (max %.2f), the mod's %.2f ms (max %.2f) | standing "
            "still: %.2f ms waiting for the game's CPU, %.2f ms while the mod waits for the headset | a picture every %.2f ms (max "
            "%.2f), busy %.0f %%; %d picture%s a VR frame -> %.1f ms of GPU work a VR frame (90 Hz needs under ~10, 45 Hz under "
            "~20) | %s%s", g_n, g_sum.game * k, g_sum.maxGame, g_sum.mod * k, g_sum.maxMod, g_sum.idleGame * k, g_sum.idleMod * k,
            g_sum.interval * k, g_sum.maxInterval, busy, ppf, ppf > 1 ? "s" : "", (g_sum.game + g_sum.mod) * k * ppf, vram,
            g_skipped || g_missed ? " | some not measured" : "");
        if (g_skipped || g_missed)
            Log("gpu: not measured in these 10 s: %d pictures (their slot in flight / not whole), %d submissions", g_skipped, g_missed);
        g_sum = Sum{};
        g_n = g_skipped = g_missed = 0;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

double GpuTimePicture(double* game) {
    const ULONGLONG at = g_pictureAt.load();
    const bool known = at && GetTickCount64() - at < 1000;
    if (game) *game = known ? g_pictureGame.load() : 0.0;
    return known ? g_picture.load() : 0.0;
}

}  // namespace gowvr::frame
