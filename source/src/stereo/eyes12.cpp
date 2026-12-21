// GoWR eye submission: see eyes12.h.
#include "eyes12.h"
#include "warp12.h"
#include "../vr/blit12.h"
#include "../core/log.h"
#include "../frame/d3d12_hooks.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <atomic>

namespace gowvr::stereo {
namespace {

struct Desc {
    PacketKind kind = PacketKind::Mono;
    vr::EyeViews used;
    uint64_t kick = 0;
};
constexpr int kRing = 16;
SRWLOCK g_lock = SRWLOCK_INIT;
Desc g_ring[kRing];
uint64_t g_head = 0, g_tail = 0;  // pushed / popped (under g_lock)
std::atomic<uint64_t> g_overflow{0}, g_mismatch{0}, g_pairs{0}, g_unpaired{0};

// render thread only
Desc g_cur;
ID3D12Resource* g_eyeTex[2] = {nullptr, nullptr};  // [0] = eye 0 of a double frame / AFR eye 0, [1] = AFR eye 1
bool g_eye0Ready = false;
UINT64 g_eyeW[2] = {0, 0};
UINT g_eyeH[2] = {0, 0};
DXGI_FORMAT g_eyeFmt[2] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN};
// AFR (D-241): each eye's last image and the views it was rendered with
bool g_afrReady[2] = {false, false};
vr::EyeViews g_afrUsed[2];
std::atomic<bool> g_afrResetReq{false};
uint64_t g_afrPairs = 0;
// native's space warp (GoWR 2026-11-30 23:00): the last complete pair - its kick, its views, both pictures kept
uint64_t g_eye0Kick = 0, g_pairKick = 0;
vr::EyeViews g_pairUsed;
constexpr int kCopySlots = 8;  // (two copies a pair with the warp)
ID3D12CommandAllocator* g_alloc[kCopySlots] = {};
ID3D12GraphicsCommandList* g_list = nullptr;
ID3D12Fence* g_fence = nullptr;
HANDLE g_event = nullptr;
UINT64 g_fenceValue = 0, g_slotValue[kCopySlots] = {};
uint64_t g_copies = 0;

bool EnsureCopyObjects(ID3D12Device* dev, const D3D12_RESOURCE_DESC& bd, int e) {
    if (!g_list) {
        HRESULT hr = S_OK;
        for (int i = 0; i < kCopySlots && SUCCEEDED(hr); ++i)
            hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                             (void**)&g_alloc[i]);
        if (SUCCEEDED(hr))
            hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc[0], nullptr,
                                        __uuidof(ID3D12GraphicsCommandList), (void**)&g_list);
        if (SUCCEEDED(hr)) hr = g_list->Close();
        if (SUCCEEDED(hr)) hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence);
        g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (FAILED(hr)) {
            Log("eyes: copy objects failed 0x%08lx", hr);
            return false;
        }
    }
    if (g_eyeTex[e] && (g_eyeW[e] != bd.Width || g_eyeH[e] != bd.Height || g_eyeFmt[e] != bd.Format)) {
        // back buffer resized: the old texture may still be read by a blit in flight - wait for our last copy
        if (g_fence->GetCompletedValue() < g_fenceValue) {
            g_fence->SetEventOnCompletion(g_fenceValue, g_event);
            WaitForSingleObject(g_event, 1000);
        }
        g_eyeTex[e]->Release();
        g_eyeTex[e] = nullptr;
        g_afrReady[e] = false;
        g_pairKick = 0;
    }
    if (!g_eyeTex[e]) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC d{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, bd.Width, bd.Height, 1, 1, bd.Format, {1, 0},
                              D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_NONE};
        HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&g_eyeTex[e]);
        if (FAILED(hr)) {
            Log("eyes: eye-%d texture %llux%u fmt=%d failed 0x%08lx", e, (unsigned long long)bd.Width, bd.Height,
                (int)bd.Format, hr);
            g_eyeTex[e] = nullptr;
            return false;
        }
        g_eyeW[e] = bd.Width;
        g_eyeH[e] = bd.Height;
        g_eyeFmt[e] = bd.Format;
        Log("eyes: eye-%d texture %llux%u fmt=%d", e, (unsigned long long)bd.Width, bd.Height, (int)bd.Format);
    }
    return true;
}

