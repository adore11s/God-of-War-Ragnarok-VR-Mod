// The native mode's space warp: see warpmath.h (why, how), warpshader.h (the two shaders), warp12.h (who calls what).
//
// The order on the game's queue, per pair N (eye 0's picture, eye 1's picture, each with its Present):
//   eye 0's lists   ... capture(0, N) at its DLSS evaluate ...
//   Present 0       [OpenXR frame: pair N - 1 half a step on - reads the captures and the pictures of N - 1]; copy picture 0
//   eye 1's lists   ... capture(1, N) ...
//   Present 1       copy picture 1; [OpenXR frame: pair N]
// The captures of N overwrite nothing that is still to be read: they go into the other slot (kick & 1). Everything of the mod is
// submitted on the same direct queue, in this order.
#include "warp12.h"
#include "warpmath.h"
#include "warpshader.h"
#include "headcam_gowr.h"
#include "r1gowr.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../frame/gputime12.h"
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <atomic>
#include <cstring>

namespace gowvr::stereo {
namespace {

int Cfg() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<int> v{2};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load(std::memory_order_relaxed) > 1000) {
        readAt = t;
        const int n = (int)lrintf(config::GetFloat("native_smooth", 2.f));
        v = n < 0 ? 0 : n > 2 ? 2 : n;
    }
    return v.load(std::memory_order_relaxed);
}

// ---- the pairs' cameras (game thread -> recording threads, the Present thread) ----------------------------------------------
struct Rec {
    uint64_t kick = 0;
    warp::EyeRec e[2];
    Mat4 prevCam[2]{};
};
constexpr int kRecs = 8;
Rec g_rec[kRecs];
SRWLOCK g_recLock = SRWLOCK_INIT;
bool GetRec(uint64_t kick, Rec* out) {
    if (!kick) return false;
    AcquireSRWLockShared(&g_recLock);
    *out = g_rec[kick % kRecs];
    ReleaseSRWLockShared(&g_recLock);
    return out->kick == kick;
}

// ---- the captures -----------------------------------------------------------------------------------------------------------
constexpr int kSets = 64;  // descriptor sets (t0 t1 u0) in the ring
SRWLOCK g_lock = SRWLOCK_INIT;
bool g_ready = false, g_failed = false;
ID3D12Device* g_dev = nullptr;
ID3D12RootSignature* g_rs = nullptr;
ID3D12PipelineState* g_pso = nullptr;
ID3D12DescriptorHeap* g_heap = nullptr;
UINT g_inc = 0;
uint32_t g_setNext = 0;
struct Tex { ID3D12Resource* r = nullptr; UINT64 w = 0; UINT h = 0; };
Tex g_tex[2][2];  // [eye][kick & 1], RGBA16F, the motion vectors' size
struct Cap { uint64_t kick = 0; ID3D12Resource* r = nullptr; uint32_t w = 0, h = 0; bool cut = false, base = false; };
Cap g_cap[2][kRecs];  // under g_lock
std::atomic<ULONGLONG> g_capAt{0};
std::atomic<uint64_t> g_caps{0}, g_capNoRec{0}, g_capOwn{0};
struct Dead { ID3D12Resource* r = nullptr; uint64_t at = 0; };
Dead g_dead[16];
void Bury(ID3D12Resource* r) {
    if (!r) return;
    for (Dead& d : g_dead)
        if (!d.r) { d.r = r; d.at = g_caps.load() + 600; return; }
    r->Release();
}
void Sweep() {
    const uint64_t now = g_caps.load();
    for (Dead& d : g_dead)
        if (d.r && now > d.at) { d.r->Release(); d.r = nullptr; }
}

