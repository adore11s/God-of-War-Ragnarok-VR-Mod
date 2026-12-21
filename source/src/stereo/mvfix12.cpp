// Per-eye DLSS motion vectors with the game's own previous camera kept for its shading passes.
//
// GoWR owner 2026-11-03: with DLSS the shading inside the stomped snow "morphs like crazy" while the head moves, and
// after the temporal AO went off (rvseam hk_RenderSettings) shadows still morph a little - the snow's and torch / flame
// shadows. `eyehist off` had calmed the snow ("fixed!") but brought DLSS's edge shimmer back in both eyes ("like hair").
//
// Both come from one camera field. The game keeps ONE history per temporal shading pass (AO ping-pong ids 0x7a / 0x83
// flipped at every kick by FUN_1403782f0, reflections, fog ...): each eye's pass reads the last kick's output - the
// other eye's - and reprojects it with the RenderView's previous camera (+0x80 / +0x100, copied into the frame constants
// by FUN_1404f9170 at +0x1070 / +0x10b0). Unseeded that is the last build's camera, which matches those histories.
// DLSS keeps one history PER EYE (sleyes, viewport 1) and reprojects it with the game's motion-vector image, which has
// the camera motion in it (sl::Constants cameraMotionIncluded = 1, mvecScale (-0.5, 0.5) = mv is curNDC - prevNDC,
// FUN_140ea3c80) - computed with the same previous camera. Seeded per eye (eyehist) DLSS is right and every shared
// history is reprojected from the wrong eye; unseeded the shared histories are right and DLSS is wrong.
//
// So the RenderView keeps the game's camera, and DLSS gets a corrected copy of the motion vectors: right before each
// eye's evaluate a compute pass writes where every pixel's surface was in THIS eye's own last camera (mvfixshader.h - the
// rule; moving things included since 2026-12-01: for them the first rule, mv + ndcPrev(last build's camera) - ndcPrev(own), was
// off by what lies between the two cameras - the player's arms ghosted while walking), and the evaluate's
// motion-vector tag points at that copy. Where the evaluate runs (the game's native callback FUN_140ea2ab0) the inputs are already in
// NON_PIXEL_SHADER_RESOURCE, the output in UNORDERED_ACCESS; Streamline's command-list state tracking is off (slInit
// flags 0x49 / 1: no list proxy) and DLSS binds its own heaps / root signature / pipeline, which the game restores after.
// AFR keeps the first rule (its own last camera is two frames back, the game's vectors one). gowrvr.ini dlss_mv_moving 0 = the first
// rule everywhere (read live).
//
// Safety: it starts in VERIFY - the per-eye camera seeded as before, and every second a check pass counts on the depth
// buffer how many pixels' game motion equals the camera-only motion of this eye's own previous camera / of the last
// build's camera to within a pixel (most of a frame is static). One of them matching >= 40 % of the samples and 10 %
// more than the other confirms the matrices, depth and sign -> ACTIVE (seeding off, the copy handed to DLSS). Active, a
// check every 10 s per eye: the game's motion must not match the own camera (that would be a double correction ->
// VERIFY). 10 verify checks without a decision -> OFF (the seeding as before). gowrvr.ini dlss_mv_fix 0 = off (live);
// `mvfix on|off|check`.
#include "mvfix12.h"
#include "mvfixshader.h"
#include "warp12.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/log.h"
#include "r1gowr.h"
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gowvr::stereo {
namespace {

enum State { kOff = -1, kVerify = 0, kActive = 1 };
std::atomic<int> g_state{kVerify};
std::atomic<bool> g_cfgOn{true};
std::atomic<ULONGLONG> g_cfgAt{0};

// ---- the eye cameras of the last kicks (game thread -> recording threads) --------------------------------------------
struct Rec {
    bool valid = false, ownFresh = false, base = false;  // (base: k.mBase is there - native with a head pose)
    int eye = 0;
    uint64_t kick = 0, ownKick = 0;  // ownKick: the kick this eye's own last camera is from
    uint32_t epoch = 0;              // the frame allocator's generation at the build (the held items' frame)
    float rot[9] = {};  // camera->world rows X, Y, Z (the kick's camera turn: matched against the DLSS constants' axes)
    Mat4 P{}, cur{}, last{}, own{};  // (the held items' matrices are made at the evaluate)
    mvfix::Consts k{};
};
constexpr uint64_t kFrameEpochVa = 0x14377fe30;  // frame allocator generation: stepped once per game frame (FUN_14036d080 ->
                                                 // FUN_1403771a0, before FUN_14038a3a0 - the kick both eyes run in)
uint32_t Epoch() { return *(volatile uint32_t*)((uint8_t*)GameVa(kFrameEpochVa)); }

// ---- the held items' roots as drawn (fp/drawbody, the render pose copies) ---------------------------------------------
// per item the last 3 frames' roots (both eyes' copies of one frame write the same frame; how far they differ is counted)
struct ItemRec {
    const void* obj = nullptr;
    bool axe = false;
    struct H { uint32_t epoch = 0; bool have = false; Mat4 root{}; } h[3];
    int at = 0;
};
constexpr int kItemRecs = 16;
ItemRec g_items[kItemRecs];
SRWLOCK g_itemLock = SRWLOCK_INIT;
std::atomic<uint32_t> g_itemSpreadMm{0};  // the most two copies of one frame differed (mm, the last 10 s)
std::atomic<uint64_t> g_itemEvals{0}, g_itemGiven{0}, g_itemAxe{0}, g_itemNoPrev{0};
bool ItemsOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> on{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        const bool v = config::GetFloat("dlss_mv_items", 1.f) > 0.5f;
        if (v != on.exchange(v)) Log("mvfix: dlss_mv_items %d - %s", v ? 1 : 0, v ? "held items' vectors from their own step" : "held items like everything else");
    }
    return on.load();
}
// the evaluate of an eye of `r`: the items drawn in its frame and the frame before, nearest the eye first (at most 4, within 3 m)
void ItemsFor(const Rec& r, mvfix::Items* out) {
    memset(out, 0, sizeof(*out));
    if (!r.epoch || !r.ownFresh || r.ownKick + 1 != r.kick || !ItemsOn()) return;
    struct C { float dist; Mat4 now, then; bool axe; } c[kItemRecs];
    int n = 0;
    bool anyNow = false;
    AcquireSRWLockShared(&g_itemLock);
    for (const ItemRec& it : g_items) {
        if (!it.obj) continue;
        const ItemRec::H *hn = nullptr, *hp = nullptr;
        for (const ItemRec::H& h : it.h) {
            if (!h.have) continue;
            if (h.epoch == r.epoch) hn = &h;
            else if (h.epoch + 1 == r.epoch) hp = &h;
        }
        if (hn) anyNow = true;
        if (!hn || !hp) continue;
        float d2 = 0.f;
        for (int j = 0; j < 3; ++j) d2 += (hn->root.m[3][j] - r.cur.m[3][j]) * (hn->root.m[3][j] - r.cur.m[3][j]);
        if (!(d2 < 9.f)) continue;
        c[n++] = {d2, hn->root, hp->root, it.axe};
    }
    ReleaseSRWLockShared(&g_itemLock);
    if (anyNow && !n) ++g_itemNoPrev;
    for (int i = 1; i < n; ++i)
        for (int j = i; j > 0 && c[j - 1].dist > c[j].dist; --j) std::swap(c[j - 1], c[j]);
    bool axe = false;
    for (int i = 0; i < n; ++i)
        if (mvfix::AddItem(out, r.P, r.cur, r.last, r.own, c[i].now, c[i].then)) axe = axe || c[i].axe;
    ++g_itemEvals;
    if (out->n[0]) ++g_itemGiven;
    if (axe) ++g_itemAxe;
}
constexpr int kRecs = 8;
Rec g_rec[kRecs];
int g_recNext = 0;
SRWLOCK g_recLock = SRWLOCK_INIT;
struct BaseRec { uint64_t kick = 0; Mat4 base{}; };
BaseRec g_base[2];  // (game thread) the player's base of each eye's last build

// ---- D3D12 objects ----------------------------------------------------------------------------------------------------
constexpr int kSets = 64, kSetSize = 6;  // descriptor sets (t0 t1 t2 u0 u1 u2) in the ring: far more than the evaluates in flight
constexpr UINT kSlots = 256, kSlotBytes = 128;  // check slots per eye (the buffer is zeroed at creation, never reused)
SRWLOCK g_lock = SRWLOCK_INIT;
bool g_ready = false, g_failed = false;
ID3D12Device* g_dev = nullptr;
ID3D12RootSignature* g_rs = nullptr;
ID3D12PipelineState* g_pso = nullptr;
ID3D12DescriptorHeap* g_heap = nullptr;
UINT g_inc = 0;
std::atomic<uint32_t> g_setNext{0};
constexpr UINT kItemSlot = 512;      // (a constant buffer's place: 256-byte steps; mvfix::Items is 400 bytes)
ID3D12Resource* g_itemBuf = nullptr;  // UPLOAD, kSets slots - the held items of each evaluate (cbuffer I), the set's slot
uint8_t* g_itemMap = nullptr;
struct Out { ID3D12Resource* tex = nullptr; UINT64 w = 0; UINT h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; };
Out g_out[2];
Out g_keep[2][2];                 // each eye's depth of its last evaluates (R32F), written in turn
int g_keepAt[2] = {0, 0};         // the one written last ...
uint64_t g_keepKick[2] = {0, 0};  // ... and the kick it is of (0 = none)
struct Stats {
    ID3D12Resource* buf = nullptr;   // DEFAULT, UAV (COMMON between checks: buffers decay at every ExecuteCommandLists)
    ID3D12Resource* rb = nullptr;    // READBACK copy, mapped
    const uint32_t* map = nullptr;
    UINT next = 0;                   // next unused slot
    int pendingSlot = -1;            // a check issued and not read yet
    int pendingState = kVerify;
    ULONGLONG pendingAt = 0, nextCheckAt = 0;
};
Stats g_stats[2];
struct Dead { ID3D12Resource* r = nullptr; uint64_t at = 0; };
Dead g_dead[16];
std::atomic<uint64_t> g_evals{0};
int g_verifyChecks = 0;           // verify checks read without a decision
// (GoWR 2026-11-08) OFF after 10 checks is no longer for the whole session: verify only measures (the seeding stays on),
// so it is tried again after mvfix_retry_s (60 s), at most 20 times
std::atomic<ULONGLONG> g_offByChecksAt{0};
int g_retries = 0;
std::atomic<bool> g_checkNow[2] = {false, false};
std::atomic<uint64_t> g_applied[2] = {0, 0}, g_passThrough{0}, g_noMatch{0}, g_older{0};

void Bury(ID3D12Resource* r) {
    if (!r) return;
    for (Dead& d : g_dead)
        if (!d.r) { d.r = r; d.at = g_evals.load() + 600; return; }
    r->Release();  // (never: 16 graves for a few resizes)
}
void Sweep() {
    const uint64_t now = g_evals.load();
    for (Dead& d : g_dead)
        if (d.r && now > d.at) { d.r->Release(); d.r = nullptr; }
}

// The shader is compiled on a thread of its own from the first stereo build: compiled where the first evaluate is
// recorded it held that frame 0.8 s (flat harness 2026-11-03). Evaluates before it is ready have no pass.
std::atomic<ID3DBlob*> g_cs{nullptr};
std::atomic<int> g_compile{0};  // 0 not started, 1 compiling, 2 done, -1 failed
DWORD WINAPI CompileThread(void*) {
    HMODULE c = LoadLibraryW(L"d3dcompiler_47.dll");
    using PFN_Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
                                         ID3DBlob**, ID3DBlob**);
    auto compile = c ? (PFN_Compile)GetProcAddress(c, "D3DCompile") : nullptr;
    ID3DBlob *cs = nullptr, *err = nullptr;
    const ULONGLONG t0 = GetTickCount64();
    const char* src = mvfix::Shader();
    if (!compile || FAILED(compile(src, strlen(src), "mvfix", nullptr, nullptr, "cs", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err))) {
        Log("mvfix: shader compile failed: %s - off", !compile ? "d3dcompiler_47 unavailable"
                                                                : err ? (const char*)err->GetBufferPointer() : "?");
        g_compile = -1;
        return 0;
    }
    g_cs = cs;
    g_compile = 2;
    Log("mvfix: shader compiled (%llu ms)", (unsigned long long)(GetTickCount64() - t0));
    return 0;
}
void StartCompile() {
    int idle = 0;
    if (!g_compile.compare_exchange_strong(idle, 1)) return;
    HANDLE h = CreateThread(nullptr, 0, &CompileThread, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    else g_compile = -1;
}

bool CreateObjects(ID3D12Device* dev) {
    if (g_ready) return true;
    if (g_failed) return false;
    if (g_compile.load() != 2) {
        if (g_compile.load() < 0) g_failed = true;
        return false;  // (still compiling: no pass yet)
    }
    g_failed = true;  // (cleared at the end)
    using PFN_Serialize = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                           ID3DBlob**);
    HMODULE d12 = GetModuleHandleW(L"d3d12.dll");
    auto serialize = d12 ? (PFN_Serialize)GetProcAddress(d12, "D3D12SerializeRootSignature") : nullptr;
    if (!serialize) { Log("mvfix: D3D12SerializeRootSignature unavailable - off"); return false; }
    ID3DBlob *cs = g_cs.load(), *err = nullptr;
    D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0},
                                        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 3}};
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, sizeof(mvfix::Consts) / 4};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;  // b1: the held items (1 + 56 + 2 of the 64 root values)
    params[2].Descriptor = {1, 0};
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd{3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* rsb = nullptr;
    if (FAILED(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err)) ||
        FAILED(dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature),
                                        (void**)&g_rs))) {
        Log("mvfix: root signature failed - off");
        return false;
    }
    rsb->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g_rs;
    pd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    const HRESULT hp = dev->CreateComputePipelineState(&pd, __uuidof(ID3D12PipelineState), (void**)&g_pso);
    if (FAILED(hp)) { Log("mvfix: compute pipeline 0x%08lx - off", hp); return false; }
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSets * kSetSize, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_heap))) {
        Log("mvfix: descriptor heap failed - off");
        return false;
    }
    g_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    {
        D3D12_HEAP_PROPERTIES up{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = (UINT64)kSets * kItemSlot;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc = {1, 0};
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* p = nullptr;
        if (FAILED(dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                __uuidof(ID3D12Resource), (void**)&g_itemBuf)) ||
            FAILED(g_itemBuf->Map(0, nullptr, &p))) {
            Log("mvfix: the held items' constant buffer failed - off");
            return false;
        }
        g_itemMap = (uint8_t*)p;
        memset(g_itemMap, 0, (size_t)kSets * kItemSlot);
    }
    g_dev = dev;
    g_dev->AddRef();
    g_failed = false;
    g_ready = true;
    Log("mvfix: DLSS motion-vector pass ready (compute shader, root signature, %d descriptor sets)", kSets);
    return true;
}

