// D3D12 blit for the OpenXR swapchains (see blit12.h). GoWR.exe renders through NVIDIA Streamline: the device and the
// queue are the interposer's wrappers, which forward every call; our objects are created on that device.
#include "blit12.h"
#include "../stereo/warpshader.h"
#include "../core/log.h"
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <cstring>
#include <vector>

namespace gowvr::vr::blit {
namespace {

constexpr int kContexts = 8;      // recordings in flight (3 swap-chain buffers + 1; GoW 2018 D-329: x2 - the desktop
                                  // window's own recording per Present, so Begin never waits on the last frame's GPU work)
constexpr UINT kSrvSlots = 64;    // shader-visible ring: <= a few per frame, kContexts frames in flight
constexpr UINT kRtvSlots = 64;

const char kShader[] = R"(
Texture2D src : register(t0);
SamplerState smp : register(s0);
cbuffer C : register(b0) { uint linearize; uint dither; float4 srcRect; float4 outTan; float4 srcTan; float4 rot0; float4 rot1;
                           float4 rot2; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 lin(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float4 ps(V i) : SV_Target {
    float3 c = saturate(src.Sample(smp, srcRect.xy + i.uv * srcRect.zw).rgb);
    if (dither) {  // interleaved gradient noise, fixed in time: +-0.5 of an 8-bit step before the sRGB encode
        const float n = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))));
        c = saturate(c + (n - 0.5) / 255.0);
    }
    return float4(linearize ? lin(c) : c, 1);
}
// GoW 2018 D-310: AFR's eye not rendered this frame, turned to this frame's head orientation (rotation-only timewarp). Output
// pixel -> its direction in the eye now (outTan: tan l r u d) -> the same direction in the eye as it was rendered (rot rows)
// -> that picture's uv (srcTan)
float4 ps_reproj(V i) : SV_Target {
    const float3 d = float3(lerp(outTan.x, outTan.y, i.uv.x), lerp(outTan.z, outTan.w, i.uv.y), -1.0);
    const float3 o = float3(dot(rot0.xyz, d), dot(rot1.xyz, d), dot(rot2.xyz, d));
    const float2 t = o.xy / max(-o.z, 1e-4);
    const float2 uv = float2((t.x - srcTan.x) / (srcTan.y - srcTan.x), (srcTan.z - t.y) / (srcTan.z - srcTan.w));
    float3 c = saturate(src.Sample(smp, uv).rgb);
    if (dither) {
        const float n = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))));
        c = saturate(c + (n - 0.5) / 255.0);
    }
    return float4(linearize ? lin(c) : c, 1);
}
)";
// GoW 2018 D-267: the low-health vignette - by the angle off the eye's own axis (its fov tangents), so it is round in the
// view whatever the image's shape, and the same in first and third person; premultiplied "over" the eye image
const char kVigShader[] = R"(
cbuffer Vig : register(b0) { float4 vigFov; float4 vigPar; };  // tan left right up down | strength, inner, outer (rad), red
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float3 lin(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float4 ps_vig(V i) : SV_Target {
    float tx = lerp(vigFov.x, vigFov.y, i.uv.x), ty = lerp(vigFov.z, vigFov.w, i.uv.y);
    float ang = atan(sqrt(tx * tx + ty * ty));
    float a = vigPar.x * smoothstep(vigPar.y, vigPar.z, ang);
    return float4(lin(float3(vigPar.w, 0.01, 0.01)) * a, a);
}
)";

struct Ctx {
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    UINT64 fence = 0;
    ID3D12Resource* upload = nullptr;  // the panel upload of this recording (kept until its fence)
    UINT64 uploadSize = 0;
};

