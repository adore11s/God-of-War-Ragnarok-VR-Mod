// Fixed foveated rendering for GoWR (D3D12 variable rate shading, tier 2). GoWR owner 2026-11-28 ("can foveated rendering
// be added to this mod? how does it work with all the headsets and their streaming ... use internet"; then "yes build
// fixed foveated"). No 2018 equivalent (the GoW 2018 mod and the playbook have none). Research (2026-11-28): VRS - the
// GPU shading 2 x 2 / 4 x 4 pixel blocks with one pixel-shader run - is what OpenXR Toolkit's fixed foveated rendering and
// Half-Life: Alyx's desktop foveated rendering (2026-10) use; done inside the game's rendering, before the picture reaches
// SteamVR / Meta Link / Virtual Desktop / Steam Link, so it is the same on every headset and stream (PS VR2, Index,
// Pimax, Quest over Link / cable / Air Link / Virtual Desktop / Steam Link). Needs an RTX 20 / GTX 16, RX 6000, Arc or
// newer (D3D12 VRS tier 2). The streaming runtimes' own foveated encoding is separate (no render cost saved) and untouched.
//
// What is foveated (hud12's command-list hooks call FovWant at every OMSetRenderTargets / BeginRenderPass):
//  - only passes drawing into a target of the SCENE size - learned from the G-buffer-like passes (2+ render targets +
//    depth, at least 30 % of the back buffer each way, the back buffer's shape): with DLSS the render resolution, without
//    it the back buffer's size. Depth-only passes (shadows, depth prepass) carry no pixel shading and are left alone;
//  - never the back-buffer-sized image of the back buffer's format (the upscaled picture the UI is drawn onto - hud12's
//    "full" target, the HUD redirect's own targets) nor the back buffer, nor sRGB 8-bit targets (the headset swapchain
//    images the mod draws), nor any other size (reflections, cube maps, half-resolution effects, shadow maps);
//  - only in the stereo 3D view of VR (not the 2D floating screen of menus / videos / loading - its edges hold text -,
//    not the flat game), and not when the game sets its own shading rate (FovGameUsesVrs: then the mod's steps aside).
// The rate image (one per scene size, R8_UINT, one texel per VRS tile of ShadingRateImageTileSize pixels): each eye is
// rendered with a symmetric frustum wider than its own (headcam_gowr), so a target's centre is straight ahead for both
// eyes, AFR and Mono alike, and one image serves every eye. Per tile, in tangent space of the rendered frustum: outside
// both eyes' own frustums (rendered, never seen in the lenses) the coarsest rate; inside, by the elliptical distance r
// from straight ahead over the eyes' half field of view (1 = the lens edge): r < inner full rate, < outer 2 x 2, beyond
// 4 x 4 (2 x 2 where the GPU has no 4 x 4). gowrvr.ini foveated_rendering (read live): 0 off, 1 wide (0.65 / 0.90,
// default since the owner saw the edges in the first VR check), 2 balanced (0.50 / 0.78), 3 performance (0.38 / 0.62);
// foveated_inner / foveated_outer override the radii.
// The images are made / remade at Present (render thread) and uploaded on the game's queue ahead of its next lists;
// replaced images live on for 16 Presents (lists in flight). Combiners: (passthrough, override) - the image's rate.
#include "foveated12.h"
#include "headcam_gowr.h"
#include "r1gowr.h"
#include "../vr/xr.h"
#include "../frame/d3d12_hooks.h"
#include "../core/config.h"
#include "../core/log.h"
#include <windows.h>
#include <d3d12.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gowvr::stereo {
namespace {

std::atomic<ID3D12Device*> g_dev{nullptr};
std::atomic<int> g_tier{0}, g_tile{0};
std::atomic<bool> g_rates4{false};     // AdditionalShadingRatesSupported (2 x 4, 4 x 2, 4 x 4)
std::atomic<int> g_preset{1};          // gowrvr.ini foveated_rendering (1 wide by default)
std::atomic<bool> g_active{false};     // this frame: foveate the scene passes
std::atomic<bool> g_flatTest{false};   // `foveated flat on`: the flat game too (desk check)
std::atomic<bool> g_gameVrs{false};
std::atomic<uint32_t> g_sceneW{0}, g_sceneH{0};
std::atomic<ULONGLONG> g_sceneSeenAt{0};
std::atomic<uint32_t> g_wantW{0}, g_wantH{0};
std::atomic<uint64_t> g_binds{0}, g_unbinds{0};

struct Img {
    std::atomic<uint32_t> w{0}, h{0};
    std::atomic<ID3D12Resource*> res{nullptr};
    uint64_t key = 0;
};
constexpr int kImgs = 4;
Img g_img[kImgs];

// render thread only
struct Dead { IUnknown* obj; uint64_t at; };
std::vector<Dead> g_dead;
uint64_t g_presents = 0;
ID3D12CommandAllocator* g_alloc = nullptr;
ID3D12GraphicsCommandList* g_list = nullptr;
ID3D12Fence* g_fence = nullptr;
HANDLE g_evt = nullptr;
uint64_t g_fenceV = 0;
bool g_uploadBroken = false;

void Bury(IUnknown* o) { if (o) g_dead.push_back({o, g_presents}); }
void Reap() {
    for (size_t i = 0; i < g_dead.size();) {
        if (g_presents - g_dead[i].at > 16) {
            g_dead[i].obj->Release();
            g_dead[i] = g_dead.back();
            g_dead.pop_back();
        } else {
            ++i;
        }
    }
}

// the geometry the rate image is laid out on: the rendered frustum's tangents and both eyes' own frustums inside it
struct Geo {
    float tx = 1.f, ty = 1.f;  // rendered (symmetric): x in [-tx, tx], y in [-ty, ty]
    bool eyes = false;         // the eyes' own frustums are known
    float l[2] = {}, r[2] = {}, u[2] = {}, d[2] = {};
    float ex = 1.f, ey = 1.f;  // the eyes' half field of view (tangent), the larger side of either eye
};
Geo GeoNow() {
    Geo g;
    vr::EyeViews used;
    if (!HeadcamUsed(&used) || !used.valid) return g;
    Mat4 m;
    float tx = 0.f, ty = 0.f;
    if (HeadcamEye(0, &m, &tx, &ty) && tx > 0.1f && ty > 0.1f) { g.tx = tx; g.ty = ty; }
    else { g.tx = tanf(used.fov[0].right); g.ty = tanf(used.fov[0].up); }
    float ex = 0.f, ey = 0.f;
    for (int e = 0; e < 2; ++e) {
        const vr::Fov& f = used.hasOwnFov ? used.ownFov[e] : used.fov[e];
        g.l[e] = tanf(f.left); g.r[e] = tanf(f.right); g.u[e] = tanf(f.up); g.d[e] = tanf(f.down);
        ex = fmaxf(ex, fmaxf(fabsf(g.l[e]), fabsf(g.r[e])));
        ey = fmaxf(ey, fmaxf(fabsf(g.u[e]), fabsf(g.d[e])));
    }
    if (ex > 0.1f && ey > 0.1f && g.tx > 0.1f && g.ty > 0.1f) { g.eyes = true; g.ex = ex; g.ey = ey; }
    return g;
}
void Radii(int preset, float* inner, float* outer) {
    static const float kIn[4] = {1.f, 0.65f, 0.50f, 0.38f}, kOut[4] = {1.f, 0.90f, 0.78f, 0.62f};
    const int p = preset < 0 ? 0 : preset > 3 ? 3 : preset;
    *inner = config::GetFloat("foveated_inner", kIn[p]);
    *outer = fmaxf(config::GetFloat("foveated_outer", kOut[p]), *inner);
}
uint64_t KeyOf(uint32_t w, uint32_t h, int preset, const Geo& g) {
    float in = 0.f, out = 0.f;
    Radii(preset, &in, &out);
    auto q = [](float v) { return (uint64_t)(int64_t)lroundf(v * 1000.f) & 0xffffull; };
    uint64_t k = (uint64_t)w * 0x9E3779B97F4A7C15ull ^ ((uint64_t)h << 20) ^ ((uint64_t)preset << 40) ^ q(in) << 8 ^
                 q(out) << 24 ^ q(g.tx) << 36 ^ q(g.ty) << 44;
    for (int e = 0; e < 2; ++e) k = k * 31 + (q(g.l[e]) ^ q(g.r[e]) << 16 ^ q(g.u[e]) << 32 ^ q(g.d[e]) << 48);
    return k;
}

bool UploadObjects(ID3D12Device* dev) {
    if (g_list) return true;
    if (g_uploadBroken) return false;
    bool ok = SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                    (void**)&g_alloc)) &&
              SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc, nullptr,
                                               __uuidof(ID3D12GraphicsCommandList), (void**)&g_list)) &&
              SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence));
    if (ok) {
        g_list->Close();
        g_evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    } else {
        g_uploadBroken = true;
        Log("foveated: the upload objects could not be made - foveated rendering off");
    }
    return ok;
}

