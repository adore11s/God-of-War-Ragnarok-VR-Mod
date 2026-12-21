// Per-eye DLSS through NVIDIA Streamline (GoW 2018 D-108 did it with a twin NGX instance; GoWR evaluates DLSS through
// sl.interposer.dll). Streamline keeps DLSS state / history per sl::ViewportHandle, so eye 1 must use its own viewport.
// Census (LIVE 2026-10-10, `slcensus`): per eye, the recording job that records DLSS calls slSetConstants then
// slEvaluateFeature (same thread, viewport 0, the frame token of the game frame - both eyes share it); the evaluate's
// command list belongs to that eye's chunk-context set and the selected set agrees at slSetConstants; resource tags are
// evaluate inputs (no slSetTag calls); slDLSSSetOptions once at setup (viewport 0).
// Per eye (`dlsseyes`, default on): eye 1's constants and evaluate go to viewport kEye1Viewport, every slDLSSSetOptions is
// mirrored to it - Streamline then runs a second DLSS instance with eye 1's own history.
// Census: GoWR.exe's imports slSetTag / slSetConstants / slEvaluateFeature / slGetNewFrameToken and
// the slDLSSSetOptions pointer from slGetFeatureFunction are wrapped; `slcensus N` logs the next N calls of each with the
// thread, the viewport, the command list's chunk-context set and the selected set (who calls what, per eye).
// Layouts (Streamline SDK sl_struct.h): BaseStructure = {next*, StructType (16-byte GUID), size_t version} (32 bytes);
// ViewportHandle = BaseStructure + uint32 value (+0x20). FrameToken = interface with a virtual operator uint32.
#include "sleyes.h"
#include "r1gowr.h"
#include "mvfix12.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/config.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gowvr::stereo {
namespace {

using Result = int;
using PFN_SetTag = Result(__cdecl*)(const void* viewport, const void* tags, uint32_t numTags, void* cmd);
using PFN_SetConstants = Result(__cdecl*)(const void* consts, const void* frame, const void* viewport);
using PFN_Evaluate = Result(__cdecl*)(uint32_t feature, const void* frame, const void** inputs, uint32_t n, void* cmd);
using PFN_NewToken = Result(__cdecl*)(void** token, const uint32_t* frameIndex);
using PFN_GetFeatureFunction = Result(__cdecl*)(uint32_t feature, const char* name, void** fn);
using PFN_DLSSSetOptions = Result(__cdecl*)(const void* viewport, const void* options);

PFN_SetTag o_SetTag = nullptr;
PFN_SetConstants o_SetConstants = nullptr;
PFN_Evaluate o_Evaluate = nullptr;
PFN_NewToken o_NewToken = nullptr;
PFN_GetFeatureFunction o_GetFeatureFunction = nullptr;
PFN_DLSSSetOptions o_DLSSSetOptions = nullptr;

std::atomic<int> g_census[5] = {};  // tag, constants, evaluate, token, dlss options
constexpr uint32_t kEye1Viewport = 1;
std::atomic<bool> g_perEye{true};
std::atomic<uint64_t> g_eye1Evals{0}, g_eye0Evals{0};
std::atomic<ULONGLONG> g_lastDlssEval{0};  // the last DLSS evaluate (feature 0): "the game's DLSS runs" (D-242 gate)
// the jitter each eye's DLSS constants carry (sl::Constants +0x160 jitterOffset): the same sub-pixel phase in both eyes
// of a frame, or different ones (GoW 2018: the phase stepped per eye, eye 0 odd / eye 1 even - sub-pixel edges shimmered)
SRWLOCK g_jitLock = SRWLOCK_INIT;
float g_jit0[2] = {0, 0};
uint32_t g_jit0Token = 0;
uint64_t g_jitFrames = 0, g_jitDiffer = 0;
alignas(16) uint8_t g_vp1[0x28];  // a ViewportHandle (copied from the game's, value = kEye1Viewport)
std::atomic<bool> g_vp1Valid{false};

// eye 1 = a double frame's second eye: the recording runs with the second chunk-context set selected
// D-241 AFR: an eye-1 frame is a single kick in the engine's own set
bool Eye1Now() { return g_perEye.load() && ((R1Doubling() && R1CtxSet() == 1) || R1AfrEye() == 1); }

const void* Eye1Viewport(const void* game) {
    if (!g_vp1Valid.load()) {
        __try {
            memcpy(g_vp1, game, sizeof(g_vp1));
            *(uint32_t*)(g_vp1 + 0x20) = kEye1Viewport;
            *(void**)g_vp1 = nullptr;  // no chain
            g_vp1Valid = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return game; }
    }
    return g_vp1;
}

uint32_t Viewport(const void* vp) {
    uint32_t v = 0xffffffff;
    __try { v = *(const uint32_t*)((const uint8_t*)vp + 0x20); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return v;
}

uint32_t Token(const void* frame) {
    uint32_t v = 0xffffffff;
    __try {
        using PFN = uint32_t(__fastcall*)(const void*);
        v = (*(PFN const*)*(void* const*)frame)(frame);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return v;
}

void Guid(const void* base, char* out, size_t n) {
    const uint8_t* g = (const uint8_t*)base + 8;
    int k = 0;
    __try {
        for (int i = 0; i < 16 && k + 3 < (int)n; ++i) k += sprintf_s(out + k, n - k, "%02x", g[i]);
    } __except (EXCEPTION_EXECUTE_HANDLER) { sprintf_s(out, n, "?"); }
}

// GoWR owner 2026-10-22: "DLSS in native stereo: when I start moving it creates two copies of my body in my left eye,
// misaligned; the right eye is the good copy; no copies when I stand still". The evaluate goes to an eye's DLSS by its
// COMMAND LIST (the chunk-context set it was recorded into), but the constants that precede it (camera, previous-clip
// reprojection, jitter) went by the set SELECTED at the moment of the call (Eye1Now) - a recording job of eye 0 that
// runs late, after the selector already moved on to eye 1, handed eye 0's camera to eye 1's DLSS and left eye 0's DLSS
// with the previous frame's camera motion: a body that moves with the head is then reprojected from the wrong place -
// a second copy in the left eye only, and only while moving. Each thread's last constants are kept, and an evaluate
// whose list belongs to the other eye than the one they were sent to gets them re-sent to ITS viewport first (the
// same thread calls slSetConstants then slEvaluateFeature - census 2026-10-10). gowrvr.ini dlss_consts_by_list 0 = off
struct ConstStash { bool have = false, sentEye1 = false; const void* frame = nullptr; alignas(16) uint8_t c[0x200]; };
thread_local ConstStash t_consts;
// mvfix12: the camera of this thread's last constants (sl::Constants cameraPos / Up / Right / Fwd +0x178..+0x1a7, reset
// +0x1bf; FUN_140ea3c80)
struct CamStash { bool have = false, reset = false; float cam[12] = {}, jitter[2] = {}; };
thread_local CamStash t_cam;
void StashCam(const void* consts) {
    t_cam.have = false;
    __try {
        memcpy(t_cam.cam, (const uint8_t*)consts + 0x178, sizeof(t_cam.cam));
        memcpy(t_cam.jitter, (const uint8_t*)consts + 0x160, sizeof(t_cam.jitter));
        t_cam.reset = ((const uint8_t*)consts)[0x1bf] == 1;
        t_cam.have = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
std::atomic<uint64_t> g_constsResent{0}, g_constsAgreed{0};
bool StashSeh(const void* consts) {
    __try {
        memcpy(t_consts.c, consts, sizeof(t_consts.c));
        *(void**)t_consts.c = nullptr;  // BaseStructure::next: a chained extension may live on the caller's stack - not re-sent
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ConstsByListOn() {
    static std::atomic<ULONGLONG> readAt{0};
    static std::atomic<bool> onA{true};
    if (const ULONGLONG t = GetTickCount64(); t - readAt.load() > 1000) {
        readAt = t;
        onA = config::GetFloat("dlss_consts_by_list", 1.f) > 0.5f;
    }
    return onA.load();
}

bool Census(int i) {
    if (g_census[i].load() <= 0) return false;
    return g_census[i].fetch_sub(1) > 0;
}

Result __cdecl hk_SetTag(const void* viewport, const void* tags, uint32_t numTags, void* cmd) {
    if (Census(0))
        Log("sleyes census: slSetTag vp=%u tags=%u cmd=%p set=%d sel=%d double=%d tid=%lu", Viewport(viewport), numTags, cmd,
            R1ListSet(cmd), R1CtxSet(), R1Doubling(), GetCurrentThreadId());
    return o_SetTag(viewport, tags, numTags, cmd);
}

void JitterNote(const void* consts, const void* frame, bool eye1) {
    if (!consts) return;
    float j[2];
    memcpy(j, (const uint8_t*)consts + 0x160, sizeof(j));
    const uint32_t tok = Token(frame);
    AcquireSRWLockExclusive(&g_jitLock);
    if (!eye1) {
        g_jit0[0] = j[0];
        g_jit0[1] = j[1];
        g_jit0Token = tok ? tok : 1;
        ReleaseSRWLockExclusive(&g_jitLock);
        return;
    }
    // (each eye's kick has its own frame token - LIVE 2026-10-20: never equal - so eye 1 is compared with the last eye 0)
    if (!g_jit0Token) { ReleaseSRWLockExclusive(&g_jitLock); return; }
    g_jit0Token = 0;
    const bool differ = fabsf(j[0] - g_jit0[0]) > 1e-4f || fabsf(j[1] - g_jit0[1]) > 1e-4f;
    ++g_jitFrames;
    if (differ) ++g_jitDiffer;
    const uint64_t n = g_jitFrames, d = g_jitDiffer;
    const float a0 = g_jit0[0], a1 = g_jit0[1];
    ReleaseSRWLockExclusive(&g_jitLock);
    if (n == 30 || n % 5400 == 0)
        Log("dlss: jitter this frame - left eye (%.3f, %.3f) px, right eye (%.3f, %.3f) px: %s (%llu of the last %llu stereo "
            "frames had different phases)", a0, a1, j[0], j[1], differ ? "DIFFERENT phases" : "the same phase",
            (unsigned long long)d, (unsigned long long)n);
}

Result __cdecl hk_SetConstants(const void* consts, const void* frame, const void* viewport) {
    if (Census(1))
        Log("sleyes census: slSetConstants vp=%u frame=%u sel=%d double=%d tid=%lu", Viewport(viewport), Token(frame),
            R1CtxSet(), R1Doubling(), GetCurrentThreadId());
    if (R1Doubling() && Viewport(viewport) == 0) JitterNote(consts, frame, R1CtxSet() == 1);
    const bool toEye1 = Eye1Now() && Viewport(viewport) == 0;
    t_consts.have = false;
    if (consts && Viewport(viewport) == 0) StashCam(consts);
    if ((R1Doubling() || R1AfrEye() >= 0) && consts && Viewport(viewport) == 0 && ConstsByListOn() && StashSeh(consts)) {
        t_consts.have = true;
        t_consts.sentEye1 = toEye1;
        t_consts.frame = frame;
    }
    if (toEye1) return o_SetConstants(consts, frame, Eye1Viewport(viewport));
    return o_SetConstants(consts, frame, viewport);
}

Result __cdecl hk_Evaluate(uint32_t feature, const void* frame, const void** inputs, uint32_t n, void* cmd) {
    if (Census(2)) {
        char line[600];
        int len = sprintf_s(line, "sleyes census: slEvaluateFeature feature=%u frame=%u inputs=%u cmd=%p set=%d sel=%d "
                                  "double=%d tid=%lu |", feature, Token(frame), n, cmd, R1ListSet(cmd), R1CtxSet(),
                            R1Doubling(), GetCurrentThreadId());
        for (uint32_t i = 0; i < n && i < 6 && len < 500; ++i) {
            char g[40];
            Guid(inputs[i], g, sizeof(g));
            len += sprintf_s(line + len, sizeof(line) - len, " [%u] guid=%s v=%u", i, g, Viewport(inputs[i]));
        }
        Log("%s", line);
    }
    if (feature == 0) g_lastDlssEval = GetTickCount64();
    const int set = R1ListSet(cmd);
    if (feature == 0 && t_consts.have && set >= 0 && n > 0 && Viewport(inputs[0]) == 0) {
        const bool evalEye1 = g_perEye.load() && (set == 1 || (set == 0 && R1AfrEye() == 1));
        if (evalEye1 != t_consts.sentEye1) {
            o_SetConstants(t_consts.c, t_consts.frame, evalEye1 ? Eye1Viewport(inputs[0]) : inputs[0]);
            const uint64_t k = ++g_constsResent;
            if (k <= 10 || k % 3600 == 0)
                Log("sleyes: eye %d's DLSS constants had gone to eye %d's DLSS (the selector had moved on) - re-sent to its own "
                    "viewport before its evaluate (#%llu, %llu agreed)", evalEye1 ? 1 : 0, evalEye1 ? 0 : 1,
                    (unsigned long long)k, (unsigned long long)g_constsAgreed.load());
        } else if (++g_constsAgreed == 3600) {
            Log("sleyes: DLSS constants and evaluates agree on the eye (3600 evaluates, %llu re-sent)",
                (unsigned long long)g_constsResent.load());
        }
    }
    t_consts.have = false;
    // mvfix12: each eye's own DLSS gets motion vectors with that eye's own camera motion (a corrected copy)
    const void* fixed[16];
    if (feature == 0 && g_perEye.load() && set >= 0 && n > 0 && n <= 16 && Viewport(inputs[0]) == 0) {
        memcpy(fixed, inputs, n * sizeof(void*));
        if (MvFixBeforeEvaluate(cmd, (set == 1 || R1AfrEye() == 1) ? 1 : 0, fixed, n, t_cam.have ? t_cam.cam : nullptr,
                                t_cam.have ? t_cam.jitter : nullptr, t_cam.reset))
            inputs = fixed;
    }
    t_cam.have = false;
    if (g_perEye.load() && (set == 1 || (set == 0 && R1AfrEye() == 1)) && n > 0 && n <= 16 && Viewport(inputs[0]) == 0) {
        const void* local[16];
        memcpy(local, inputs, n * sizeof(void*));
        local[0] = Eye1Viewport(inputs[0]);
        const uint64_t k = ++g_eye1Evals;
        if (k == 1 || k % 3600 == 0)
            Log("sleyes: eye 1 DLSS on viewport %u (#%llu; eye 0 #%llu)", kEye1Viewport, (unsigned long long)k,
                (unsigned long long)g_eye0Evals.load());
        return o_Evaluate(feature, frame, local, n, cmd);
    }
    if (set == 0) ++g_eye0Evals;
    return o_Evaluate(feature, frame, inputs, n, cmd);
}

Result __cdecl hk_NewToken(void** token, const uint32_t* frameIndex) {
    const Result r = o_NewToken(token, frameIndex);
    if (Census(3))
        Log("sleyes census: slGetNewFrameToken index=%d -> %u sel=%d double=%d tid=%lu", frameIndex ? (int)*frameIndex : -1,
            token && *token ? Token(*token) : 0u, R1CtxSet(), R1Doubling(), GetCurrentThreadId());
    return r;
}

Result __cdecl hk_DLSSSetOptions(const void* viewport, const void* options) {
    if (Census(4))
        Log("sleyes census: slDLSSSetOptions vp=%u sel=%d double=%d tid=%lu", Viewport(viewport), R1CtxSet(), R1Doubling(),
            GetCurrentThreadId());
    const Result r = o_DLSSSetOptions(viewport, options);
    if (Viewport(viewport) == 0) {  // eye 1's instance gets the same options
        const Result r1 = o_DLSSSetOptions(Eye1Viewport(viewport), options);
        Log("sleyes: DLSS options mirrored to viewport %u (result %d / %d)", kEye1Viewport, r, r1);
    }
    return r;
}

Result __cdecl hk_GetFeatureFunction(uint32_t feature, const char* name, void** fn) {
    const Result r = o_GetFeatureFunction(feature, name, fn);
    if (r == 0 && fn && *fn && name && !strcmp(name, "slDLSSSetOptions")) {
        o_DLSSSetOptions = (PFN_DLSSSetOptions)*fn;
        *fn = (void*)&hk_DLSSSetOptions;
        Log("sleyes: slDLSSSetOptions wrapped (feature %u)", feature);
    }
    return r;
}

}  // namespace

bool SlEyesInstall() {
    HMODULE exe = GetModuleHandleW(nullptr);
    const char* lib = "sl.interposer.dll";
    const bool a = PatchImport(exe, lib, "slSetTag", (void*)&hk_SetTag, (void**)&o_SetTag);
    const bool b = PatchImport(exe, lib, "slSetConstants", (void*)&hk_SetConstants, (void**)&o_SetConstants);
    const bool c = PatchImport(exe, lib, "slEvaluateFeature", (void*)&hk_Evaluate, (void**)&o_Evaluate);
    const bool d = PatchImport(exe, lib, "slGetNewFrameToken", (void*)&hk_NewToken, (void**)&o_NewToken);
    const bool e = PatchImport(exe, lib, "slGetFeatureFunction", (void*)&hk_GetFeatureFunction, (void**)&o_GetFeatureFunction);
    Log("sleyes: Streamline imports wrapped tag=%d constants=%d evaluate=%d token=%d getFeatureFunction=%d", a, b, c, d, e);
    return a && b && c && d && e;
}

bool SlEyesDlssActive() { return GetTickCount64() - g_lastDlssEval.load() < 2000; }

void SlEyesPerEye(bool on) {
    g_perEye = on;
    Log("sleyes: per-eye DLSS %s", on ? "ON (eye 1 on its own viewport / history)" : "off (both eyes on the game's viewport)");
}

void SlEyesCensus(int n) {
    for (auto& c : g_census) c = n;
    Log("sleyes: census of the next %d calls of each Streamline entry", n);
}

}  // namespace gowvr::stereo
