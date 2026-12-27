// GoWR sharp HUD (D3D12) - GoW 2018 D-104 sharpui.cpp ported to Ragnarok's renderer.
//
// GoW 2018 (D3D11): the 2D UI views are not scaled; their camera x (view +0x180, 0 for the UI camera) carries a marker
// (1/1024) into the view's viewData constants, the game's draws that read a marked viewData onto a full-resolution
// target go into the mod's own transparent HUD target instead, and the finished HUD is pasted scaled about the centre
// into each eye's image (owner 2018: the UI shrunk by its 2D view was drawn ~3x smaller into the eye image - pixelated).
//
// GoWR (probe `hudprobe`, flat 2026-10-21): the same structure - the upscaled scene is drawn into an offscreen image the
// size of the back buffer (R10G10B10A2), the UI on top of it (every UI draw reads its viewData through a ROOT constant
// buffer, root parameter 3: the marker at float 19 - 2018's float 19), and one last draw copies that image to the back
// buffer. What D3D12 changes: constants are written straight into mapped upload memory (the marker is looked for in the
// bound root CBV's memory at the draw: GPU address -> the CPU address its ID3D12Resource::Map gave), and blending lives
// in the pipeline states (2018 converted the blend states to accumulate coverage in alpha; here the game's own PSO must
// draw, so our targets have the game target's format, whose alpha is 2 bits). So each UI draw is drawn TWICE, into two
// targets of our own: one cleared black (B), one cleared to 50 % grey (G). For any blend linear in the destination
// (over, additive, premultiplied) the result is C + T x background, so B = C (the HUD's premultiplied colour) and
// T = 2 (G - B) (what of the scene stays visible); pasted as C + T x scene it is exactly the game's UI over the scene.
//
// Frame flow:
// - Game thread (rvseam hk_ViewUpdate -> Hud12MarkView): in stereo frames the UI views are marked instead of scaled
//   (rvseam keeps its scaled copy when the sharp HUD is not active).
// - Recording (any thread, the game's command lists - hooked vtable): a draw onto a back-buffer-sized target with a
//   marked root CBV is drawn into B, then G (OMSetRenderTargets around the original draw), then the game's targets are
//   bound again. The list is flagged.
// - Submission (ExecuteCommandLists): a batch holding a flagged list gets our clear list first (once per Present).
// - Present (before the screenshot / the eye copy): our paste list - C + T x the back buffer, the HUD scaled about the
//   centre by the UI size of the mode (rvseam UiScaleNow: third person / first person / the shop) and the headset's
//   vertical stretch undone (UiVerticalFix), 3 x 3 bilinear taps over each output pixel's footprint (no mips: 2018
//   generated mips; same result for a ~0.2-0.3 scale).
// - Safety (2018): marked views but no marked UI draw in 600 view updates -> off, the scaled UI as before; a failed
//   resource / shader -> off.
// - GoWR owner (VR, first build: "still not fixed, low resolution"): (1) in VR the game renders at the back buffer's size
//   (2816 x 2816), so scene targets of other formats matched "full size" and a scene draw now and then read 1/1024 at
//   float 19 - the HUD targets were remade for formats 34 / 28 / 24 over and over (each waits for the GPU) and most UI
//   draws went by. The target must now have the back buffer's format too. (2) GoW 2018 D-246 / D-265 (owner 2018: "make
//   the HUD sharper - it is very low res"): pasted into the eye image the HUD is the full-resolution UI shrunk to
//   ui_scale of the frame, then resampled again into the headset's image. In VR each eye's HUD now goes to the headset
//   as its own layer (xr.cpp: a quad where the paste was, so the compositor samples it once at the display's
//   resolution): at that eye's Present it is resolved (C, T -> premultiplied linear RGBA in the headset's sRGB format)
//   at hud_layer_density (1.5) texels per headset pixel under it. gowrvr.ini hud_layer 0 = the paste as before.
// gowrvr.ini sharp_ui 0 = off; sharp_ui_flat 1 = the whole path in the flat game too (scale 1: must look unchanged).
#include "hud12.h"
#include "foveated12.h"
#include "rvseam.h"
#include "r1gowr.h"
#include "eyes12.h"
#include "../vr/xr.h"
#include "../fp/drawplan.h"
#include "../frame/d3d12slots.h"
#include "../frame/d3d12_hooks.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/perf.h"
#include "../core/log.h"
#include "../diag/shot.h"
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gowvr::stereo {
namespace {

constexpr float kMarker = 0.0009765625f;  // 1/1024, exact in float: the UI camera's x (0 otherwise) - 2018 D-104
constexpr int kMarkerFloat = 19;          // where the UI's viewData carries it (probe: root CBV, float 19)

const d3d::D3d12Slots& S() { return d3d::Slots(); }

// ---- vtable patching: originals per vtable (an interface may come in more than one class) ------------------------
constexpr int kMaxSlots = 96;
struct VtOrig { void** vt = nullptr; void* fn[kMaxSlots] = {}; };
VtOrig g_listVt[4], g_devVt[2], g_resVt[8];
SRWLOCK g_vtLock = SRWLOCK_INIT;

void* OrigOf(VtOrig* tab, int n, void* self, int slot) {
    void** vt = *(void***)self;
    for (int i = 0; i < n; ++i)
        if (tab[i].vt == vt) return tab[i].fn[slot];
    return nullptr;
}
// patches the given slots of self's vtable once (the original kept per vtable); false: no room / failed
bool PatchSlots(VtOrig* tab, int n, void* self, const int* slots, void* const* hooks, int count, const char* what) {
    void** vt = *(void***)self;
    AcquireSRWLockExclusive(&g_vtLock);
    int k = -1;
    for (int i = 0; i < n; ++i) {
        if (tab[i].vt == vt) { ReleaseSRWLockExclusive(&g_vtLock); return true; }
        if (!tab[i].vt && k < 0) k = i;
    }
    bool ok = k >= 0;
    if (ok) {
        VtOrig& o = tab[k];
        for (int i = 0; i < count && ok; ++i) {
            const int s = slots[i];
            if (s < 0 || s >= kMaxSlots) { ok = false; break; }
            o.fn[s] = vt[s];
            DWORD old = 0;
            if (!VirtualProtect(&vt[s], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) { ok = false; break; }
            vt[s] = hooks[i];
            VirtualProtect(&vt[s], sizeof(void*), old, &old);
        }
        o.vt = vt;  // (published after the originals are in place)
    }
    ReleaseSRWLockExclusive(&g_vtLock);
    Log("hud12: %s vtable %p %s (%d slots)", what, (void*)vt, ok ? "hooked" : "NOT hooked", count);
    return ok;
}
#define ORIG(tab, self, slot, T) ((T)OrigOf(tab, (int)(sizeof(tab) / sizeof(tab[0])), (void*)(self), (slot)))

// ---- descriptor / memory bookkeeping ------------------------------------------------------------------------------
// RTV descriptors -> the resource (open addressing by the CPU handle)
struct RtvInfo { SIZE_T h; ID3D12Resource* res; UINT64 w; UINT hgt; DXGI_FORMAT fmt; };
constexpr int kRtvs = 1 << 14;
RtvInfo g_rtv[kRtvs];
SRWLOCK g_rtvLock = SRWLOCK_INIT;
size_t HashH(SIZE_T h, size_t n) { return (size_t)((h >> 5) * 0x9E3779B97F4A7C15ull >> 20) & (n - 1); }
void RtvPut(SIZE_T h, ID3D12Resource* r, DXGI_FORMAT f) {
    RtvInfo e{h, r, 0, 0, f};
    if (r) {
        const D3D12_RESOURCE_DESC d = r->GetDesc();
        e.w = d.Width;
        e.hgt = d.Height;
        if (f == DXGI_FORMAT_UNKNOWN) e.fmt = d.Format;
    }
    AcquireSRWLockExclusive(&g_rtvLock);
    size_t i = HashH(h, kRtvs);
    for (int k = 0; k < 64; ++k, i = (i + 1) & (kRtvs - 1))
        if (g_rtv[i].h == h || !g_rtv[i].h) { g_rtv[i] = e; break; }
    ReleaseSRWLockExclusive(&g_rtvLock);
}
bool RtvGet(SIZE_T h, RtvInfo* out) {
    AcquireSRWLockShared(&g_rtvLock);
    size_t i = HashH(h, kRtvs);
    bool ok = false;
    for (int k = 0; k < 64; ++k, i = (i + 1) & (kRtvs - 1)) {
        if (g_rtv[i].h == h) { *out = g_rtv[i]; ok = true; break; }
        if (!g_rtv[i].h) break;
    }
    ReleaseSRWLockShared(&g_rtvLock);
    return ok;
}
// CBV descriptors (CPU handle) -> buffer range; copied along by CopyDescriptors* (the probe's table CBVs)
struct CbvInfo { SIZE_T h; D3D12_GPU_VIRTUAL_ADDRESS va; UINT size; };
constexpr int kCbvs = 1 << 18;
CbvInfo* g_cbv = nullptr;  // (allocated at install: 6 MB)
SRWLOCK g_cbvLock = SRWLOCK_INIT;
void CbvPutLocked(SIZE_T h, D3D12_GPU_VIRTUAL_ADDRESS va, UINT size) {
    size_t i = HashH(h, kCbvs);
    for (int k = 0; k < 64; ++k, i = (i + 1) & (kCbvs - 1))
        if (g_cbv[i].h == h || !g_cbv[i].h) {
            if (va || g_cbv[i].h == h) g_cbv[i] = {h, va, size};  // (va 0: no longer a CBV - kept as a tombstone)
            return;
        }
}
bool CbvGetLocked(SIZE_T h, CbvInfo* out) {
    size_t i = HashH(h, kCbvs);
    for (int k = 0; k < 64; ++k, i = (i + 1) & (kCbvs - 1)) {
        if (g_cbv[i].h == h) { *out = g_cbv[i]; return g_cbv[i].va != 0; }
        if (!g_cbv[i].h) return false;
    }
    return false;
}
UINT g_incCbv = 0;
// shader-visible CBV / SRV / UAV heaps: GPU handle -> CPU handle
struct HeapInfo { SIZE_T cpu; UINT64 gpu; UINT n; };
HeapInfo g_heaps[64];
std::atomic<int> g_nHeaps{0};
SIZE_T GpuToCpu(UINT64 gpu) {
    const int n = g_nHeaps.load();
    for (int i = 0; i < n; ++i) {
        const HeapInfo& h = g_heaps[i];
        if (gpu >= h.gpu && gpu < h.gpu + (UINT64)h.n * g_incCbv) return h.cpu + (SIZE_T)(gpu - h.gpu);
    }
    return 0;
}
// mapped buffers: GPU VA range -> CPU address, sorted by VA (binary search at the draws)
struct MapInfo { UINT64 va, size; uint8_t* cpu; ID3D12Resource* res; };
constexpr int kMaps = 8192;
MapInfo g_maps[kMaps];
std::atomic<int> g_nMaps{0};
SRWLOCK g_mapLock = SRWLOCK_INIT;
const uint8_t* CpuOf(UINT64 va, UINT64 bytes) {
    AcquireSRWLockShared(&g_mapLock);
    int lo = 0, hi = g_nMaps.load() - 1;
    const uint8_t* p = nullptr;
    while (lo <= hi) {  // the last range starting at or below va
        const int mid = (lo + hi) / 2;
        if (g_maps[mid].va <= va) lo = mid + 1;
        else hi = mid - 1;
    }
    if (hi >= 0) {
        const MapInfo& m = g_maps[hi];
        if (va + bytes <= m.va + m.size) p = m.cpu + (va - m.va);
    }
    ReleaseSRWLockShared(&g_mapLock);
    return p;
}
void MapPut(ID3D12Resource* r, UINT64 va, UINT64 size, uint8_t* cpu) {
    AcquireSRWLockExclusive(&g_mapLock);
    int n = g_nMaps.load();
    for (int i = 0; i < n; ++i)
        if (g_maps[i].res == r || g_maps[i].va == va) {  // remapped / a new resource at that address: taken out
            memmove(&g_maps[i], &g_maps[i + 1], sizeof(MapInfo) * (size_t)(n - i - 1));
            --n;
            break;
        }
    if (n < kMaps) {
        int at = n;
        while (at > 0 && g_maps[at - 1].va > va) { g_maps[at] = g_maps[at - 1]; --at; }
        g_maps[at] = {va, size, cpu, r};
        ++n;
    }
    g_nMaps = n;
    ReleaseSRWLockExclusive(&g_mapLock);
}

// ---- probe / active state -------------------------------------------------------------------------------------------
std::atomic<uint64_t> g_probeFrom{0}, g_probeTo{0};  // Present counts [from, to)
std::atomic<int> g_markViews{0};                     // probe: view updates still to mark
bool Probing() {
    const uint64_t p = d3d::PresentCount();
    return p >= g_probeFrom.load(std::memory_order_relaxed) && p < g_probeTo.load(std::memory_order_relaxed);
}
std::atomic<bool> g_on{true}, g_flat{false}, g_broken{false}, g_failed{false};
std::atomic<uint64_t> g_markedUpdates{0}, g_uiSeen{0}, g_redirects{0}, g_pastes{0}, g_rpSkips{0}, g_sizeSkips{0};
std::atomic<uint64_t> g_markRefused{0};  // UI view updates not marked (the UI camera elsewhere - its draws not redirected)
std::atomic<ULONGLONG> g_lastMarkAt{0};
// the back buffer's size (Present); our two targets' size / format, and what the game's UI image needs
std::atomic<UINT> g_bbW{0}, g_bbH{0}, g_bbFmt{0};
std::atomic<UINT64> g_needKey{0};  // (w << 40 | h << 16 | fmt) of the UI image a draw wanted, 0 = none
std::atomic<UINT64> g_haveKey{0};  // our targets' (same key)
bool TargetsMatch(UINT64 w, UINT h, DXGI_FORMAT f) {
    const UINT64 key = (w << 40) | ((UINT64)h << 16) | (UINT64)f;
    if (key == g_haveKey.load() && key) return true;
    g_needKey = key;
    return false;
}
D3D12_CPU_DESCRIPTOR_HANDLE g_hudRtv[2] = {};  // B, G
std::atomic<bool> g_drewPacket{false};
std::atomic<uint64_t> g_clearedFor{~0ull};     // the Present count our clear ran for

struct Run {
    SIZE_T rtv;
    ID3D12Resource* res;
    UINT64 w;
    UINT h;
    int fmt;
    uint32_t draws, ui, indirect;
    int uiRoot;
    char uiKind;
    int uiOff;
    void* pso;
    bool viaRp, dsv;
};
constexpr int kRuns = 48, kRoots = 32;
struct ListState {
    std::atomic<void*> list{nullptr};
    // the game's bound targets
    D3D12_CPU_DESCRIPTOR_HANDLE rts[8] = {};
    UINT nRt = 0;
    BOOL single = FALSE;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = {};
    bool hasDsv = false, viaRp = false, full = false;
    UINT64 fullW = 0;
    UINT fullH = 0;
    DXGI_FORMAT fullFmt = DXGI_FORMAT_UNKNOWN;
    bool hudUsed = false;  // a UI draw went into our targets in this recording
    // the first bound target (any size) and the shading-rate image the mod bound on this list (foveated12; the list's
    // own state - D3D12 resets it with the list)
    UINT64 rt0W = 0;
    UINT rt0H = 0;
    DXGI_FORMAT rt0Fmt = DXGI_FORMAT_UNKNOWN;
    ID3D12Resource* fovImg = nullptr;
    void* pso = nullptr;
    UINT64 cbv[kRoots] = {};
    SIZE_T tbl[kRoots] = {};
    uint32_t con[kRoots][16] = {};
    uint8_t conN[kRoots] = {};
    Run runs[kRuns];
    int nRuns = 0;
    uint32_t dropped = 0;
};
constexpr int kLists = 1024;
ListState* g_lists = nullptr;  // (allocated at install)
ListState* StateOf(void* l, bool create) {
    if (!g_lists) return nullptr;
    size_t i = HashH((SIZE_T)l, kLists);
    for (int k = 0; k < kLists; ++k, i = (i + 1) & (kLists - 1)) {
        void* cur = g_lists[i].list.load(std::memory_order_acquire);
        if (cur == l) return &g_lists[i];
        if (!cur) {
            if (!create) return nullptr;
            void* expect = nullptr;
            if (g_lists[i].list.compare_exchange_strong(expect, l)) return &g_lists[i];
            if (expect == l) return &g_lists[i];
        }
    }
    return nullptr;
}
void ResetState(ListState* s) {
    s->nRt = 0;
    s->hasDsv = s->viaRp = s->full = false;
    s->hudUsed = false;
    s->rt0W = 0;
    s->rt0H = 0;
    s->rt0Fmt = DXGI_FORMAT_UNKNOWN;
    s->fovImg = nullptr;  // (Reset puts the list's shading rate back to the default: 1x1, no image)
    s->pso = nullptr;
    memset(s->cbv, 0, sizeof(s->cbv));
    memset(s->tbl, 0, sizeof(s->tbl));
    memset(s->conN, 0, sizeof(s->conN));
    s->nRuns = 0;
    s->dropped = 0;
}
void NoteTargets(ListState* s, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rts, BOOL single,
                 const D3D12_CPU_DESCRIPTOR_HANDLE* ds, bool viaRp) {
    s->nRt = n > 8 ? 8 : n;
    s->single = single;
    for (UINT i = 0; i < s->nRt; ++i) s->rts[i] = rts ? (single ? rts[0] : rts[i]) : D3D12_CPU_DESCRIPTOR_HANDLE{};
    s->hasDsv = ds != nullptr;
    if (ds) s->dsv = *ds;
    s->viaRp = viaRp;
    s->full = false;
    s->rt0W = 0;
    s->rt0H = 0;
    s->rt0Fmt = DXGI_FORMAT_UNKNOWN;
    RtvInfo ri{};
    if (s->nRt >= 1 && rts && RtvGet(rts[0].ptr, &ri) && ri.res) {
        s->rt0W = ri.w;
        s->rt0H = ri.hgt;
        s->rt0Fmt = ri.fmt;
        if (ri.w == g_bbW.load() && ri.hgt == g_bbH.load() && (UINT)ri.fmt == g_bbFmt.load()) {
            s->full = true;
            s->fullW = ri.w;
            s->fullH = ri.hgt;
            s->fullFmt = ri.fmt;
        }
    }
}

int FindMarker(const uint8_t* p, UINT bytes) {
    if (!p) return -1;
    const UINT n = bytes / 4 > 512 ? 512 : bytes / 4;
    __try {
        const float* f = (const float*)p;
        for (UINT i = 0; i < n; ++i)
            if (f[i] == kMarker) return (int)i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}
// the active test: a root CBV whose memory holds the marker at float 19 (the UI's viewData) - on root parameter 3, where
// the probe found every UI draw's viewData (gowrvr.ini sharp_ui_root, -1 = any: scene buffers can hold 1/1024 there too)
std::atomic<int> g_uiRoot{-2};  // (read on first use: no static initialiser in the __try function below)
bool UiCbvBound(const ListState* s) {
    if (g_uiRoot.load(std::memory_order_relaxed) == -2) g_uiRoot = (int)config::GetFloat("sharp_ui_root", 3.f);
    const int only = g_uiRoot.load(std::memory_order_relaxed);
    for (int r = 0; r < kRoots; ++r) {
        if (!s->cbv[r] || (only >= 0 && r != only)) continue;
        const uint8_t* p = CpuOf(s->cbv[r], (kMarkerFloat + 1) * 4);
        if (!p) continue;
        __try {
            if (((const float*)p)[kMarkerFloat] == kMarker) return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return false;
}

// probe: does this draw read a marked viewData? (root index, kind C root CBV / K root constants / T table CBV, offset)
bool MarkedNow(ListState* s, int* root, char* kind, int* off) {
    for (int r = 0; r < kRoots; ++r) {
        if (s->cbv[r]) {
            const int o = FindMarker(CpuOf(s->cbv[r], 256), 256);
            if (o >= 0) { *root = r; *kind = 'C'; *off = o; return true; }
        }
        if (s->conN[r]) {
            for (int i = 0; i < s->conN[r]; ++i) {
                float v;
                memcpy(&v, &s->con[r][i], 4);
                if (v == kMarker) { *root = r; *kind = 'K'; *off = i; return true; }
            }
        }
        if (s->tbl[r] && g_cbv && g_incCbv) {
            for (int d = 0; d < 8; ++d) {
                CbvInfo c;
                AcquireSRWLockShared(&g_cbvLock);
                const bool ok = CbvGetLocked(s->tbl[r] + (SIZE_T)d * g_incCbv, &c);
                ReleaseSRWLockShared(&g_cbvLock);
                if (!ok) continue;
                const UINT bytes = c.size < 2048 ? c.size : 2048;
                const int o = FindMarker(CpuOf(c.va, bytes), bytes);
                if (o >= 0) { *root = r; *kind = 'T'; *off = d * 1000 + o; return true; }
            }
        }
    }
    return false;
}

void NoteDrawProbe(ListState* s, bool indirect) {
    Run* r = s->nRuns ? &s->runs[s->nRuns - 1] : nullptr;
    const SIZE_T rt0 = s->nRt ? s->rts[0].ptr : 0;
    if (!r || r->rtv != rt0) {
        if (s->nRuns >= kRuns) { ++s->dropped; return; }
        r = &s->runs[s->nRuns++];
        memset(r, 0, sizeof(*r));
        r->rtv = rt0;
        r->uiRoot = -1;
        r->pso = s->pso;
        r->viaRp = s->viaRp;
        r->dsv = s->hasDsv;
        RtvInfo ri{};
        if (rt0 && RtvGet(rt0, &ri)) { r->res = ri.res; r->w = ri.w; r->h = ri.hgt; r->fmt = (int)ri.fmt; }
    }
    ++r->draws;
    if (indirect) ++r->indirect;
    int root = -1, off = -1;
    char kind = '?';
    if (MarkedNow(s, &root, &kind, &off)) {
        ++r->ui;
        if (r->uiRoot < 0) { r->uiRoot = root; r->uiKind = kind; r->uiOff = off; }
        static std::atomic<int> dumped{0};
        if (kind == 'C' && dumped.fetch_add(1) < 2)
            if (const uint8_t* p = CpuOf(s->cbv[root], 256)) {
                char line[1400];
                int len = sprintf_s(line, "hudprobe: UI viewData (root %d, marker at float %d):", root, off);
                for (int i = 0; i < 64 && len < 1300; ++i)
                    len += sprintf_s(line + len, sizeof(line) - len, "%s%.4g", i % 16 ? " " : " | ", ((const float*)p)[i]);
                Log("%s", line);
            }
    }
}

bool ActiveNow();  // (below)

// ---- hooks: the command lists ---------------------------------------------------------------------------------------
using PFN_Reset = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
using PFN_DrawI = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
using PFN_DrawII = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, INT, UINT);
using PFN_SetPso = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using PFN_SetRootSig = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);
using PFN_SetTable = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
using PFN_SetCbv = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
using PFN_Set32 = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
using PFN_OMSetRT = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL,
                                             const D3D12_CPU_DESCRIPTOR_HANDLE*);
using PFN_ExecInd = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandSignature*, UINT, ID3D12Resource*,
                                             UINT64, ID3D12Resource*, UINT64);
using PFN_BeginRP = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*, UINT, const D3D12_RENDER_PASS_RENDER_TARGET_DESC*,
                                             const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC*, D3D12_RENDER_PASS_FLAGS);
using PFN_EndRP = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*);

