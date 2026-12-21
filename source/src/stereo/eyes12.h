#pragma once
#include "../vr/xr.h"

struct IDXGISwapChain3;

namespace gowvr::stereo {

// GoWR eye submission (D3D12). In an R1 double frame each eye is a complete engine packet followed by its own Present
// (FRAME_MAP.md, R1). The game thread describes every packet in submit order; the render thread pairs each executed
// game packet (classified by the chunk-context set its lists come from) with its description:
//   eye 0 packet -> at its Present the back buffer is copied into our eye-0 texture (on the game's queue);
//   eye 1 packet -> at its Present both eyes go to OpenXR (eye 0 texture + the back buffer) with the views they were
//                   rendered with; mono packets keep the flat path (screen in the headset).
// AfrEye0 / AfrEye1 (D-241 AFR rendering): a frame with ONE kick for that eye (recorded in the engine's own set); at its
// Present it is copied into that eye's texture and both eyes - the other one from its last frame, each with the pose
// it was rendered with - go to OpenXR (the runtime reprojects the older one).
// MonoEyes (GoW 2018 D-294 mono rendering): one picture from the head's centre, shown to both eyes (`used`: both views
// at the centre). Mono = a plain flat frame (2D screen)
enum class PacketKind : int { Mono = 0, Eye0 = 1, Eye1 = 2, AfrEye0 = 3, AfrEye1 = 4, MonoEyes = 5 };
// Game thread: describe the next game packet. `used` (Eye1): views + FoV both eyes were rendered with.
// `kick` (native: Eye0 / Eye1) = the pair both belong to (warp12)
void EyesPushPacket(PacketKind kind, const vr::EyeViews* used = nullptr, uint64_t kick = 0);
// Render thread, main-queue submit of a game packet recorded by chunk-context set `set` (0 / 1).
void EyesOnGamePacket(int set);
// Render thread, Present hook: true when the Present was handled for OpenXR (else the mono path runs).
bool EyesOnPresent(IDXGISwapChain3* sc);
void EyesStatus();
// Render thread, before EyesOnPresent: the eye of the game packet being presented (0 / 1; -1 mono)
int EyesPacketEye();
void EyesAfrReset();  // AFR switched on / off: both eyes are waited for again

}  // namespace gowvr::stereo
