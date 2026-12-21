// Backbuffer screenshots (GoWR, D3D12) for inspecting the game without the desktop: window captures are invalid
// whenever another window covers the game (the first RE-08 run measured the chat window on top of it).
// Render thread (Present hook): CopyTextureRegion of the current back buffer into a READBACK buffer on our own command
// list, executed on the game's queue and waited for with a fence; rows copied to a CPU buffer.
// Command thread: convert (R10G10B10A2 / RGBA8 / BGRA8), box-downscale and encode PNG through WIC (gowvr's encoder).
#include "shot.h"
#include "../core/log.h"
#include "../core/config.h"
#include "../frame/d3d12_hooks.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wincodec.h>
#include <atomic>
#include <mutex>
#include <string>
#include <cstdio>
#include <vector>

namespace gowvr::diag {
namespace {
std::mutex g_mu;
std::atomic<int> g_pending{0};  // Presents still to capture
std::atomic<int> g_ready{0};    // captures waiting to be encoded
std::string g_name;
int g_div = 4;
bool g_seq = false;
int g_seqIndex = 0;
struct Capture {
    std::string name;
    std::vector<uint8_t> pixels;
    UINT w = 0, h = 0, pitch = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
};
std::vector<Capture> g_caps;

ID3D12CommandAllocator* g_alloc = nullptr;
ID3D12GraphicsCommandList* g_list = nullptr;
ID3D12Fence* g_fence = nullptr;
HANDLE g_event = nullptr;
UINT64 g_fenceValue = 0;
ID3D12Resource* g_readback = nullptr;
UINT64 g_readbackSize = 0;

void ToRgb8(uint32_t px, DXGI_FORMAT f, uint8_t* out) {
    switch (f) {
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            out[0] = (uint8_t)(((px >> 0) & 1023) >> 2);
            out[1] = (uint8_t)(((px >> 10) & 1023) >> 2);
            out[2] = (uint8_t)(((px >> 20) & 1023) >> 2);
            break;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            out[0] = (uint8_t)(px >> 16);
            out[1] = (uint8_t)(px >> 8);
            out[2] = (uint8_t)px;
            break;
        default:  // R8G8B8A8
            out[0] = (uint8_t)px;
            out[1] = (uint8_t)(px >> 8);
            out[2] = (uint8_t)(px >> 16);
            break;
    }
}

bool EnsureObjects(ID3D12Device* dev) {
    if (g_list) return true;
    HRESULT hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&g_alloc);
    if (SUCCEEDED(hr))
        hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc, nullptr, __uuidof(ID3D12GraphicsCommandList),
                                    (void**)&g_list);
    if (SUCCEEDED(hr)) hr = g_list->Close();
    if (SUCCEEDED(hr)) hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&g_fence);
    g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (FAILED(hr)) Log("shot: D3D12 objects failed 0x%08lx", hr);
    return SUCCEEDED(hr);
}
}  // namespace

void ShotRequest(const char* name, int div) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_name = name;
    g_div = div < 1 ? 1 : div;
    g_seq = false;
    g_caps.clear();
    g_ready = 0;
    g_pending = 1;
}

void ShotRequestSeq(const char* name, int div, int count) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_name = name;
    g_div = div < 1 ? 1 : div;
    g_seq = true;
    g_seqIndex = 0;
    g_caps.clear();
    g_ready = 0;
    g_pending = count < 1 ? 1 : (count > 8 ? 8 : count);
}

void ShotOnPresent(IDXGISwapChain* sc, int eye) {
    if (g_pending.load() <= 0) return;
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3))) { --g_pending; return; }
    ID3D12CommandQueue* q = d3d::GameQueue();
    ID3D12Resource* bb = nullptr;
    ID3D12Device* dev = nullptr;
    if (q && SUCCEEDED(sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) &&
        SUCCEEDED(q->GetDevice(__uuidof(ID3D12Device), (void**)&dev)) && EnsureObjects(dev)) {
        const D3D12_RESOURCE_DESC d = bb->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT rows = 0;
        UINT64 rowBytes = 0, total = 0;
        dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, &rows, &rowBytes, &total);
        if (!g_readback || g_readbackSize < total) {
            if (g_readback) g_readback->Release();
            g_readback = nullptr;
            D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
            D3D12_RESOURCE_DESC bd{D3D12_RESOURCE_DIMENSION_BUFFER, 0, total, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                   D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
            if (SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                       nullptr, __uuidof(ID3D12Resource), (void**)&g_readback)))
                g_readbackSize = total;
        }
        if (g_readback && SUCCEEDED(g_alloc->Reset()) && SUCCEEDED(g_list->Reset(g_alloc, nullptr))) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {bb, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                            D3D12_RESOURCE_STATE_COPY_SOURCE};
            g_list->ResourceBarrier(1, &b);
            D3D12_TEXTURE_COPY_LOCATION dst{g_readback, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
            dst.PlacedFootprint = fp;
            D3D12_TEXTURE_COPY_LOCATION src{bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            src.SubresourceIndex = 0;
            g_list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
            g_list->ResourceBarrier(1, &b);
            if (SUCCEEDED(g_list->Close())) {
                ID3D12CommandList* lists[] = {g_list};
                q->ExecuteCommandLists(1, lists);
                q->Signal(g_fence, ++g_fenceValue);
                if (g_fence->GetCompletedValue() < g_fenceValue) {
                    g_fence->SetEventOnCompletion(g_fenceValue, g_event);
                    WaitForSingleObject(g_event, 2000);
                }
                void* p = nullptr;
                D3D12_RANGE rr{0, (SIZE_T)total};
                if (g_fence->GetCompletedValue() >= g_fenceValue && SUCCEEDED(g_readback->Map(0, &rr, &p))) {
                    std::lock_guard<std::mutex> lk(g_mu);
                    Capture c;
                    if (g_seq) {
                        char nm[160];
                        sprintf_s(nm, "%s_%d_e%d", g_name.c_str(), g_seqIndex++, eye);
                        c.name = nm;
                    } else {
                        c.name = g_name;
                    }
                    c.w = (UINT)d.Width;
                    c.h = d.Height;
                    c.pitch = fp.Footprint.RowPitch;
                    c.fmt = d.Format;
                    c.pixels.assign((uint8_t*)p + fp.Offset, (uint8_t*)p + fp.Offset + (size_t)fp.Footprint.RowPitch * d.Height);
                    D3D12_RANGE none{0, 0};
                    g_readback->Unmap(0, &none);
                    g_caps.push_back(std::move(c));
                    ++g_ready;
                }
            }
        }
    }
    if (dev) dev->Release();
    if (bb) bb->Release();
    sc3->Release();
    --g_pending;  // after the capture is stored: ShotFlush waits for pending == 0
}