// Before a draw: a UI draw onto the full-resolution image goes into B and G instead (true = drawn here)
template <class F>
bool RedirectUi(ID3D12GraphicsCommandList* l, ListState* s, F&& draw) {
    if (!s || !s->full || !ActiveNow()) return false;
    bool ui;
    {
        GOWVR_PERF(kCmdList);
        ui = UiCbvBound(s);
    }
    if (!ui) return false;
    ++g_uiSeen;
    if (s->viaRp) { ++g_rpSkips; return false; }  // (inside a render pass the targets cannot change: drawn as the game's)
    if (!TargetsMatch(s->fullW, s->fullH, s->fullFmt)) { ++g_sizeSkips; return false; }
    auto setRt = ORIG(g_listVt, l, S().listOMSetRenderTargets, PFN_OMSetRT);
    for (int k = 0; k < 2; ++k) {
        setRt(l, 1, &g_hudRtv[k], FALSE, s->hasDsv ? &s->dsv : nullptr);
        draw();
    }
    setRt(l, s->nRt, s->nRt ? s->rts : nullptr, s->single, s->hasDsv ? &s->dsv : nullptr);
    s->hudUsed = true;
    ++g_redirects;
    return true;
}

HRESULT STDMETHODCALLTYPE hk_Reset(ID3D12GraphicsCommandList* l, ID3D12CommandAllocator* a, ID3D12PipelineState* p) {
    const HRESULT hr = ORIG(g_listVt, l, S().listReset, PFN_Reset)(l, a, p);
    if (ListState* s = StateOf(l, false)) { ResetState(s); s->pso = p; }
    return hr;
}
void STDMETHODCALLTYPE hk_DrawI(ID3D12GraphicsCommandList* l, UINT a, UINT b, UINT c, UINT d) {
    auto orig = ORIG(g_listVt, l, S().listDrawInstanced, PFN_DrawI);
    const uint64_t perfA = __rdtsc();
    ListState* s = StateOf(l, false);
    if (s && Probing()) NoteDrawProbe(s, false);
    perf::Add(perf::kCmdList, __rdtsc() - perfA);
    if (RedirectUi(l, s, [&] { orig(l, a, b, c, d); })) return;
    orig(l, a, b, c, d);
}
void STDMETHODCALLTYPE hk_DrawII(ID3D12GraphicsCommandList* l, UINT a, UINT b, UINT c, INT d, UINT e) {
    auto orig = ORIG(g_listVt, l, S().listDrawIndexedInstanced, PFN_DrawII);
    const uint64_t perfA = __rdtsc();
    ListState* s = StateOf(l, false);
    if (s && Probing()) NoteDrawProbe(s, false);
    perf::Add(perf::kCmdList, __rdtsc() - perfA);
    if (RedirectUi(l, s, [&] { orig(l, a, b, c, d, e); })) return;
    orig(l, a, b, c, d, e);
}
void STDMETHODCALLTYPE hk_ExecInd(ID3D12GraphicsCommandList* l, ID3D12CommandSignature* sig, UINT n, ID3D12Resource* a,
                                  UINT64 ao, ID3D12Resource* c, UINT64 co) {
    auto orig = ORIG(g_listVt, l, S().listExecuteIndirect, PFN_ExecInd);
    ListState* s = StateOf(l, false);
    if (s && Probing()) NoteDrawProbe(s, true);
    orig(l, sig, n, a, ao, c, co);  // (never redirected: the UI's draws are direct ones)
}
void STDMETHODCALLTYPE hk_SetPso(ID3D12GraphicsCommandList* l, ID3D12PipelineState* p) {
    ORIG(g_listVt, l, S().listSetPipelineState, PFN_SetPso)(l, p);
    if (ListState* s = StateOf(l, false)) s->pso = p;
}
void STDMETHODCALLTYPE hk_SetRootSig(ID3D12GraphicsCommandList* l, ID3D12RootSignature* rs) {
    ORIG(g_listVt, l, S().listSetGraphicsRootSignature, PFN_SetRootSig)(l, rs);
    if (ListState* s = StateOf(l, false)) {  // a new root signature: the root arguments are undefined again
        memset(s->cbv, 0, sizeof(s->cbv));
        memset(s->tbl, 0, sizeof(s->tbl));
        memset(s->conN, 0, sizeof(s->conN));
    }
}
void STDMETHODCALLTYPE hk_SetTable(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h) {
    ORIG(g_listVt, l, S().listSetGraphicsRootDescriptorTable, PFN_SetTable)(l, i, h);
    if (i < kRoots)
        if (ListState* s = StateOf(l, false)) {
            s->tbl[i] = Probing() ? GpuToCpu(h.ptr) : 0;
            s->cbv[i] = 0;
            s->conN[i] = 0;
        }
}
void STDMETHODCALLTYPE hk_SetCbv(ID3D12GraphicsCommandList* l, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va) {
    ORIG(g_listVt, l, S().listSetGraphicsRootConstantBufferView, PFN_SetCbv)(l, i, va);
    if (i < kRoots)
        if (ListState* s = StateOf(l, false)) { s->cbv[i] = va; s->tbl[i] = 0; s->conN[i] = 0; }
}
void STDMETHODCALLTYPE hk_Set32(ID3D12GraphicsCommandList* l, UINT i, UINT n, const void* data, UINT off) {
    ORIG(g_listVt, l, S().listSetGraphicsRoot32BitConstants, PFN_Set32)(l, i, n, data, off);
    if (i < kRoots && data)
        if (ListState* s = StateOf(l, false)) {
            if (Probing()) {
                for (UINT k = 0; k < n && off + k < 16; ++k) s->con[i][off + k] = ((const uint32_t*)data)[k];
                const UINT top = off + n > 16 ? 16 : off + n;
                if (top > s->conN[i]) s->conN[i] = (uint8_t)top;
            }
            s->cbv[i] = 0;
            s->tbl[i] = 0;
        }
}
// ---- fixed foveated rendering (stereo/foveated12): the shading-rate image bound / unbound with the game's targets -----
using PFN_RSRate = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList5*, D3D12_SHADING_RATE, const D3D12_SHADING_RATE_COMBINER*);
using PFN_RSImage = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList5*, ID3D12Resource*);
// after the game bound its targets (OMSetRenderTargets / BeginRenderPass): the mod's own calls go to the ORIGINAL
// functions (never through the hooks below, which tell the game's own use apart)
void FovApply(ID3D12GraphicsCommandList* l, ListState* s) {
    auto rate = ORIG(g_listVt, l, S().listRSSetShadingRate, PFN_RSRate);
    auto img = ORIG(g_listVt, l, S().listRSSetShadingRateImage, PFN_RSImage);
    if (!rate || !img) return;  // (not an ID3D12GraphicsCommandList5 vtable)
    ID3D12Resource* want = s->nRt && s->rt0W ? FovWant(s->nRt, s->rt0W, s->rt0H, s->rt0Fmt, s->hasDsv, s->full, g_bbW.load(),
                                                       g_bbH.load())
                                             : nullptr;
    if (want == s->fovImg) return;
    ID3D12GraphicsCommandList5* l5 = (ID3D12GraphicsCommandList5*)l;
    if (want) {
        const D3D12_SHADING_RATE_COMBINER c[2] = {D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_OVERRIDE};
        rate(l5, D3D12_SHADING_RATE_1X1, c);
        img(l5, want);
    } else {
        img(l5, nullptr);
        const D3D12_SHADING_RATE_COMBINER c[2] = {D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_PASSTHROUGH};
        rate(l5, D3D12_SHADING_RATE_1X1, c);
    }
    s->fovImg = want;
    FovCounted(want != nullptr);
}
void STDMETHODCALLTYPE hk_RSRate(ID3D12GraphicsCommandList5* l, D3D12_SHADING_RATE r, const D3D12_SHADING_RATE_COMBINER* c) {
    FovGameUsesVrs("RSSetShadingRate");
    ORIG(g_listVt, l, S().listRSSetShadingRate, PFN_RSRate)(l, r, c);
}
void STDMETHODCALLTYPE hk_RSImage(ID3D12GraphicsCommandList5* l, ID3D12Resource* res) {
    FovGameUsesVrs("RSSetShadingRateImage");
    ORIG(g_listVt, l, S().listRSSetShadingRateImage, PFN_RSImage)(l, res);
}