// (compiled on a thread of its own from the first native build: a compile where the list is recorded would hold that frame)
std::atomic<ID3DBlob*> g_cs{nullptr};
std::atomic<int> g_compile{0};
DWORD WINAPI CompileThread(void*) {
    HMODULE c = LoadLibraryW(L"d3dcompiler_47.dll");
    using PFN_Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    auto compile = c ? (PFN_Compile)GetProcAddress(c, "D3DCompile") : nullptr;
    ID3DBlob *cs = nullptr, *err = nullptr;
    const char* src = warp::CaptureShader();
    if (!compile || FAILED(compile(src, strlen(src), "warp12", nullptr, nullptr, "cs_capture", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err))) {
        Log("warp: capture shader compile failed: %s - the native space warp is off", !compile ? "d3dcompiler_47 unavailable"
                                                                                          : err ? (const char*)err->GetBufferPointer() : "?");
        g_compile = -1;
        return 0;
    }
    g_cs = cs;
    g_compile = 2;
    return 0;
}
void StartCompile() {
    int idle = 0;
    if (!g_compile.compare_exchange_strong(idle, 1)) return;
    HANDLE h = CreateThread(nullptr, 0, &CompileThread, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    else g_compile = -1;
}
bool CreateObjects(ID3D12Device* dev) {  // under g_lock
    if (g_ready) return true;
    if (g_failed || g_compile.load() != 2) return false;
    g_failed = true;  // (cleared at the end)
    using PFN_Serialize = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
    HMODULE d12 = GetModuleHandleW(L"d3d12.dll");
    auto serialize = d12 ? (PFN_Serialize)GetProcAddress(d12, "D3D12SerializeRootSignature") : nullptr;
    if (!serialize) { Log("warp: D3D12SerializeRootSignature unavailable - off"); return false; }
    D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2}};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, sizeof(warp::CaptureConsts) / 4};
    D3D12_ROOT_SIGNATURE_DESC rsd{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob *rsb = nullptr, *err = nullptr, *cs = g_cs.load();
    if (FAILED(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err)) ||
        FAILED(dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)&g_rs))) {
        Log("warp: root signature failed - off");
        return false;
    }
    rsb->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g_rs;
    pd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    HRESULT hr = dev->CreateComputePipelineState(&pd, __uuidof(ID3D12PipelineState), (void**)&g_pso);
    if (FAILED(hr)) { Log("warp: compute pipeline 0x%08lx - off", hr); return false; }
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSets * 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    hr = dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_heap);
    if (FAILED(hr)) { Log("warp: descriptor heap 0x%08lx - off", hr); return false; }
    g_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_dev = dev;
    g_dev->AddRef();
    g_failed = false;
    g_ready = true;
    Log("warp: the capture pass is ready (the game's depth and motion vectors of each eye, taken at its DLSS evaluate)");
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
constexpr D3D12_RESOURCE_STATES kRead =
    (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
bool EnsureTex(int eye, int slot, UINT64 w, UINT h) {  // under g_lock
    Tex& t = g_tex[eye][slot];
    if (t.r && t.w == w && t.h == h) return true;
    if (t.r) {
        for (auto& c : g_cap[eye]) if (c.r == t.r) c = Cap{};
        Bury(t.r);
        t = Tex{};
    }
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc = {1, 0};
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const HRESULT hr = g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, kRead, nullptr, __uuidof(ID3D12Resource), (void**)&t.r);
    if (FAILED(hr)) {
        t.r = nullptr;
        Log("warp: capture texture %llux%u failed 0x%08lx", w, h, hr);
        return false;
    }
    t.w = w;
    t.h = h;
    if (eye == 0 && slot == 0) Log("warp: captures %llux%u (the game's render resolution)", w, h);
    return true;
}
bool NativeList(void* cmd) {  // (as mvfix12: the real list, not a Streamline proxy)
    static std::atomic<void*> good{nullptr};
    void* vt = *(void**)cmd;
    if (vt == good.load()) return true;
    HMODULE m = nullptr;
    wchar_t path[MAX_PATH] = L"";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)vt, &m))
        GetModuleFileNameW(m, path, MAX_PATH);
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    const bool native = !_wcsicmp(base, L"D3D12Core.dll") || !_wcsicmp(base, L"d3d12.dll");
    static std::atomic<int> logged{0};
    if (!native && logged.fetch_add(1) < 3) Log("warp: the DLSS evaluate's command list is in %ls - not native, no capture", base);
    if (native) good = vt;
    return native;
}

// ---- the Present thread -----------------------------------------------------------------------------------------------------
std::atomic<bool> g_on{false};
std::atomic<int64_t> g_lead{0};
warp::Ctl g_ctl;
warp::Lead g_leadSt;
vr::WarpDraw g_draw;
int64_t g_lastDisplay = 0;
struct Win {
    int pairs = 0, between = 0, late = 0, noCapture = 0, noPose = 0, cuts = 0, steps[4] = {};
    double moveMax = 0, turnMax = 0;
    ULONGLONG at = 0;
} g_win;

}  // namespace

