#pragma once
#include <cstdint>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct IDXGISwapChain3;
struct ID3D12CommandList;

namespace gowvr::d3d {

// GoWR: patches GoWR.exe's own imports of sl.interposer.dll!D3D12CreateDevice / CreateDXGIFactory2 (the game has no
// d3d12.dll / dxgi.dll import - NVIDIA Streamline's interposer creates and wraps the device, factory and swap chain).
// Call only after the target guard passed.
void Install();
uint64_t PresentCount();
// Monotonic counts of ExecuteCommandLists calls / lists on the swap-chain queue (R1 census).
uint64_t MainQueueSubmits();
uint64_t MainQueueLists();
// Log the RE-04 frame packet for the next n Presents.
void LogPackets(int n);

// The objects the game renders and presents with (null until created). The swap chain and the queue are the
// interposer's wrappers - the objects the game itself calls.
ID3D12Device* GameDevice();
ID3D12CommandQueue* GameQueue();  // the DIRECT queue the swap chain was created on
IDXGISwapChain3* GameSwapChain();

// Main-queue submit observer (render thread, before the original ExecuteCommandLists): returns the eye tag of the
// submit (R1: 0 / 1 for the two packets of a double frame, -1 mono / unknown). The Present that follows a submit
// carries its tag (one packet -> one Present).
using EclObserver = int (*)(unsigned n, ID3D12CommandList* const* lists);
void SetEclObserver(EclObserver fn);
int LastSubmitEye();
// Present handler (render thread, before the original Present): true = the frame was handled for OpenXR (R1 eyes),
// false = the mono path (the back buffer as a screen in the headset).
using PresentHandler = bool (*)(IDXGISwapChain3* sc);
void SetPresentHandler(PresentHandler fn);

extern bool g_xrMono;  // diagnostic `xrmono on`

}  // namespace gowvr::d3d