void STDMETHODCALLTYPE hk_OMSetRT(ID3D12GraphicsCommandList* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rts, BOOL single,
                                  const D3D12_CPU_DESCRIPTOR_HANDLE* ds) {
    ORIG(g_listVt, l, S().listOMSetRenderTargets, PFN_OMSetRT)(l, n, rts, single, ds);
    if (ListState* s = StateOf(l, true)) {
        NoteTargets(s, n, rts, single, ds, false);
        FovApply(l, s);
    }
}
void STDMETHODCALLTYPE hk_BeginRP(ID3D12GraphicsCommandList4* l, UINT n, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* rts,
                                  const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* ds, D3D12_RENDER_PASS_FLAGS f) {
    ORIG(g_listVt, l, S().listBeginRenderPass, PFN_BeginRP)(l, n, rts, ds, f);
    if (ListState* s = StateOf(l, true)) {
        D3D12_CPU_DESCRIPTOR_HANDLE h[8] = {};
        for (UINT i = 0; i < n && i < 8; ++i) h[i] = rts[i].cpuDescriptor;
        D3D12_CPU_DESCRIPTOR_HANDLE dh = ds ? ds->cpuDescriptor : D3D12_CPU_DESCRIPTOR_HANDLE{};
        NoteTargets(s, n, n ? h : nullptr, FALSE, ds ? &dh : nullptr, true);
        FovApply((ID3D12GraphicsCommandList*)l, s);
    }
}
void STDMETHODCALLTYPE hk_EndRP(ID3D12GraphicsCommandList4* l) {
    ORIG(g_listVt, l, S().listEndRenderPass, PFN_EndRP)(l);
    if (ListState* s = StateOf(l, false)) { s->nRt = 0; s->full = false; s->viaRp = false; }
}

void HookList(void* l) {
    const d3d::D3d12Slots& s = S();
    const int slots[] = {s.listReset, s.listDrawInstanced, s.listDrawIndexedInstanced, s.listExecuteIndirect,
                         s.listSetPipelineState, s.listSetGraphicsRootSignature, s.listSetGraphicsRootDescriptorTable,
                         s.listSetGraphicsRootConstantBufferView, s.listSetGraphicsRoot32BitConstants,
                         s.listOMSetRenderTargets, s.listBeginRenderPass, s.listEndRenderPass, s.listRSSetShadingRate,
                         s.listRSSetShadingRateImage};
    void* const hooks[] = {(void*)&hk_Reset, (void*)&hk_DrawI, (void*)&hk_DrawII, (void*)&hk_ExecInd, (void*)&hk_SetPso,
                           (void*)&hk_SetRootSig, (void*)&hk_SetTable, (void*)&hk_SetCbv, (void*)&hk_Set32,
                           (void*)&hk_OMSetRT, (void*)&hk_BeginRP, (void*)&hk_EndRP, (void*)&hk_RSRate, (void*)&hk_RSImage};
    void** vt = *(void***)l;
    for (const VtOrig& o : g_listVt)
        if (o.vt == vt) return;
    // the render pass calls exist only on ID3D12GraphicsCommandList4 and later, the shading-rate calls (foveated12) on
    // ID3D12GraphicsCommandList5: patched only when the list is one - and, for 5, only when the interface is this very
    // object (Streamline's wrapper: the same vtable carries the slots; another object would not)
    ID3D12GraphicsCommandList4* l4 = nullptr;
    const bool has4 = SUCCEEDED(((IUnknown*)l)->QueryInterface(__uuidof(ID3D12GraphicsCommandList4), (void**)&l4));
    if (l4) l4->Release();
    ID3D12GraphicsCommandList5* l5 = nullptr;
    const bool got5 = has4 && SUCCEEDED(((IUnknown*)l)->QueryInterface(__uuidof(ID3D12GraphicsCommandList5), (void**)&l5));
    const bool has5 = got5 && (void*)l5 == l;
    if (l5) l5->Release();
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 4)
        Log("hud12: command list vtable %p - ID3D12GraphicsCommandList4 %s, 5 %s (foveated rendering %s)", (void*)vt,
            has4 ? "yes" : "no", has5 ? "yes" : got5 ? "another object" : "no", has5 ? "possible" : "not on these lists");
    PatchSlots(g_listVt, 4, l, slots, hooks, has5 ? 14 : has4 ? 12 : 10, "command list");
}