namespace {
std::atomic<bool> g_autoBusy{false};
DWORD WINAPI AutoFlushThread(void*) {
    ShotFlush(6000);
    g_autoBusy = false;
    return 0;
}
}  // namespace
void ShotAuto(const char* name, int div, int count) {
    static const bool on = config::GetFloat("auto_shots", 1.f) > 0.5f;
    if (!on || g_autoBusy.exchange(true)) return;
    ShotRequestSeq(name, div, count);
    if (HANDLE t = CreateThread(nullptr, 0, &AutoFlushThread, nullptr, 0, nullptr)) CloseHandle(t);
    else g_autoBusy = false;
    Log("shot: automatic capture '%s' (%d frames, gowrvr_logs/shots)", name, count);
}

bool ShotFlush(int timeoutMs) {
    for (int t = 0; (g_pending.load() > 0 || g_ready.load() == 0) && t < timeoutMs; t += 10) Sleep(10);
    g_pending = 0;
    std::vector<Capture> caps;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        caps.swap(g_caps);
        g_ready = 0;
    }
    if (caps.empty()) {
        Log("shot: no frame captured (game not presenting?)");
        return false;
    }
    bool ok = true;
    for (auto& c : caps) ok = WritePng(c.name.c_str(), c.pixels.data(), c.w, c.h, c.pitch, (int)c.fmt, g_div) && ok;
    return ok;
}

bool WritePng(const char* name, const uint8_t* pixels, uint32_t w, uint32_t h, uint32_t pitch, int format, int div) {
    const DXGI_FORMAT fmt = (DXGI_FORMAT)format;
    if (div < 1) div = 1;
    UINT ow = w / div, oh = h / div;
    std::vector<uint8_t> rgb((size_t)ow * oh * 3);
    for (UINT y = 0; y < oh; ++y)
        for (UINT x = 0; x < ow; ++x) {
            uint32_t acc[3] = {0, 0, 0};
            for (int dy = 0; dy < div; ++dy)
                for (int dx = 0; dx < div; ++dx) {
                    uint32_t px = *(const uint32_t*)&pixels[(size_t)(y * div + dy) * pitch + (size_t)(x * div + dx) * 4];
                    uint8_t c[3];
                    ToRgb8(px, fmt, c);
                    acc[0] += c[0];
                    acc[1] += c[1];
                    acc[2] += c[2];
                }
            uint8_t* o = &rgb[((size_t)y * ow + x) * 3];
            int n = div * div;
            o[0] = (uint8_t)(acc[2] / n);  // WIC 24bppBGR
            o[1] = (uint8_t)(acc[1] / n);
            o[2] = (uint8_t)(acc[0] / n);
        }
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    *wcsrchr(path, L'\\') = 0;
    wcscat_s(path, L"\\gowrvr_logs\\shots");
    CreateDirectoryW(path, nullptr);
    wchar_t file[MAX_PATH];
    swprintf_s(file, L"%s\\%hs.png", path, name);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    IWICStream* s = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
              SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(file, GENERIC_WRITE)) &&
              SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(s, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) &&
              SUCCEEDED(fr->SetSize(ow, oh));
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&pf)) &&
         SUCCEEDED(fr->WritePixels(oh, ow * 3, (UINT)rgb.size(), rgb.data())) && SUCCEEDED(fr->Commit()) &&
         SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (s) s->Release();
    if (f) f->Release();
    Log("shot: %ls %ux%u (src %ux%u fmt=%d) %s", file, ow, oh, w, h, format, ok ? "ok" : "FAILED");
    return ok;
}

}  // namespace gowvr::diag