DXGI_FORMAT SrvFormat(DXGI_FORMAT f, bool depth) {
    switch (f) {
        case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT: return DXGI_FORMAT_R32G32_FLOAT;
        default: return depth ? DXGI_FORMAT_UNKNOWN : f;
    }
}

bool EnsureTex(Out& o, const D3D12_RESOURCE_DESC& mv, DXGI_FORMAT fmt, int eye, const char* what) {
    if (o.tex && o.w == mv.Width && o.h == mv.Height && o.fmt == fmt) return true;
    Bury(o.tex);
    o.tex = nullptr;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = mv.Width;
    d.Height = mv.Height;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = fmt;
    d.SampleDesc = {1, 0};
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const HRESULT hr = g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d,
                                                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                      __uuidof(ID3D12Resource), (void**)&o.tex);
    if (FAILED(hr)) { o.tex = nullptr; Log("mvfix: eye %d %s %llux%u fmt %d failed 0x%08lx", eye, what, mv.Width, mv.Height, fmt, hr); return false; }
    o.w = mv.Width;
    o.h = mv.Height;
    o.fmt = fmt;
    if (what[0] == 'm') Log("mvfix: eye %d %s %llux%u (format %d)", eye, what, mv.Width, mv.Height, (int)fmt);
    return true;
}
bool EnsureOut(int eye, const D3D12_RESOURCE_DESC& mv, DXGI_FORMAT fmt) {
    const bool same = g_keep[eye][0].tex && g_keep[eye][0].w == mv.Width && g_keep[eye][0].h == mv.Height;
    if (!same) g_keepKick[eye] = 0;  // (another size: no last depth)
    return EnsureTex(g_out[eye], mv, fmt, eye, "motion-vector copy") && EnsureTex(g_keep[eye][0], mv, DXGI_FORMAT_R32_FLOAT, eye, "last depth") &&
           EnsureTex(g_keep[eye][1], mv, DXGI_FORMAT_R32_FLOAT, eye, "last depth");
}

