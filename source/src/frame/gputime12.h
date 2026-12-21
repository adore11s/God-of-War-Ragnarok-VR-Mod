#pragma once
// GoWR owner 2026-11-29 ("read trough the whole code and find out what could be doing the lag in vr even in mono"): the GPU's
// own time per picture, measured with D3D12 timestamps round every submission on the game's queue (2026-11-30: the headset's
// wait is no GPU work) - see gputime12.cpp, gpurules.h
#include <d3d12.h>

namespace gowvr::frame {

using SubmitFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
// the ExecuteCommandLists hook, on the swap chain's queue: submits the lists (always), timed. `submit` = the original (no
// re-entry into the hook). Any thread
void GpuTimeSubmit(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists, SubmitFn submit);
// the Present thread: the Present arrived (the game's work for the picture is all submitted; the mod's begins) / the mod's own
// work for it is submitted (just before the real Present)
void GpuTimePresent(ID3D12CommandQueue* q, SubmitFn submit);
void GpuTimeEnd(ID3D12CommandQueue* q, SubmitFn submit);
// the Present thread, once a Present: finished measurements read back (no waiting), the 10 s "gpu:" line
void GpuTimeOnPresent(int picturesPerVrFrame);
// the GPU's work for one of the last pictures (the game's and the mod's, ms, smoothed over ~30; game = the game's alone); 0 = not
// known (gpu_time 0)
double GpuTimePicture(double* game = nullptr);

}  // namespace gowvr::frame