// ---- hooks: the device ------------------------------------------------------------------------------------------------
using PFN_CreateList = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*,
                                                   ID3D12PipelineState*, REFIID, void**);
using PFN_CreateList1 = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device4*, UINT, D3D12_COMMAND_LIST_TYPE, D3D12_COMMAND_LIST_FLAGS,
                                                    REFIID, void**);
using PFN_CreateRtv = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*,
                                               D3D12_CPU_DESCRIPTOR_HANDLE);
using PFN_CreateCbv = void(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using PFN_CreateHeap = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**);
using PFN_CopyDesc = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
                                              const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
using PFN_CopyDescSimple = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);
using PFN_CreateCommitted = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
                                                        const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
                                                        const D3D12_CLEAR_VALUE*, REFIID, void**);
using PFN_CreatePlaced = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*,
                                                     D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**);
using PFN_Map = HRESULT(STDMETHODCALLTYPE*)(ID3D12Resource*, UINT, const D3D12_RANGE*, void**);

HRESULT STDMETHODCALLTYPE hk_Map(ID3D12Resource* r, UINT sub, const D3D12_RANGE* range, void** data) {
    const HRESULT hr = ORIG(g_resVt, r, S().resMap, PFN_Map)(r, sub, range, data);
    if (SUCCEEDED(hr) && data && *data && sub == 0) {
        const D3D12_RESOURCE_DESC d = r->GetDesc();
        if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) MapPut(r, r->GetGPUVirtualAddress(), d.Width, (uint8_t*)*data);
    }
    return hr;
}
void HookResource(void* r) {
    const int slots[] = {S().resMap};
    void* const hooks[] = {(void*)&hk_Map};
    void** vt = *(void***)r;
    for (const VtOrig& o : g_resVt)
        if (o.vt == vt) return;
    PatchSlots(g_resVt, 8, r, slots, hooks, 1, "resource");
}

HRESULT STDMETHODCALLTYPE hk_CreateList(ID3D12Device* d, UINT mask, D3D12_COMMAND_LIST_TYPE t, ID3D12CommandAllocator* a,
                                        ID3D12PipelineState* p, REFIID riid, void** out) {
    const HRESULT hr = ORIG(g_devVt, d, S().devCreateCommandList, PFN_CreateList)(d, mask, t, a, p, riid, out);
    if (SUCCEEDED(hr) && out && *out && t == D3D12_COMMAND_LIST_TYPE_DIRECT) HookList(*out);
    return hr;
}
HRESULT STDMETHODCALLTYPE hk_CreateList1(ID3D12Device4* d, UINT mask, D3D12_COMMAND_LIST_TYPE t, D3D12_COMMAND_LIST_FLAGS f,
                                         REFIID riid, void** out) {
    const HRESULT hr = ORIG(g_devVt, d, S().devCreateCommandList1, PFN_CreateList1)(d, mask, t, f, riid, out);
    if (SUCCEEDED(hr) && out && *out && t == D3D12_COMMAND_LIST_TYPE_DIRECT) HookList(*out);
    return hr;
}
void STDMETHODCALLTYPE hk_CreateRtv(ID3D12Device* d, ID3D12Resource* r, const D3D12_RENDER_TARGET_VIEW_DESC* desc,
                                    D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ORIG(g_devVt, d, S().devCreateRenderTargetView, PFN_CreateRtv)(d, r, desc, h);
    RtvPut(h.ptr, r, desc ? desc->Format : DXGI_FORMAT_UNKNOWN);
}
void STDMETHODCALLTYPE hk_CreateCbv(ID3D12Device* d, const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ORIG(g_devVt, d, S().devCreateConstantBufferView, PFN_CreateCbv)(d, desc, h);
    if (!g_cbv) return;
    AcquireSRWLockExclusive(&g_cbvLock);
    CbvPutLocked(h.ptr, desc ? desc->BufferLocation : 0, desc ? desc->SizeInBytes : 0);
    ReleaseSRWLockExclusive(&g_cbvLock);
}
HRESULT STDMETHODCALLTYPE hk_CreateHeap(ID3D12Device* d, const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID riid, void** out) {
    const HRESULT hr = ORIG(g_devVt, d, S().devCreateDescriptorHeap, PFN_CreateHeap)(d, desc, riid, out);
    if (SUCCEEDED(hr) && out && *out && desc && desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
        (desc->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) {
        ID3D12DescriptorHeap* h = nullptr;
        if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(__uuidof(ID3D12DescriptorHeap), (void**)&h)) && h) {
            const int i = g_nHeaps.load();
            if (i < 64) {
                g_heaps[i] = {h->GetCPUDescriptorHandleForHeapStart().ptr, h->GetGPUDescriptorHandleForHeapStart().ptr,
                              desc->NumDescriptors};
                g_nHeaps = i + 1;
                Log("hud12: shader-visible CBV/SRV/UAV heap %p: %u descriptors", (void*)h, desc->NumDescriptors);
            }
            h->Release();
        }
    }
    return hr;
}
void CopyCbvs(SIZE_T dst, SIZE_T src, UINT n) {
    if (!g_cbv || !g_incCbv) return;
    AcquireSRWLockExclusive(&g_cbvLock);
    for (UINT i = 0; i < n; ++i) {
        CbvInfo c;
        const bool ok = CbvGetLocked(src + (SIZE_T)i * g_incCbv, &c);
        CbvPutLocked(dst + (SIZE_T)i * g_incCbv, ok ? c.va : 0, ok ? c.size : 0);
    }
    ReleaseSRWLockExclusive(&g_cbvLock);
}
std::atomic<bool> g_trackTables{false};  // descriptor-table CBVs: only for the probe (the copies are frequent)
void STDMETHODCALLTYPE hk_CopyDescSimple(ID3D12Device* d, UINT n, D3D12_CPU_DESCRIPTOR_HANDLE dst, D3D12_CPU_DESCRIPTOR_HANDLE src,
                                         D3D12_DESCRIPTOR_HEAP_TYPE t) {
    ORIG(g_devVt, d, S().devCopyDescriptorsSimple, PFN_CopyDescSimple)(d, n, dst, src, t);
    if (t == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV && g_trackTables.load(std::memory_order_relaxed)) CopyCbvs(dst.ptr, src.ptr, n);
}
void STDMETHODCALLTYPE hk_CopyDesc(ID3D12Device* d, UINT nd, const D3D12_CPU_DESCRIPTOR_HANDLE* ds, const UINT* dsz, UINT ns,
                                   const D3D12_CPU_DESCRIPTOR_HANDLE* ss, const UINT* ssz, D3D12_DESCRIPTOR_HEAP_TYPE t) {
    ORIG(g_devVt, d, S().devCopyDescriptors, PFN_CopyDesc)(d, nd, ds, dsz, ns, ss, ssz, t);
    if (t != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !ds || !ss || !g_trackTables.load(std::memory_order_relaxed)) return;
    // the flattened destination and source sequences walked together (a null size = 1 descriptor per range)
    UINT di = 0, doff = 0, si = 0, soff = 0;
    while (di < nd && si < ns) {
        const UINT dn = dsz ? dsz[di] : 1, sn = ssz ? ssz[si] : 1;
        const UINT k = dn - doff < sn - soff ? dn - doff : sn - soff;
        if (k) CopyCbvs(ds[di].ptr + (SIZE_T)doff * g_incCbv, ss[si].ptr + (SIZE_T)soff * g_incCbv, k);
        doff += k;
        soff += k;
        if (doff >= dn) { ++di; doff = 0; }
        if (soff >= sn) { ++si; soff = 0; }
    }
}
HRESULT STDMETHODCALLTYPE hk_CreateCommitted(ID3D12Device* d, const D3D12_HEAP_PROPERTIES* hp, D3D12_HEAP_FLAGS hf,
                                             const D3D12_RESOURCE_DESC* rd, D3D12_RESOURCE_STATES st,
                                             const D3D12_CLEAR_VALUE* cv, REFIID riid, void** out) {
    const HRESULT hr = ORIG(g_devVt, d, S().devCreateCommittedResource, PFN_CreateCommitted)(d, hp, hf, rd, st, cv, riid, out);
    if (SUCCEEDED(hr) && out && *out) HookResource(*out);
    return hr;
}
HRESULT STDMETHODCALLTYPE hk_CreatePlaced(ID3D12Device* d, ID3D12Heap* h, UINT64 off, const D3D12_RESOURCE_DESC* rd,
                                          D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE* cv, REFIID riid, void** out) {
    const HRESULT hr = ORIG(g_devVt, d, S().devCreatePlacedResource, PFN_CreatePlaced)(d, h, off, rd, st, cv, riid, out);
    if (SUCCEEDED(hr) && out && *out) HookResource(*out);
    return hr;
}

const char* FmtName(int f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8s";
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "BGRA8";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "BGRA8s";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
    case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10F";
    default: return nullptr;
    }
}

// ---- our own objects: the two HUD targets, the clear / paste recordings ---------------------------------------------
const char kPasteShader[] = R"(
Texture2D hudB : register(t0);
Texture2D hudG : register(t1);
SamplerState smp : register(s0);
// UI scale x / y; one output pixel in HUD uv; the boss bar's box (GoW 2018 D-326 for GoWR, bs 0 = off): within bu of the
// centre across and between the lines bt .. bb (HUD uv; the bar, the boss's name and the emblem as the game lays them out)
// the HUD is shown bs higher - its own place left empty - in the headset's HUD (the layer / the in-picture paste)
cbuffer C : register(b0) { float sx; float sy; float fx; float fy; float bs; float bu; float bt; float bb; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
// 3 x 3 taps `st` apart (one HUD texel or the output pixel's footprint): colour, see-through
void Taps(float2 a, float2 st, out float3 c, out float3 t) {
    c = 0;
    t = 0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 o = a + float2(x, y) * st;
            float3 b = hudB.SampleLevel(smp, o, 0).rgb, g = hudG.SampleLevel(smp, o, 0).rgb;
            c += b;
            t += saturate(2 * (g - b));
        }
    }
    c /= 9;
    t /= 9;
}
bool InBox(float2 a) { return abs(a.x - 0.5) <= bu && a.y >= bt && a.y <= bb; }
// the HUD at a, with the boss bar's box moved: empty at its own place, drawn bs higher over what is there
void HudAt(float2 a, float2 st, out float3 c, out float3 t) {
    Taps(a, st, c, t);
    if (bs > 0) {
        if (InBox(a)) { c = 0; t = 1; }
        const float2 s = float2(a.x, a.y + bs);
        if (InBox(s)) {
            float3 c2, t2;
            Taps(s, st, c2, t2);
            c = c2 + t2 * c;  // (premultiplied over: colour + see-through x under)
            t = t2 * t;
        }
    }
}
// the paste: 3 x 3 taps over the output pixel's footprint when it covers more than one HUD texel (the VR paste: sx < 1;
// the desktop window's full-size HUD: the 2560-texel HUD into a 720 .. 1440-pixel window)
float4 ps(V i) : SV_Target {
    float2 a = 0.5 + (i.uv - 0.5) / float2(sx, sy);
    if (any(a < 0) || any(a > 1)) return float4(0, 0, 0, 0);
    float2 dim;
    hudB.GetDimensions(dim.x, dim.y);
    const float n = any(float2(fx, fy) * dim > 1.01) ? 1.0 / 3 : 0;
    float3 c, t;
    HudAt(a, float2(fx, fy) * n, c, t);
    return float4(c, 1 - dot(t, 1.0 / 3));
}
// the HUD layer (D-246): the whole HUD at the layer's size - 3 x 3 taps over each layer texel's footprint (sx, sy unused;
// fx, fy = one layer texel in HUD uv) - as premultiplied LINEAR colour (the headset's swapchain is sRGB: the hardware
// encodes on write, the compositor blends in linear)
float3 lin(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float4 ps_layer(V i) : SV_Target {
    float3 c, t;
    HudAt(i.uv, float2(fx, fy) / 3, c, t);
    const float a = saturate(1 - dot(t, 1.0 / 3));
    // (un-premultiplied for the decode, premultiplied again; a nearly transparent texel - an additive glow - as it is)
    const float3 l = a > 0.02 ? lin(saturate(c / a)) * a : lin(saturate(c));
    return float4(l, a);
}
)";