bool EnsureStats(int eye) {
    Stats& s = g_stats[eye];
    if (s.buf && s.next < kSlots) return true;
    if (s.pendingSlot >= 0) return false;  // the last check is read first
    Bury(s.buf);
    Bury(s.rb);
    s.buf = s.rb = nullptr;
    s.map = nullptr;
    s.next = 0;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = kSlots * kSlotBytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc = {1, 0};
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              __uuidof(ID3D12Resource), (void**)&s.buf))) { s.buf = nullptr; return false; }
    D3D12_HEAP_PROPERTIES rp{D3D12_HEAP_TYPE_READBACK};
    d.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(g_dev->CreateCommittedResource(&rp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              __uuidof(ID3D12Resource), (void**)&s.rb))) { s.rb = nullptr; return false; }
    void* p = nullptr;
    if (FAILED(s.rb->Map(0, nullptr, &p))) return false;
    s.map = (const uint32_t*)p;
    return true;
}

// ---- Streamline structures (sl_struct.h / sl.h: BaseStructure = next*, 16-byte GUID at +8, version at +0x18) ----------
constexpr uint64_t kTagGuid[2] = {0x496cb4454c6a5aadull, 0x53e65b84f31aff87ull};  // sl::ResourceTag
constexpr uint64_t kResGuid[2] = {0x4b7224183a9d70cfull, 0x61721c72f8139183ull};  // sl::Resource
constexpr uint32_t kTypeDepth = 0, kTypeMvec = 1;
struct TagCopy { alignas(16) uint8_t tag[0x40]; alignas(16) uint8_t res[0x70]; };
thread_local TagCopy t_tag;