// the rate image for a w x h target, uploaded on the game's queue (render thread); nullptr when it failed
ID3D12Resource* Build(uint32_t w, uint32_t h, int preset, const Geo& g, int* coarse, int* mid, int* full) {
    ID3D12Device* dev = g_dev.load();
    ID3D12CommandQueue* q = d3d::GameQueue();
    const int T = g_tile.load();
    if (!dev || !q || T <= 0 || !UploadObjects(dev)) return nullptr;
    const uint32_t iw = (w + T - 1) / T, ih = (h + T - 1) / T;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = iw;
    d.Height = ih;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R8_UINT;
    d.SampleDesc.Count = 1;
    ID3D12Resource* img = nullptr;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                            __uuidof(ID3D12Resource), (void**)&img)))
        return nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 total = 0;
    dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES up{D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buf = nullptr;
    uint8_t* p = nullptr;
    if (FAILED(dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                            __uuidof(ID3D12Resource), (void**)&buf)) ||
        FAILED(buf->Map(0, nullptr, (void**)&p)) || !p) {
        if (buf) buf->Release();
        img->Release();
        return nullptr;
    }
    // the rates
    float in = 0.f, out = 0.f;
    Radii(preset, &in, &out);
    const uint8_t r1 = (uint8_t)D3D12_SHADING_RATE_1X1, r2 = (uint8_t)D3D12_SHADING_RATE_2X2,
                  r4 = g_rates4.load() ? (uint8_t)D3D12_SHADING_RATE_4X4 : (uint8_t)D3D12_SHADING_RATE_2X2;
    *coarse = *mid = *full = 0;
    for (uint32_t y = 0; y < ih; ++y) {
        uint8_t* row = p + fp.Offset + (size_t)y * fp.Footprint.RowPitch;
        const float vy = ((float)y + 0.5f) * (float)T / (float)h;  // 0 top .. 1 bottom
        const float ty = (1.f - 2.f * fminf(vy, 1.f)) * g.ty;
        for (uint32_t x = 0; x < iw; ++x) {
            const float ux = ((float)x + 0.5f) * (float)T / (float)w;
            const float tx = (2.f * fminf(ux, 1.f) - 1.f) * g.tx;
            bool seen = true;
            if (g.eyes) {
                seen = false;
                for (int e = 0; e < 2 && !seen; ++e) seen = tx >= g.l[e] && tx <= g.r[e] && ty >= g.d[e] && ty <= g.u[e];
            }
            const float rx = tx / g.ex, ry = ty / g.ey, rr = sqrtf(rx * rx + ry * ry);
            uint8_t v = r1;
            if (!seen || rr >= out) v = r4;
            else if (rr >= in) v = r2;
            row[x] = v;
            if (v == r1) ++*full; else if (v == r2) ++*mid; else ++*coarse;
        }
    }
    buf->Unmap(0, nullptr);
    // upload on the game's queue (ahead of the lists recorded from now on - queue order)
    if (g_fenceV && g_fence->GetCompletedValue() < g_fenceV) {
        g_fence->SetEventOnCompletion(g_fenceV, g_evt);
        WaitForSingleObject(g_evt, 200);
    }
    bool ok = SUCCEEDED(g_alloc->Reset()) && SUCCEEDED(g_list->Reset(g_alloc, nullptr));
    if (ok) {
        D3D12_TEXTURE_COPY_LOCATION dst{img, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        dst.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION src{buf, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        src.PlacedFootprint = fp;
        g_list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {img, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE};
        g_list->ResourceBarrier(1, &b);
        ok = SUCCEEDED(g_list->Close());
    }
    if (!ok) {
        buf->Release();
        img->Release();
        return nullptr;
    }
    ID3D12CommandList* lists[] = {g_list};
    q->ExecuteCommandLists(1, lists);
    q->Signal(g_fence, ++g_fenceV);
    Bury(buf);  // (the copy's source, released once the queue is long past it)
    return img;
}

bool Srgb8(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}
// first VR check 2026-11-28 (owner headset, hudprobe): the scene passes at 1280 x 1280 (back buffer 2560, DLSS) are
// RGBA8 + depth (the G-buffer), RGBA16F (+ depth) and RGB10A2 - and an R16G16_FLOAT + depth pass: the motion vectors
// DLSS reprojects with. Coarse motion vectors at the edges would smear DLSS there; that pass is cheap - kept at full rate
bool MotionVectors(DXGI_FORMAT f) { return f == DXGI_FORMAT_R16G16_FLOAT; }

}  // namespace

