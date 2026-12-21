// GoW 2018 D-329 (v0.3.0) frame/desktopview.cpp for GoWR's D3D12 (desktopview12.h). 2018 drew with its own D3D11
// pipeline state; GoWR records on vr/blit12's ring (its root signature / PSOs, the game's queue), one recording per
// Present, submitted after every headset copy of that Present (queue order: the headset's copies read the back buffer
// before anything here changes it).
#include "desktopview12.h"
#include "d3d12_hooks.h"
#include "rendersize_gowr.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../stereo/hud12.h"
#include "../stereo/headcam_gowr.h"
#include "../stereo/foveated12.h"
#include "../vr/blit12.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gowvr::frame {
namespace {

struct Tex {
    ID3D12Resource* res = nullptr;
    UINT64 w = 0;
    UINT h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
};
Tex g_kept;  // D-329d: the last left (eye 0) picture, with its HUD, before the fit
Tex g_tmp;   // the back buffer's picture, read while it is drawn back fitted
bool g_keepValid = false;
// GoWR owner 2026-11-28 ("can you also make the desktop show like view of both eyes combined, instead of one ... and dont
// forget about the sharp hud in the desktop"): both eyes side by side - each eye's latest picture (its HUD pasted in)
Tex g_eyePic[2];
bool g_eyePicValid[2] = {false, false};
uint64_t g_sbs = 0;
// textures replaced by a new size: released once the GPU cannot use them any more (blit12 keeps 8 recordings in flight)
struct Dead { ID3D12Resource* res; uint64_t at; };
std::vector<Dead> g_dead;
uint64_t g_presents = 0, g_fits = 0, g_kepts = 0, g_replaced = 0;

void Bury(Tex& t) {
    if (t.res) g_dead.push_back({t.res, g_presents});
    t = Tex{};
}
void ReapDead() {
    for (size_t i = 0; i < g_dead.size();) {
        if (g_presents - g_dead[i].at > 16) {
            g_dead[i].res->Release();
            g_dead[i] = g_dead.back();
            g_dead.pop_back();
        } else {
            ++i;
        }
    }
}

bool Ensure(Tex& t, const D3D12_RESOURCE_DESC& bd, const char* what) {
    if (t.res && t.w == bd.Width && t.h == bd.Height && t.fmt == bd.Format) return true;
    Bury(t);
    ID3D12Device* dev = d3d::GameDevice();
    if (!dev) return false;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = bd.Width;
    d.Height = bd.Height;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = bd.Format;
    d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            __uuidof(ID3D12Resource), (void**)&t.res))) {
        t.res = nullptr;
        static int logs = 0;
        if (logs++ < 5) Log("desktopview: %s %llux%u fmt=%d failed - left out (D-329)", what, bd.Width, bd.Height, (int)bd.Format);
        return false;
    }
    t.w = bd.Width;
    t.h = bd.Height;
    t.fmt = bd.Format;
    Log("desktopview: %s %llux%u fmt=%d made (D-329)", what, bd.Width, bd.Height, (int)bd.Format);
    return true;
}

void Barrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    l->ResourceBarrier(1, &x);
}
// dst <- src (src in `srcState`, dst in `dstState`, both back in them after)
void Copy(ID3D12GraphicsCommandList* l, ID3D12Resource* dst, D3D12_RESOURCE_STATES dstState, ID3D12Resource* src,
          D3D12_RESOURCE_STATES srcState) {
    Barrier(l, src, srcState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Barrier(l, dst, dstState, D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyResource(dst, src);
    Barrier(l, dst, D3D12_RESOURCE_STATE_COPY_DEST, dstState);
    Barrier(l, src, D3D12_RESOURCE_STATE_COPY_SOURCE, srcState);
}

// ---- the picture check (owner VR check 2026-11-28: "the desktop window is just pure black"): one row of 256 pixels in
// the middle of the back buffer read back at three points of one Present - 0 as the headset copies left it, 1 after the
// HUD paste, 2 after the side-by-side picture - and their mean level logged 12 Presents later (0 = black). A side-by-side
// picture that comes out black from a picture that was not falls back to the single picture (g_sbsBroken)
constexpr uint32_t kProbePx = 256, kProbeRow = 1024;  // (RGB10A2 / RGBA8: 4 bytes a pixel; 1024 = a 512-aligned slot)
ID3D12Resource* g_probeBuf = nullptr;
uint64_t g_probeAt = 0, g_probeNext = 60;
int g_probeSlots = 0;          // which slots this probe filled (bits)
DXGI_FORMAT g_probeFmt = DXGI_FORMAT_UNKNOWN;
bool g_sbsBroken = false;
uint32_t g_probeRowY = 0;  // the middle row of the view rect (the part the window shows), 0 = the buffer's middle
void ProbeCopy(ID3D12GraphicsCommandList* l, ID3D12Resource* bb, const D3D12_RESOURCE_DESC& bd, int slot,
               D3D12_RESOURCE_STATES state) {
    if (!g_probeBuf) {
        ID3D12Device* dev = d3d::GameDevice();
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = kProbeRow * 3;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (!dev || FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                        __uuidof(ID3D12Resource), (void**)&g_probeBuf))) {
            g_probeBuf = nullptr;
            return;
        }
    }
    if (bd.Width < kProbePx) return;
    Barrier(l, bb, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst{g_probeBuf, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dst.PlacedFootprint.Offset = (UINT64)slot * kProbeRow;
    dst.PlacedFootprint.Footprint = {bd.Format, kProbePx, 1, 1, kProbeRow};
    D3D12_TEXTURE_COPY_LOCATION src{bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    src.SubresourceIndex = 0;
    const UINT x0 = (UINT)(bd.Width / 2 - kProbePx / 2), y = g_probeRowY && g_probeRowY < bd.Height ? g_probeRowY : bd.Height / 2;
    const D3D12_BOX box{x0, y, 0, x0 + kProbePx, y + 1, 1};
    l->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    Barrier(l, bb, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    g_probeSlots |= 1 << slot;
    g_probeFmt = bd.Format;
    g_probeAt = g_presents;
}
float ProbeMean(const uint8_t* p) {
    double s = 0.0;
    for (uint32_t i = 0; i < kProbePx; ++i) {
        const uint32_t v = ((const uint32_t*)p)[i];
        if (g_probeFmt == DXGI_FORMAT_R10G10B10A2_UNORM)
            s += ((v & 0x3ff) + ((v >> 10) & 0x3ff) + ((v >> 20) & 0x3ff)) / (3.0 * 1023.0);
        else
            s += ((v & 0xff) + ((v >> 8) & 0xff) + ((v >> 16) & 0xff)) / (3.0 * 255.0);
    }
    return (float)(s / kProbePx);
}
void ProbeRead() {
    if (!g_probeSlots || !g_probeBuf || g_presents - g_probeAt < 12) return;
    uint8_t* p = nullptr;
    const D3D12_RANGE r{0, kProbeRow * 3};
    if (FAILED(g_probeBuf->Map(0, &r, (void**)&p)) || !p) { g_probeSlots = 0; return; }
    float m[3] = {-1.f, -1.f, -1.f};
    for (int s = 0; s < 3; ++s)
        if (g_probeSlots & (1 << s)) m[s] = ProbeMean(p + (size_t)s * kProbeRow);
    const D3D12_RANGE none{0, 0};
    g_probeBuf->Unmap(0, &none);
    static int logs = 0;
    if (logs++ < 40)
        Log("desktopview: picture check (mean level of a middle row, 0 = black): as the headset copies left it %.3f, after the "
            "HUD paste %.3f, after the side-by-side %.3f", m[0], m[1], m[2]);
    if (m[2] >= 0.f && m[2] < 0.002f && m[0] > 0.01f && !g_sbsBroken) {
        g_sbsBroken = true;
        Log("desktopview: the side-by-side picture came out black - the single picture again (desktop_eyes 1)");
    }
    g_probeSlots = 0;
}

// the part of eye e's picture its own lens shows (each eye is rendered with a symmetric frustum wider than its own -
// headcam_gowr; the crop as xr.cpp CropToFov), cut to fill `aspect` (on-screen width / height) about that part's middle:
// u0, v0, width, height in the picture (v down)
void EyeCrop(int e, float aspect, float out[4]) {
    float u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;
    vr::EyeViews used;
    if (stereo::HeadcamUsed(&used) && used.valid && used.hasOwnFov) {
        const vr::Fov& r = used.fov[e & 1];
        const vr::Fov& o = used.ownFov[e & 1];
        const float rl = tanf(r.left), rr = tanf(r.right), ru = tanf(r.up), rd = tanf(r.down);
        const float w = rr - rl, h = ru - rd;
        auto c01 = [](float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; };
        if (w > 0.f && h > 0.f) {
            u0 = c01((tanf(o.left) - rl) / w);
            u1 = c01((tanf(o.right) - rl) / w);
            v0 = c01((ru - tanf(o.up)) / h);
            v1 = c01((ru - tanf(o.down)) / h);
            if (u1 - u0 < 0.2f || v1 - v0 < 0.2f) { u0 = v0 = 0.f; u1 = v1 = 1.f; }
        }
    }
    // the picture is square in pixels but its frustum is wider than tall (tan 2.30 x 1.60 on PS VR2): the shape on screen is
    // measured in tangent units - a UV width / height ratio of aspect x (tanY / tanX)
    float tx = 1.f, ty = 1.f;
    if (used.valid) { tx = tanf(used.fov[e & 1].right); ty = tanf(used.fov[e & 1].up); }
    const float uvAspect = tx > 0.1f && ty > 0.1f ? aspect * ty / tx : aspect;
    float du = u1 - u0, dv = v1 - v0;
    const float cu = 0.5f * (u0 + u1), cv = 0.5f * (v0 + v1);
    if (du / dv > uvAspect) du = dv * uvAspect;  // wider than the half: the sides cut
    else dv = du / uvAspect;                     // taller: top / bottom cut
    out[0] = cu - 0.5f * du;
    out[1] = cv - 0.5f * dv;
    out[2] = du;
    out[3] = dv;
}

// GoWR owner 2026-11-28 ("i wanted both eyes merged into a one full picture so i can see that nice centered wide fov
// picture"): the eyes' combined field of view, centred straight ahead, cut to fill `aspect` (on-screen width / height).
// From ONE picture: every eye is rendered with the same symmetric frustum covering both eyes' own (headcam_gowr), so one
// eye's picture already holds the whole combined field - no seam where near things (Kratos, the hands) would split, as a
// stitch of the two would (the eyes stand 6 cm apart). `outerR` (< 1 while foveated rendering is on, foveated12): the
// rectangle kept inside the foveation's 4x4 ring (elliptical r = |(tx / ex, ty / ey)| < outerR at its corners) - the
// coarsest shading never on the monitor (owner: "i can see on edge a bit of the foveated rendering")
void MergedCrop(float aspect, float outerR, float out[4]) {
    out[0] = out[1] = 0.f;
    out[2] = out[3] = 1.f;
    vr::EyeViews used;
    if (!stereo::HeadcamUsed(&used) || !used.valid) return;
    const float TX = tanf(used.fov[0].right), TY = tanf(used.fov[0].up);
    if (!(TX > 0.1f) || !(TY > 0.1f)) return;
    float ex = TX, ey = TY;  // the eyes' combined half field of view (tangent)
    if (used.hasOwnFov) {
        ex = ey = 0.f;
        for (int e = 0; e < 2; ++e) {
            const vr::Fov& o = used.ownFov[e];
            ex = fmaxf(ex, fmaxf(-tanf(o.left), tanf(o.right)));
            ey = fmaxf(ey, fmaxf(tanf(o.up), -tanf(o.down)));
        }
        ex = fminf(ex, TX);
        ey = fminf(ey, TY);
    }
    float hx, hy;
    if (outerR > 0.f && outerR < 1.f) {  // the largest rectangle of this shape inside the ellipse r = outerR
        hx = outerR / sqrtf(1.f / (ex * ex) + 1.f / (aspect * aspect * ey * ey));
        hy = hx / aspect;
    } else {  // the whole combined field, cut to the shape
        hx = ex;
        hy = ey;
        if (hx / hy > aspect) hx = hy * aspect;
        else hy = hx / aspect;
    }
    hx = fminf(hx, TX);
    hy = fminf(hy, TY);
    out[0] = 0.5f - 0.5f * hx / TX;
    out[1] = 0.5f - 0.5f * hy / TY;
    out[2] = hx / TX;
    out[3] = hy / TY;
}

}  // namespace

void DesktopViewOnPresent(IDXGISwapChain3* sc, int eye) {
    ++g_presents;
    ReapDead();
    int cw = 0, ch = 0;
    if (!sc || !DesktopWindowClient(&cw, &ch)) {  // the game's own window (VR off, borderless): nothing to do
        g_keepValid = false;
        return;
    }
    ProbeRead();  // (the picture check of 12 Presents ago, if any)
    const bool probe = !g_probeSlots && g_presents >= g_probeNext && vr::blit::Ready();
    if (probe) {  // 0: as the headset copies left it
        g_probeNext = g_presents + 5400;
        ID3D12Resource* pb = nullptr;
        if (SUCCEEDED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&pb)) && pb) {
            if (vr::blit::Begin()) {
                ProbeCopy(vr::blit::List(), pb, pb->GetDesc(), 0, D3D12_RESOURCE_STATE_PRESENT);
                vr::blit::Submit();
            }
            pb->Release();
        }
    }
    // GoWR owner 2026-12-06 ("can you make on desktop window show the sharp hud and bigger scale? like yk the full 16:9
    // scale"): the HUD pasted at the headset's UI scale (0.18 of the square picture, 2018 D-329) came out as a small box in
    // the window's middle - the window shows only the eyes' combined view (~0.8 of the picture across). In the square 3D
    // view the sharp HUD is now drawn LAST over the window's view rect at the flat game's size: the window-shaped middle of
    // the HUD target (the game fits its 16:9 UI canvas to the square's width - hud12 Paste), sampled straight into the
    // window's pixels (sharp: no headset-scale shrink). Side by side
    // (desktop_eyes 3) keeps each eye's HUD in its half; flat screens / no layer: as before. gowrvr.ini desktop_hud_full 0
    // = the headset-scale HUD as before
    static const int eyesMode = config::GetFloat("desktop_one_eye", 1.f) < 0.5f ? 0 : (int)config::GetFloat("desktop_eyes", 2.f);
    static const bool hudFullOn = config::GetFloat("desktop_hud_full", 1.f) > 0.5f;
    bool hudFull = false;
    {
        DXGI_SWAP_CHAIN_DESC1 d1{};
        hudFull = hudFullOn && eyesMode != 3 && eye >= 0 && eye <= 1 && SquareViewNow() && SUCCEEDED(sc->GetDesc1(&d1)) &&
                  d1.Width && d1.Width == d1.Height;
    }
    if (!hudFull) stereo::Hud12DesktopPaste(sc);  // 1. the HUD the headset got as its own layer
    if (probe) {  // 1: after the HUD paste
        ID3D12Resource* pb = nullptr;
        if (SUCCEEDED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&pb)) && pb) {
            if (vr::blit::Begin()) {
                ProbeCopy(vr::blit::List(), pb, pb->GetDesc(), 1, D3D12_RESOURCE_STATE_PRESENT);
                vr::blit::Submit();
            }
            pb->Release();
        }
    }
    static const bool fitOn = config::GetFloat("desktop_fit", 1.f) > 0.5f;
    static const bool cropOn = config::GetFloat("desktop_crop", 1.f) > 0.5f;
    // GoWR owner 2026-11-28: desktop_eyes 2 = the eyes' combined field of view, one centred wide picture (default: "i
    // wanted both eyes merged into a one full picture"), 3 = both eyes side by side, 1 = the left eye steadily (D-329d),
    // 0 = each Present's eye as it comes (the old desktop_one_eye 0, still honoured) - eyesMode, read above
    const bool composite = eyesMode == 2 || eyesMode == 3;
    const bool oneEyeOn = eyesMode == 1;
    ID3D12Resource* bb = nullptr;
    if (FAILED(sc->GetBuffer(sc->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) || !bb) return;
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    if (bd.SampleDesc.Count != 1 || bd.DepthOrArraySize != 1 || !bd.Width || !bd.Height) { bb->Release(); return; }
    // D-329c: crop only the square stereo view; a square picture on a flat-screen frame (the switch) is shown whole
    const bool square = SquareViewNow() && bd.Width == bd.Height;
    // Where the window shows the back buffer (owner VR check 2026-11-28, "the desktop window is just pure black" / "still
    // black" - the back buffer held the night scene with its campfire): D-329 assumed DXGI stretches the whole back buffer
    // onto the client area. A swap chain made with DXGI_SCALING_NONE shows only its top-left client-sized corner - of the
    // 2560 x 2560 eye picture the sky, black at night. The picture is now composed into the part the window shows (the
    // view rect, in back-buffer pixels) with that part's on-screen shape: STRETCH the whole buffer at the window's shape,
    // NONE the top-left client-sized corner (pixels 1:1), ASPECT_RATIO_STRETCH the whole buffer at its own shape
    const uint32_t W = (uint32_t)bd.Width, H = bd.Height;
    DXGI_SWAP_CHAIN_DESC1 sd1{};
    const DXGI_SCALING scaling = SUCCEEDED(sc->GetDesc1(&sd1)) ? sd1.Scaling : DXGI_SCALING_STRETCH;
    NoteBackBufferSize(W, H, scaling == DXGI_SCALING_NONE);  // (the window's size cap, rendersize_gowr)
    float vx = 0.f, vy = 0.f, vw = (float)W, vh = (float)H;
    double va = (double)cw / (double)ch;  // the view rect's on-screen width / height
    if (scaling == DXGI_SCALING_NONE) {
        vw = (float)(cw < (int)W ? cw : (int)W);
        vh = (float)(ch < (int)H ? ch : (int)H);
        va = (double)vw / (double)vh;
    } else if (scaling == DXGI_SCALING_ASPECT_RATIO_STRETCH) {
        va = (double)W / (double)H;
    }
    g_probeRowY = (uint32_t)(vy + vh * 0.5f);
    // the full-size HUD over the view rect, after this Present's picture is in it (the same queue: drawn after it)
    auto hudLast = [&] {
        if (!hudFull) return;
        const float view[5] = {vx, vy, vw, vh, (float)va};
        stereo::Hud12DesktopPaste(sc, view);
    };
    {
        static int lastScaling = -1;
        static float lw = 0.f, lh = 0.f;
        if ((int)scaling != lastScaling || vw != lw || vh != lh) {
            static int logs = 0;
            if (logs++ < 40)
                Log("desktopview: the swap chain shows the back buffer %s - the picture goes into %.0fx%.0f at (%.0f, %.0f) of "
                    "the %ux%u back buffer (window %dx%d)", scaling == DXGI_SCALING_NONE ? "unscaled (DXGI_SCALING_NONE: the "
                    "top-left corner the window's size)" : scaling == DXGI_SCALING_ASPECT_RATIO_STRETCH ? "stretched keeping "
                    "its shape" : "stretched onto the window", vw, vh, vx, vy, W, H, cw, ch);
            lastScaling = (int)scaling;
            lw = vw;
            lh = vh;
        }
    }
    // GoWR owner 2026-11-28: both eyes side by side in the window - this Present's eye picture (its HUD already pasted in
    // by step 1) kept, then the left half of the window = the left eye's, the right half = the right eye's latest picture,
    // each the part its own lens shows, cut to fill the half (no bars). The two halves are not merged into one picture:
    // the eyes stand 6 cm apart, so near things (Kratos, the hands) would split at the seam. Only in the square stereo
    // view with a known eye (mono / flat screens / the flat game: as before); until both eyes are kept: as before
    if (composite && (!square || eye < 0)) g_eyePicValid[0] = g_eyePicValid[1] = false;
    if (composite && !g_sbsBroken && square && eye >= 0 && eye <= 1 && vr::blit::Ready()) {
        if (Ensure(g_eyePic[eye], bd, eye ? "right eye picture" : "left eye picture") && vr::blit::Begin()) {
            ID3D12GraphicsCommandList* l = vr::blit::List();
            const D3D12_RESOURCE_STATES present = D3D12_RESOURCE_STATE_PRESENT;
            Copy(l, g_eyePic[eye].res, D3D12_RESOURCE_STATE_COMMON, bb, present);
            g_eyePicValid[eye] = true;
            const bool both = g_eyePicValid[0] && g_eyePicValid[1] && g_eyePic[0].w == bd.Width && g_eyePic[1].w == bd.Width &&
                              g_eyePic[0].h == bd.Height && g_eyePic[1].h == bd.Height;
            bool drawn = false;
            // merged (2): the left eye's latest picture (steady - the two eyes' pictures alternating would shake by the eyes'
            // 6 cm), the combined field cut to fill the window, kept inside the foveation's coarsest ring
            const bool left = g_eyePicValid[0] && g_eyePic[0].w == bd.Width && g_eyePic[0].h == bd.Height;
            if (eyesMode == 2 && left) {
                Barrier(l, bb, present, D3D12_RESOURCE_STATE_RENDER_TARGET);
                float src[4];
                MergedCrop((float)va, stereo::FovOuterRadius(), src);
                const float dst[4] = {vx, vy, vw, vh};
                drawn = vr::blit::DrawRect(g_eyePic[0].res, bb, bd.Format, W, H, src, dst);
                Barrier(l, bb, D3D12_RESOURCE_STATE_RENDER_TARGET, present);
                if (probe) ProbeCopy(l, bb, bd, 2, present);
                static int logs = 0;
                static float lastU = -1.f;
                if (drawn && fabsf(src[2] - lastU) > 0.01f && logs++ < 40) {
                    lastU = src[2];
                    vr::EyeViews uv;
                    const float TX = stereo::HeadcamUsed(&uv) && uv.valid ? tanf(uv.fov[0].right) : 1.f;
                    const float TY = uv.valid ? tanf(uv.fov[0].up) : 1.f;
                    Log("desktopview: both eyes' combined view, one centred picture %.0f x %.0f deg (u %.2f .. %.2f, v %.2f .. %.2f "
                        "of the left eye's picture; foveation's coarsest ring kept out: r < %.2f) in the %dx%d window, HUD "
                        "included (desktop_eyes 2)", 2.f * atanf(src[2] * TX) * 57.2958f, 2.f * atanf(src[3] * TY) * 57.2958f,
                        src[0], src[0] + src[2], src[1], src[1] + src[3], stereo::FovOuterRadius(), cw, ch);
                }
            }
            if (eyesMode == 3 && both) {
                Barrier(l, bb, present, D3D12_RESOURCE_STATE_RENDER_TARGET);
                const float half = (float)(va * 0.5);  // each half's on-screen width / height
                const float hw = floorf(vw * 0.5f);
                drawn = true;
                for (int e = 0; e < 2; ++e) {
                    float src[4];
                    EyeCrop(e, half, src);
                    const float dst[4] = {vx + (e ? hw : 0.f), vy, e ? vw - hw : hw, vh};
                    drawn = vr::blit::DrawRect(g_eyePic[e].res, bb, bd.Format, W, H, src, dst) && drawn;
                }
                Barrier(l, bb, D3D12_RESOURCE_STATE_RENDER_TARGET, present);
                if (probe) ProbeCopy(l, bb, bd, 2, present);  // 2: the side-by-side picture
            }
            vr::blit::Submit();
            if (drawn) {
                bb->Release();
                hudLast();
                const uint64_t n = ++g_sbs;
                static int lastCw = 0, lastCh = 0;
                if (eyesMode == 3 && (n <= 2 || cw != lastCw || ch != lastCh)) {
                    static int logs = 0;
                    if (logs++ < 60) {
                        float s0[4], s1[4];
                        EyeCrop(0, (float)(va * 0.5), s0);
                        EyeCrop(1, (float)(va * 0.5), s1);
                        Log("desktopview: both eyes side by side in the %dx%d window, each with its HUD (left eye u %.2f .. %.2f, "
                            "right eye u %.2f .. %.2f; desktop_eyes 3)", cw, ch, s0[0], s0[0] + s0[2], s1[0], s1[0] + s1[2]);
                    }
                    lastCw = cw;
                    lastCh = ch;
                }
                return;
            }
        }
    }
    // 2. D-329d / playbook 08.2: one eye - the left kept (after its HUD, before the fit), each right one replaced by it.
    // Forgotten outside the square stereo view, so the first right picture after 3D returns never shows an old left one
    if (!square || eye < 0) g_keepValid = false;
    const bool keep = oneEyeOn && square && eye == 0;
    const bool replace = oneEyeOn && square && eye == 1 && g_keepValid && g_kept.res && g_kept.w == bd.Width &&
                         g_kept.h == bd.Height && g_kept.fmt == bd.Format;
    // 3. the fit into the view rect (above: where the window shows the back buffer, at its on-screen shape)
    const double pa = (double)bd.Width / (double)bd.Height, wa = va;
    const bool fit = fitOn && (scaling == DXGI_SCALING_NONE ? (vw != (float)W || vh != (float)H)
                                                             : fabs(pa / wa - 1.0) >= 0.01);  // (within 1 %: unseen)
    if (!keep && !replace && !fit) { bb->Release(); hudLast(); return; }
    if (!vr::blit::Ready() || !vr::blit::Begin()) { bb->Release(); hudLast(); return; }
    ID3D12GraphicsCommandList* l = vr::blit::List();
    const D3D12_RESOURCE_STATES present = D3D12_RESOURCE_STATE_PRESENT;
    if (keep && Ensure(g_kept, bd, "kept left picture")) {
        Copy(l, g_kept.res, D3D12_RESOURCE_STATE_COMMON, bb, present);
        g_keepValid = true;
        ++g_kepts;
    }
    if (replace) {
        Copy(l, bb, present, g_kept.res, D3D12_RESOURCE_STATE_COMMON);
        ++g_replaced;
    }
    bool fitted = false;
    if (fit && Ensure(g_tmp, bd, "desktop picture copy")) {
        Copy(l, g_tmp.res, D3D12_RESOURCE_STATE_COMMON, bb, present);
        Barrier(l, bb, present, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float view[4] = {vx, vy, vw, vh};
        if (square && cropOn) {
            // crop to fill (D-329c, owner 2018: "16:9 with crop, no black bars"): the middle band of the window's shape,
            // drawn into the view rect - the headset keeps the whole picture; the HUD (ui_scale 0.18 .. 0.22 of the view)
            // stays inside the band
            float rect[4] = {0.f, 0.f, 1.f, 1.f};
            if (wa > pa) { rect[3] = (float)(pa / wa); rect[1] = 0.5f * (1.f - rect[3]); }  // wider window: top / bottom cut
            else { rect[2] = (float)(wa / pa); rect[0] = 0.5f * (1.f - rect[2]); }         // taller: the sides cut
            fitted = vr::blit::DrawRect(g_tmp.res, bb, bd.Format, W, H, rect, view);
        } else {
            // flat screens (menus, videos, loading - their edges hold text): the whole picture, black around it
            float r[4] = {vx, vy, vw, vh};
            if (wa > pa) { r[2] = floorf(vw * (float)(pa / wa) + 0.5f); r[0] = vx + floorf((vw - r[2]) * 0.5f); }
            else { r[3] = floorf(vh * (float)(wa / pa) + 0.5f); r[1] = vy + floorf((vh - r[3]) * 0.5f); }
            fitted = vr::blit::DrawFit(g_tmp.res, bb, bd.Format, W, H, nullptr, r, true);
        }
        Barrier(l, bb, D3D12_RESOURCE_STATE_RENDER_TARGET, present);
    }
    vr::blit::Submit();
    bb->Release();
    hudLast();
    if (fitted) {
        const uint64_t n = ++g_fits;
        static bool lastCrop = false;
        static int lastCw = 0, lastCh = 0;
        const bool c = square && cropOn;
        if (n <= 2 || c != lastCrop || cw != lastCw || ch != lastCh) {
            static int logs = 0;
            if (logs++ < 60)
                Log("desktopview: %llux%u picture %s the %dx%d window (%s) - kept left %llu, right replaced %llu (D-329)",
                    (unsigned long long)bd.Width, bd.Height, c ? "cropped to fill" : "fitted whole into", cw, ch,
                    c ? "the square 3D view" : "a flat screen / not square", (unsigned long long)g_kepts,
                    (unsigned long long)g_replaced);
            lastCrop = c;
            lastCw = cw;
            lastCh = ch;
        }
    }
}

}  // namespace gowvr::frame
