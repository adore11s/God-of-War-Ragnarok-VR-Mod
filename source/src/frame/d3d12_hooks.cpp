// M0 / RE-04 for GoWR (D3D12): observe device, queue and swap-chain creation, command-list submission and Present
// cadence. Read-only: every hook calls the original with unchanged arguments and only logs.
//
// GoWR.exe imports D3D12CreateDevice and CreateDXGIFactory2 from NVIDIA Streamline's sl.interposer.dll (there is no
// d3d12.dll / dxgi.dll import - TARGET_PROFILE.md). The interposer returns wrapper objects; the vtables patched here
// are the wrappers' - the ones the game calls.
#include "d3d12_hooks.h"
#include "../diag/crash_gowr.h"
#include "../core/perf.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../vr/xr.h"
#include "../diag/shot.h"
#include "../stereo/hud12.h"
#include "../stereo/foveated12.h"
#include "../stereo/eyes12.h"
#include "../stereo/warp12.h"
#include "desktopview12.h"
#include "rendersize_gowr.h"
#include "gputime12.h"
#include "../stereo/r1gowr.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace gowvr::d3d {
bool g_xrMono = false;
namespace {

// vtable slots (d3d12.h / dxgi1_4.h declaration order)
constexpr int kDevice_CreateCommandQueue = 8;
constexpr int kQueue_ExecuteCommandLists = 10;
constexpr int kFactory_CreateSwapChain = 10;
constexpr int kFactory2_CreateSwapChainForHwnd = 15;
constexpr int kSwap_Present = 8;
constexpr int kSwap_ResizeBuffers = 13;
constexpr int kSwap1_Present1 = 22;
constexpr int kSwap3_ResizeBuffers1 = 39;

using PFN_CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_CreateFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_CreateCommandQueue = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**);
using PFN_ExecuteCommandLists = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using PFN_CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using PFN_CreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                               const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                                               IDXGISwapChain1**);
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using PFN_ResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using PFN_ResizeBuffers1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*,
                                                       IUnknown* const*);

PFN_CreateDevice o_CreateDevice = nullptr;
PFN_CreateFactory2 o_CreateFactory2 = nullptr;
PFN_CreateCommandQueue o_CreateCommandQueue = nullptr;
PFN_ExecuteCommandLists o_ExecuteCommandLists = nullptr;
PFN_CreateSwapChain o_CreateSwapChain = nullptr;
PFN_CreateSwapChainForHwnd o_CreateSwapChainForHwnd = nullptr;
PFN_Present o_Present = nullptr;
PFN_Present1 o_Present1 = nullptr;
PFN_ResizeBuffers o_ResizeBuffers = nullptr;
PFN_ResizeBuffers1 o_ResizeBuffers1 = nullptr;

std::mutex g_mu;
ID3D12Device* g_device = nullptr;
ID3D12CommandQueue* g_swapQueue = nullptr;
IDXGISwapChain3* g_swap = nullptr;
// queues seen by CreateCommandQueue (type, priority) for the census
struct QueueInfo { ID3D12CommandQueue* q; D3D12_COMMAND_LIST_TYPE type; INT prio; };
QueueInfo g_queues[32];
std::atomic<int> g_nQueues{0};

std::atomic<uint64_t> g_presents{0};
std::atomic<int> g_packetsLeft{0};
// submissions since the last Present: on the swap-chain queue / on any other queue, and the threads
std::atomic<uint32_t> g_eclMain{0}, g_eclListsMain{0}, g_eclOther{0};
std::atomic<EclObserver> g_eclObserver{nullptr};
std::atomic<int> g_submitEye{-1};
std::atomic<PresentHandler> g_presentHandler{nullptr};
std::atomic<DWORD> g_eclThread{0};
std::atomic<uint64_t> g_eclTotal{0}, g_eclListsTotal{0};
DWORD g_presentThread = 0;
double g_windowStart = 0, g_last = 0, g_min = 1e9, g_max = 0;
uint64_t g_windowFrames = 0;