ID3D12Device* g_dev = nullptr;
ID3D12CommandQueue* g_queue = nullptr;
ID3D12RootSignature* g_rs = nullptr;
ID3DBlob* g_vs = nullptr;
ID3DBlob* g_ps = nullptr;
ID3DBlob* g_psVig = nullptr;  // D-267 (null: no vignette)
ID3DBlob* g_psReproj = nullptr;  // GoW 2018 D-310 (null: AFR's stale eye goes out as before)
struct Pso { DXGI_FORMAT fmt; ID3D12PipelineState* pso; };
std::vector<Pso> g_psos, g_vigPsos, g_reprojPsos;
// the native space warp (2026-11-30 23:00): its own root signature (two textures, 60 values) and pipelines
ID3D12RootSignature* g_rsWarp = nullptr;
ID3DBlob *g_vsWarp = nullptr, *g_psWarp = nullptr;
std::vector<Pso> g_warpPsos;
ID3D12DescriptorHeap* g_srvHeap = nullptr;
ID3D12DescriptorHeap* g_rtvHeap = nullptr;
UINT g_srvInc = 0, g_rtvInc = 0, g_srvNext = 0, g_rtvNext = 0;
ID3D12Fence* g_fence = nullptr;
HANDLE g_event = nullptr;
UINT64 g_fenceNext = 0;
Ctx g_ctx[kContexts];
int g_cur = -1;
bool g_recording = false;
bool g_ready = false;
std::vector<ID3D12Resource*> g_sources;  // transitioned to PIXEL_SHADER_RESOURCE in this recording

ID3D12PipelineState* PsoFor(DXGI_FORMAT fmt, bool vig = false, bool reproj = false) {
    std::vector<Pso>& list = vig ? g_vigPsos : reproj ? g_reprojPsos : g_psos;
    for (auto& p : list)
        if (p.fmt == fmt) return p.pso;
    if (vig && !g_psVig) return nullptr;
    if (reproj && !g_psReproj) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = g_rs;
    d.VS = {g_vs->GetBufferPointer(), g_vs->GetBufferSize()};
    d.PS = vig      ? D3D12_SHADER_BYTECODE{g_psVig->GetBufferPointer(), g_psVig->GetBufferSize()}
           : reproj ? D3D12_SHADER_BYTECODE{g_psReproj->GetBufferPointer(), g_psReproj->GetBufferSize()}
                    : D3D12_SHADER_BYTECODE{g_ps->GetBufferPointer(), g_ps->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (vig) {  // premultiplied "over"; the image's alpha kept
        auto& t = d.BlendState.RenderTarget[0];
        t.BlendEnable = TRUE;
        t.SrcBlend = D3D12_BLEND_ONE;
        t.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        t.BlendOp = D3D12_BLEND_OP_ADD;
        t.SrcBlendAlpha = D3D12_BLEND_ZERO;
        t.DestBlendAlpha = D3D12_BLEND_ONE;
        t.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        t.LogicOp = D3D12_LOGIC_OP_NOOP;
    }
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.DepthStencilState.DepthEnable = FALSE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = fmt;
    d.SampleDesc.Count = 1;
    ID3D12PipelineState* pso = nullptr;
    HRESULT hr = g_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&pso);
    Log("blit12: %sPSO for format %d hr=0x%08lx", vig ? "low-health vignette " : reproj ? "AFR reprojection " : "", (int)fmt, hr);
    if (FAILED(hr)) return nullptr;
    list.push_back({fmt, pso});
    return pso;
}

ID3D12PipelineState* WarpPsoFor(DXGI_FORMAT fmt) {
    for (auto& p : g_warpPsos)
        if (p.fmt == fmt) return p.pso;
    if (!g_rsWarp || !g_vsWarp || !g_psWarp) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = g_rsWarp;
    d.VS = {g_vsWarp->GetBufferPointer(), g_vsWarp->GetBufferSize()};
    d.PS = {g_psWarp->GetBufferPointer(), g_psWarp->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = fmt;
    d.SampleDesc.Count = 1;
    ID3D12PipelineState* pso = nullptr;
    const HRESULT hr = g_dev->CreateGraphicsPipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&pso);
    Log("blit12: native space warp PSO for format %d hr=0x%08lx", (int)fmt, hr);
    if (FAILED(hr)) return nullptr;
    g_warpPsos.push_back({fmt, pso});
    return pso;
}

}  // namespace