// the depth / motion-vector tags of an evaluate: index into inputs, their ID3D12Resource; false = not the expected layout
bool FindTags(const void** inputs, uint32_t n, int* iDepth, int* iMv, ID3D12Resource** depth, ID3D12Resource** mv) {
    *iDepth = *iMv = -1;
    __try {
        for (uint32_t i = 1; i < n; ++i) {
            const uint8_t* t = (const uint8_t*)inputs[i];
            if (!t || ((const uint64_t*)(t + 8))[0] != kTagGuid[0] || ((const uint64_t*)(t + 8))[1] != kTagGuid[1]) continue;
            if (*(const uint64_t*)(t + 0x18) != 1) continue;
            const uint8_t* r = *(const uint8_t* const*)(t + 0x20);
            if (!r || ((const uint64_t*)(r + 8))[0] != kResGuid[0] || ((const uint64_t*)(r + 8))[1] != kResGuid[1] ||
                *(const uint64_t*)(r + 0x18) != 1 || r[0x20] != 0 /* eTex2d */)
                continue;
            const uint32_t type = *(const uint32_t*)(t + 0x28);
            if (type == kTypeDepth) { *iDepth = (int)i; *depth = *(ID3D12Resource* const*)(r + 0x28); }
            if (type == kTypeMvec) { *iMv = (int)i; *mv = *(ID3D12Resource* const*)(r + 0x28); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return *iDepth >= 0 && *iMv >= 0 && *depth && *mv;
}
bool CopyTag(const void* tag, ID3D12Resource* out) {
    __try {
        memcpy(t_tag.tag, tag, sizeof(t_tag.tag));
        memcpy(t_tag.res, *(const uint8_t* const*)((const uint8_t*)tag + 0x20), sizeof(t_tag.res));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    *(void**)t_tag.tag = nullptr;
    *(void**)t_tag.res = nullptr;
    *(void**)(t_tag.tag + 0x20) = t_tag.res;
    *(ID3D12Resource**)(t_tag.res + 0x28) = out;  // native
    *(uint32_t*)(t_tag.res + 0x40) = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;  // state
    return true;
}

// the list must be the native one (Streamline's command-list proxy is off - slInit flags; checked, not assumed)
bool NativeList(void* cmd) {
    static std::atomic<void*> good{nullptr};
    void* vt = *(void**)cmd;
    if (vt == good.load()) return true;
    HMODULE m = nullptr;
    wchar_t path[MAX_PATH] = L"";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)vt,
                           &m))
        GetModuleFileNameW(m, path, MAX_PATH);
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    const bool native = !_wcsicmp(base, L"D3D12Core.dll") || !_wcsicmp(base, L"d3d12.dll");
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 3)
        Log("mvfix: the DLSS evaluate's command list vtable %p is in %ls - %s", vt, base,
            native ? "native, the pass is recorded on it" : "NOT native, no pass");
    if (native) good = vt;
    return native;
}