const char* QueueTypeName(D3D12_COMMAND_LIST_TYPE t) {
    switch (t) {
    case D3D12_COMMAND_LIST_TYPE_DIRECT: return "direct";
    case D3D12_COMMAND_LIST_TYPE_COMPUTE: return "compute";
    case D3D12_COMMAND_LIST_TYPE_COPY: return "copy";
    default: return "other";
    }
}

void LogModulesOnce() {
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    HMODULE mods[1024];
    DWORD bytes = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &bytes)) return;
    const char* interesting[] = {"d3d11", "d3d12", "dxgi", "sl.", "nvngx", "amd_", "ffx", "xess", "openxr", "openvr",
                                 "renderdoc", "gameoverlay", "rtss", "reshade", "nvapi", "xinput", "libsce", "version"};
    for (DWORD i = 0; i < bytes / sizeof(HMODULE); ++i) {
        char name[MAX_PATH];
        if (!GetModuleFileNameA(mods[i], name, MAX_PATH)) continue;
        char lower[MAX_PATH];
        strcpy_s(lower, name);
        _strlwr_s(lower);
        for (auto key : interesting)
            if (strstr(lower, key)) { Log("module: %p %s", (void*)mods[i], name); break; }
    }
}

// RE-04 packet (D3D12): the swap chain, its back buffer and the submissions between two Presents.
void LogFramePacket(IDXGISwapChain* sc, const char* via, UINT sync, UINT flags) {
    DXGI_SWAP_CHAIN_DESC1 d{};
    IDXGISwapChain1* sc1 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1))) {
        sc1->GetDesc1(&d);
        sc1->Release();
    }
    UINT bbIndex = 0xffffffff;
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3))) {
        bbIndex = sc3->GetCurrentBackBufferIndex();
        sc3->Release();
    }
    char bb[96] = "?";
    ID3D12Resource* res = nullptr;
    if (bbIndex != 0xffffffff && SUCCEEDED(sc->GetBuffer(bbIndex, __uuidof(ID3D12Resource), (void**)&res))) {
        D3D12_RESOURCE_DESC rd = res->GetDesc();
        sprintf_s(bb, "%p %llux%u fmt=%d", (void*)res, (unsigned long long)rd.Width, rd.Height, (int)rd.Format);
        res->Release();
    }
    Log("frameCandidate=%s swapchain=%p queue=%p callIndex=%llu sync=%u flags=0x%x size=%ux%u fmt=%d buffers=%u "
        "effect=%d scflags=0x%x bbIndex=%u backbuffer=[%s] submits(main queue %u calls/%u lists, other queues %u) "
        "lastSubmitThread=%lu",
        via, (void*)sc, (void*)g_swapQueue, (unsigned long long)g_presents.load(), sync, flags, d.Width, d.Height,
        (int)d.Format, d.BufferCount, (int)d.SwapEffect, d.Flags, bbIndex, bb, g_eclMain.load(), g_eclListsMain.load(),
        g_eclOther.load(), g_eclThread.load());
}

void OnPresent(IDXGISwapChain* sc, const char* via, UINT sync, UINT flags) {
    uint64_t n = ++g_presents;
    double now = NowMs();
    DWORD tid = GetCurrentThreadId();
    if (n == 1) {
        LogModulesOnce();
        g_windowStart = now;
    } else {
        double dt = now - g_last;
        if (dt < g_min) g_min = dt;
        if (dt > g_max) g_max = dt;
    }
    if (g_presentThread != tid) {
        Log("present: thread changed %lu -> %lu at call %llu (%s)", g_presentThread, tid, (unsigned long long)n, via);
        g_presentThread = tid;
    }
    g_last = now;
    ++g_windowFrames;
    if (n <= 3 || n % 1800 == 0 || g_packetsLeft.load() > 0) {
        if (g_packetsLeft > 0) --g_packetsLeft;
        LogFramePacket(sc, via, sync, flags);
    }
    g_eclMain = 0;
    g_eclListsMain = 0;
    g_eclOther = 0;
    if (now - g_windowStart >= 5000.0) {
        Log("cadence: presents=%llu window=%.0fms frames=%llu avg=%.2fms min=%.2fms max=%.2fms thread=%lu",
            (unsigned long long)n, now - g_windowStart, (unsigned long long)g_windowFrames,
            (now - g_windowStart) / double(g_windowFrames), g_min, g_max, tid);
        g_windowStart = now;
        g_windowFrames = 0;
        g_min = 1e9;
        g_max = 0;
    }
}