bool Init(ID3D12Device* dev, ID3D12CommandQueue* queue) {
    if (g_ready) return true;
    g_dev = dev;
    g_queue = queue;
    HMODULE c = LoadLibraryW(L"d3dcompiler_47.dll");
    using PFN_Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
                                         ID3DBlob**, ID3DBlob**);
    auto compile = c ? (PFN_Compile)GetProcAddress(c, "D3DCompile") : nullptr;
    // d3d12.dll is loaded by the game (through the interposer); the serializer is taken from it, not imported
    using PFN_Serialize = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                           ID3DBlob**);
    HMODULE d12 = GetModuleHandleW(L"d3d12.dll");
    auto serialize = d12 ? (PFN_Serialize)GetProcAddress(d12, "D3D12SerializeRootSignature") : nullptr;
    if (!compile || !serialize) {
        Log("blit12: d3dcompiler_47 (%p) / D3D12SerializeRootSignature (%p) unavailable", (void*)compile, (void*)serialize);
        return false;
    }
    ID3DBlob* err = nullptr;
    if (FAILED(compile(kShader, sizeof(kShader) - 1, "blit12", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &g_vs, &err)) ||
        FAILED(compile(kShader, sizeof(kShader) - 1, "blit12", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &g_ps, &err))) {
        Log("blit12: shader compile failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    if (FAILED(compile(kVigShader, sizeof(kVigShader) - 1, "blit12vig", nullptr, nullptr, "ps_vig", "ps_5_0", 0, 0, &g_psVig,
                       &err))) {
        g_psVig = nullptr;
        Log("blit12: low-health vignette shader unavailable (D-267): %s", err ? (const char*)err->GetBufferPointer() : "?");
    }
    if (FAILED(compile(kShader, sizeof(kShader) - 1, "blit12", nullptr, nullptr, "ps_reproj", "ps_5_0", 0, 0, &g_psReproj, &err))) {
        g_psReproj = nullptr;
        Log("blit12: AFR reprojection shader unavailable (D-310): %s", err ? (const char*)err->GetBufferPointer() : "?");
    }
    // root signature: t0 table, b0 = one root constant (linearize), s0 static linear clamp
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 28};  // linearize, dither, (pad x2), srcRect; D-310: outTan, srcTan, rot0..2
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rsd{2, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ID3DBlob* rsb = nullptr;
    HRESULT hr = serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err);
    if (FAILED(hr)) {
        Log("blit12: root signature serialize failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    hr = dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), __uuidof(ID3D12RootSignature),
                                  (void**)&g_rs);
    rsb->Release();
    if (FAILED(hr)) { Log("blit12: CreateRootSignature 0x%08lx", hr); return false; }
    {   // the native space warp: t0 the picture, t1 its capture, 60 root values, the linear sampler. Not there = without it
        const char* src = stereo::warp::WarpShader();
        D3D12_DESCRIPTOR_RANGE wr{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
        D3D12_ROOT_PARAMETER wp[2]{};
        wp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        wp[0].DescriptorTable = {1, &wr};
        wp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        wp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        wp[1].Constants = {0, 0, sizeof(stereo::warp::WarpConsts) / 4};
        wp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC wd{2, wp, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ID3DBlob* wb = nullptr;
        if (FAILED(compile(src, strlen(src), "warp", nullptr, nullptr, "vs_warp", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &g_vsWarp, &err)) ||
            FAILED(compile(src, strlen(src), "warp", nullptr, nullptr, "ps_warp", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &g_psWarp, &err)) ||
            FAILED(serialize(&wd, D3D_ROOT_SIGNATURE_VERSION_1, &wb, &err)) ||
            FAILED(dev->CreateRootSignature(0, wb->GetBufferPointer(), wb->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)&g_rsWarp))) {
            g_psWarp = nullptr;
            Log("blit12: the native space warp is not available: %s", err ? (const char*)err->GetBufferPointer() : "?");
        }
        if (wb) wb->Release();
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvSlots,
                                  D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    hr = dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_srvHeap);
    if (FAILED(hr)) { Log("blit12: SRV heap 0x%08lx", hr); return false; }
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvSlots, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    hr = dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&g_rtvHeap);
    if (FAILED(hr)) { Log("blit12: RTV heap 0x%08lx", hr); return false; }
    g_srvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence);
    if (FAILED(hr)) { Log("blit12: fence 0x%08lx", hr); return false; }
    g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    for (auto& cx : g_ctx) {
        hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                         (void**)&cx.alloc);
        if (SUCCEEDED(hr))
            hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cx.alloc, nullptr,
                                        __uuidof(ID3D12GraphicsCommandList), (void**)&cx.list);
        if (FAILED(hr)) { Log("blit12: command list 0x%08lx", hr); return false; }
        cx.list->Close();
    }
    g_ready = true;
    Log("blit12: ready (device %p queue %p)", (void*)dev, (void*)queue);
    return true;
}