ID3D12Device* g_dev = nullptr;
ID3D12Resource* g_tgt[2] = {};          // B, G
D3D12_RESOURCE_STATES g_tgtState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
ID3D12DescriptorHeap* g_rtvHeap = nullptr;  // 0, 1: B, G; 2..5: back buffers; 6, 7: the eyes' HUD layers
ID3D12DescriptorHeap* g_srvHeap = nullptr;  // shader visible: B, G
UINT g_rtvInc = 0;
ID3D12RootSignature* g_rs = nullptr;
ID3DBlob* g_vsb = nullptr;
ID3DBlob* g_psb = nullptr;
ID3DBlob* g_pslb = nullptr;  // the layer's pixel shader
ID3D12PipelineState* g_pso = nullptr;
ID3D12PipelineState* g_layerPso = nullptr;
DXGI_FORMAT g_layerPsoFmt = DXGI_FORMAT_UNKNOWN;
// the HUD layer of each eye (D-246): resolved at that eye's Present, copied into its quad swapchain by xr.cpp
struct LayerTex { ID3D12Resource* tex = nullptr; UINT w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
                  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_SOURCE; float sx = 0, sy = 0; };
LayerTex g_layer[2];
std::atomic<bool> g_layerFresh[2] = {false, false};
std::atomic<ULONGLONG> g_layerAt[2] = {0, 0};
std::atomic<uint64_t> g_layerResolves{0};
DXGI_FORMAT g_psoFmt = DXGI_FORMAT_UNKNOWN;
constexpr int kCtx = 6;
struct Ctx { ID3D12CommandAllocator* alloc = nullptr; ID3D12GraphicsCommandList* list = nullptr; UINT64 fence = 0; };
Ctx g_ctx[kCtx];
int g_ctxNext = 0;
ID3D12Fence* g_fence = nullptr;
HANDLE g_event = nullptr;
UINT64 g_fenceValue = 0;
SRWLOCK g_ownLock = SRWLOCK_INIT;  // our recordings (the clear at a submit, the paste at Present)
bool g_objectsReady = false;

bool CreateObjects(ID3D12Device* dev) {
    if (g_objectsReady) return true;
    if (g_failed.load()) return false;
    g_failed = true;  // (cleared at the end)
    HMODULE c = LoadLibraryW(L"d3dcompiler_47.dll");
    using PFN_Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
                                         ID3DBlob**, ID3DBlob**);
    auto compile = c ? (PFN_Compile)GetProcAddress(c, "D3DCompile") : nullptr;
    using PFN_Serialize = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                           ID3DBlob**);
    HMODULE d12 = GetModuleHandleW(L"d3d12.dll");
    auto serialize = d12 ? (PFN_Serialize)GetProcAddress(d12, "D3D12SerializeRootSignature") : nullptr;
    if (!compile || !serialize) { Log("hud12: d3dcompiler_47 / D3D12SerializeRootSignature unavailable - sharp HUD off"); return false; }
    ID3DBlob* err = nullptr;
    if (FAILED(compile(kPasteShader, sizeof(kPasteShader) - 1, "hud12", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &g_vsb, &err)) ||
        FAILED(compile(kPasteShader, sizeof(kPasteShader) - 1, "hud12", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &g_psb, &err)) ||
        FAILED(compile(kPasteShader, sizeof(kPasteShader) - 1, "hud12", nullptr, nullptr, "ps_layer", "ps_5_0", 0, 0, &g_pslb,
                       &err))) {
        Log("hud12: paste shader compile failed: %s - sharp HUD off", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 8};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rsd{2, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* rsb = nullptr;
    if (FAILED(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err)) ||
        FAILED(dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature),
                                        (void**)&g_rs))) {
        Log("hud12: root signature failed - sharp HUD off");
        return false;
    }
    rsb->Release();
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_rtvHeap))) return false;
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_srvHeap))) return false;
    g_rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (int k = 0; k < 2; ++k) {
        g_hudRtv[k] = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        g_hudRtv[k].ptr += (SIZE_T)k * g_rtvInc;
    }
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence))) return false;
    g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    for (Ctx& cx : g_ctx) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                               (void**)&cx.alloc)) ||
            FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cx.alloc, nullptr,
                                          __uuidof(ID3D12GraphicsCommandList), (void**)&cx.list)))
            return false;
        cx.list->Close();
    }
    g_failed = false;
    g_objectsReady = true;
    Log("hud12: sharp HUD objects ready");
    return true;
}

ID3D12PipelineState* PasteFor(DXGI_FORMAT fmt) {
    if (g_pso && g_psoFmt == fmt) return g_pso;
    if (g_pso) { g_pso->Release(); g_pso = nullptr; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = g_rs;
    d.VS = {g_vsb->GetBufferPointer(), g_vsb->GetBufferSize()};
    d.PS = {g_psb->GetBufferPointer(), g_psb->GetBufferSize()};
    auto& t = d.BlendState.RenderTarget[0];  // C + T x the image; its alpha kept
    t.BlendEnable = TRUE;
    t.SrcBlend = D3D12_BLEND_ONE;
    t.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    t.BlendOp = D3D12_BLEND_OP_ADD;
    t.SrcBlendAlpha = D3D12_BLEND_ZERO;
    t.DestBlendAlpha = D3D12_BLEND_ONE;
    t.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    t.LogicOp = D3D12_LOGIC_OP_NOOP;
    t.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.DepthStencilState.DepthEnable = FALSE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = fmt;
    d.SampleDesc.Count = 1;
    const HRESULT hr = g_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&g_pso);
    Log("hud12: paste PSO for format %d hr=0x%08lx", (int)fmt, hr);
    if (FAILED(hr)) { g_pso = nullptr; g_failed = true; Log("hud12: no paste PSO - sharp HUD off"); return nullptr; }
    g_psoFmt = fmt;
    return g_pso;
}

void WaitFence(UINT64 v) {
    if (!v || g_fence->GetCompletedValue() >= v) return;
    g_fence->SetEventOnCompletion(v, g_event);
    WaitForSingleObject(g_event, 2000);
}
// a recording context whose last use the GPU has finished; Reset for recording
ID3D12GraphicsCommandList* BeginOwn(Ctx** out) {
    Ctx& cx = g_ctx[g_ctxNext];
    g_ctxNext = (g_ctxNext + 1) % kCtx;
    WaitFence(cx.fence);
    if (FAILED(cx.alloc->Reset()) || FAILED(cx.list->Reset(cx.alloc, nullptr))) return nullptr;
    *out = &cx;
    return cx.list;
}
void SubmitOwn(ID3D12CommandQueue* q, Ctx* cx) {
    cx->list->Close();
    ID3D12CommandList* l = cx->list;
    q->ExecuteCommandLists(1, &l);
    q->Signal(g_fence, ++g_fenceValue);
    cx->fence = g_fenceValue;
}

void Barrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    if (from == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    l->ResourceBarrier(1, &b);
}

// the two targets at the size / format the game's UI image wants (render thread, at Present: the queue is waited for)
void EnsureTargets(ID3D12CommandQueue* q) {
    const UINT64 key = g_needKey.load();
    if (!key || key == g_haveKey.load() || !g_objectsReady) return;
    const UINT64 w = key >> 40;
    const UINT h = (UINT)((key >> 16) & 0xffffff);
    const DXGI_FORMAT fmt = (DXGI_FORMAT)(key & 0xffff);
    if (g_haveKey.load()) {  // in use by work in flight: the queue finishes first (once per resize)
        q->Signal(g_fence, ++g_fenceValue);
        WaitFence(g_fenceValue);
        for (ID3D12Resource*& t : g_tgt) if (t) { t->Release(); t = nullptr; }
        g_haveKey = 0;
    }
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv[2] = {{fmt, {0, 0, 0, 0}}, {fmt, {0.5f, 0.5f, 0.5f, 0.5f}}};
    for (int k = 0; k < 2; ++k)
        if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                  &cv[k], __uuidof(ID3D12Resource), (void**)&g_tgt[k]))) {
            Log("hud12: HUD targets %llux%u fmt %d failed - sharp HUD off", (unsigned long long)w, h, (int)fmt);
            for (ID3D12Resource*& t : g_tgt) if (t) { t->Release(); t = nullptr; }
            g_failed = true;
            return;
        }
    g_tgtState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_CPU_DESCRIPTOR_HANDLE srv = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    const UINT srvInc = g_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (int k = 0; k < 2; ++k) {
        g_dev->CreateRenderTargetView(g_tgt[k], nullptr, g_hudRtv[k]);
        D3D12_CPU_DESCRIPTOR_HANDLE s = srv;
        s.ptr += (SIZE_T)k * srvInc;
        g_dev->CreateShaderResourceView(g_tgt[k], nullptr, s);
    }
    g_haveKey = key;
    Log("hud12: HUD targets %llux%u fmt %d (black / grey: the UI drawn twice - colour and coverage)", (unsigned long long)w,
        h, (int)fmt);
}

// our clear, before the batch that draws the UI into the targets (once per Present)
void ClearTargets(ID3D12CommandQueue* q) {
    AcquireSRWLockExclusive(&g_ownLock);
    Ctx* cx = nullptr;
    if (g_haveKey.load() && g_tgt[0] && g_tgt[1])
        if (ID3D12GraphicsCommandList* l = BeginOwn(&cx)) {
            for (int k = 0; k < 2; ++k) Barrier(l, g_tgt[k], g_tgtState, D3D12_RESOURCE_STATE_RENDER_TARGET);
            g_tgtState = D3D12_RESOURCE_STATE_RENDER_TARGET;
            static const float black[4] = {0, 0, 0, 0}, grey[4] = {0.5f, 0.5f, 0.5f, 0.5f};
            l->ClearRenderTargetView(g_hudRtv[0], black, 0, nullptr);
            l->ClearRenderTargetView(g_hudRtv[1], grey, 0, nullptr);
            SubmitOwn(q, cx);
        }
    ReleaseSRWLockExclusive(&g_ownLock);
}

// the HUD onto the back buffer (Present, before anything copies it). `rect` (x, y, w, h in back-buffer pixels, on-screen
// width / height; the desktop window's view rect): the HUD at the flat game's size over that rect only. The game draws
// its UI undistorted, its 16:9 canvas fitted to the target's width and centred (2018: ortho +-16 x +-9 units; GoWR
// hud_target.png of the 2048 square: the UI spans x 0.03 .. 0.98, the health bar ends at y 0.778 - the 16:9 band is
// 0.219 .. 0.781), so the window gets the window-shaped middle of the target, cut to fill: 16:9 = exactly that band
// GoW 2018 D-326 (owner 2018: "move the boss health bar more up - the boss's name is part of the bar") for GoWR: the boss
// bar's box boss_bar_up UI units higher in the HEADSET's HUD (the layer, the in-picture paste) while a visible boss bar is
// drawn in VR stereo (fp::BossBarLiftNow); the shaders' bs / bu / bt / bb. 2018 moved the bar's skeleton root; in GoWR the
// game draws the boss's NAME as text at the un-lifted spot (owner 2026-12-06, screenshots of the VR desktop window and the
// flat game: "THOR" under the lifted bar - "only the name of the boss is suppose to be up"), so the finished HUD is moved:
// the box as the flat game lays it out - r_ui.wad bossHealthMeter bind pose: HealthMeter y 7.65, bossName 8.27, Backing
// 8.65, joints x -6 .. 5.5; on the flat screenshot the name 0.56 units above the segments, the emblem's bottom 1.05 under
// them - = |x| <= 10.5, y 6.0 .. 9.6 (the canvas' top 9.57; the compass' place, which the game hides while a boss bar is
// up). The desktop window shows the flat layout, so it needs nothing (owner: "in the desktop capture, the boss health bar
// doesnt show up" - the lifted bar was above the 16:9 band it shows). The target holds the UI in square units: 34.02
// (2 x 17.01) across its width and its height
void BossBox(float* k4, const char* where) {
    k4[0] = k4[1] = k4[2] = k4[3] = 0.f;
    const float up = fp::BossBarLiftNow();
    if (!(up > 0.f && up < 12.f)) return;
    k4[0] = up / 34.02f;
    k4[1] = 10.5f / 34.02f;
    k4[2] = 0.5f - 9.6f / 34.02f;
    k4[3] = 0.5f - 6.0f / 34.02f;
    static uint64_t logs = 0;
    if (logs++ % 20000 == 0)
        Log("hud12: the boss bar's box (bar, name, emblem: |x| <= 10.5, y 6.0 .. 9.6 UI units) %.2f units up in the "
            "headset's HUD (%s; D-326, boss_bar_up)", up, where);
}

