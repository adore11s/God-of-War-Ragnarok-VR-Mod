#pragma once
#include <cstdint>

struct IDXGISwapChain3;
struct ID3D12Resource;

namespace gowvr::vr {

struct Pose { float q[4]; float p[3]; };  // OpenXR convention: quaternion (x,y,z,w), position (m), view space -Z forward
struct Fov { float left, right, up, down; };  // radians
// GoWR owner 2026-11-30 23:00: each eye's picture redrawn from the pose of the layer instead of copied (the native space warp,
// stereo/warp12): the shader's 60 values and the capture of each eye. between = the in-between frame (its HUD is the last one)
struct WarpDraw {
    float k[2][60] = {};
    ID3D12Resource* data[2] = {};
    bool between = false;
};
struct EyeViews {
    bool valid = false;
    Pose pose[2];
    Fov fov[2];
    // the runtime's own (asymmetric) frustum of each eye when `fov` is the wider symmetric one the game rendered with
    // (headcam_gowr): the Quest Link crop (crop_to_eye_fov) submits exactly this one
    bool hasOwnFov = false;
    Fov ownFov[2];
    int64_t displayTime = 0;
    int64_t period = 0;  // predicted display period (ns)
    uint64_t serial = 0;
    // GoW 2018 D-310 (v0.2.9): AFR - the eye NOT rendered this frame (-1 = none) and what this frame would have used for it
    // (xr.cpp turns that eye's older picture to this pose before submitting it)
    int afrStale = -1;
    Pose afrNowPose{};
    Fov afrNowFov{}, afrNowOwnFov{};
    int64_t latestTime = 0;          // the display time of the views this one was predicted from (headcam: XrLatestViews)
    const WarpDraw* warp = nullptr;  // (Present thread only)
};

// PORT-08. The OpenXR runtime (SteamVR) is loaded through the loader-runtime negotiation interface (no loader DLL).
// GoWR: XR_KHR_D3D12_enable on the game's device and the direct queue its swap chain was created on. Everything runs on
// the game's render thread from the Present hook: session creation on the first Present after XrRequest(true), then per
// Present: poll events, end the frame begun at the previous Present with the eye images of the frame being presented
// (blitted on our own command lists, executed on the game's queue before its Present), wait/begin the next frame and
// locate its views (published for the game thread through XrLatestViews).
void XrRequest(bool on);
bool XrRunning();
int64_t XrSwapchainFormat();  // the eye swapchains' DXGI format (sRGB 8-bit), 0 = not running
// Render thread, before the original Present. eye0/eye1 = this frame's eye images in PIXEL_SHADER_RESOURCE-compatible
// state COMMON/PRESENT (nullptr: mono -> the back buffer as a screen / to both eyes); `used` = the views the game
// rendered them with (nullptr: the latest located views).
void XrOnPresent(IDXGISwapChain3* sc, ID3D12Resource* eye0, ID3D12Resource* eye1, const EyeViews* used);
// The head camera (stereo/headcam.cpp) registers its recenter here (F8 / SteamVR recenter).
void XrSetRecenterCallback(void (*fn)());
// Any thread: most recently located views (for the eye cameras of the next frame).
EyeViews XrLatestViews();
// Present thread: both eye views located now for the frame begun last (the one the next EndFrame shows); its display time and
// period (ns). False: no frame begun
bool XrFrameViews(EyeViews* out);
bool XrFrameTimes(int64_t* display, int64_t* period);
// Runtime system name (e.g. "SteamVR/OpenXR : <driver>"), empty until the instance exists.
const char* XrSystemName();
// The frustum the game renders the eyes with, measured in HEADSET pixels (the runtime's recommended image over its own
// frustum) - for the HUD layer's size (hud12). False until the first stereo frame.
bool XrRenderSpanPx(float* w, float* h);
// Any thread: locate both eye views for an arbitrary (future) display time. False if not running.
bool XrLocateAt(int64_t displayTime, EyeViews* out);
void XrStatus();
// D-085: the flat 2D screen is placed in front of the head again at the next flat frame (F8 / runtime recenter)
void XrScreenRecenter();

// Motion controllers (OpenXR actions). Physical state only - game meaning is decided by the consumer (vrmap.cpp).
struct HandState {
    bool active = false;                 // controller connected / bound
    bool gripValid = false, aimValid = false;
    Pose grip{}, aim{};                  // LOCAL space, predicted for the frame's display time
    float stick[2] = {0, 0};
    float trigger = 0, squeeze = 0, trackpadForce = 0;
    // GoW 2018 D-305 (v0.2.9): the Valve Index's /input/squeeze/value is the hand around the handle (~1 just from holding
    // it), /input/squeeze/force the real squeeze. With squeezeForce set, `squeeze` above is the force and squeezeTouch the
    // capacitive value
    float squeezeTouch = 0;
    bool squeezeForce = false;
    bool a = false, b = false, stickClick = false, triggerTouch = false;
    bool menu = false;                   // D-236: the controller's own menu button (Quest left = the three lines)
    // Finger curl 0 (open) .. 1 (fist) from the runtime's hand skeleton (XR_EXT_hand_tracking driven by the
    // controller's finger sensing: PSVR2 touch sensors, Index capacitive grip, ...): thumb, index, middle, ring, little.
    float fingerCurl[5] = {0, 0, 0, 0, 0};
    bool fingersValid = false;
};
struct InputSnapshot {
    uint64_t serial = 0;
    bool focused = false;                // session FOCUSED: otherwise every value is neutral
    HandState hand[2];                   // 0 = left, 1 = right
    char profile[2][96] = {};
    int64_t time = 0;
};
InputSnapshot XrInput();
// D-110: any thread - both controllers' grip poses (LOCAL space) for an arbitrary (future) display time; valid[h] false
// for an untracked hand. False: not running / neither hand located.
bool XrLocateHandsAt(int64_t displayTime, Pose grip[2], bool valid[2]);
// Haptics: amplitude 0..1, seconds, frequency (0 = runtime default).
void XrHaptic(int hand, float amplitude, float seconds, float frequency = 0.f);
// D-111: the game's pad rumble (large / small motor 0..1, 0 = off): kept on the controllers until changed (any thread).
void XrRumble(float heavy, float light);
// GoWR owner 2026-11-17 ("import the ps5 dualsense haptics and make it apply if the mod knows that you're playing on psvr2
// sense controllers"): a DualSense adaptive-trigger effect felt through the vibration of one controller (hand 0 = L2 / the
// left trigger, 1 = R2 / the right one) - the fallback when PSVR2Toolkit does not drive the real triggers
// (input/psvr2tk). mode 0 off, 1 feedback, 2 weapon, 3 vibration, 4 multiple-position feedback, 5 slope feedback,
// 6 multiple-position vibration; `data` the effect's 48 parameter bytes (nullptr = off). Any thread
void XrTriggerEffect(int hand, int mode, const uint8_t* data);
bool XrIsPsvr2();  // PS VR2 Sense controllers: a playstation_vr2 system with the Touch profile (SteamVR) - any thread
// Command thread: save the swapchain images of the next submitted frame (what the headset receives) + layer views.
void XrHmdShot(const char* name, int div);

}  // namespace gowvr::vr