bool Ready() { return g_ready; }

// the eye images' pipelines built ahead (a first build in play stalled a frame for 643 ms - xr CreateSession)
void Prewarm(DXGI_FORMAT fmt) {
    if (!g_ready || fmt == DXGI_FORMAT_UNKNOWN) return;
    PsoFor(fmt);
    PsoFor(fmt, true);
    PsoFor(fmt, false, true);  // D-310
    WarpPsoFor(fmt);
}

bool Begin() {
    if (!g_ready || g_recording) return false;
    g_cur = (g_cur + 1) % kContexts;
    Ctx& cx = g_ctx[g_cur];
    if (cx.fence && g_fence->GetCompletedValue() < cx.fence) {
        g_fence->SetEventOnCompletion(cx.fence, g_event);
        if (WaitForSingleObject(g_event, 500) != WAIT_OBJECT_0) {
            static int logs = 0;
            if (logs++ < 10) Log("blit12: GPU still busy with recording %d after 500 ms - frame skipped", g_cur);
            return false;
        }
    }
    if (FAILED(cx.alloc->Reset()) || FAILED(cx.list->Reset(cx.alloc, nullptr))) return false;
    ID3D12DescriptorHeap* heaps[] = {g_srvHeap};
    cx.list->SetDescriptorHeaps(1, heaps);
    cx.list->SetGraphicsRootSignature(g_rs);
    cx.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_sources.clear();
    g_recording = true;
    return true;
}

namespace {
const float* g_reprojConst = nullptr;  // D-310: the 20 constants of the next DrawImpl (null = the plain blit)
const float* g_viewport = nullptr;     // DrawRect: the next Draw's viewport (x, y, w, h pixels; null = the whole target)
}
bool Draw(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, bool linearize,
          bool dither, const float* srcRect) {
    if (!g_recording || !src || !dst) return false;
    const float* rc = g_reprojConst;
    g_reprojConst = nullptr;
    ID3D12PipelineState* pso = rc ? PsoFor(rtvFormat, false, true) : PsoFor(rtvFormat);
    if (!pso) return false;
    ID3D12GraphicsCommandList* l = g_ctx[g_cur].list;
    bool seen = false;
    for (auto* s : g_sources) seen |= s == src;
    if (!seen) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        l->ResourceBarrier(1, &b);
        g_sources.push_back(src);
    }
    const D3D12_RESOURCE_DESC sd = src->GetDesc();
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = sd.Format;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    const UINT si = g_srvNext++ % kSrvSlots;
    D3D12_CPU_DESCRIPTOR_HANDLE scpu = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    scpu.ptr += (SIZE_T)si * g_srvInc;
    D3D12_GPU_DESCRIPTOR_HANDLE sgpu = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
    sgpu.ptr += (UINT64)si * g_srvInc;
    g_dev->CreateShaderResourceView(src, &sv, scpu);
    D3D12_RENDER_TARGET_VIEW_DESC rv{};
    rv.Format = rtvFormat;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_CPU_DESCRIPTOR_HANDLE rcpu = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rcpu.ptr += (SIZE_T)(g_rtvNext++ % kRtvSlots) * g_rtvInc;
    g_dev->CreateRenderTargetView(dst, &rv, rcpu);
    l->SetPipelineState(pso);
    l->SetGraphicsRootDescriptorTable(0, sgpu);
    l->SetGraphicsRoot32BitConstant(1, linearize ? 1u : 0u, 0);
    l->SetGraphicsRoot32BitConstant(1, dither ? 1u : 0u, 1);
    const float full[4] = {0.f, 0.f, 1.f, 1.f};
    l->SetGraphicsRoot32BitConstants(1, 4, srcRect ? srcRect : full, 4);  // (HLSL packs the float4 at offset 16)
    if (rc) l->SetGraphicsRoot32BitConstants(1, 20, rc, 8);  // D-310: outTan, srcTan, rot0..2
    const float* vr4 = g_viewport;
    g_viewport = nullptr;
    D3D12_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    if (vr4) vp = {vr4[0], vr4[1], vr4[2], vr4[3], 0, 1};
    D3D12_RECT sc{0, 0, (LONG)w, (LONG)h};
    l->RSSetViewports(1, &vp);
    l->RSSetScissorRects(1, &sc);
    l->OMSetRenderTargets(1, &rcpu, FALSE, nullptr);
    l->DrawInstanced(3, 1, 0, 0);
    return true;
}