void ReadCheck(int eye) {
    Stats& s = g_stats[eye];
    if (s.pendingSlot < 0 || !s.map || GetTickCount64() - s.pendingAt < 500) return;
    uint32_t v[32];
    memcpy(v, s.map + s.pendingSlot * (kSlotBytes / 4), sizeof(v));
    const int st = s.pendingState;
    s.pendingSlot = -1;
    const double n = v[0] ? (double)v[0] : 1.0;
    const double last = v[1] / n, own = v[2] / n;
    const int* sv = (const int*)v;
    Log("mvfix: check eye %d (%s): %u samples, %u sky, %u skipped - the game's motion = this eye's own previous camera "
        "%.0f %%, the last build's camera %.0f %%, zero %.0f %% (sign-flipped own %.0f %% / last %.0f %%, y-flipped own %.0f %%); "
        "mean game (%.4f %.4f) own (%.4f %.4f) last (%.4f %.4f)", eye, st == kActive ? "active" : "verify", v[0], v[4], v[5],
        own * 100, last * 100, v[3] / n * 100, v[6] / n * 100, v[14] / n * 100, v[7] / n * 100, sv[8] / n / 100,
        sv[9] / n / 100, sv[10] / n / 100, sv[11] / n / 100, sv[12] / n / 100, sv[13] / n / 100);
    if (st == kActive && (v[16] > 2000 || v[21] > 200)) {  // the player's arms / held things moving along with him (every check: 10 s an eye)
        Log("mvfix: eye %d - what moves with the player close by (the arms, held things): %u pixels; the first rule had their vectors %.1f px off "
            "on average (over 2 px on %.0f %% of them); moving on their own %u, read from the last depth %u | held items by their own step: %u pixels, "
            "the first rule had them %.1f px off (over 2 px on %.0f %%)", eye, v[16], v[16] ? v[17] / 4.0 / v[16] : 0.0, v[16] ? 100.0 * v[18] / v[16] : 0.0,
            v[19], v[20], v[21], v[21] ? v[22] / 4.0 / v[21] : 0.0, v[21] ? 100.0 * v[23] / v[21] : 0.0);
        if (eye == 1) {
            const uint64_t e = g_itemEvals.exchange(0), g2 = g_itemGiven.exchange(0), a = g_itemAxe.exchange(0), np = g_itemNoPrev.exchange(0);
            Log("mvfix: held items, 10 s - %llu evaluates, %llu with items (the axe in %llu), %llu with items of this frame but not the last; "
                "the two eyes' copies of one frame differed up to %u mm", (unsigned long long)e, (unsigned long long)g2, (unsigned long long)a,
                (unsigned long long)np, g_itemSpreadMm.exchange(0));
        }
    }
    if (v[0] < 5000) return;
    // GoWR owner 2026-11-08 ("the shadows from fire follow the head a little and flicker"). Owner log 2026-11-03: all ten
    // verify checks ran 7.8 - 15.8 s after the start, in the faded cinematic after the load ("faded=1 cinematic=1"): the
    // game's motion was zero on 100 % of the samples (nothing drawn moves), so no camera could match, and the fix went
    // OFF for the whole session - the torch / flame shadow fix it is (2026-11-03) never ran in the headset. A check whose
    // game motion is zero on mvfix_zero_inconclusive (90 %) or more of its samples says nothing: not counted
    static const double zeroMax = config::GetFloat("mvfix_zero_inconclusive", 0.9f);
    if (st == kVerify && v[3] / n >= zeroMax) {
        static int told = 0;
        if (told++ < 10)
            Log("mvfix: check eye %d inconclusive - the game's motion is zero on %.0f %% of the samples (a still / faded picture), "
                "not counted (%d of 10 counted so far)", eye, v[3] / n * 100, g_verifyChecks);
        return;
    }
    const bool decided = (own >= 0.4 || last >= 0.4) && fabs(own - last) >= 0.1;
    if (st == kVerify && g_state.load() == kVerify) {
        if (decided) {
            g_state = kActive;
            g_verifyChecks = 0;
            Log("mvfix: ACTIVE - the motion vectors match %s camera, the matrices / depth / sign are right: the RenderView "
                "keeps the game's previous camera (its shading histories), DLSS gets each eye's own camera motion",
                own > last ? "this eye's own" : "the last build's");
        } else if (++g_verifyChecks >= 10) {
            g_state = kOff;
            g_offByChecksAt = GetTickCount64();
            Log("mvfix: OFF - 10 checks matched neither camera; the per-eye camera is seeded into the RenderView as before "
                "(verify again in %.0f s)", config::GetFloat("mvfix_retry_s", 60.f));
        }
    } else if (st == kActive && g_state.load() == kActive && decided && own > last) {
        g_state = kVerify;
        g_verifyChecks = 0;
        Log("mvfix: the game's motion already has this eye's own camera (seeded?) - the copy would correct it twice: "
            "back to verify");
    }
}

bool CfgOn() {
    const ULONGLONG now = GetTickCount64();
    if (now - g_cfgAt.load() > 1000) {
        g_cfgAt = now;
        const bool on = config::GetFloat("dlss_mv_fix", 1.f) > 0.5f;
        if (on != g_cfgOn.exchange(on)) {
            g_state = on ? kVerify : kOff;
            g_verifyChecks = 0;
            Log("mvfix: dlss_mv_fix %s", on ? "on (verify)" : "off (the per-eye camera seeding)");
        }
    }
    return g_cfgOn.load();
}

bool MovingOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> on{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        const bool v = config::GetFloat("dlss_mv_moving", 1.f) > 0.5f;
        if (v != on.exchange(v)) Log("mvfix: dlss_mv_moving %d - %s", v ? 1 : 0, v ? "moving things' vectors by where they were" : "the first rule for everything");
    }
    return on.load();
}

// the pass on the evaluate's list: the corrected copy of its vectors (true = g_out[eye] is it, the evaluate's tag `*iMv` to be replaced)
bool RecordFix(void* cmd, int eye, const Rec& rec, ID3D12Resource* depth, ID3D12Resource* mv, bool reset, const float* jitter, uint64_t ev);

}  // namespace

void MvFixRecord(uint64_t kick, int eye, const Mat4& proj, const Mat4& cur, const Mat4& prevLast, const Mat4& prevOwn,
                 bool ownFresh, uint64_t ownKick, const Mat4* eyePose, const float jitter[2]) {
    if (eye < 0 || eye > 1) return;
    StartCompile();
    Rec r;
    r.valid = true;
    r.ownFresh = ownFresh;
    r.eye = eye;
    r.kick = kick;
    r.ownKick = ownFresh ? ownKick : 0;
    r.epoch = Epoch();
    r.P = proj;
    r.cur = cur;
    r.last = prevLast;
    r.own = prevOwn;
    for (int a = 0; a < 3; ++a)
        for (int j = 0; j < 3; ++j) r.rot[a * 3 + j] = cur.m[a][j];
    r.base = ownFresh && eyePose && g_base[eye].kick == ownKick;
    if (!mvfix::Fill(&r.k, proj, cur, prevLast, prevOwn, r.base ? eyePose : nullptr, r.base ? &g_base[eye].base : nullptr, jitter)) return;
    g_base[eye] = BaseRec{};
    if (eyePose) {
        g_base[eye].kick = kick;
        g_base[eye].base = Mul(RigidInverse(*eyePose), cur);
    }
    AcquireSRWLockExclusive(&g_recLock);
    g_rec[g_recNext] = r;
    g_recNext = (g_recNext + 1) % kRecs;
    ReleaseSRWLockExclusive(&g_recLock);
}