// PORT-08: the OpenXR frame is submitted from here, on the render thread, before the game's own Present (our blit runs
// on the game's queue behind the frame and ahead of the Present). Eye images: none yet (mono) - R1 stereo is not ported.
void XrPresent(IDXGISwapChain* sc) {
    // GoWR owner 2026-11-29 ("the lag in vr even in mono"): the GPU's own time per picture (frame/gputime12) - the game's
    // work for this picture is all in the queue now
    if ((void*)sc == (void*)g_swap && g_swapQueue) frame::GpuTimePresent(g_swapQueue, o_ExecuteCommandLists);
    if ((void*)sc == (void*)g_swap) perf::OnPresent();  // (the 10 s "perf:" line of the mod's CPU time)
    GOWVR_PERF(kPresentMod);
    if ((void*)sc == (void*)g_swap) stereo::FovOnPresent();  // fixed foveated rendering: settings, rate images (foveated12)
    if ((void*)sc == (void*)g_swap) stereo::Hud12OnPresent(g_swap);  // the sharp HUD onto the back buffer first (hud12)
    diag::ShotOnPresent(sc, g_submitEye.load());  // the game's frame, before our blit transitions the back buffer
    IDXGISwapChain3* sc3 = g_swap;
    if (sc3 && (void*)sc3 == (void*)sc) {
        const int eye = stereo::EyesPacketEye();  // (before the handler: the eye this back buffer holds)
        PresentHandler h = g_presentHandler.load();
        if (!h || !h(sc3)) vr::XrOnPresent(sc3, nullptr, nullptr, nullptr);
        // GoW 2018 D-329: the desktop window's picture - last, after every headset copy of this Present
        frame::DesktopViewOnPresent(sc3, eye);
        // (the mod's own GPU work for this picture submitted: its end mark, then last pictures' results - gputime12)
        if (g_swapQueue) {
            frame::GpuTimeEnd(g_swapQueue, o_ExecuteCommandLists);
            frame::GpuTimeOnPresent(stereo::R1VrOn() && stereo::R1AfrEye() < 0 && stereo::R1Doubling() && !stereo::WarpOn() ? 2 : 1);
        }
    }
}