bool DrawRect(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, const float* srcRect,
              const float dstRect[4]) {
    g_viewport = dstRect;
    const bool ok = Draw(src, dst, rtvFormat, w, h, false, false, srcRect);
    g_viewport = nullptr;
    return ok;
}

// GoW 2018 D-329 (desktopview12): `src` (COMMON) drawn into the rectangle dstRect (x, y, w, h pixels; may reach past
// the target - the scissor is the whole target) of `dst` (RENDER_TARGET), the rest cleared black first when `clearBlack`
bool DrawFit(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, const float* srcRect,
             const float dstRect[4], bool clearBlack) {
    if (!Draw(src, dst, rtvFormat, w, h, false, false, srcRect)) return false;  // (sets everything; drawn again below)
    ID3D12GraphicsCommandList* l = g_ctx[g_cur].list;
    D3D12_CPU_DESCRIPTOR_HANDLE rcpu = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rcpu.ptr += (SIZE_T)((g_rtvNext - 1) % kRtvSlots) * g_rtvInc;  // (the view Draw just made)
    if (clearBlack) {
        const float black[4] = {0.f, 0.f, 0.f, 1.f};
        l->ClearRenderTargetView(rcpu, black, 0, nullptr);
    }
    D3D12_VIEWPORT vp{dstRect[0], dstRect[1], dstRect[2], dstRect[3], 0, 1};
    l->RSSetViewports(1, &vp);
    l->DrawInstanced(3, 1, 0, 0);
    return true;
}

bool DrawReproject(ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, bool linearize,
                   bool dither, const float outTan[4], const float srcTan[4], const float rot[9]) {
    if (!g_psReproj) return false;
    float c[20] = {outTan[0], outTan[1], outTan[2], outTan[3], srcTan[0], srcTan[1], srcTan[2], srcTan[3],
                   rot[0], rot[1], rot[2], 0.f, rot[3], rot[4], rot[5], 0.f, rot[6], rot[7], rot[8], 0.f};
    g_reprojConst = c;
    const bool ok = Draw(src, dst, rtvFormat, w, h, linearize, dither, nullptr);
    g_reprojConst = nullptr;
    return ok;
}
bool ReprojectReady() { return g_psReproj != nullptr; }
bool WarpReady() { return g_ready && g_psWarp != nullptr && g_rsWarp != nullptr; }