// Back buffer (PRESENT = COMMON) -> eye texture e (COMMON), on the game's queue ahead of the next packet.
bool CopyEye(IDXGISwapChain3* sc, int e) {
    ID3D12CommandQueue* q = d3d::GameQueue();
    ID3D12Resource* bb = nullptr;
    ID3D12Device* dev = nullptr;
    bool ok = q && SUCCEEDED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) &&
              SUCCEEDED(q->GetDevice(__uuidof(ID3D12Device), (void**)&dev));
    if (ok) ok = EnsureCopyObjects(dev, bb->GetDesc(), e);
    if (ok) {
        const int slot = (int)(g_copies % kCopySlots);
        if (g_fence->GetCompletedValue() < g_slotValue[slot]) {
            g_fence->SetEventOnCompletion(g_slotValue[slot], g_event);
            WaitForSingleObject(g_event, 1000);
        }
        ok = SUCCEEDED(g_alloc[slot]->Reset()) && SUCCEEDED(g_list->Reset(g_alloc[slot], nullptr));
        if (ok) {
            D3D12_RESOURCE_BARRIER b[2] = {};
            b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[0].Transition = {bb, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT,
                               D3D12_RESOURCE_STATE_COPY_SOURCE};
            b[1].Transition = {g_eyeTex[e], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                               D3D12_RESOURCE_STATE_COPY_DEST};
            g_list->ResourceBarrier(2, b);
            g_list->CopyResource(g_eyeTex[e], bb);
            b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
            g_list->ResourceBarrier(2, b);
            ok = SUCCEEDED(g_list->Close());
        }
        if (ok) {
            ID3D12CommandList* lists[] = {g_list};
            q->ExecuteCommandLists(1, lists);
            q->Signal(g_fence, ++g_fenceValue);
            g_slotValue[slot] = g_fenceValue;
            ++g_copies;
        }
    }
    if (dev) dev->Release();
    if (bb) bb->Release();
    return ok;
}

}  // namespace

void EyesPushPacket(PacketKind kind, const vr::EyeViews* used, uint64_t kick) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_head - g_tail >= kRing) {
        ++g_tail;  // the render thread stopped consuming (no game packets): drop the oldest
        ++g_overflow;
    }
    Desc& d = g_ring[g_head % kRing];
    d.kind = kind;
    d.used = used ? *used : vr::EyeViews{};
    d.used.warp = nullptr;
    d.kick = kick;
    ++g_head;
    ReleaseSRWLockExclusive(&g_lock);
}

void EyesOnGamePacket(int set) {
    Desc d;
    bool found = false;
    AcquireSRWLockExclusive(&g_lock);
    while (g_tail < g_head) {
        const Desc& e = g_ring[g_tail % kRing];
        ++g_tail;
        const int want = e.kind == PacketKind::Eye1 ? 1 : 0;
        if (want == set) {
            d = e;
            found = true;
            break;
        }
        ++g_mismatch;  // resync: a description without its packet
    }
    ReleaseSRWLockExclusive(&g_lock);
    g_cur = found ? d : Desc{};
    static uint64_t logged = 0;
    if (!found && set == 1 && logged++ < 5) Log("eyes: eye-1 packet without a description (resync)");
}