// a failing Present (device removed / hung) is the GPU-side crash signature: log the first few with the reason
HRESULT PresentResult(const char* via, HRESULT hr) {
    static std::atomic<int> logged{0};
    if (FAILED(hr) && logged.fetch_add(1) < 5) {
        ID3D12Device* dev = GameDevice();
        Log("present: %s FAILED hr=0x%08lx removedReason=0x%08lx", via, hr,
            dev ? (unsigned long)dev->GetDeviceRemovedReason() : 0ul);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hk_Present(IDXGISwapChain* sc, UINT sync, UINT flags) {
    OnPresent(sc, "Present", sync, flags);
    XrPresent(sc);
    return PresentResult("Present", o_Present(sc, sync, flags));
}

HRESULT STDMETHODCALLTYPE hk_Present1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p) {
    OnPresent(sc, "Present1", sync, flags);
    XrPresent(sc);
    return PresentResult("Present1", o_Present1(sc, sync, flags, p));
}

// GoWR owner 2026-11-28 ("it only crashed when i closed the window") and 2026-11-30 21:38 (the same at closing, now at
// GoWR.exe+0xe92690): the swap chain's window is already destroyed (WM_CLOSE -> DefWindowProc -> DestroyWindow). The
// 28 Nov fix let the real resize fail and told the game "done" - but a failed ResizeBuffers leaves the swap chain without
// buffers: the game's next GetBuffer (FUN_140e91760) got DXGI_ERROR_INVALID_CALL -> "D3D Device Crash" -> its
// deliberate crash. Measured outside the game (tools/closetest, the game's flags 0x840, the resize from another thread):
// destroyed window + ResizeBuffers -> E_ACCESSDENIED, then GetBuffer x3 and Present 0x887a0001; destroyed window, NO
// resize -> GetBuffer x3 and Present succeed. So a resize of a destroyed window's swap chain is not made at all: the
// buffers stay as they are and the game is told "done" (rendersize no longer asks for one at closing - this is the
// safety net)
bool SkipClosedResize(IDXGISwapChain* sc, const char* what, UINT w, UINT h) {
    DXGI_SWAP_CHAIN_DESC d{};
    if (!sc || FAILED(sc->GetDesc(&d)) || !d.OutputWindow || IsWindow(d.OutputWindow)) return false;
    Log("swapchain: %s to %ux%u on the destroyed game window - not made (the buffers kept; a failed resize leaves none: "
        "\"D3D Device Crash\")", what, w, h);
    return true;
}
HRESULT STDMETHODCALLTYPE hk_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    if (SkipClosedResize(sc, "ResizeBuffers", w, h)) return S_OK;
    HRESULT hr = o_ResizeBuffers(sc, n, w, h, f, fl);
    Log("swapchain: ResizeBuffers %p count=%u %ux%u fmt=%d flags=0x%x hr=0x%08lx%s", (void*)sc, n, w, h, (int)f, fl, hr,
        FAILED(hr) && frame::RenderSizeClosing() ? " (the game window is closing)" : "");
    return hr;
}

HRESULT STDMETHODCALLTYPE hk_ResizeBuffers1(IDXGISwapChain3* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl,
                                            const UINT* masks, IUnknown* const* queues) {
    if (SkipClosedResize(sc, "ResizeBuffers1", w, h)) return S_OK;
    HRESULT hr = o_ResizeBuffers1(sc, n, w, h, f, fl, masks, queues);
    Log("swapchain: ResizeBuffers1 %p count=%u %ux%u fmt=%d flags=0x%x hr=0x%08lx%s", (void*)sc, n, w, h, (int)f, fl, hr,
        FAILED(hr) && frame::RenderSizeClosing() ? " (the game window is closing)" : "");
    return hr;
}

void HookSwapChain(IUnknown* obj, IUnknown* queue, const char* via) {
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(obj->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3))) {
        Log("swapchain: %s %p has no IDXGISwapChain3 - not hooked", via, (void*)obj);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        // not kept referenced (owner crash 2026-10-20 12:54: after a graphics change in the pause menu the game released its
        // swap chain and made a new one on the same window - CreateSwapChainForHwnd 0x80070005 (E_ACCESSDENIED, the window
        // still had a swap chain: ours kept the old one alive), "D3D Device Crash", then an access violation). The game
        // owns it; we only remember the pointer (compared with the presenting one, used only during its own Present)
        g_swap = sc3;
        ID3D12CommandQueue* q = nullptr;
        if (queue && SUCCEEDED(queue->QueryInterface(__uuidof(ID3D12CommandQueue), (void**)&q))) {
            g_swapQueue = q;
            q->Release();  // the game owns it; we only remember the pointer
        }
    }
    bool p = PatchVtable(sc3, kSwap_Present, (void*)&hk_Present, (void**)&o_Present);
    bool p1 = PatchVtable(sc3, kSwap1_Present1, (void*)&hk_Present1, (void**)&o_Present1);
    bool r = PatchVtable(sc3, kSwap_ResizeBuffers, (void*)&hk_ResizeBuffers, (void**)&o_ResizeBuffers);
    bool r1 = PatchVtable(sc3, kSwap3_ResizeBuffers1, (void*)&hk_ResizeBuffers1, (void**)&o_ResizeBuffers1);
    Log("swapchain: %s %p queue=%p hooks Present=%d Present1=%d ResizeBuffers=%d ResizeBuffers1=%d", via, (void*)sc3,
        (void*)g_swapQueue, p, p1, r, r1);
    sc3->Release();  // (the QueryInterface reference: the game's own references keep it alive)
}

