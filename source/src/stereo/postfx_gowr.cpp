// VR comfort post-effect policy (GoW 2018 D-008): depth of field off - there is no in-game setting for it.
// FUN_1404dd6f0(rv, flag) runs inside the kick (RenderViews_Rebuild 0x14038c360) and writes the post-effect constant
// block 0x142513050..0x14251307f: +0x50 = DoF enable (1.0 / 0.0 from the camera's DoF flag & settings +0x2e5),
// +0x64 = circle-of-confusion scale (multiplied by that enable). With the camera's DoF off the engine writes 0 to both
// - forcing both to 0 after it runs is exactly the engine's own "DoF disabled" state (as 0x141188b50 / 0x141188b60 in
// GoW 2018). STATIC: reverse_engineering FUN_1404dd6f0 (decompiled lines ~1083-1118).
#include "postfx_gowr.h"
#include "../core/addr.h"
#include "../core/detour.h"
#include "../core/log.h"
#include <windows.h>
#include <atomic>

namespace gowvr::stereo {
namespace {

// tools/re/hookgen.py 0x1404dd6f0: push rbp; push rbx; push rsi; push r13 (6 bytes stolen)
constexpr HookSite kPostFxParams{"PostFxParams", 0x1404dd6f0, 6,
    {0x40, 0x55, 0x53, 0x56, 0x41, 0x55, 0x48, 0x8d, 0xac, 0x24, 0x18, 0xee, 0xff, 0xff, 0xb8, 0xe8}};
constexpr uint64_t kDofEnable = 0x142513050, kDofCocScale = 0x142513064;

using PFN_PostFx = void(__fastcall*)(uint8_t* rv, uint8_t flag);
PFN_PostFx o_PostFx = nullptr;
uint8_t* g_base = nullptr;
std::atomic<bool> g_noDof{false};
std::atomic<uint64_t> g_forced{0};

void __fastcall hk_PostFx(uint8_t* rv, uint8_t flag) {
    o_PostFx(rv, flag);
    if (!g_noDof.load()) return;
    float* en = (float*)(((uint8_t*)GameVa(kDofEnable)));
    float* coc = (float*)(((uint8_t*)GameVa(kDofCocScale)));
    if (*en != 0.f || *coc != 0.f) ++g_forced;
    *en = 0.f;
    *coc = 0.f;
}

}  // namespace

bool PostFxInstall() {
    static bool done = false;
    if (done) return true;
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    done = DetourInstall(kPostFxParams, (void*)&hk_PostFx, (void**)&o_PostFx);
    Log("postfx: post-effect constants hook %s", done ? "installed" : "FAILED (depth of field stays the game's)");
    return done;
}

void NoDepthOfField(bool on) {
    g_noDof = on;
    Log("postfx: depth of field %s (frames where DoF was active and forced off so far: %llu)", on ? "OFF" : "game default",
        (unsigned long long)g_forced.load());
}

}  // namespace gowvr::stereo