// GoWR owner 2026-11-28 ("remove fixed rendering"): off - no longer in the shipped gowrvr.ini / guide; a hidden
// gowrvr.ini foveated_rendering 1..3 still turns it on
void FovOnDevice(ID3D12Device* dev) {
    if (!dev || g_dev.load()) return;
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 o6{};
    if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o6, sizeof(o6)))) {
        g_tier = (int)o6.VariableShadingRateTier;
        g_tile = (int)o6.ShadingRateImageTileSize;
        g_rates4 = o6.AdditionalShadingRatesSupported != FALSE;
    }
    g_preset = (int)config::GetFloat("foveated_rendering", 0.f);
    g_dev = dev;
    Log("foveated: GPU variable rate shading tier %d, tile %d px, 4x4 rates %s -> fixed foveated rendering %s "
        "(gowrvr.ini foveated_rendering %d: 0 off, 1 wide, 2 balanced, 3 performance)", g_tier.load(), g_tile.load(),
        g_rates4.load() ? "yes" : "no", g_tier.load() >= 2 && g_tile.load() > 0 ? "available" : "NOT available on this GPU",
        g_preset.load());
}

ID3D12Resource* FovWant(uint32_t nRt, uint64_t w, uint32_t h, DXGI_FORMAT fmt, bool hasDsv, bool bbTarget, uint32_t bbW,
                        uint32_t bbH) {
    if (!g_active.load(std::memory_order_relaxed) || !nRt || bbTarget || !w || !h || w > 16384) return nullptr;
    // the scene size: a G-buffer-like pass (2+ targets + depth, >= 30 % of the back buffer each way - DLSS Ultra
    // Performance renders at a third -, its shape). The largest such size wins; it is forgotten after 2 s unseen
    // (FovOnPresent), so a resolution change is followed and a smaller pass of that kind never makes it flip
    if (nRt >= 2 && hasDsv && bbW && bbH && w * 10 >= (uint64_t)bbW * 3 && (uint64_t)h * 10 >= (uint64_t)bbH * 3) {
        const double a = (double)w / (double)h, b = (double)bbW / (double)bbH;
        const uint32_t cw = g_sceneW.load(std::memory_order_relaxed), ch = g_sceneH.load(std::memory_order_relaxed);
        if (fabs(a / b - 1.0) < 0.02) {
            if (cw == (uint32_t)w && ch == h) {
                const ULONGLONG t = GetTickCount64();
                if (t - g_sceneSeenAt.load(std::memory_order_relaxed) > 100) g_sceneSeenAt.store(t, std::memory_order_relaxed);
            } else if ((uint32_t)w > cw) {
                g_sceneW = (uint32_t)w;
                g_sceneH = h;
                g_sceneSeenAt = GetTickCount64();
            }
        }
    }
    if ((uint32_t)w != g_sceneW.load(std::memory_order_relaxed) || h != g_sceneH.load(std::memory_order_relaxed)) return nullptr;
    if (Srgb8(fmt) || MotionVectors(fmt)) return nullptr;
    for (Img& i : g_img)
        if (i.w.load(std::memory_order_relaxed) == (uint32_t)w && i.h.load(std::memory_order_relaxed) == h)
            if (ID3D12Resource* r = i.res.load(std::memory_order_acquire)) return r;
    g_wantW = (uint32_t)w;
    g_wantH = h;
    return nullptr;
}

