#pragma once
#include <cstdint>

struct IDXGISwapChain;

namespace gowvr::diag {

// Request a backbuffer screenshot; written as gowrvr_logs/shots/<name>.png at 1/`div` resolution.
void ShotRequest(const char* name, int div);
// Request `count` consecutive Presents: <name>_<i>_e<eye>.png (eye tag of the submit before each Present: 0 / 1 in an R1
// double frame, -1 mono / unknown).
void ShotRequestSeq(const char* name, int div, int count);
// Called from the Present hook (render thread) before the original Present.
void ShotOnPresent(IDXGISwapChain* sc, int eye = -1);
// Called from the command thread: encodes a completed capture, if any. Returns true when a file was written.
bool ShotFlush(int timeoutMs);
// A one-time automatic capture for evidence (GoWR 2026-10-26): `count` Presents as <name>_<i>_e<eye>.png, encoded on a
// thread of its own (no command needed); ignored while another one runs. gowrvr.ini auto_shots 0 = off
void ShotAuto(const char* name, int div, int count);
// Encode a mapped 32-bit texture (R10G10B10A2 / RGBA8 / BGRA8) to gowrvr_logs/shots/<name>.png at 1/div scale.
bool WritePng(const char* name, const uint8_t* pixels, uint32_t w, uint32_t h, uint32_t pitch, int format, int div);

}  // namespace gowvr::diag