void Paste(IDXGISwapChain3* sc, ID3D12CommandQueue* q, const float* rect = nullptr) {
    ID3D12Resource* bb = nullptr;
    if (FAILED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) || !bb) return;
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    AcquireSRWLockExclusive(&g_ownLock);
    ID3D12PipelineState* pso = PasteFor(bd.Format);
    Ctx* cx = nullptr;
    ID3D12GraphicsCommandList* l = pso && g_haveKey.load() ? BeginOwn(&cx) : nullptr;
    if (l) {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += (SIZE_T)(2 + sc->GetCurrentBackBufferIndex() % 4) * g_rtvInc;
        g_dev->CreateRenderTargetView(bb, nullptr, rtv);
        for (int k = 0; k < 2; ++k) Barrier(l, g_tgt[k], g_tgtState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        g_tgtState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        Barrier(l, bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        // the scale of the mode (flat test: 1 - the game's own size)
        const bool stereo = !g_flat.load() || R1VrOn();
        const float s = stereo ? fmaxf(RvUiScaleNow(), 0.05f) : 1.f;
        const UINT64 hk = g_haveKey.load();
        const UINT64 w = hk >> 40;
        const UINT h = (UINT)((hk >> 16) & 0xffffff);
        const float sy = stereo ? fmaxf(s * RvUiVerticalFix(h ? (float)w / (float)h : 1.f), 0.02f) : 1.f;
        float k[8] = {s, sy, 1.f / ((float)bd.Width * s), 1.f / ((float)bd.Height * sy), 0.f, 0.f, 0.f, 0.f};
        D3D12_VIEWPORT vp{0, 0, (float)bd.Width, (float)bd.Height, 0, 1};
        D3D12_RECT sr{0, 0, (LONG)bd.Width, (LONG)bd.Height};
        if (rect && rect[2] >= 16.f && rect[3] >= 16.f) {
            const float x0 = fmaxf(rect[0], 0.f), y0 = fmaxf(rect[1], 0.f);
            const float x1 = fminf(rect[0] + rect[2], (float)bd.Width), y1 = fminf(rect[1] + rect[3], (float)bd.Height);
            // the part of the target (uv width du, height dv about its centre) with the window's on-screen shape
            const float ha = h ? (float)w / (float)h : 1.f, wa = rect[4] > 0.1f ? rect[4] : rect[2] / rect[3];
            float du = 1.f, dv = 1.f;
            if (wa > ha) dv = ha / wa;  // the window is wider: top / bottom of the target cut
            else du = wa / ha;          // taller: the sides cut
            // GoWR owner 2026-12-09 ("the hud is little bit cropped out on desktop i guess make it tiny bit smaller"; the owner's
            // 16:12 log: a 1280x720 view - the game's 16:9 canvas lands exactly on the window's edges, and what the game puts at
            // its edge was cut): the HUD drawn at desktop_hud_scale (0.92) of the window, centred - an even 4 % margin (the
            // shader: a = 0.5 + (uv - 0.5) / sx, nothing drawn outside the HUD; tools/desktophud_scale_model.py)
            // 17:44 (owner: "make the desktop width 100% percent again"): 1.00 again - the corners stayed cut at 0.92, the cut is not
            // the paste's (the target's own edges: the once-a-session hudshot below logs it)
            static const float hs = fminf(fmaxf(config::GetFloat("desktop_hud_scale", 1.f), 0.5f), 1.f);
            k[0] = hs / du;
            k[1] = hs / dv;
            k[2] = du / (hs * rect[2]);
            k[3] = dv / (hs * rect[3]);
            vp = {rect[0], rect[1], rect[2], rect[3], 0, 1};
            sr = {(LONG)x0, (LONG)y0, (LONG)x1, (LONG)y1};
            // (the desktop window: the HUD as the flat game lays it out - the boss bar's box is not moved, BossBox)
        } else if (stereo) {
            BossBox(k + 4, "in-picture paste");
        }
        l->SetGraphicsRootSignature(g_rs);
        ID3D12DescriptorHeap* heaps[] = {g_srvHeap};
        l->SetDescriptorHeaps(1, heaps);
        l->SetGraphicsRootDescriptorTable(0, g_srvHeap->GetGPUDescriptorHandleForHeapStart());
        l->SetGraphicsRoot32BitConstants(1, 8, k, 0);
        l->SetPipelineState(pso);
        l->RSSetViewports(1, &vp);
        l->RSSetScissorRects(1, &sr);
        l->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        l->DrawInstanced(3, 1, 0, 0);
        Barrier(l, bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        SubmitOwn(q, cx);
        const uint64_t n = ++g_pastes;
        if (n <= 3 || n % 3000 == 0)
            Log("hud12: HUD pasted #%llu (scale %.2f x %.2f, %llu UI draws redirected so far)", (unsigned long long)n, k[0], k[1],
                (unsigned long long)g_redirects.load());
    }
    ReleaseSRWLockExclusive(&g_ownLock);
    bb->Release();
}

ID3D12PipelineState* LayerPsoFor(DXGI_FORMAT fmt) {
    if (g_layerPso && g_layerPsoFmt == fmt) return g_layerPso;
    if (g_layerPso) { g_layerPso->Release(); g_layerPso = nullptr; }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = g_rs;
    d.VS = {g_vsb->GetBufferPointer(), g_vsb->GetBufferSize()};
    d.PS = {g_pslb->GetBufferPointer(), g_pslb->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = fmt;
    d.SampleDesc.Count = 1;
    const HRESULT hr = g_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&g_layerPso);
    Log("hud12: HUD layer PSO for format %d hr=0x%08lx", (int)fmt, hr);
    if (FAILED(hr)) { g_layerPso = nullptr; return nullptr; }
    g_layerPsoFmt = fmt;
    return g_layerPso;
}

// this eye's HUD into its layer texture (Present, render thread); false: not done (the paste instead)
bool ResolveLayer(int eye, ID3D12CommandQueue* q, UINT bbW, UINT bbH) {
    const DXGI_FORMAT fmt = (DXGI_FORMAT)vr::XrSwapchainFormat();
    const UINT64 hk = g_haveKey.load();
    if (eye < 0 || eye > 1 || !fmt || !hk || !g_tgt[0] || !g_tgt[1]) return false;
    ID3D12PipelineState* pso = LayerPsoFor(fmt);
    if (!pso) return false;
    const UINT hudW = (UINT)(hk >> 40), hudH = (UINT)((hk >> 16) & 0xffffff);
    const float s = fmaxf(RvUiScaleNow(), 0.05f);
    const float sy = fmaxf(s * RvUiVerticalFix(hudH ? (float)hudW / (float)hudH : 1.f), 0.02f);
    // hud_layer_density texels per headset pixel under the HUD (2018: ~1.5, the compositor's own downsampling stays mild).
    // GoWR owner 2026-10-22 ("hud isn't sharp still"; owner log: "HUD layer 790x1134 ... 2.37 x 2.37 m at 2 m"): the
    // game renders each eye over a wider symmetric frustum than the headset's own, so one pixel of its image is more than
    // one headset pixel (PS VR2: ~1.6 across, ~1.2 down) - counted in image pixels the layer had ~0.9 texels per headset
    // pixel across, not 1.5. The layer is now sized in headset pixels (xr XrRenderSpanPx: the rendered frustum measured
    // with the runtime's recommended image over its own frustum)
    static const float density = fminf(fmaxf(config::GetFloat("hud_layer_density", 1.5f), 0.5f), 4.f);
    float spanX = (float)bbW, spanY = (float)bbH;
    {
        float dx = 0.f, dy = 0.f;
        if (vr::XrRenderSpanPx(&dx, &dy)) {
            spanX = fminf(fmaxf(dx, 0.5f * (float)bbW), 3.f * (float)bbW);
            spanY = fminf(fmaxf(dy, 0.5f * (float)bbH), 3.f * (float)bbH);
            static float told = 0.f;
            if (fabsf(spanX - told) > 0.05f * spanX) {
                told = spanX;
                Log("hud12: HUD layer sized in headset pixels - the rendered view is %.0f x %.0f of them (the game's image "
                    "%u x %u)", spanX, spanY, bbW, bbH);
            }
        }
    }
    // GoW 2018 D-285 (a Steam Link player: SteamVR asked for 816 x 856 eye images, the HUD picture was 322 x 338 texels stretched
    // up on ~2000-pixel panels): at least hud_layer_min_eye_px (2048) across - the compositor shows the HUD at the panel's
    // resolution, not the eye image's
    static const float minEye = fminf(fmaxf(config::GetFloat("hud_layer_min_eye_px", 2048.f), 256.f), 8192.f);
    const float eyeScale = spanX > 0.f ? fmaxf(1.f, minEye / spanX) : 1.f;
    const UINT lw = (UINT)fminf((float)hudW, ceilf(density * s * spanX * eyeScale));
    const UINT lh = (UINT)fminf((float)hudH, ceilf(density * sy * spanY * eyeScale));
    if (lw < 16 || lh < 16) return false;
    LayerTex& L = g_layer[eye];
    if (!L.tex || L.w != lw || L.h != lh || L.fmt != fmt) {
        if (L.tex) {  // (in use by work in flight: the queue finishes first)
            q->Signal(g_fence, ++g_fenceValue);
            WaitFence(g_fenceValue);
            L.tex->Release();
            L.tex = nullptr;
        }
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = lw;
        d.Height = lh;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = fmt;
        d.SampleDesc.Count = 1;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&L.tex))) {
            L.tex = nullptr;
            Log("hud12: HUD layer texture %ux%u failed - the paste instead", lw, lh);
            return false;
        }
        L.w = lw;
        L.h = lh;
        L.fmt = fmt;
        L.state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        Log("hud12: HUD layer eye %d %ux%u (of the %ux%u HUD; scale %.2f x %.2f)", eye, lw, lh, hudW, hudH, s, sy);
    }
    Ctx* cx = nullptr;
    ID3D12GraphicsCommandList* l = BeginOwn(&cx);
    if (!l) return false;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += (SIZE_T)(6 + eye) * g_rtvInc;
    g_dev->CreateRenderTargetView(L.tex, nullptr, rtv);
    for (int k = 0; k < 2; ++k) Barrier(l, g_tgt[k], g_tgtState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    g_tgtState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    Barrier(l, L.tex, L.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    float k4[8] = {1.f, 1.f, 1.f / (float)lw, 1.f / (float)lh, 0.f, 0.f, 0.f, 0.f};
    BossBox(k4 + 4, "HUD layer");
    l->SetGraphicsRootSignature(g_rs);
    ID3D12DescriptorHeap* heaps[] = {g_srvHeap};
    l->SetDescriptorHeaps(1, heaps);
    l->SetGraphicsRootDescriptorTable(0, g_srvHeap->GetGPUDescriptorHandleForHeapStart());
    l->SetGraphicsRoot32BitConstants(1, 8, k4, 0);
    l->SetPipelineState(pso);
    D3D12_VIEWPORT vp{0, 0, (float)lw, (float)lh, 0, 1};
    D3D12_RECT sr{0, 0, (LONG)lw, (LONG)lh};
    l->RSSetViewports(1, &vp);
    l->RSSetScissorRects(1, &sr);
    l->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    l->DrawInstanced(3, 1, 0, 0);
    Barrier(l, L.tex, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    L.state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    SubmitOwn(q, cx);
    L.sx = s;
    L.sy = sy;
    g_layerAt[eye] = GetTickCount64();
    g_layerFresh[eye] = true;
    const uint64_t n = ++g_layerResolves;
    if (n <= 3 || n % 5000 == 0)
        Log("hud12: HUD layer eye %d #%llu (scale %.2f x %.2f, %llu UI draws redirected so far)", eye, (unsigned long long)n,
            s, sy, (unsigned long long)g_redirects.load());
    return true;
}

// `sharpui hudshot` (GoW 2018 "sharpui hudshot"): both targets read back at the next Present - the HUD alone (C = black,
// T = 2 (grey - black)) written as shots/hud_target.png (colour over dark grey, uncovered = grey), with the coverage-
// weighted centre / box of what is drawn in the middle (the reticle while aiming: gowrvr.ini ui_reticle_x / _y)
std::atomic<bool> g_hudShotReq{false};
void HudShot(ID3D12CommandQueue* q) {
    const UINT64 hk = g_haveKey.load();
    if (!hk || !g_tgt[0] || !g_tgt[1]) { Log("sharpui hudshot: no HUD targets yet"); return; }
    const D3D12_RESOURCE_DESC d = g_tgt[0]->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0;
    UINT64 rowBytes = 0, total = 0;
    g_dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, &rows, &rowBytes, &total);
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total * 2;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* rb = nullptr;
    if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              __uuidof(ID3D12Resource), (void**)&rb))) {
        Log("sharpui hudshot: readback buffer failed");
        return;
    }
    Ctx* cx = nullptr;
    ID3D12GraphicsCommandList* l = BeginOwn(&cx);
    if (!l) { rb->Release(); return; }
    for (int k = 0; k < 2; ++k) {
        Barrier(l, g_tgt[k], g_tgtState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{g_tgt[k], D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        src.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION dst{rb, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        dst.PlacedFootprint = fp;
        dst.PlacedFootprint.Offset = (UINT64)k * total;
        l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        Barrier(l, g_tgt[k], D3D12_RESOURCE_STATE_COPY_SOURCE, g_tgtState);
    }
    SubmitOwn(q, cx);
    WaitFence(cx->fence);
    void* mp = nullptr;
    D3D12_RANGE rr{0, (SIZE_T)(total * 2)};
    if (FAILED(rb->Map(0, &rr, &mp)) || !mp) { rb->Release(); return; }
    const UINT w = (UINT)d.Width, h = d.Height, pitch = fp.Footprint.RowPitch;
    std::vector<uint8_t> rgba((size_t)w * h * 4);
    auto ch = [](uint32_t px, int c) { return (float)((px >> (10 * c)) & 1023) / 1023.f; };  // R10G10B10A2
    const bool is10 = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
    double sw = 0, su = 0, sv = 0;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    uint64_t covered = 0;
    // (GoWR owner 2026-12-09 17:44, "the left and right corner of screen are cut off"): everything drawn, and how much of it
    // sits on the target's own left / right columns - drawn there = the game's HUD reaches past the target (cut before any paste)
    int ax0 = w, ay0 = h, ax1 = -1, ay1 = -1;
    uint64_t edgeL = 0, edgeR = 0;
    for (UINT y = 0; y < h; ++y) {
        const uint32_t* rowB = (const uint32_t*)((const uint8_t*)mp + (size_t)y * pitch);
        const uint32_t* rowG = (const uint32_t*)((const uint8_t*)mp + total + (size_t)y * pitch);
        for (UINT x = 0; x < w; ++x) {
            float b[3], g[3], t = 0.f;
            for (int c = 0; c < 3; ++c) {
                b[c] = is10 ? ch(rowB[x], c) : (float)((rowB[x] >> (8 * c)) & 255) / 255.f;
                g[c] = is10 ? ch(rowG[x], c) : (float)((rowG[x] >> (8 * c)) & 255) / 255.f;
                t += fminf(fmaxf(2.f * (g[c] - b[c]), 0.f), 1.f) / 3.f;
            }
            const float a = 1.f - t;
            if (a > 0.05f) {
                ++covered;
                ax0 = (int)x < ax0 ? (int)x : ax0; ay0 = (int)y < ay0 ? (int)y : ay0;
                ax1 = (int)x > ax1 ? (int)x : ax1; ay1 = (int)y > ay1 ? (int)y : ay1;
                if (x <= 1) ++edgeL;
                if (x + 2 >= w) ++edgeR;
            }
            // the middle third of the width / height: where the reticle is while aiming
            if (a > 0.3f && x > w / 3 && x < 2 * w / 3 && y > h / 3 && y < 2 * h / 3) {
                sw += a; su += a * x; sv += a * y;
                x0 = (int)x < x0 ? (int)x : x0; y0 = (int)y < y0 ? (int)y : y0;
                x1 = (int)x > x1 ? (int)x : x1; y1 = (int)y > y1 ? (int)y : y1;
            }
            uint8_t* o = &rgba[((size_t)y * w + x) * 4];
            const float bg = 0.18f * t;
            for (int c = 0; c < 3; ++c) o[c] = (uint8_t)(fminf(fmaxf(b[c] + bg, 0.f), 1.f) * 255.f);
            o[3] = 255;
        }
    }
    rb->Unmap(0, nullptr);
    rb->Release();
    if (sw > 0)
        Log("sharpui hudshot: %ux%u, %llu px covered; the middle: centre (%.4f %.4f) of the HUD (uv), box %d..%d x %d..%d px",
            w, h, (unsigned long long)covered, su / sw / w, sv / sw / h, x0, x1, y0, y1);
    else
        Log("sharpui hudshot: %ux%u, %llu px covered; nothing drawn in the middle third", w, h, (unsigned long long)covered);
    if (ax1 >= 0)
        Log("sharpui hudshot: everything drawn x %.4f .. %.4f, y %.4f .. %.4f of the target; on its left edge %llu px, its right "
            "edge %llu px (%s)", (double)ax0 / w, (double)(ax1 + 1) / w, (double)ay0 / h, (double)(ay1 + 1) / h,
            (unsigned long long)edgeL, (unsigned long long)edgeR,
            edgeL + edgeR > 8 ? "the game's HUD reaches past the target's sides - cut before any paste"
                              : "nothing on the target's sides - the HUD fits it");
    diag::WritePng("hud_target", rgba.data(), w, h, w * 4, (int)DXGI_FORMAT_R8G8B8A8_UNORM, 1);
}

// GoWR owner 2026-12-09 17:44 ("the left and right corner of screen are cut off for some reason ... find out why"): the game's
// layout inputs (decompile: FUN_1403766b0 = the render aspect - DAT_14377fe3c, the AspectRatio table's value (the mod's
// square 1.0 in VR), with Auto 0 the size DAT_1424c2858 / 285c; FUN_140540440 builds every view's projection from it - an
// orthographic view of size S spans S across the width up to 16:9, wider ones S x 9/16 high; FUN_140376d00 = the safe frame,
// (DAT_14377fe40 + DAT_1424c28a8) % clamped to 90 .. 100, offsets DAT_1424c28ac / 28b0) - logged with the HUD target's shot
void LogUiLayoutInputs(const char* when) {
    auto rd = [](uint64_t va) { return GameVa(va); };
    if (!AddrHave({0x14377fe3cull, 0x1424c2850ull, 0x14377fe40ull, 0x1424c28a8ull, 0x1424c28acull, 0x1424c28b0ull})) return;
    const float aspect = *(const float*)rd(0x14377fe3cull);
    const int* sz = (const int*)rd(0x1424c2850ull);
    const int safe = *(const int*)rd(0x14377fe40ull) + *(const int*)rd(0x1424c28a8ull);
    const unsigned offX = *(const unsigned*)rd(0x1424c28acull), offY = *(const unsigned*)rd(0x1424c28b0ull);
    Log("hud12: the game's layout inputs (%s): render aspect %.4f (DAT_14377fe3c; 0 = from the size), sizes %dx%d / %dx%d / "
        "%dx%d (DAT_1424c2850..), safe frame %d %% (90 .. 100 used), offsets %u %u", when, aspect, sz[0], sz[1], sz[2], sz[3],
        sz[4], sz[5], safe, offX, offY);
}

bool ActiveNow() {
    return g_on.load(std::memory_order_relaxed) && !g_broken.load(std::memory_order_relaxed) &&
           !g_failed.load(std::memory_order_relaxed) && g_haveKey.load(std::memory_order_relaxed) &&
           GetTickCount64() - g_lastMarkAt.load(std::memory_order_relaxed) < 500;
}

}  // namespace

void Hud12OnDevice(ID3D12Device* dev) {
    static std::atomic<bool> once{false};
    if (!dev || once.exchange(true)) return;
    g_dev = dev;
    FovOnDevice(dev);  // fixed foveated rendering: the GPU's variable rate shading support
    g_on = config::GetFloat("sharp_ui", 1.f) > 0.5f;
    g_flat = config::GetFloat("sharp_ui_flat", 0.f) > 0.5f;
    g_cbv = (CbvInfo*)VirtualAlloc(nullptr, sizeof(CbvInfo) * kCbvs, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_lists = new ListState[kLists];
    g_incCbv = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const d3d::D3d12Slots& s = S();
    const int slots[] = {s.devCreateCommandList, s.devCreateRenderTargetView, s.devCreateConstantBufferView,
                         s.devCreateDescriptorHeap, s.devCopyDescriptors, s.devCopyDescriptorsSimple,
                         s.devCreateCommittedResource, s.devCreatePlacedResource, s.devCreateCommandList1};
    void* const hooks[] = {(void*)&hk_CreateList, (void*)&hk_CreateRtv, (void*)&hk_CreateCbv, (void*)&hk_CreateHeap,
                           (void*)&hk_CopyDesc, (void*)&hk_CopyDescSimple, (void*)&hk_CreateCommitted,
                           (void*)&hk_CreatePlaced, (void*)&hk_CreateList1};
    ID3D12Device4* d4 = nullptr;
    const bool has4 = SUCCEEDED(dev->QueryInterface(__uuidof(ID3D12Device4), (void**)&d4));
    if (d4) d4->Release();
    PatchSlots(g_devVt, 2, dev, slots, hooks, has4 ? 9 : 8, "device");
    Log("hud12: sharp HUD %s%s (gowrvr.ini sharp_ui / sharp_ui_flat); slots list OMSetRenderTargets %d, device "
        "CreateCommandList %d, resource Map %d", g_on.load() ? "on" : "off", g_flat.load() ? ", also in the flat game" : "",
        s.listOMSetRenderTargets, s.devCreateCommandList, s.resMap);
}

bool Hud12MarkView(uint8_t* view, bool stereo) {
    if (!view) return false;
    const bool probe = g_markViews.load(std::memory_order_relaxed) > 0;
    const bool want = g_on.load() && !g_broken.load() && !g_failed.load() && g_haveKey.load() && (stereo || g_flat.load());
    if (!probe && !want) return false;
    float* pos = (float*)(view + 0x180);  // the UI camera's camera->world translation (2018: (0, 0, 30))
    if (fabsf(pos[0]) > 0.01f || pos[2] < 1.f) {
        ++g_markRefused;
        static std::atomic<int> refused{0};
        if (refused.fetch_add(1) < 8)
            Log("hud12: UI view %p not marked - camera at (%.3f %.3f %.3f)", (void*)view, pos[0], pos[1], pos[2]);
        return false;
    }
    pos[0] = kMarker;
    if (probe) --g_markViews;
    if (!want) return true;
    g_lastMarkAt = GetTickCount64();
    // safety (2018: 600 view updates ~ 300 frames): marked, yet no marked UI draw seen -> the scaled UI as before
    const uint64_t m = ++g_markedUpdates;
    if (m > 600 && g_uiSeen.load() == 0 && !g_broken.exchange(true)) {
        Log("hud12: sharp HUD not working (%llu marked view updates, no marked UI draw) - the scaled UI as before",
            (unsigned long long)m);
        pos[0] = 0.f;
        return false;
    }
    return true;
}

void Hud12Probe(int frames) {
    if (frames <= 0) frames = 2;
    const uint64_t p = d3d::PresentCount();
    g_markViews = (frames + 6) * 2;  // (the game thread runs a frame or two ahead of the recording)
    g_trackTables = true;
    g_probeFrom = p + 3;
    g_probeTo = p + 3 + (uint64_t)frames;
    if (IDXGISwapChain3* sc = d3d::GameSwapChain()) {
        for (UINT i = 0; i < 4; ++i) {
            ID3D12Resource* b = nullptr;
            if (FAILED(sc->GetBuffer(i, __uuidof(ID3D12Resource), (void**)&b)) || !b) break;
            const D3D12_RESOURCE_DESC d = b->GetDesc();
            Log("hudprobe: back buffer %u = %p (%llux%u fmt %d)", i, (void*)b, (unsigned long long)d.Width, d.Height,
                (int)d.Format);
            b->Release();
        }
    }
    Log("hudprobe: the UI views marked; command lists logged for presents %llu .. %llu (%d frames; maps %d, heaps %d) | "
        "sharp HUD: UI draws seen %llu, redirected %llu, pasted %llu, render-pass skips %llu, size skips %llu%s%s",
        (unsigned long long)g_probeFrom.load(), (unsigned long long)(g_probeTo.load() - 1), frames, g_nMaps.load(),
        g_nHeaps.load(), (unsigned long long)g_uiSeen.load(), (unsigned long long)g_redirects.load(),
        (unsigned long long)g_pastes.load(), (unsigned long long)g_rpSkips.load(), (unsigned long long)g_sizeSkips.load(),
        g_broken.load() ? ", BROKEN" : "", g_failed.load() ? ", FAILED" : "");
}

void Hud12OnSubmit(void* queue, unsigned n, void* const* lists) {
    if (!g_lists || !lists) return;
    bool hud = false;
    for (unsigned i = 0; i < n; ++i)
        if (ListState* s = StateOf(lists[i], false); s && s->hudUsed) { hud = true; s->hudUsed = false; }
    if (hud && queue) {
        const uint64_t p = d3d::PresentCount();
        if (g_clearedFor.exchange(p) != p) ClearTargets((ID3D12CommandQueue*)queue);
        g_drewPacket = true;
    }
    if (!Probing()) {
        if (g_trackTables.load(std::memory_order_relaxed) && d3d::PresentCount() >= g_probeTo.load()) g_trackTables = false;
        return;
    }
    const uint64_t frame = d3d::PresentCount();
    for (unsigned i = 0; i < n; ++i) {
        ListState* s = StateOf(lists[i], false);
        if (!s || !s->nRuns) continue;
        uint32_t draws = 0, ui = 0;
        for (int k = 0; k < s->nRuns; ++k) { draws += s->runs[k].draws; ui += s->runs[k].ui; }
        char line[1900];
        int len = sprintf_s(line, "hudprobe f%llu: list %p (#%u of %u) %d runs, %u draws, %u UI%s:", (unsigned long long)frame,
                            lists[i], i, n, s->nRuns, draws, ui, s->dropped ? " (runs dropped)" : "");
        for (int k = 0; k < s->nRuns && len < 1750; ++k) {
            const Run& r = s->runs[k];
            const char* fn = FmtName(r.fmt);
            char fb[16];
            if (!fn) { sprintf_s(fb, "f%d", r.fmt); fn = fb; }
            len += sprintf_s(line + len, sizeof(line) - len, " | %p %llux%u %s%s%s d%u", (void*)r.res, (unsigned long long)r.w, r.h,
                             fn, r.viaRp ? " RP" : "", r.dsv ? " DSV" : "", r.draws);
            if (r.indirect) len += sprintf_s(line + len, sizeof(line) - len, " (ind %u)", r.indirect);
            if (r.ui) len += sprintf_s(line + len, sizeof(line) - len, " UI %u (root %d %c +%d, pso %p)", r.ui, r.uiRoot, r.uiKind,
                                       r.uiOff, r.pso);
        }
        Log("%s", line);
        s->nRuns = 0;  // (logged once)
    }
}

// GoW 2018 D-329 (v0.3.0; owner 2018: "ever since the sharp UI I cannot see it in the desktop window"): with the HUD layer
// the HUD goes to the headset as its own layer and the game's picture - the one the desktop window shows - has none. Set
// when that happened this Present; Hud12DesktopPaste pastes it into the back buffer after the headset's copies.
std::atomic<bool> g_desktopHud{false};

void Hud12OnPresent(void* swapChain) {
    IDXGISwapChain3* sc = (IDXGISwapChain3*)swapChain;
    ID3D12CommandQueue* q = d3d::GameQueue();
    if (!sc || !q || !g_dev) return;
    {
        DXGI_SWAP_CHAIN_DESC1 d{};
        if (SUCCEEDED(sc->GetDesc1(&d))) { g_bbW = d.Width; g_bbH = d.Height; g_bbFmt = (UINT)d.Format; }
    }
    if (!g_on.load() || g_broken.load()) return;
    if (!CreateObjects(g_dev)) return;
    if (g_drewPacket.exchange(false)) {
        static const bool layerOn = config::GetFloat("hud_layer", 1.f) > 0.5f;
        bool layered = false;
        if (layerOn && vr::XrRunning() && R1VrOn()) {
            AcquireSRWLockExclusive(&g_ownLock);
            layered = ResolveLayer(EyesPacketEye(), q, g_bbW.load(), g_bbH.load());
            // GoW 2018 D-294 mono: one picture for both eyes - eye 1's HUD layer is the one eye 0 took this frame
            if (layered && R1MonoNow()) ResolveLayer(1, q, g_bbW.load(), g_bbH.load());
            ReleaseSRWLockExclusive(&g_ownLock);
        }
        if (!layered) Paste(sc, q);
        g_desktopHud = layered;  // D-329
    }
    if (!g_haveKey.load() && !g_needKey.load()) {  // first: the back buffer's size / format (the UI image's, probe)
        ID3D12Resource* bb = nullptr;
        if (SUCCEEDED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) && bb) {
            const D3D12_RESOURCE_DESC d = bb->GetDesc();
            g_needKey = (d.Width << 40) | ((UINT64)d.Height << 16) | (UINT64)d.Format;
            bb->Release();
        }
    }
    // (17:44: once a session, 3 s into VR gameplay with the HUD's bars drawn - the HUD target read back, its bounds logged;
    // gowrvr.ini hud_auto_shot 0 = off)
    {
        static const bool autoShot = config::GetFloat("hud_auto_shot", 1.f) > 0.5f;
        static bool shotDone = false;
        static ULONGLONG since = 0;
        if (autoShot && !shotDone) {
            const bool ready = ActiveNow() && R1VrOn() && fp::HudBarsShown();
            const ULONGLONG now = GetTickCount64();
            if (!ready) since = 0;
            else if (!since) since = now;
            else if (now - since >= 3000) {
                shotDone = true;
                g_hudShotReq = true;
                LogUiLayoutInputs("the HUD's once-a-session shot, VR gameplay");
            }
        }
    }
    if (g_hudShotReq.exchange(false)) {
        AcquireSRWLockExclusive(&g_ownLock);
        HudShot(q);
        ReleaseSRWLockExclusive(&g_ownLock);
    }
    EnsureTargets(q);  // (after the paste: a resize takes effect from the next frame)
}

bool Hud12Active() { return ActiveNow(); }

void Hud12DesktopPaste(void* swapChain, const float* rect) {
    if (!g_desktopHud.exchange(false)) return;
    static const bool on = config::GetFloat("desktop_hud", 1.f) > 0.5f;
    ID3D12CommandQueue* q = d3d::GameQueue();
    if (!on || !swapChain || !q || !g_dev || !g_on.load() || g_broken.load()) return;
    // the HUD as it was in the game's picture before the HUD layer (the same scale, Paste); its targets still hold this
    // Present's HUD (the next UI draw clears them)
    Paste((IDXGISwapChain3*)swapChain, q, rect);
    static uint64_t n = 0;
    static bool lastFull = false;
    const bool full = rect != nullptr;
    if (++n <= 2 || n % 20000 == 0 || full != lastFull) {
        if (full)
            Log("hud12: HUD pasted into the desktop window's picture #%llu at full size over its %.0fx%.0f view (the headset "
                "has it as its own layer; desktop_hud_full)", (unsigned long long)n, rect[2], rect[3]);
        else
            Log("hud12: HUD pasted into the desktop window's picture #%llu (the headset has it as its own layer) (D-329)",
                (unsigned long long)n);
    }
    lastFull = full;
}

void Hud12Counters(uint64_t c[7]) {
    c[0] = g_markedUpdates.load();
    c[1] = g_markRefused.load();
    c[2] = g_uiSeen.load();
    c[3] = g_redirects.load();
    c[4] = g_rpSkips.load();
    c[5] = g_sizeSkips.load();
    c[6] = g_layerResolves.load();
}

float Hud12Aspect() {
    const UINT64 hk = g_haveKey.load();
    const UINT w = (UINT)(hk >> 40), h = (UINT)((hk >> 16) & 0xffffff);
    return w && h ? (float)w / (float)h : 1.f;
}

bool Hud12Layer(int eye, ID3D12Resource** tex, uint32_t* w, uint32_t* h, float* sx, float* sy) {
    eye &= 1;
    // GoW 2018 D-243: an eye keeps its last HUD picture until its next one, at most 120 ms (AFR renders each eye every
    // other frame; a frame without UI draws drops it)
    const bool fresh = g_layerFresh[eye].exchange(false);
    const ULONGLONG at = g_layerAt[eye].load();
    if (!fresh && !(at && GetTickCount64() - at < 120)) return false;
    const LayerTex& L = g_layer[eye];
    if (!L.tex) return false;
    *tex = L.tex;
    *w = L.w;
    *h = L.h;
    *sx = L.sx;
    *sy = L.sy;
    return true;
}

void Hud12Command(const char* what, const char* arg) {
    if (what && !strcmp(what, "hudshot")) {
        g_hudShotReq = true;
        Log("sharpui hudshot: requested (next Present)");
        return;
    }
    if (what && !strcmp(what, "flat")) {
        g_flat = arg && !strcmp(arg, "on");
        Log("hud12: sharp HUD in the flat game %s (scale 1: the UI must look unchanged)", g_flat.load() ? "on" : "off");
    } else if (what && (!strcmp(what, "on") || !strcmp(what, "off"))) {
        g_on = !strcmp(what, "on");
        g_broken = false;
        g_markedUpdates = 0;
        Log("hud12: sharp HUD %s", g_on.load() ? "on" : "off");
    }
    Log("hud12: sharp HUD %s%s%s%s - targets %s, marked view updates %llu, UI draws seen %llu, redirected %llu, pasted %llu, "
        "render-pass skips %llu, size skips %llu", g_on.load() ? "on" : "off", g_flat.load() ? " (flat test)" : "",
        g_broken.load() ? " BROKEN" : "", g_failed.load() ? " FAILED" : "", g_haveKey.load() ? "ready" : "none",
        (unsigned long long)g_markedUpdates.load(), (unsigned long long)g_uiSeen.load(),
        (unsigned long long)g_redirects.load(), (unsigned long long)g_pastes.load(), (unsigned long long)g_rpSkips.load(),
        (unsigned long long)g_sizeSkips.load());
}

}  // namespace gowvr::stereo