HRESULT STDMETHODCALLTYPE hk_CreateSwapChainForHwnd(IDXGIFactory2* f, IUnknown* dev, HWND hwnd,
                                                    const DXGI_SWAP_CHAIN_DESC1* d,
                                                    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* out,
                                                    IDXGISwapChain1** sc) {
    HRESULT hr = o_CreateSwapChainForHwnd(f, dev, hwnd, d, fs, out, sc);
    Log("factory: CreateSwapChainForHwnd queue=%p hwnd=%p %ux%u fmt=%d buffers=%u effect=%d flags=0x%x windowed=%d "
        "hr=0x%08lx sc=%p", (void*)dev, (void*)hwnd, d ? d->Width : 0, d ? d->Height : 0, d ? (int)d->Format : -1,
        d ? d->BufferCount : 0, d ? (int)d->SwapEffect : -1, d ? d->Flags : 0, fs ? fs->Windowed : -1, hr,
        SUCCEEDED(hr) && sc ? (void*)*sc : nullptr);
    if (SUCCEEDED(hr) && sc && *sc) HookSwapChain(*sc, dev, "CreateSwapChainForHwnd");
    return hr;
}

HRESULT STDMETHODCALLTYPE hk_CreateSwapChain(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** sc) {
    HRESULT hr = o_CreateSwapChain(f, dev, d, sc);
    Log("factory: CreateSwapChain queue=%p %ux%u fmt=%d buffers=%u hr=0x%08lx sc=%p", (void*)dev,
        d ? d->BufferDesc.Width : 0, d ? d->BufferDesc.Height : 0, d ? (int)d->BufferDesc.Format : -1,
        d ? d->BufferCount : 0, hr, SUCCEEDED(hr) && sc ? (void*)*sc : nullptr);
    if (SUCCEEDED(hr) && sc && *sc) HookSwapChain(*sc, dev, "CreateSwapChain");
    return hr;
}

void STDMETHODCALLTYPE hk_ExecuteCommandLists(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists) {
    const uint64_t perfA = __rdtsc();
    if (q == g_swapQueue) {
        ++g_eclMain;
        g_eclListsMain += n;
        ++g_eclTotal;
        g_eclListsTotal += n;
        g_eclThread = GetCurrentThreadId();
        if (EclObserver fn = g_eclObserver.load()) {
            const int tag = fn(n, lists);
            if (tag >= 0) g_submitEye = tag;  // our own submits (blits, copies) are not game packets
        }
    } else {
        ++g_eclOther;
    }
    stereo::Hud12OnSubmit(q, n, (void* const*)lists);  // the sharp HUD: its clear before a batch that draws the UI (hud12)
    perf::Add(perf::kExecLists, __rdtsc() - perfA);
    if (q && q == g_swapQueue) frame::GpuTimeSubmit(q, n, lists, o_ExecuteCommandLists);  // (timed by itself - gputime12)
    else o_ExecuteCommandLists(q, n, lists);
}

HRESULT STDMETHODCALLTYPE hk_CreateCommandQueue(ID3D12Device* dev, const D3D12_COMMAND_QUEUE_DESC* d, REFIID riid,
                                                void** out) {
    HRESULT hr = o_CreateCommandQueue(dev, d, riid, out);
    ID3D12CommandQueue* q = SUCCEEDED(hr) && out ? (ID3D12CommandQueue*)*out : nullptr;
    Log("device: CreateCommandQueue type=%s priority=%d flags=0x%x node=%u hr=0x%08lx queue=%p thread=%lu",
        d ? QueueTypeName(d->Type) : "?", d ? d->Priority : 0, d ? (unsigned)d->Flags : 0, d ? d->NodeMask : 0, hr,
        (void*)q, GetCurrentThreadId());
    if (q) {
        int i = g_nQueues.fetch_add(1);
        if (i < 32) g_queues[i] = {q, d ? d->Type : D3D12_COMMAND_LIST_TYPE_DIRECT, d ? d->Priority : 0};
        // one concrete queue class: the first patch owns the slot for every queue
        PatchVtable(q, kQueue_ExecuteCommandLists, (void*)&hk_ExecuteCommandLists, (void**)&o_ExecuteCommandLists);
    }
    return hr;
}