void FovCounted(bool bound) { (bound ? g_binds : g_unbinds).fetch_add(1, std::memory_order_relaxed); }

void FovGameUsesVrs(const char* what) {
    if (g_gameVrs.exchange(true)) return;
    Log("foveated: the game itself called %s - the mod's foveated rendering steps aside (its own shading rates win)", what);
}

void FovOnPresent() {
    ++g_presents;
    Reap();
    static ULONGLONG readAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (!readAt || now - readAt > 1000) {
        readAt = now;
        const int p = (int)config::GetFloat("foveated_rendering", 0.f);
        const int c = p < 0 ? 0 : p > 3 ? 3 : p;
        if (c != g_preset.exchange(c)) {
            static const char* kName[4] = {"off", "wide", "balanced", "performance"};
            Log("foveated: foveated_rendering %d (%s)", c, kName[c]);
        }
    }
    const int preset = g_preset.load();
    const bool supported = g_dev.load() && g_tier.load() >= 2 && g_tile.load() > 0 && !g_gameVrs.load();
    const bool scene = g_flatTest.load() || (vr::XrRunning() && !R1Flat2DNow());
    const bool active = supported && preset > 0 && scene;
    if (active != g_active.load()) {
        static int logs = 0;
        if (logs++ < 60)
            Log("foveated: %s (%s)", active ? "ON - the scene passes shaded coarser toward the edges" : "off",
                !supported ? "not supported / the game's own shading rates" : preset <= 0 ? "foveated_rendering 0"
                : !scene ? "not the 3D view in VR (2D screen / flat game)" : g_flatTest.load() ? "the flat test" : "VR 3D view");
        g_active = active;
    }
    if (g_sceneW.load() && now - g_sceneSeenAt.load() > 2000) {  // not seen for 2 s: the next G-buffer-like pass sets it
        g_sceneW = 0;
        g_sceneH = 0;
    }
    {   // the scene size, once per change
        static uint32_t lw = 0, lh = 0;
        const uint32_t sw = g_sceneW.load(), sh = g_sceneH.load();
        if (sw && (sw != lw || sh != lh)) {
            lw = sw;
            lh = sh;
            Log("foveated: scene size %ux%u (a 2+ target pass with depth; the back buffer %s)", sw, sh,
                vr::XrRunning() ? "is the eye picture" : "is the window");
        }
    }
    if (!active) return;
    // the image for the scene size (and any size a recording asked for): made, or remade for new settings / frustums
    const Geo g = GeoNow();
    uint32_t sizes[2][2] = {{g_sceneW.load(), g_sceneH.load()}, {g_wantW.load(), g_wantH.load()}};
    for (auto& s : sizes) {
        const uint32_t w = s[0], h = s[1];
        if (!w || !h) continue;
        const uint64_t key = KeyOf(w, h, preset, g);
        Img* slot = nullptr;
        for (Img& i : g_img)
            if (i.w.load() == w && i.h.load() == h) { slot = &i; break; }
        if (slot && slot->key == key && slot->res.load()) continue;
        if (!slot) {  // a free slot, else the oldest (first) one
            for (Img& i : g_img)
                if (!i.w.load()) { slot = &i; break; }
            if (!slot) slot = &g_img[0];
        }
        int coarse = 0, mid = 0, full = 0;
        ID3D12Resource* img = Build(w, h, preset, g, &coarse, &mid, &full);
        if (!img) {
            static int fails = 0;
            if (fails++ < 5) Log("foveated: the %ux%u rate image could not be made", w, h);
            continue;
        }
        ID3D12Resource* old = slot->res.exchange(nullptr);
        slot->w = w;
        slot->h = h;
        slot->key = key;
        slot->res.store(img, std::memory_order_release);
        Bury(old);
        float in = 0.f, out = 0.f;
        Radii(preset, &in, &out);
        const int n = coarse + mid + full;
        static int logs = 0;
        if (logs++ < 40)
            Log("foveated: rate image for %ux%u (%d px tiles): full rate %.0f %%, 2x2 %.0f %%, %s %.0f %% (inner %.2f, outer %.2f; "
                "rendered tan %.2f x %.2f, the eyes' %s %.2f x %.2f)", w, h, g_tile.load(), 100.f * full / fmaxf(1.f, (float)n),
                100.f * mid / fmaxf(1.f, (float)n), g_rates4.load() ? "4x4" : "2x2", 100.f * coarse / fmaxf(1.f, (float)n),
                in, out, g.tx, g.ty, g.eyes ? "own" : "(unknown, all seen)", g.ex, g.ey);
    }
    g_wantW = 0;
    g_wantH = 0;
    {   // every 30 s: how many scene passes got the image
        static ULONGLONG at = 0;
        if (!at) at = now;
        if (now - at > 30000) {
            at = now;
            Log("foveated: last 30 s - %llu passes foveated, %llu back to the full rate (scene %ux%u, preset %d)",
                (unsigned long long)g_binds.exchange(0), (unsigned long long)g_unbinds.exchange(0), g_sceneW.load(),
                g_sceneH.load(), preset);
        }
    }
}