bool DrawWarp(ID3D12Resource* src, ID3D12Resource* data, ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h,
              const float k[60], bool dither, const float viewport[4]) {
    if (!g_recording || !src || !data || !dst) return false;
    ID3D12PipelineState* pso = WarpPsoFor(rtvFormat);
    if (!pso) return false;
    ID3D12GraphicsCommandList* l = g_ctx[g_cur].list;
    bool seen = false;
    for (auto* s : g_sources) seen |= s == src;
    if (!seen) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        l->ResourceBarrier(1, &b);
        g_sources.push_back(src);
    }
    if (g_srvNext % kSrvSlots == kSrvSlots - 1) ++g_srvNext;  // (two in a row)
    const UINT si = g_srvNext % kSrvSlots;
    g_srvNext += 2;
    D3D12_CPU_DESCRIPTOR_HANDLE scpu = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    scpu.ptr += (SIZE_T)si * g_srvInc;
    D3D12_GPU_DESCRIPTOR_HANDLE sgpu = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
    sgpu.ptr += (UINT64)si * g_srvInc;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = src->GetDesc().Format;
    g_dev->CreateShaderResourceView(src, &sv, scpu);
    scpu.ptr += g_srvInc;
    sv.Format = data->GetDesc().Format;
    g_dev->CreateShaderResourceView(data, &sv, scpu);
    D3D12_RENDER_TARGET_VIEW_DESC rv{};
    rv.Format = rtvFormat;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_CPU_DESCRIPTOR_HANDLE rcpu = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rcpu.ptr += (SIZE_T)(g_rtvNext++ % kRtvSlots) * g_rtvInc;
    g_dev->CreateRenderTargetView(dst, &rv, rcpu);
    float c[60];
    memcpy(c, k, sizeof(c));
    c[32 + 11] = dither ? 1.f : 0.f;  // (H[2].w)
    l->SetGraphicsRootSignature(g_rsWarp);
    l->SetPipelineState(pso);
    l->SetGraphicsRootDescriptorTable(0, sgpu);
    l->SetGraphicsRoot32BitConstants(1, 60, c, 0);
    D3D12_VIEWPORT vp{viewport[0], viewport[1], viewport[2], viewport[3], 0, 1};
    D3D12_RECT sc{0, 0, (LONG)w, (LONG)h};
    l->RSSetViewports(1, &vp);
    l->RSSetScissorRects(1, &sc);
    l->OMSetRenderTargets(1, &rcpu, FALSE, nullptr);
    l->DrawInstanced(3, 1, 0, 0);
    l->SetGraphicsRootSignature(g_rs);  // (the plain draws of this recording go on with theirs)
    return true;
}

bool Vignette(ID3D12Resource* dst, DXGI_FORMAT rtvFormat, uint32_t w, uint32_t h, const float tanLRUD[4], float strength,
              float innerRad, float outerRad, float red) {
    if (!g_recording || !dst || strength <= 0.001f) return false;
    ID3D12PipelineState* pso = PsoFor(rtvFormat, true);
    if (!pso) return false;
    ID3D12GraphicsCommandList* l = g_ctx[g_cur].list;
    D3D12_RENDER_TARGET_VIEW_DESC rv{};
    rv.Format = rtvFormat;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_CPU_DESCRIPTOR_HANDLE rcpu = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rcpu.ptr += (SIZE_T)(g_rtvNext++ % kRtvSlots) * g_rtvInc;
    g_dev->CreateRenderTargetView(dst, &rv, rcpu);
    l->SetPipelineState(pso);
    const float k[8] = {tanLRUD[0], tanLRUD[1], tanLRUD[2], tanLRUD[3], strength, innerRad, outerRad, red};
    l->SetGraphicsRoot32BitConstants(1, 8, k, 0);
    D3D12_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    D3D12_RECT sc{0, 0, (LONG)w, (LONG)h};
    l->RSSetViewports(1, &vp);
    l->RSSetScissorRects(1, &sc);
    l->OMSetRenderTargets(1, &rcpu, FALSE, nullptr);
    l->DrawInstanced(3, 1, 0, 0);
    return true;
}