HRESULT WINAPI hk_D3D12CreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL fl, REFIID riid, void** out) {
    HRESULT hr = o_CreateDevice(adapter, fl, riid, out);
    Log("d3d12: D3D12CreateDevice adapter=%p minFL=0x%x hr=0x%08lx device=%p thread=%lu", (void*)adapter, (unsigned)fl,
        hr, out && SUCCEEDED(hr) ? *out : nullptr, GetCurrentThreadId());
    if (SUCCEEDED(hr) && out && *out) {
        ID3D12Device* dev = nullptr;
        if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(__uuidof(ID3D12Device), (void**)&dev))) {
            if (!g_device) {
                g_device = dev;  // first real device: keep the reference for the session
                diag::CrashNoteDevice(dev);
                stereo::Hud12OnDevice(dev);  // the sharp HUD's device / command-list hooks (hud12.cpp)
                bool ok = PatchVtable(dev, kDevice_CreateCommandQueue, (void*)&hk_CreateCommandQueue,
                                      (void**)&o_CreateCommandQueue);
                Log("d3d12: device %p hooked CreateCommandQueue=%d", (void*)dev, ok);
            } else {
                dev->Release();
            }
        }
    }
    return hr;
}

HRESULT WINAPI hk_CreateDXGIFactory2(UINT flags, REFIID riid, void** out) {
    HRESULT hr = o_CreateFactory2(flags, riid, out);
    Log("dxgi: CreateDXGIFactory2 flags=0x%x hr=0x%08lx factory=%p thread=%lu", flags, hr,
        out && SUCCEEDED(hr) ? *out : nullptr, GetCurrentThreadId());
    if (SUCCEEDED(hr) && out && *out) {
        IDXGIFactory2* f2 = nullptr;
        if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(__uuidof(IDXGIFactory2), (void**)&f2))) {
            bool a = PatchVtable(f2, kFactory2_CreateSwapChainForHwnd, (void*)&hk_CreateSwapChainForHwnd,
                                 (void**)&o_CreateSwapChainForHwnd);
            bool b = PatchVtable(f2, kFactory_CreateSwapChain, (void*)&hk_CreateSwapChain, (void**)&o_CreateSwapChain);
            Log("dxgi: factory %p hooks CreateSwapChainForHwnd=%d CreateSwapChain=%d", (void*)f2, a, b);
            f2->Release();
        }
    }
    return hr;
}

}  // namespace

void Install() {
    HMODULE exe = GetModuleHandleW(nullptr);
    const char* lib = "sl.interposer.dll";
    bool a = PatchImport(exe, lib, "D3D12CreateDevice", (void*)&hk_D3D12CreateDevice, (void**)&o_CreateDevice);
    bool b = PatchImport(exe, lib, "CreateDXGIFactory2", (void*)&hk_CreateDXGIFactory2, (void**)&o_CreateFactory2);
    Log("d3d12: IAT %s!D3D12CreateDevice=%d CreateDXGIFactory2=%d", lib, a, b);
}

void SetEclObserver(EclObserver fn) { g_eclObserver = fn; }
void SetPresentHandler(PresentHandler fn) { g_presentHandler = fn; }
int LastSubmitEye() { return g_submitEye.load(); }

uint64_t PresentCount() { return g_presents.load(); }
uint64_t MainQueueSubmits() { return g_eclTotal.load(); }
uint64_t MainQueueLists() { return g_eclListsTotal.load(); }
void LogPackets(int n) { g_packetsLeft = n; }
ID3D12Device* GameDevice() { return g_device; }
ID3D12CommandQueue* GameQueue() { return g_swapQueue; }
IDXGISwapChain3* GameSwapChain() { return g_swap; }

}  // namespace gowvr::d3d