bool WarpWanted() { return Cfg() >= 1 && g_compile.load() >= 0 && R1VrOn() && R1Doubling() && R1AfrEye() < 0 && !R1Flat2DNow(); }
bool WarpLate() { return Cfg() >= 2; }
bool WarpOn() { return g_on.load(); }
int64_t WarpLead(int64_t period) {
    const int64_t l = g_lead.load();
    return g_on.load() && period > 0 ? l : 0;
}

void WarpRecord(uint64_t kick, int eye, const Mat4& proj, const Mat4& cam, const Mat4& prevCam, const Mat4& eyePose) {
    if (eye < 0 || eye > 1 || Cfg() < 1) return;
    StartCompile();
    warp::EyeRec r;
    if (!HeadcamEyeRaw(eye, &r.rawE, &r.originInv)) return;
    r.valid = true;
    r.P = proj;
    r.cam = cam;
    r.E = eyePose;
    AcquireSRWLockExclusive(&g_recLock);
    Rec& s = g_rec[kick % kRecs];
    if (s.kick != kick) { s = Rec{}; s.kick = kick; }
    s.e[eye] = r;
    s.prevCam[eye] = prevCam;
    ReleaseSRWLockExclusive(&g_recLock);
}

void WarpCapture(void* cmd, int eye, uint64_t kick, ID3D12Resource* depth, ID3D12Resource* mv, ID3D12Resource* own, uint64_t ownKick, bool reset) {
    Rec rec, prev;
    if (!GetRec(kick, &rec) || !rec.e[eye].valid) { ++g_capNoRec; return; }
    const bool havePrev = GetRec(kick - 1, &prev) && prev.e[eye].valid;
    // GoWR owner 2026-12-01 (the arms ghost while walking): the eye's OWN vectors where mvfix12 made them - the game's are from the other
    // eye's camera: an arm moving nearer or away, seen from 6 cm aside, was carried on up to 4 pixels beside its way
    const bool fixed = own && ownKick && havePrev && ownKick == kick - 1;
    if (fixed) mv = own;
    ID3D12GraphicsCommandList* l = (ID3D12GraphicsCommandList*)cmd;
    if (!NativeList(cmd)) return;
    if (l->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 3) Log("warp: DLSS runs on a list of type %d (not the direct queue) - no capture", (int)l->GetType());
        return;
    }
    warp::CaptureConsts k{};
    if (!warp::CaptureMatrices(rec.e[eye], fixed ? prev.e[eye].cam : rec.prevCam[eye], warp::BaseOf(havePrev ? prev.e[eye] : rec.e[eye]), k.mWorld, k.mBase)) return;
    const D3D12_RESOURCE_DESC dd = depth->GetDesc(), md = mv->GetDesc();
    const DXGI_FORMAT dfmt = SrvFormat(dd.Format, true), mfmt = SrvFormat(md.Format, false);
    if (dd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || md.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || dd.SampleDesc.Count != 1 ||
        md.SampleDesc.Count != 1 || dfmt == DXGI_FORMAT_UNKNOWN || (mfmt != DXGI_FORMAT_R16G16_FLOAT && mfmt != DXGI_FORMAT_R32G32_FLOAT))
        return;
    AcquireSRWLockExclusive(&g_lock);
    Sweep();
    if (!g_ready) {
        ID3D12Device* dev = nullptr;
        if (SUCCEEDED(l->GetDevice(__uuidof(ID3D12Device), (void**)&dev)) && dev) {
            CreateObjects(dev);
            dev->Release();
        }
    }
    const int slot = (int)(kick & 1);
    if (!g_ready || !EnsureTex(eye, slot, md.Width, md.Height)) { ReleaseSRWLockExclusive(&g_lock); return; }
    ID3D12Resource* out = g_tex[eye][slot].r;
    const uint32_t set = g_setNext++ % kSets;
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (SIZE_T)set * 3 * g_inc;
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
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    g_dev->CreateUnorderedAccessView(out, nullptr, &uv, h);
    k.info[0] = (uint32_t)md.Width;
    k.info[1] = md.Height;
    k.info[2] = (uint32_t)dd.Width;
    k.info[3] = dd.Height;
    k.opt[0] = havePrev && !reset ? 1u : 0u;
    const float reach = warp::DepthOf(rec.e[eye].P, 2.2f);
    memcpy(&k.opt[1], &reach, 4);
    ID3D12DescriptorHeap* heaps[] = {g_heap};
    l->SetDescriptorHeaps(1, heaps);
    l->SetComputeRootSignature(g_rs);
    l->SetPipelineState(g_pso);
    D3D12_GPU_DESCRIPTOR_HANDLE gh = g_heap->GetGPUDescriptorHandleForHeapStart();
    gh.ptr += (UINT64)set * 3 * g_inc;
    l->SetComputeRootDescriptorTable(0, gh);
    l->SetComputeRoot32BitConstants(1, sizeof(k) / 4, &k, 0);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {out, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    l->ResourceBarrier(1, &b);
    l->Dispatch((UINT)((md.Width + 7) / 8), (md.Height + 7) / 8, 1);
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    b.Transition.StateAfter = kRead;
    l->ResourceBarrier(1, &b);
    Cap& c = g_cap[eye][kick % kRecs];
    c.kick = kick;
    c.r = out;
    c.w = (uint32_t)md.Width;
    c.h = md.Height;
    c.cut = reset;
    c.base = havePrev && !reset;
    ReleaseSRWLockExclusive(&g_lock);
    g_capAt = GetTickCount64();
    const uint64_t n = ++g_caps;
    if (fixed && ++g_capOwn == 1) Log("warp: the captures take the eyes' own motion vectors (mvfix12's copy)");
    if (n == 1) Log("warp: first capture (eye %d, kick %llu, depth %llux%u format %d, motion vectors %llux%u format %d)", eye, (unsigned long long)kick,
                    dd.Width, dd.Height, (int)dd.Format, md.Width, md.Height, (int)md.Format);
}