bool Upload(ID3D12Resource* dst, const uint32_t* argb, uint32_t w, uint32_t h, bool rgba) {
    if (!g_recording || !dst || !argb || !w || !h) return false;
    Ctx& cx = g_ctx[g_cur];
    const UINT pitch = (w * 4 + 255u) & ~255u;
    const UINT64 size = (UINT64)pitch * h;
    if (!cx.upload || cx.uploadSize < size) {
        if (cx.upload) cx.upload->Release();
        cx.upload = nullptr;
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                               D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
        if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                  __uuidof(ID3D12Resource), (void**)&cx.upload))) {
            cx.upload = nullptr;
            Log("blit12: upload buffer %llu bytes failed", (unsigned long long)size);
            return false;
        }
        cx.uploadSize = size;
    }
    uint8_t* map = nullptr;
    D3D12_RANGE none{0, 0};
    if (FAILED(cx.upload->Map(0, &none, (void**)&map))) return false;
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t* row = (uint32_t*)(map + (size_t)y * pitch);
        const uint32_t* in = argb + (size_t)y * w;
        if (rgba)
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t v = in[x];  // ARGB -> ABGR in memory order R, G, B, A
                row[x] = (v & 0xff00ff00u) | (v >> 16 & 0xffu) | (v & 0xffu) << 16;
            }
        else
            memcpy(row, in, (size_t)w * 4);  // B, G, R, A in memory = 0xAARRGGBB little endian
    }
    cx.upload->Unmap(0, nullptr);
    ID3D12GraphicsCommandList* l = cx.list;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET,
                    D3D12_RESOURCE_STATE_COPY_DEST};
    l->ResourceBarrier(1, &b);
    const D3D12_RESOURCE_DESC dd = dst->GetDesc();
    D3D12_TEXTURE_COPY_LOCATION to{dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    to.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION from{cx.upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    from.PlacedFootprint.Offset = 0;
    from.PlacedFootprint.Footprint = {dd.Format, w, h, 1, pitch};
    l->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    l->ResourceBarrier(1, &b);
    return true;
}

void Submit() {
    if (!g_recording) return;
    Ctx& cx = g_ctx[g_cur];
    for (auto* s : g_sources) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {s, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_COMMON};
        cx.list->ResourceBarrier(1, &b);
    }
    g_sources.clear();
    g_recording = false;
    if (FAILED(cx.list->Close())) {
        Log("blit12: command list Close failed");
        return;
    }
    ID3D12CommandList* lists[] = {cx.list};
    g_queue->ExecuteCommandLists(1, lists);
    cx.fence = ++g_fenceNext;
    g_queue->Signal(g_fence, cx.fence);
}

ID3D12GraphicsCommandList* List() { return g_recording ? g_ctx[g_cur].list : nullptr; }

void Shutdown() {
    if (!g_ready) return;
    if (g_fence && g_fenceNext && g_fence->GetCompletedValue() < g_fenceNext) {
        g_fence->SetEventOnCompletion(g_fenceNext, g_event);
        WaitForSingleObject(g_event, 2000);
    }
    for (auto& cx : g_ctx) {
        if (cx.list) cx.list->Release();
        if (cx.alloc) cx.alloc->Release();
        if (cx.upload) cx.upload->Release();
        cx = Ctx{};
    }
    for (auto& p : g_psos) p.pso->Release();
    g_psos.clear();
    for (auto& p : g_vigPsos) p.pso->Release();
    g_vigPsos.clear();
    for (auto& p : g_warpPsos) p.pso->Release();
    g_warpPsos.clear();
    if (g_vsWarp) g_vsWarp->Release();
    if (g_psWarp) g_psWarp->Release();
    if (g_rsWarp) g_rsWarp->Release();
    g_vsWarp = g_psWarp = nullptr;
    g_rsWarp = nullptr;
    if (g_psVig) g_psVig->Release();
    g_psVig = nullptr;
    if (g_srvHeap) g_srvHeap->Release();
    if (g_rtvHeap) g_rtvHeap->Release();
    if (g_rs) g_rs->Release();
    if (g_vs) g_vs->Release();
    if (g_ps) g_ps->Release();
    if (g_fence) g_fence->Release();
    if (g_event) CloseHandle(g_event);
    g_srvHeap = g_rtvHeap = nullptr;
    g_rs = nullptr;
    g_vs = g_ps = nullptr;
    g_fence = nullptr;
    g_event = nullptr;
    g_ready = false;
}

}  // namespace gowvr::vr::blit