bool EyesOnPresent(IDXGISwapChain3* sc) {
    const Desc d = g_cur;
    g_cur = Desc{};  // a Present without a new game packet is mono
    if (g_afrResetReq.exchange(false)) { g_afrReady[0] = g_afrReady[1] = false; }
    if (d.kind == PacketKind::MonoEyes) {  // GoW 2018 D-294: the one picture for both eyes, its views both at the centre
        g_eye0Ready = false;
        g_afrReady[0] = g_afrReady[1] = false;  // (AFR starts over after a switch)
        if (!CopyEye(sc, 0) || !CopyEye(sc, 1)) return false;  // (two textures: each eye's copy has its own states)
        if (!vr::XrRunning()) return false;
        vr::XrOnPresent(sc, g_eyeTex[0], g_eyeTex[1], d.used.valid ? &d.used : nullptr);
        static uint64_t monoFrames = 0;
        const uint64_t k = ++monoFrames;
        if (k <= 3 || k % 900 == 0) Log("eyes: mono frame #%llu (one picture from the head's centre, both eyes)", (unsigned long long)k);
        return true;
    }
    if (d.kind == PacketKind::AfrEye0 || d.kind == PacketKind::AfrEye1) {
        const int e = d.kind == PacketKind::AfrEye1 ? 1 : 0;
        g_eye0Ready = false;
        if (!CopyEye(sc, e)) return false;
        g_afrReady[e] = true;
        g_afrUsed[e] = d.used;
        if (!g_afrReady[0] || !g_afrReady[1] || !vr::XrRunning()) return vr::XrRunning();  // the first AFR frame waits
        vr::EyeViews u = g_afrUsed[0];
        const vr::EyeViews& o = g_afrUsed[1];
        u.valid = g_afrUsed[0].valid && o.valid;
        u.pose[1] = o.pose[1];
        u.fov[1] = o.fov[1];
        u.ownFov[1] = o.ownFov[1];
        u.hasOwnFov = g_afrUsed[0].hasOwnFov && o.hasOwnFov;
        // GoW 2018 D-310: the other eye's picture is a frame old - and what this frame would have used for it
        const int st = 1 - e;
        u.afrStale = st;
        u.afrNowPose = d.used.pose[st];
        u.afrNowFov = d.used.fov[st];
        u.afrNowOwnFov = d.used.ownFov[st];
        vr::XrOnPresent(sc, g_eyeTex[0], g_eyeTex[1], u.valid ? &u : nullptr);
        const uint64_t k = ++g_afrPairs;
        if (k <= 3 || k % 900 == 0) Log("eyes: AFR frame #%llu (eye %d new, the other from its last frame)", (unsigned long long)k, e);
        return true;
    }
    if (d.kind == PacketKind::Eye0) {
        // GoWR owner 2026-11-30 23:00 ("make the native rendering actually smooth"): with the space warp (warp12) this Present is an
        // OpenXR frame too - the last pair half a step on, before its pictures are replaced by this one's
        if (WarpOn() && g_pairKick && g_pairKick + 1 == d.kick && vr::XrRunning()) {
            vr::EyeViews u;
            if (vr::blit::WarpReady() && WarpPair(g_pairKick, true, g_pairUsed, (uint32_t)g_eyeW[0], g_eyeH[0], &u)) {
                vr::XrOnPresent(sc, g_eyeTex[0], g_eyeTex[1], &u);
                WarpFrame(true, &u);
            }
        }
        g_pairKick = 0;
        g_eye0Ready = CopyEye(sc, 0);
        g_eye0Kick = d.kick;
        return g_eye0Ready && vr::XrRunning();  // (without the warp the eye-0 Present is not an OpenXR frame)
    }
    if (d.kind == PacketKind::Eye1 && g_eye0Ready) {
        g_eye0Ready = false;
        ID3D12Resource* bb = nullptr;
        if (FAILED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb))) return false;
        const bool whole = d.kick && d.kick == g_eye0Kick && d.used.valid && vr::XrRunning();
        // (the pair kept for the in-between frame: the second eye's picture too - the back buffer is the game's again after this)
        const bool kept = whole && WarpWanted() && CopyEye(sc, 1);
        vr::EyeViews u = d.used;
        if (whole) {
            int64_t shown = 0, period = 0;
            if (vr::XrFrameTimes(&shown, &period)) WarpNoteLead(d.used.latestTime, shown);
            if (kept && WarpOn() && WarpLate() && vr::blit::WarpReady() && g_eyeW[0] == g_eyeW[1] && g_eyeH[0] == g_eyeH[1]) {
                vr::EyeViews l;
                if (WarpPair(d.kick, false, d.used, (uint32_t)g_eyeW[0], g_eyeH[0], &l)) u = l;
            }
        }
        vr::XrOnPresent(sc, g_eyeTex[0], bb, u.valid ? &u : nullptr);
        bb->Release();
        if (kept) {
            g_pairKick = d.kick;
            g_pairUsed = d.used;
        }
        if (whole) WarpFrame(false, &u);
        const uint64_t k = ++g_pairs;
        if (k <= 3 || k % 900 == 0)
            Log("eyes: stereo pair #%llu submitted (copies=%llu mismatches=%llu overflow=%llu)", (unsigned long long)k,
                (unsigned long long)g_copies, (unsigned long long)g_mismatch.load(),
                (unsigned long long)g_overflow.load());
        return true;
    }
    if (d.kind == PacketKind::Eye1) ++g_unpaired;
    return false;
}

int EyesPacketEye() {
    switch (g_cur.kind) {
    case PacketKind::Eye0: case PacketKind::AfrEye0: case PacketKind::MonoEyes: return 0;
    case PacketKind::Eye1: case PacketKind::AfrEye1: return 1;
    default: return -1;
    }
}

void EyesAfrReset() { g_afrResetReq = true; }

void EyesStatus() {
    Log("eyes: pairs=%llu copies=%llu mismatches=%llu overflow=%llu unpaired=%llu queued=%llu",
        (unsigned long long)g_pairs.load(), (unsigned long long)g_copies, (unsigned long long)g_mismatch.load(),
        (unsigned long long)g_overflow.load(), (unsigned long long)g_unpaired.load(),
        (unsigned long long)(g_head - g_tail));
}

}  // namespace gowvr::stereo