bool MvFixActive() { return CfgOn() && g_state.load() == kActive; }

bool MvFixItemRootAt(const void* obj, uint32_t epoch, Mat4* root) {
    bool got = false;
    AcquireSRWLockShared(&g_itemLock);
    for (const ItemRec& it : g_items) {
        if (it.obj != obj) continue;
        for (const ItemRec::H& h : it.h)
            if (h.have && h.epoch == epoch) { *root = h.root; got = true; }
        break;
    }
    ReleaseSRWLockShared(&g_itemLock);
    return got;
}

void MvFixItemPlaced(const void* obj, const Mat4& root, uint32_t epoch, bool axe) {
    if (!obj || !epoch) return;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            if (!std::isfinite(root.m[r][c])) return;
    AcquireSRWLockExclusive(&g_itemLock);
    ItemRec* e = nullptr;
    for (ItemRec& it : g_items)
        if (it.obj == obj) { e = &it; break; }
    if (!e) {  // a free one, else the one written longest ago
        uint32_t age = 0;
        for (ItemRec& it : g_items) {
            if (!it.obj) { e = &it; break; }
            const uint32_t a = epoch - it.h[it.at].epoch;
            if (!e || a > age) { e = &it; age = a; }
        }
        *e = ItemRec{};
        e->obj = obj;
    }
    e->axe = axe;
    ItemRec::H& h = e->h[e->at];
    if (h.have && h.epoch == epoch) {  // the other eye's copy of the same frame: the same place (counted)
        float d = 0.f;
        for (int r = 0; r < 4; ++r) {
            float q = 0.f;
            for (int c = 0; c < 3; ++c) q += (h.root.m[r][c] - root.m[r][c]) * (h.root.m[r][c] - root.m[r][c]);
            d = std::max(d, sqrtf(q) * (r == 3 ? 1.f : 0.7f));  // (rows: the axe head 0.7 m out)
        }
        const uint32_t mm = (uint32_t)std::min(d * 1000.f, 1e6f);
        uint32_t was = g_itemSpreadMm.load();
        while (mm > was && !g_itemSpreadMm.compare_exchange_weak(was, mm)) {}
        h.root = root;
    } else {
        e->at = (e->at + 1) % 3;
        e->h[e->at] = {epoch, true, root};
    }
    ReleaseSRWLockExclusive(&g_itemLock);
}

bool MvFixBeforeEvaluate(void* cmd, int eye, const void** inputs, uint32_t n, const float* cam, const float* jitter, bool reset) {
    if (cmd && CfgOn() && g_state.load() == kOff && g_offByChecksAt.load()) {
        static const ULONGLONG retryMs = (ULONGLONG)(fmaxf(config::GetFloat("mvfix_retry_s", 60.f), 5.f) * 1000.f);
        if (GetTickCount64() - g_offByChecksAt.load() > retryMs && g_retries < 20) {
            ++g_retries;
            g_offByChecksAt = 0;
            g_verifyChecks = 0;
            g_state = kVerify;
            Log("mvfix: verify again (retry %d of 20) - the per-eye camera stays seeded while it measures", g_retries);
        }
    }
    const bool fixOn = CfgOn() && g_state.load() != kOff;
    const bool warp = WarpWanted();  // (native's space warp takes the same depth and motion vectors, whatever this fix does)
    if (!cmd || eye < 0 || eye > 1 || (!fixOn && !warp)) return false;
    if (!R1Doubling() && R1AfrEye() < 0) return false;
    const uint64_t ev = ++g_evals;
    int iDepth, iMv;
    ID3D12Resource *depth = nullptr, *mv = nullptr;
    if (!FindTags(inputs, n, &iDepth, &iMv, &depth, &mv)) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 3) Log("mvfix: the evaluate has no depth / motion-vector tag of the known layout - no pass");
        return false;
    }
    // this eye's cameras of the kick the constants belong to, by the camera's turn (flat harness 2026-11-03: the
    // constants' cameraPos is 0, 0, 0 - DLSS gets a camera-relative view); equal turns (a still head) -> the newest of them
    Rec rec, newestRec;
    float best = 1e30f;
    int bestVariant = -1;
    uint64_t newest = 0;
    AcquireSRWLockShared(&g_recLock);
    Rec recs[kRecs];
    int nr = 0;
    for (const Rec& r : g_rec)
        if (r.valid && r.eye == eye) recs[nr++] = r;
    ReleaseSRWLockShared(&g_recLock);
    float err[kRecs];
    for (int i = 0; i < nr; ++i) {
        if (recs[i].kick > newest) { newest = recs[i].kick; newestRec = recs[i]; }
        err[i] = 1e30f;
        if (!cam) continue;
        for (int v = 0; v < 4; ++v) {  // the constants' right / up / forward as camera->world rows or columns, forward +-
            float e = 0.f;
            for (int a = 0; a < 3; ++a) {
                const float* c = cam + 3 * (a == 0 ? 2 : a == 1 ? 1 : 3);  // right +0x190, up +0x184, fwd +0x19c
                const float sign = a == 2 && (v & 2) ? -1.f : 1.f;
                for (int j = 0; j < 3; ++j) {
                    const float m = (v & 1) ? recs[i].rot[j * 3 + a] : recs[i].rot[a * 3 + j];
                    e += (c[j] - sign * m) * (c[j] - sign * m);
                }
            }
            if (e < err[i]) err[i] = e;
            if (e < best) { best = e; bestVariant = v; }
        }
    }
    if (!newest) return false;
    if (best <= 1e-3f) {  // ~1.5 deg
        uint64_t k = 0;
        for (int i = 0; i < nr; ++i)
            if (err[i] <= best + 1e-7f && recs[i].kick > k) { k = recs[i].kick; rec = recs[i]; }
        static std::atomic<int> matchLogged{0};
        if (matchLogged.exchange(1) == 0)
            Log("mvfix: the DLSS constants' camera axes are the eye camera's %s (forward %s, error %.2g) - each evaluate "
                "takes the cameras of its kick", bestVariant & 1 ? "columns" : "rows", bestVariant & 2 ? "negated" : "as is",
                best);
        if (rec.kick < newest) {
            const uint64_t o = ++g_older;
            if (o <= 3 || o % 600 == 0)
                Log("mvfix: eye %d's evaluate belongs to kick %llu, %llu kick(s) before its newest build (#%llu)", eye,
                    (unsigned long long)rec.kick, (unsigned long long)(newest - rec.kick), (unsigned long long)o);
        }
    } else {
        rec = newestRec;
        const uint64_t k = ++g_noMatch;
        if (k <= 3 || k % 3600 == 0)
            Log("mvfix: eye %d: no kick's camera with the DLSS constants' axes (right %.3f %.3f %.3f up %.3f %.3f %.3f fwd %.3f "
                "%.3f %.3f; the newest kick's rows %.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f; error %.3g) - the newest "
                "used (#%llu)", eye, cam ? cam[6] : 0.f, cam ? cam[7] : 0.f, cam ? cam[8] : 0.f, cam ? cam[3] : 0.f,
                cam ? cam[4] : 0.f, cam ? cam[5] : 0.f, cam ? cam[9] : 0.f, cam ? cam[10] : 0.f, cam ? cam[11] : 0.f,
                newestRec.rot[0], newestRec.rot[1], newestRec.rot[2], newestRec.rot[3], newestRec.rot[4], newestRec.rot[5],
                newestRec.rot[6], newestRec.rot[7], newestRec.rot[8], best, (unsigned long long)k);
    }
    const bool fixed = fixOn && RecordFix(cmd, eye, rec, depth, mv, reset, jitter, ev);
    // (native's space warp: after the fix - the eye's own vectors, where it made them)
    if (warp) WarpCapture(cmd, eye, rec.kick, depth, mv, fixed ? g_out[eye].tex : nullptr, rec.ownKick, reset);
    if (!fixed || !CopyTag(inputs[iMv], g_out[eye].tex)) return false;
    inputs[iMv] = t_tag.tag;
    return true;
}