void FovCommand(const char* arg) {
    if (!arg) arg = "";
    if (!strncmp(arg, "flat", 4)) {
        g_flatTest = strstr(arg, "off") == nullptr;
        Log("foveated: flat test %s", g_flatTest.load() ? "ON (the flat game foveated - desk check)" : "off");
    } else if (arg[0] >= '0' && arg[0] <= '3') {
        config::SetFloat("foveated_rendering", (float)(arg[0] - '0'));
        Log("foveated: foveated_rendering set to %c (saved)", arg[0]);
    } else {
        Log("foveated: status - tier %d, tile %d, 4x4 %d, preset %d, active %d, flat test %d, game VRS %d, scene %ux%u, "
            "binds %llu, unbinds %llu", g_tier.load(), g_tile.load(), (int)g_rates4.load(), g_preset.load(),
            (int)g_active.load(), (int)g_flatTest.load(), (int)g_gameVrs.load(), g_sceneW.load(), g_sceneH.load(),
            (unsigned long long)g_binds.load(), (unsigned long long)g_unbinds.load());
    }
}

float FovPreset() { return g_active.load() ? (float)g_preset.load() : 0.f; }

float FovOuterRadius() {
    if (!g_active.load()) return 1.f;
    float in = 0.f, out = 0.f;
    Radii(g_preset.load(), &in, &out);
    return out;
}

}  // namespace gowvr::stereo
