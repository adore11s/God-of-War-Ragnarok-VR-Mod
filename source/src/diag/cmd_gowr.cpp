// GoWR M0 command channel: <game>\gowrvr_logs\cmd.txt is read every 100 ms; each line is one command, and the
// file is deleted after reading. Read-only diagnostics for the static findings in
// reverse_engineering/docs/VR_SEAMS.md (RE-04 / RE-05). The full GoW (2018) command set (diag/cmd.cpp) is ported
// module by module as the anchors behind it are re-derived for GoWR.
//
//   echo <text>             log the text (harness handshake)
//   packets [n]             log the RE-04 frame packet for the next n Presents
//   status                  device / queue / swap chain / present count
//   dump <va> [n]           n bytes (default 64) at a static VA (0x140000000-based) as hex + floats
//   views                   g_views[0..3] and the main view's camera / projection / near / far / type
//   rv                      the main RenderView 0x1439c01b0 (first matrices)
//   vr on|off               OpenXR session (PORT-08) + R1 stereo (ini stereo=0: screen only); F9 toggles it, F8
//                           re-centres the head camera and the flat screen. VR starts by itself
//                           at launch (gowrvr.ini autovr_delay seconds, default 0) unless gowrvr.ini autovr=0 or env
//                           GOWVR_NOAUTOVR=1 (test harness)
//   xr                      OpenXR status
//   mut <yawDeg> [offX] [n] RE-08: rotate/offset the main RenderView camera (copy of view 0) for n builds (default 120)
//   camlog [n]              log the next n main RenderView builds
//   freeze on|off           hold view 0's camera (menu stills)
//   r1observe [n]           log the next n frame-graph kicks with render-side counters
//   r1double [n] [mask]     zero-delta double kick for n frames; hex between-eyes mask (default fb): 1 engine tail,
//                           2 render frame end, 4 full queue + allocator reset (empties object lists), 8 queue count +
//                           render-prep index, 10 render begin, 20 submit eye 0, 40 main contexts begin,
//                           80 eye 1 records into the second chunk-context set
//   shot <name> [div]       back buffer -> gowrvr_logs\shots\<name>.png at 1/div (default 3)
//   shotseq <name> [n]      the next n Presents (default 2) -> <name>_<i>_e<eye>.png (eye = submit's context set)
//   r1vr on|off             R1 stereo alone (continuous double kick, head-tracked eyes); eyes = eye pairing status
//   uiscale <s>             UI (HUD / menus) scale about the centre in stereo frames (default 0.18; D-083; saved, live)
//   screen2d off|on|force   pause menu / loading shown as the flat screen in VR (auto = on)
//   eyehist on|off          per-eye previous camera in the main RenderView (motion vectors / TAA / DLSS per eye)
//   rvprobe [n]             log RenderView blocks eye 1 copied from eye 0
//   fp f1|f3|off|status     first person: toggle F1 (gameplay) / F3 (cutscenes); in VR the right trigger at the head
//                           does the same (tap F1, hold F3)
//   player [dump]           read-only: player object, skeleton, head joint (dump: all joints -> joints_player.txt)
//   vpad on|off             VR controllers merged into the game's pad (XInput user 0) + rumble to them (default on)
//   dlsseyes on|off         per-eye DLSS (eye 1 on Streamline viewport 1, its own history); slcensus [n] = call census
//   mvfix on|off|check      per-eye DLSS motion vectors (mvfix12; the game keeps its previous camera); check = both eyes now
//   viewhead on|off         D-009: the head camera written into view 0 (culling / shadows follow the head)
//   dof on|off              depth of field (vr on turns it off, D-008)
//   overscan <deg> [frames] head camera frustum margin (default 5) and head-pose prediction (default 1 frame)
//   r1eyes <sep>            eye separation in metres for r1double frames (eye 0 -sep/2, eye 1 +sep/2; 0 = off)
//   afr on|off              D-241 AFR rendering: one eye per frame, alternating (gowrvr.ini afr_rendering, live)
//   turn smooth|snap [deg]  F1 turning (gowrvr.ini turn_snap / snap_turn_degrees / turn_speed)
//   set <key> <value>       any gowrvr.ini value (saved; most first-person values are read live)
//   pad <hex> [ms] [lx ly rx ry lt rt]   harness: a pad state (XInput buttons hex) held for ms (default 150)
//   fplook <pitch> [yaw]    diagnostic: the head camera turned (degrees; down < 0)
//   itemdiag [n]            log the objects on / near Kratos' hands for n pose copies (default 600)
//   camoff <right> <up> <back>  diagnostic: view 0's camera moved in its own frame (m; back < 0 = forward)
//   kdump                   diagnostic: Kratos' object / render-component fields changed since the last kdump
//   sharpui on|off|status   the sharp HUD (hud12; gowrvr.ini sharp_ui); `sharpui flat on|off` = also in the flat game
//   foveated 0..3|flat on|off|status  fixed foveated rendering (foveated12; gowrvr.ini foveated_rendering, saved);
//                           `foveated flat on` = the flat game foveated too (desk check)
//   hudprobe [frames]       diagnostic: the UI views marked, each command list's render-target runs logged (hud12)
//   handdump [tag] [n] [ms] diagnostic: both hands' joints + the forearms' twist / bracer joints (game / drawn / bind
//                           pose) -> gowrvr_logs\hands_<tag>.txt; n samples ms apart (playbook 14.13 point 3)
//   bindings                the game's live button per control (GoWR action table)
//   kratos2 hide|show|off   diagnostic: the second (parented) Kratos model collapsed in its drawing / logged
//   crashreport             write a sample crash report (gowrvr_logs\crash_reports, no crash)
//   combattest on|off       diagnostic: the F1 combat rules (holds, time scale, logs) in the flat game - no drawing
//   tsdump [n]              Kratos' time-scale slots for n frames (default 60)
//   watchpos <base> <ptrOff> <off> [slot]  hardware write watchpoint on a Kratos position copy (base 0 creature, 1
//                           object; ptrOff -1 = the base); watchstacks on|off, report, unwatch (GoW 2018 diag/watch)
#include "cmd.h"
#include "../core/addr.h"
#include "../core/log.h"
#include "../core/config.h"
#include "../frame/d3d12_hooks.h"
#include "../vr/xr.h"
#include "../stereo/rvseam.h"
#include "../stereo/r1gowr.h"
#include "../stereo/eyes12.h"
#include "../stereo/headcam_gowr.h"
#include "../stereo/postfx_gowr.h"
#include "../stereo/sleyes.h"
#include "../stereo/mvfix12.h"
#include "../stereo/hud12.h"
#include "../stereo/foveated12.h"
#include "../stereo/skinprev.h"
#include "../input/vpad_gowr.h"
#include "../input/vrmap_gowr.h"
#include "../input/psvr2tk.h"
#include "../fp/fp_gowr.h"
#include "../fp/combat_gowr.h"
#include "../fp/drawplan.h"
#include "shot.h"
#include "crash_gowr.h"
#include "watch.h"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace gowvr::diag {
namespace {

uintptr_t g_base = 0;

// static VA (image base 0x140000000) -> live address
template <class T = uint8_t> T* At(uint64_t va) { return (T*)(((uint8_t*)GameVa(va))); }

bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return (uintptr_t)p + n <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

void DumpBytes(const char* tag, const uint8_t* p, size_t n) {
    if (!Readable(p, n)) {
        Log("%s: %p not readable", tag, (const void*)p);
        return;
    }
    for (size_t o = 0; o < n; o += 16) {
        char hex[64] = {}, flt[96] = {};
        size_t k = 0, fk = 0;
        for (size_t i = 0; i < 16 && o + i < n; ++i) k += sprintf_s(hex + k, sizeof(hex) - k, "%02x", p[o + i]);
        for (size_t i = 0; i + 4 <= 16 && o + i + 4 <= n; i += 4)
            fk += sprintf_s(flt + fk, sizeof(flt) - fk, " %10.4g", *(const float*)(p + o + i));
        Log("%s +%03zx %-32s |%s", tag, o, hex, flt);
    }
}

void LogMat(const char* name, const float* m) {
    Log("  %-14s [%9.4f %9.4f %9.4f %9.4f] [%9.4f %9.4f %9.4f %9.4f] [%9.4f %9.4f %9.4f %9.4f] [%9.4f %9.4f %9.4f %9.4f]",
        name, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
}

void Views() {
    auto views = At<uint8_t*>(0x144032280);  // g_views
    for (int i = 0; i < 4; ++i) Log("views: g_views[%d] = %p", i, (void*)views[i]);
    uint8_t* v = views[0];
    if (!v || !Readable(v, 0x340)) {
        Log("views: view 0 not readable");
        return;
    }
    Log("views: view0 %p type=%llu tan=(%.5f, %.5f) near=%.4f far=%.2f viewport=(%.1f %.1f %.1f %.1f) camera=%p",
        (void*)v, *(unsigned long long*)(v + 0x310), *(float*)(v + 0x2c0), *(float*)(v + 0x2c4), *(float*)(v + 0x2c8),
        *(float*)(v + 0x2cc), *(float*)(v + 0x2d0), *(float*)(v + 0x2d4), *(float*)(v + 0x2d8), *(float*)(v + 0x2dc),
        *(void**)(v + 0x300));
    LogMat("world->view", (float*)(v + 0x10));
    LogMat("projection", (float*)(v + 0xd0));
    LogMat("cam->world", (float*)(v + 0x150));
    LogMat("inverse proj", (float*)(v + 0x190));
}

void Rv() {
    uint8_t* rv = At(0x1439c01b0);  // g_mainRenderView
    if (!Readable(rv, 0x510)) {
        Log("rv: not readable");
        return;
    }
    for (int o = 0; o < 0x200; o += 0x40) {
        char name[32];
        sprintf_s(name, "rv+0x%03x", o);
        LogMat(name, (float*)(rv + o));
    }
}

// Read-only player probe (F1 groundwork): player record DAT_145b923f0 -> +8 transform -> +8 game object, object
// name *(obj+0x38)+2, skeleton = obj+0x1b0: +0xba joint count (short), +0x70 joint name hashes (u64 each, the
// FindJointIndex lookup FUN_1406562a0), +0x90 matrix cache with the world joints at [count + j] (0x40 each, render
// snapshot FUN_140542920), +0x98 per-joint flags, +0x80 frame stamp. Head = the GoW 2018 head hash af26b97f3448d61a.
bool g_playerDumped = false;  // auto: one read-only dump per session once Kratos has a skeleton

void PlayerProbe(bool dump, bool quiet = false) {
    __try {
        // LIVE 2026-10-14 (owner's gameplay): record +8 = the player's transform (world matrix +0x20), its +8 = the game
        // object 'HeroA00' (world matrix +0x60, skeleton +0x1b0, back pointer to the transform +0x198)
        uint8_t* rec = *At<uint8_t*>(0x145b923f0);
        uint8_t* xform = rec ? *(uint8_t**)(rec + 8) : nullptr;
        uint8_t* obj = xform ? *(uint8_t**)(xform + 8) : nullptr;
        if (!obj) {
            if (!quiet) Log("player: no player object (record %p) - title / loading?", (void*)rec);
            return;
        }
        const uint8_t* nameRec = *(uint8_t**)(obj + 0x38);
        const char* name = nameRec ? (const char*)(nameRec + 2) : "?";
        uint8_t* skel = *(uint8_t**)(obj + 0x1b0);
        if (!skel) {
            if (!quiet) Log("player: record %p object %p '%s' has no skeleton", (void*)rec, (void*)obj, name);
            return;
        }
        const int count = *(short*)(skel + 0xba);
        if (quiet && count < 50) return;  // auto mode: wait for a real character skeleton (Kratos ~1000 joints)
        const uint64_t* hashes = *(const uint64_t**)(skel + 0x70);
        const float* cache = *(const float**)(skel + 0x90);
        int head = -1;
        for (int j = 0; j < count; ++j)
            if (hashes[j] == 0xaf26b97f3448d61aull) head = j;
        const float* hw = head >= 0 ? cache + (size_t)(count + head) * 16 : nullptr;
        const float* w0 = cache + (size_t)count * 16;
        using PFN_Bool = bool(__fastcall*)();
        const bool cine = At<std::remove_pointer_t<PFN_Bool>>(0x1403f64b0)();
        Log("player: record %p object %p '%s' skeleton %p joints %d stamp %llu | joint0 (%.3f %.3f %.3f) | head joint %d "
            "(%.3f %.3f %.3f) | cinematic %d", (void*)rec, (void*)obj, name, (void*)skel, count,
            (unsigned long long)*(uint64_t*)(skel + 0x80), w0[12], w0[13], w0[14], head, hw ? hw[12] : 0.f,
            hw ? hw[13] : 0.f, hw ? hw[14] : 0.f, cine);
        if (!dump) return;
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        *wcsrchr(path, L'\\') = 0;
        wcscat_s(path, L"\\gowrvr_logs\\joints_player.txt");
        FILE* f = nullptr;
        if (_wfopen_s(&f, path, L"w") || !f) return;
        const uint8_t* flags = *(const uint8_t**)(skel + 0x98);
        fprintf(f, "# player '%s' joints %d: index hash flags world-x world-y world-z\n", name, count);
        for (int j = 0; j < count; ++j) {
            const float* m = cache + (size_t)(count + j) * 16;
            fprintf(f, "%d %016llx %02x %.4f %.4f %.4f\n", j, (unsigned long long)hashes[j], flags[j], m[12], m[13], m[14]);
        }
        fclose(f);
        g_playerDumped = true;
        Log("player: %d joints written to gowrvr_logs\\joints_player.txt", count);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("player: probe faulted (object changed under it)");
    }
}

// Frame allocator groups (FUN_140377360 / FUN_1403774f0 / per-frame advance FUN_1403771a0, STATIC 2026-10-14):
// 3 groups of 0x50 at 0x14377fe90: [0..2] buffer pointers, +0x18 current index, +0x1c buffer count, +0x30 last frame's
// use, +0x34 high-water mark, +0x38 per-buffer size (bytes). Group 1 = render pass constants (FUN_14037c2e0).
void Allocs() {
    for (int gi = 0; gi < 3; ++gi) {
        const uint8_t* g = At(0x14377fe90 + 0x50ull * gi);
        Log("allocs: group %d buffers %u index %u size %.2f MB last %.2f MB peak %.2f MB (%.0f %% of a buffer)", gi,
            *(uint32_t*)(g + 0x1c), *(uint32_t*)(g + 0x18), *(uint32_t*)(g + 0x38) / 1048576.0,
            *(uint32_t*)(g + 0x30) / 1048576.0, *(uint32_t*)(g + 0x34) / 1048576.0,
            *(uint32_t*)(g + 0x38) ? 100.0 * *(uint32_t*)(g + 0x34) / *(uint32_t*)(g + 0x38) : 0.0);
    }
}

// `watchpos`: the address of a Kratos position copy (0 = not resolved)
uintptr_t HeroPosAddr(int base, int ptrOff, int off) {
    __try {
        uint8_t* hero = fp::FpHeroObject();
        uint8_t* bp = base == 0 ? (hero ? *(uint8_t**)(hero + 0x198) : nullptr) : hero;
        if (bp && ptrOff >= 0) bp = *(uint8_t**)(bp + ptrOff);
        return bp ? (uintptr_t)(bp + off) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void Execute(const std::string& line) {
    char verb[64] = {}, a[128] = {}, b[64] = {};
    int got = sscanf_s(line.c_str(), "%63s %127s %63s", verb, (unsigned)sizeof(verb), a, (unsigned)sizeof(a), b,
                       (unsigned)sizeof(b));
    if (got < 1) return;
    Log("cmd: %s", line.c_str());
    if (!strcmp(verb, "echo")) {
        Log("echo: %s", line.size() > 5 ? line.c_str() + 5 : "");
    } else if (!strcmp(verb, "triggertest")) {  // the PS VR2 adaptive triggers felt without the game's own effect (psvr2tk)
        input::Psvr2TriggerTest();
    } else if (!strcmp(verb, "packets")) {
        d3d::LogPackets(got >= 2 ? atoi(a) : 5);
    } else if (!strcmp(verb, "status")) {
        Log("status: presents=%llu xinput polls=%llu device=%p queue=%p swapchain=%p", (unsigned long long)d3d::PresentCount(), (unsigned long long)input::VpadPolls(),
            (void*)d3d::GameDevice(), (void*)d3d::GameQueue(), (void*)d3d::GameSwapChain());
    } else if (!strcmp(verb, "dump")) {
        uint64_t va = strtoull(a, nullptr, 16);
        size_t n = got >= 3 ? (size_t)strtoul(b, nullptr, 0) : 64;
        if (n > 4096) n = 4096;
        DumpBytes("dump", va >= 0x140000000ull && va < 0x150000000ull ? At(va) : (uint8_t*)va, n);
    } else if (!strcmp(verb, "views")) {
        Views();
    } else if (!strcmp(verb, "rv")) {
        Rv();
    } else if (!strcmp(verb, "vr")) {
        // vr on = OpenXR + stereo (gowrvr.ini stereo=0: the flat game as a screen only)
        const bool on = strcmp(a, "off") != 0;
        static const bool stereo = config::GetFloat("stereo", 1.f) > 0.5f;
        vr::XrRequest(on);
        if (stereo || !on) stereo::R1Vr(on);
        stereo::NoDepthOfField(on);  // D-008
        static const bool viewHead = config::GetFloat("view_head", 1.f) > 0.5f;
        stereo::RvViewHead(on && viewHead);
        stereo::RvUiScale(config::GetFloat("ui_scale", 0.18f));  // D-009: shadow fits / light culling follow the head (A/B: tools/viewheadtest.ps1)
    } else if (!strcmp(verb, "uiscale")) {
        config::SetFloat("ui_scale", got >= 2 ? (float)atof(a) : 0.18f);  // read live (rvseam UiScaleNow)
        stereo::RvUiScale(got >= 2 ? (float)atof(a) : 0.18f);
        if (!stereo::R1VrOn()) stereo::RvUiActive(true);  // flat test: show it on the desktop too
    } else if (!strcmp(verb, "screen2d")) {
        stereo::R1Screen2D(!strcmp(a, "off") ? 0 : !strcmp(a, "force") ? 2 : 1);
    } else if (!strcmp(verb, "eyehist")) {
        stereo::RvEyeHistory(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "rvcensus")) {
        stereo::RvCensus(got >= 2 ? atoi(a) : 16);
    } else if (!strcmp(verb, "rvprobe")) {
        stereo::RvProbe(got >= 2 ? atoi(a) : 3);
    } else if (!strcmp(verb, "fp")) {
        if (!strcmp(a, "f1")) fp::FpToggle(1);
        else if (!strcmp(a, "f3")) fp::FpToggle(3);
        else if (!strcmp(a, "off")) { fp::FpSet(1, false); fp::FpSet(3, false); }
        else if (!strcmp(a, "hidetest")) fp::FpHideTest(strcmp(b, "off") != 0);
        else fp::FpStatus();
    } else if (!strcmp(verb, "allocs")) {
        Allocs();
    } else if (!strcmp(verb, "player")) {
        PlayerProbe(got >= 2 && !strcmp(a, "dump"));
    } else if (!strcmp(verb, "vpad")) {
        input::VpadEnable(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "dlsseyes")) {
        stereo::SlEyesPerEye(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "mvfix")) {
        stereo::MvFixCommand(!strcmp(a, "check") ? 2 : strcmp(a, "off") != 0 ? 1 : 0);
    } else if (!strcmp(verb, "slcensus")) {
        stereo::SlEyesCensus(got >= 2 ? atoi(a) : 12);
    } else if (!strcmp(verb, "viewhead")) {
        stereo::RvViewHead(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "dof")) {
        stereo::NoDepthOfField(strcmp(a, "on") != 0);  // dof on = the game's depth of field
    } else if (!strcmp(verb, "r1vr")) {
        stereo::R1Vr(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "eyes")) {
        stereo::EyesStatus();
    } else if (!strcmp(verb, "overscan")) {
        float m = 5.f;
        int pf = 1;
        sscanf_s(line.c_str(), "%*s %f %d", &m, &pf);
        stereo::HeadcamOverscan(m, pf);
    } else if (!strcmp(verb, "xr")) {
        vr::XrStatus();
    } else if (!strcmp(verb, "mut")) {
        float yaw = 0.f, off = 0.f;
        int n = 120;
        sscanf_s(line.c_str(), "%*s %f %f %d", &yaw, &off, &n);
        stereo::RvMutate(yaw, off, n);
    } else if (!strcmp(verb, "r1observe")) {
        stereo::R1Observe(got >= 2 ? atoi(a) : 10);
    } else if (!strcmp(verb, "r1double")) {
        stereo::R1Double(got >= 2 ? atoi(a) : 300, got >= 3 ? (unsigned)strtoul(b, nullptr, 16) : 0xfbu);
    } else if (!strcmp(verb, "r1eyes")) {
        stereo::R1Eyes(got >= 2 ? (float)atof(a) : 0.f);
    } else if (!strcmp(verb, "shotseq")) {
        ShotRequestSeq(got >= 2 ? a : "seq", 3, got >= 3 ? atoi(b) : 2);
        ShotFlush(5000);
    } else if (!strcmp(verb, "freeze")) {
        stereo::RvFreeze(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "shot")) {
        ShotRequest(got >= 2 ? a : "shot", got >= 3 ? atoi(b) : 3);
        ShotFlush(3000);
    } else if (!strcmp(verb, "camlog")) {
        stereo::RvCamLog(got >= 2 ? atoi(a) : 3);
    } else if (!strcmp(verb, "afr")) {
        config::SetFloat("afr_rendering", strcmp(a, "off") != 0 ? 1.f : 0.f);
        Log("cmd: AFR rendering %s", strcmp(a, "off") != 0 ? "ON" : "off");
    } else if (!strcmp(verb, "turn")) {
        config::SetFloat("turn_snap", !strcmp(a, "snap") ? 1.f : 0.f);
        if (got >= 3) config::SetFloat("snap_turn_degrees", (float)atof(b));
        Log("cmd: turning %s", a);
    } else if (!strcmp(verb, "pad")) {
        unsigned btn = 0;
        int ms = 150;
        float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
        sscanf_s(line.c_str(), "%*s %x %d %f %f %f %f %f %f", &btn, &ms, &lx, &ly, &rx, &ry, &lt, &rt);
        input::PadInject(btn, ms, lx, ly, rx, ry, lt, rt);
    } else if (!strcmp(verb, "padmode")) {  // the F10 / F11 switch from the command file (no key press needed)
        input::SetPadMode(!strcmp(a, "ps") || !strcmp(a, "playstation") || !strcmp(a, "1") ? 1 : 0);
        Log("cmd: pad mode %s", input::PadMode() ? "PlayStation" : "Xbox");
    } else if (!strcmp(verb, "fplook")) {
        stereo::HeadcamLook(got >= 2 ? (float)atof(a) : 0.f, got >= 3 ? (float)atof(b) : 0.f);
    } else if (!strcmp(verb, "camoff")) {
        float r = 0, u = 0, bk = 0;
        sscanf_s(line.c_str(), "%*s %f %f %f", &r, &u, &bk);
        stereo::RvCamOffset(r, u, bk);
    } else if (!strcmp(verb, "kdump")) {
        fp::DrawBodyKDump();
    } else if (!strcmp(verb, "posetiming")) {
        stereo::PoseTiming(got >= 2 ? atoi(a) : 6);
    } else if (!strcmp(verb, "fxcensus")) {
        fp::DrawBodyFxCensus(got >= 2 ? atoi(a) : 8);
    } else if (!strcmp(verb, "sharpui")) {
        stereo::Hud12Command(got >= 2 ? a : "status", got >= 3 ? b : "");
    } else if (!strcmp(verb, "foveated")) {  // foveated 0..3 | flat on|off | status (stereo/foveated12)
        std::string arg = got >= 2 ? a : "status";
        if (got >= 3) arg = arg + " " + b;
        stereo::FovCommand(arg.c_str());
    } else if (!strcmp(verb, "hudprobe")) {
        stereo::Hud12Probe(got >= 2 ? atoi(a) : 2);
    } else if (!strcmp(verb, "handdump")) {  // handdump [tag] [samples] [ms between] (playbook 14.13 point 3)
        int ms = 0;
        char v2[64] = {}, a2[128] = {}, b2[64] = {};
        sscanf_s(line.c_str(), "%63s %127s %63s %d", v2, (unsigned)sizeof(v2), a2, (unsigned)sizeof(a2), b2, (unsigned)sizeof(b2), &ms);
        fp::DrawBodyHandDump(got >= 2 ? a : "hands", got >= 3 ? atoi(b) : 1, ms);
    } else if (!strcmp(verb, "weapon")) {
        fp::CombatLogWeaponNow();
    } else if (!strcmp(verb, "combattest")) {
        fp::CombatTest(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "poshold")) {
        int base = 0, ptrOff = -1, off = 0, frames = 300;
        sscanf_s(line.c_str(), "%*s %d %i %i %d", &base, &ptrOff, &off, &frames);
        fp::CombatPosHold(base, ptrOff, off, frames);
    } else if (!strcmp(verb, "watchpos")) {
        // 2018 D-062 G1 method: a hardware write watchpoint on one of Kratos' position copies (base 0 creature / 1 object,
        // ptrOff -1 = the base itself, else the struct it points to, + off) - `report` lists the writing instructions
        int base = 0, ptrOff = -1, off = 0x50, slot = 0;
        sscanf_s(line.c_str(), "%*s %d %i %i %d", &base, &ptrOff, &off, &slot);
        const uintptr_t addr = HeroPosAddr(base, ptrOff, off);
        if (addr) WatchArm(slot, addr, 4, false);
        else Log("watchpos: not resolved");
    } else if (!strcmp(verb, "watchstacks")) {
        WatchStacks(strcmp(a, "off") != 0);
    } else if (!strcmp(verb, "unwatch")) {
        WatchDisarmAll();
    } else if (!strcmp(verb, "report")) {
        WatchReport();
    } else if (!strcmp(verb, "tsdump")) {
        fp::CombatTsDump(got >= 2 ? atoi(a) : 60);
    } else if (!strcmp(verb, "bindings")) {
        input::LogBindings();
    } else if (!strcmp(verb, "kratos2")) {
        fp::DrawBodyKratos2(got >= 2 && !strcmp(a, "hide") ? 2 : got >= 2 && !strcmp(a, "show") ? 1 : 0);
    } else if (!strcmp(verb, "crashreport")) {
        CrashReportTest();
    } else if (!strcmp(verb, "itemdiag")) {
        fp::DrawBodyItemDiag(got >= 2 ? atoi(a) : 600);
    } else if (!strcmp(verb, "set") && got >= 3) {
        config::SetFloat(a, (float)atof(b));
        Log("cmd: %s = %s", a, b);
    } else if (!strcmp(verb, "recenter")) {
        stereo::HeadcamRecenter();  // the head camera origin and the 2D screen
    } else {
        Log("cmd: unknown '%s'", line.c_str());
    }
}

std::atomic<int> g_vrRequest{-1};  // RequestVr: -1 none, 0 off, 1 on (the Poll thread acts on it)

DWORD WINAPI Poll(void*) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    *wcsrchr(path, L'\\') = 0;
    wcscat_s(path, L"\\gowrvr_logs\\cmd.txt");
    bool autovr = config::GetFloat("autovr", 1.f) > 0.5f;
    if (char env[8] = {}; GetEnvironmentVariableA("GOWVR_NOAUTOVR", env, sizeof(env)) && env[0] == '1') autovr = false;
    // owner 2026-10-10: VR from the start of the game by default (gowrvr.ini autovr_delay = seconds, default 0)
    const int autovrTick = 1 + (int)(10.f * config::GetFloat("autovr_delay", 0.f));
    Log("cmd: autovr %s (%.1f s after launch)", autovr ? "on" : "off", autovrTick / 10.f);
    bool vrOn = false, f8 = false, f9 = false, f10 = false, f11 = false;
    for (int tick = 1;; ++tick) {
        Sleep(100);
        if (tick % 10 == 0) {
            CrashKeepFilter();
            WatchRefreshThreads();  // armed watchpoints on threads created since
            input::ImportWatch();  // GoW 2018 D-287
        }
        // read-only: the first time the player object has a skeleton (gameplay), log it and dump its joints once
        if (!g_playerDumped && tick % 20 == 0) PlayerProbe(true, true);
        if (autovr && tick == autovrTick) {
            Log("cmd: autovr");
            Execute("vr on");
            vrOn = true;
        }
        // F-keys only while a GoWR window (or a SteamVR window, which takes the focus in the headset) is in front
        // (GoW 2018 D-110 M7: they were read globally)
        const bool gameFront = [] {
            DWORD pid = 0;
            HWND w = GetForegroundWindow();
            if (!w || !GetWindowThreadProcessId(w, &pid)) return false;
            if (pid == GetCurrentProcessId()) return true;
            bool ok = false;
            if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                wchar_t img[MAX_PATH];
                DWORD len = MAX_PATH;
                if (QueryFullProcessImageNameW(p, 0, img, &len)) {
                    const wchar_t* name = wcsrchr(img, L'\\');
                    name = name ? name + 1 : img;
                    for (const wchar_t* vr : {L"vrmonitor.exe", L"vrcompositor.exe", L"vrserver.exe", L"vrdashboard.exe",
                                              L"vrwebhelper.exe", L"vrstartup.exe"})
                        if (!_wcsicmp(name, vr)) ok = true;
                }
                CloseHandle(p);
            }
            return ok;
        }();
        const bool k8 = gameFront && (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        const bool k9 = gameFront && (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        if (k8 && !f8) Execute("recenter");
        // D-217: F10 = Xbox pad, F11 = PlayStation pad (the game's button prompts follow)
        const bool k10 = gameFront && (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        const bool k11 = gameFront && (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        if (k10 && !f10) input::SetPadMode(0);
        if (k11 && !f11) input::SetPadMode(1);
        f10 = k10;
        f11 = k11;
        if (const int rq = g_vrRequest.exchange(-1); rq >= 0) {
            vrOn = rq == 1;
            Execute(vrOn ? "vr on" : "vr off");
        }
        if (k9 && !f9) {
            vrOn = !vrOn;
            Execute(vrOn ? "vr on" : "vr off");
        }
        f8 = k8;
        f9 = k9;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path, L"rb") != 0 || !f) continue;
        std::vector<std::string> lines;
        char buf[512];
        while (fgets(buf, sizeof(buf), f)) {
            std::string s = buf;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            if (!s.empty()) lines.push_back(s);
        }
        fclose(f);
        DeleteFileW(path);
        for (auto& l : lines) Execute(l);
    }
}

}  // namespace

void RequestVr(bool on) { g_vrRequest = on ? 1 : 0; }

void StartCommandChannel() {
    g_base = (uintptr_t)GetModuleHandleW(nullptr);
    if (HANDLE h = CreateThread(nullptr, 0, Poll, nullptr, 0, nullptr)) CloseHandle(h);
    Log("cmd: channel gowrvr_logs\\cmd.txt (M0 command set)");
}

}  // namespace gowvr::diag