namespace {
bool RecordFix(void* cmd, int eye, const Rec& rec, ID3D12Resource* depth, ID3D12Resource* mv, bool reset, const float* jitter, uint64_t ev) {
    const int st = g_state.load();
    const bool apply = st == kActive && rec.ownFresh && !reset;
    AcquireSRWLockExclusive(&g_lock);
    Sweep();
    ReadCheck(eye);
    Stats& s = g_stats[eye];
    const ULONGLONG now = GetTickCount64();
    bool check = false;
    if (rec.ownFresh && s.pendingSlot < 0 && (g_checkNow[eye].exchange(false) || now >= s.nextCheckAt)) check = true;
    if (!apply && !check) {
        ReleaseSRWLockExclusive(&g_lock);
        if (st == kActive) ++g_passThrough;
        return false;
    }
    ID3D12GraphicsCommandList* l = (ID3D12GraphicsCommandList*)cmd;
    if (!NativeList(cmd) || l->GetType() == D3D12_COMMAND_LIST_TYPE_COPY) { ReleaseSRWLockExclusive(&g_lock); return false; }
    if (!g_ready) {
        ID3D12Device* dev = nullptr;
        if (SUCCEEDED(l->GetDevice(__uuidof(ID3D12Device), (void**)&dev)) && dev) {
            CreateObjects(dev);
            dev->Release();
        }
        if (!g_ready) {
            if (g_failed) g_state = kOff;  // (else the shader is still compiling)
            ReleaseSRWLockExclusive(&g_lock);
            return false;
        }
    }
    const D3D12_RESOURCE_DESC dd = depth->GetDesc(), md = mv->GetDesc();
    const DXGI_FORMAT dfmt = SrvFormat(dd.Format, true), mfmt = SrvFormat(md.Format, false);
    if (dd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || md.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        dd.SampleDesc.Count != 1 || md.SampleDesc.Count != 1 || dfmt == DXGI_FORMAT_UNKNOWN ||
        (mfmt != DXGI_FORMAT_R16G16_FLOAT && mfmt != DXGI_FORMAT_R32G32_FLOAT)) {
        ReleaseSRWLockExclusive(&g_lock);
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 3)
            Log("mvfix: depth format %d (%llux%u, %u samples) / motion vectors format %d (%llux%u) not handled - no pass",
                (int)dd.Format, dd.Width, dd.Height, dd.SampleDesc.Count, (int)md.Format, md.Width, md.Height);
        return false;
    }
    if (!EnsureOut(eye, md, mfmt) || (check && !EnsureStats(eye))) {
        if (!g_out[eye].tex || !g_keep[eye][0].tex || !g_keep[eye][1].tex) { ReleaseSRWLockExclusive(&g_lock); return false; }
        check = false;
        if (!apply) { ReleaseSRWLockExclusive(&g_lock); return false; }
    }
    // descriptors: t0 depth, t1 motion vectors, t2 the eye's last depth, u0 the copy, u1 the check counters, u2 this depth kept
    ID3D12Resource *prev = g_keep[eye][g_keepAt[eye]].tex, *keep = g_keep[eye][g_keepAt[eye] ^ 1].tex;
    const uint32_t set = g_setNext.fetch_add(1) % kSets;
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (SIZE_T)set * kSetSize * g_inc;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = dfmt;
    g_dev->CreateShaderResourceView(depth, &sv, h);
    h.ptr += g_inc;
    sv.Format = mfmt;
    g_dev->CreateShaderResourceView(mv, &sv, h);
    h.ptr += g_inc;
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    g_dev->CreateShaderResourceView(prev, &sv, h);
    h.ptr += g_inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = mfmt;
    g_dev->CreateUnorderedAccessView(g_out[eye].tex, nullptr, &uv, h);
    h.ptr += g_inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC bv{};
    bv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    bv.Format = DXGI_FORMAT_R32_TYPELESS;
    bv.Buffer.NumElements = kSlots * (kSlotBytes / 4);
    bv.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    g_dev->CreateUnorderedAccessView(check ? s.buf : nullptr, nullptr, &bv, h);
    h.ptr += g_inc;
    uv.Format = DXGI_FORMAT_R32_FLOAT;
    g_dev->CreateUnorderedAccessView(keep, nullptr, &uv, h);
    mvfix::Consts k = rec.k;
    const UINT slot = check ? s.next++ : 0;
    // (the last depth only if it is the one of the kick the own camera is from; AFR / no head pose: the first rule)
    const bool moving = rec.base && MovingOn();
    const uint32_t flags = (apply ? mvfix::kApply : 0u) | (moving ? mvfix::kBase : mvfix::kPlain) |
                           (moving && rec.ownKick && g_keepKick[eye] == rec.ownKick ? mvfix::kPrev : 0u);
    mvfix::SetInfo(&k, (uint32_t)md.Width, md.Height, (uint32_t)dd.Width, dd.Height, flags, check ? slot + 1 : 0u);
    if (flags & mvfix::kApply) {
        static std::atomic<int> told{0};
        if ((flags & mvfix::kPrev) && told.fetch_add(1) == 0 && jitter)
            Log("mvfix: moving things go by where they WERE (the player's base and eye %d's last depth of kick %llu); the sample in the pixel: the "
                "RenderView's jitter (%.3f, %.3f) px, DLSS's (%.3f, %.3f) px (the same = right)", eye, (unsigned long long)rec.ownKick,
                -k.par[0] * 0.5f * (float)md.Width, k.par[1] * 0.5f * (float)md.Height, jitter[0], jitter[1]);
    }
    // record (the inputs are in NON_PIXEL_SHADER_RESOURCE here; DLSS rebinds heaps / root signature / pipeline itself)
    ID3D12DescriptorHeap* heaps[] = {g_heap};
    l->SetDescriptorHeaps(1, heaps);
    l->SetComputeRootSignature(g_rs);
    l->SetPipelineState(g_pso);
    D3D12_GPU_DESCRIPTOR_HANDLE gh = g_heap->GetGPUDescriptorHandleForHeapStart();
    gh.ptr += (UINT64)set * kSetSize * g_inc;
    l->SetComputeRootDescriptorTable(0, gh);
    l->SetComputeRoot32BitConstants(1, sizeof(k) / 4, &k, 0);
    {   // the held items (none: an empty list - the shader's rules as before)
        mvfix::Items items;
        memset(&items, 0, sizeof(items));
        if (moving) ItemsFor(rec, &items);
        memcpy(g_itemMap + (size_t)set * kItemSlot, &items, sizeof(items));
        l->SetComputeRootConstantBufferView(2, g_itemBuf->GetGPUVirtualAddress() + (UINT64)set * kItemSlot);
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = g_out[eye].tex;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_BARRIER in[2] = {b, b};
    in[1].Transition.pResource = keep;
    l->ResourceBarrier(2, in);
    l->Dispatch((UINT)((md.Width + 7) / 8), (md.Height + 7) / 8, 1);
    D3D12_RESOURCE_BARRIER a[3] = {in[0], in[1], b};
    for (int i = 0; i < 2; ++i) {
        a[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        a[i].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
    UINT na = 2;
    if (check) {  // the counters: promoted COMMON -> UAV by the dispatch, copied to the readback slot
        a[2].Transition.pResource = s.buf;
        a[2].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        a[2].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        na = 3;
    }
    l->ResourceBarrier(na, a);
    g_keepAt[eye] ^= 1;
    g_keepKick[eye] = rec.kick;
    if (check) {
        l->CopyBufferRegion(s.rb, (UINT64)slot * kSlotBytes, s.buf, (UINT64)slot * kSlotBytes, kSlotBytes);
        s.pendingSlot = (int)slot;
        s.pendingState = st;
        s.pendingAt = now;
        s.nextCheckAt = now + (st == kActive ? 10000 : 1000);
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!apply) return false;  // (verify: measured only, DLSS keeps the game's motion vectors)
    const uint64_t c = ++g_applied[eye];
    if (c == 1 || c % 5400 == 0)
        Log("mvfix: eye %d's DLSS reads the corrected motion vectors (#%llu; eye 0 %llu / eye 1 %llu, %llu passed through "
            "without a fresh own camera, %llu evaluates)", eye, (unsigned long long)c,
            (unsigned long long)g_applied[0].load(), (unsigned long long)g_applied[1].load(),
            (unsigned long long)g_passThrough.load(), (unsigned long long)ev);
    return true;
}
}  // namespace

void MvFixCommand(int what) {
    if (what == 2) {
        g_checkNow[0] = g_checkNow[1] = true;
        Log("mvfix: check of both eyes at their next DLSS evaluate (state %d)", g_state.load());
        return;
    }
    config::SetFloat("dlss_mv_fix", what ? 1.f : 0.f);
    g_cfgAt = 0;
    g_state = what ? kVerify : kOff;
    g_verifyChecks = 0;
    Log("mvfix: %s", what ? "on (verify, then active)" : "off (the per-eye camera seeding)");
}

}  // namespace gowvr::stereo