bool WarpPair(uint64_t kick, bool between, const vr::EyeViews& used, uint32_t w, uint32_t h, vr::EyeViews* out) {
    Cap c[2];
    Rec rec, prev;
    AcquireSRWLockShared(&g_lock);
    for (int e = 0; e < 2; ++e) c[e] = g_cap[e][kick % kRecs];
    ReleaseSRWLockShared(&g_lock);
    if (c[0].kick != kick || c[1].kick != kick || !c[0].r || !c[1].r || !GetRec(kick, &rec) || !rec.e[0].valid || !rec.e[1].valid || !used.valid) {
        ++g_win.noCapture;
        return false;
    }
    vr::EyeViews v;
    if (!vr::XrFrameViews(&v)) { ++g_win.noPose; return false; }
    HeadcamParallel(v);  // (canted displays: both eyes along the head, as the pair was rendered)
    const Mat4 base = warp::BaseOf(rec.e[0]);
    Mat4 to = base;
    bool cut = c[0].cut || c[1].cut;
    if (between && !cut && GetRec(kick - 1, &prev) && prev.e[0].valid) {
        warp::BaseStep st;
        to = warp::BaseOn(warp::BaseOf(prev.e[0]), base, 0.5f, &st);
        if (st.cut) { cut = true; ++g_win.cuts; }
        else {
            if (st.move > g_win.moveMax) g_win.moveMax = st.move;
            if (st.turn > g_win.turnMax) g_win.turnMax = st.turn;
        }
    }
    const float alpha = between && !cut ? 0.5f : 0.f;
    for (int e = 0; e < 2; ++e) {
        float T[16], B[16], H[9], K[9];
        const Mat4 cam = warp::CamAt(rec.e[e], HeadcamFromPose(v.pose[e]), to);
        if (!warp::WarpMatrices(rec.e[e], cam, to, T, B, H, K)) { ++g_win.noPose; return false; }
        static_assert(sizeof(warp::WarpConsts) == sizeof(g_draw.k[0]), "the warp's constants");
        warp::SetWarpConsts((warp::WarpConsts*)g_draw.k[e], T, B, H, K, alpha, true, false, true, c[e].base, (int)w, (int)h, (int)c[e].w, (int)c[e].h, between);
        g_draw.data[e] = c[e].r;
    }
    g_draw.between = between;
    *out = used;
    for (int e = 0; e < 2; ++e) out->pose[e] = v.pose[e];
    out->displayTime = v.displayTime;
    out->warp = &g_draw;
    return true;
}

void WarpFrame(bool between, const vr::EyeViews* used) {
    if (Cfg() < 1 && !g_on.load()) { g_lastDisplay = 0; return; }  // (native_smooth 0: nothing at all)
    int64_t display = 0, period = 0;
    if (!vr::XrFrameTimes(&display, &period)) return;
    const double step = g_lastDisplay && display > g_lastDisplay ? (double)(display - g_lastDisplay) / 1e6 : 0.0;
    g_lastDisplay = display;
    const ULONGLONG now = GetTickCount64();
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    warp::CtlIn in;
    in.ms = (double)q.QuadPart * 1000.0 / (double)f.QuadPart;
    in.want = WarpWanted() && g_capAt.load() && now - g_capAt.load() < 500;
    in.period = (double)period / 1e6;
    in.step = step;
    in.gpuPicture = frame::GpuTimePicture(&in.gpuGame);
    const bool was = g_ctl.on;
    const bool on = warp::CtlStep(g_ctl, in);
    g_on = on;
    if (on != was) {
        static int logs = 0;
        if (logs++ < 200)
            Log("warp: native space warp %s (%s) - the frame period %.2f ms (the headset's %.2f), the last step %.2f ms, a picture's GPU work %.2f ms%s",
                on ? "ON: every Present is an OpenXR frame, between two pairs the last one half a step on" : "off: one OpenXR frame per pair",
                on ? Cfg() >= 2 ? "native_smooth 2: the real pairs from the frame's own head pose too" : "native_smooth 1" : g_ctl.why, in.period,
                g_ctl.basePeriod, step, in.gpuPicture, "");
    }
    if (between) ++g_win.between; else ++g_win.pairs;
    if (used && used->warp && !between) ++g_win.late;
    if (step > 0 && g_ctl.basePeriod > 0) {
        const int n = (int)(step / g_ctl.basePeriod + 0.5);
        ++g_win.steps[n < 1 ? 0 : n > 3 ? 3 : n - 1 < 0 ? 0 : n - 1];
    }
    if (!g_win.at) g_win.at = now;
    if (now - g_win.at >= 10000) {
        const int n = g_win.pairs + g_win.between;
        if (n > 0)
            Log("warp: 10 s - %s; %d OpenXR frames (%.1f a second): %d real pairs (%d from the late pose), %d in between; shown 1 / 2 / 3 / more refreshes "
                "apart: %d / %d / %d / %d; not possible: %d no capture, %d no pose; cuts %d; the player moved up to %.0f mm, turned up to %.1f deg a pair; "
                "the pair's pose located %.1f ms ahead; a picture's GPU work %.2f ms; captures %llu", on ? "ON" : g_ctl.why, n, n * 1000.0 / (double)(now - g_win.at), g_win.pairs,
                g_win.late, g_win.between, g_win.steps[0], g_win.steps[1], g_win.steps[2], g_win.steps[3], g_win.noCapture, g_win.noPose, g_win.cuts,
                g_win.moveMax * 1000.0, g_win.turnMax * 57.2958, (double)g_lead.load() / 1e6, in.gpuPicture, (unsigned long long)g_caps.load());
        g_win = Win{};
        g_win.at = now;
    }
}

void WarpNoteLead(int64_t latestTime, int64_t shownTime) {
    if (latestTime <= 0 || shownTime <= 0) return;
    g_leadSt.Add(shownTime - latestTime);
    g_lead = g_leadSt.Median(0);
}

void WarpStatus() {
    Log("warp: native_smooth %d, wanted %d, %s (%s), captures %llu (%llu without their pair's cameras), lead %.1f ms, compile %d ready %d", Cfg(),
        WarpWanted() ? 1 : 0, g_on.load() ? "ON" : "off", g_ctl.why, (unsigned long long)g_caps.load(), (unsigned long long)g_capNoRec.load(),
        (double)g_lead.load() / 1e6, g_compile.load(), g_ready ? 1 : 0);
}

}  // namespace gowvr::stereo
