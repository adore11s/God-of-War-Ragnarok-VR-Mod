// Frame allocator capacity for stereo (crash 2026-10-14 in the owner's gameplay session: PassSSSS / PassGammaAdjust
// recording jobs wrote through 0x1200000200 - corrupted memory).
// Render passes take their per-frame constant blocks from frame allocator group 1 (FUN_14037c2e0 -> FUN_140377360(1)):
// a lock-free bump allocator (FUN_141a8bdc0) with NO capacity check, 3 buffers rotated once per GAME frame
// (FUN_1403771a0, "DMAAsyncReset"). R1 records both eyes into the same frame's buffer - twice the traffic. LIVE: title
// 1.78 MB mono -> 3.51 MB double of a 4 MB buffer (88 %); gameplay scenes overran it.
// Fix: the group-1 creation (FUN_1403774f0(group, heap, total size, name, tag, zero, async), called once at game init,
// after this DLL's DllMain) gets its total size multiplied by gowrvr.ini frame_alloc_scale (default 3: 12 MB per
// buffer). Rotation / lifetime unchanged (no extra reuse pressure on the GPU side). FrameAllocWatch logs any group
// whose high-water mark passes 85 % of a buffer.
#include "framealloc.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/log.h"
#include <windows.h>
#include <atomic>
#include <cstring>

namespace gowvr::stereo {
namespace {

// tools/re/hookgen.py 0x1403774f0: mov rax,rsp; mov [rax+8],rcx (7 bytes stolen, position-independent)
constexpr HookSite kFrameAllocCreate{"FrameAllocCreate", 0x1403774f0, 7,
    {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x48, 0x08, 0x55, 0x48, 0x83, 0xec, 0x50, 0x83, 0x79, 0x1c, 0x00}};
constexpr uint64_t kGroups = 0x14377fe90;  // 3 groups x 0x50
constexpr uint64_t kGroup1 = kGroups + 0x50;

using PFN_Create = void(__fastcall*)(uint64_t* group, uint64_t heap, uint32_t size, uint64_t name, uint32_t tag,
                                     char zero, uint8_t async);
PFN_Create o_Create = nullptr;
uint8_t* g_base = nullptr;

void __fastcall hk_Create(uint64_t* group, uint64_t heap, uint32_t size, uint64_t name, uint32_t tag, char zero,
                          uint8_t async) {
    if ((uint8_t*)group == ((uint8_t*)GameVa(kGroup1)) && *(int*)((uint8_t*)group + 0x1c) == 0) {
        const float scale = config::GetFloat("frame_alloc_scale", 3.f);
        const uint64_t want = (uint64_t)((double)size * (scale < 1.f ? 1.f : scale > 8.f ? 8.f : scale));
        const uint32_t scaled = want > 0x7fffffffull ? 0x7fffffffu : (uint32_t)want;
        Log("framealloc: render-pass group 1 %.1f MB -> %.1f MB in total (x%.1f, %u buffers) for two eyes per frame",
            size / 1048576.0, scaled / 1048576.0, scale, async + 2u);
        size = scaled;
    }
    o_Create(group, heap, size, name, tag, zero, async);
}

// ---- GoW 2018 D-223 (the VR cutscene crash: a per-frame array filled per kick overflowed with both eyes) for GoWR ------
// STATIC (2026-10-22): GoWR keeps the same render-object record array - 0x180-byte records, 0x7800 = 30720 of them
// (0xb40000 bytes at *0x143d59940, allocated once by FUN_14047b450 at renderer start), count 0x143d59938 bumped by the
// submission paths (FUN_14047c440 / FUN_14047ec00 / the VisModel and MshTrans paths at 0x14048255d / 0x140488348) and
// reset once per FRAME (FUN_14047bb80 in the frame's reset 0x14037d5e0 - after both eyes in stereo). Unlike 2018 every
// fill tests the capacity (`cmp eax, 0x7800`): no corruption here, but with both eyes in one frame the second eye's
// records were REFUSED once the two together passed 30720 - objects missing from the right eye in dense scenes. The array
// is given render_records_scale (2: one flat frame's worth per eye; at most 2, so a record index stays below 65536) x
// the records: at DLL load (no game thread runs yet, before the renderer exists) the four limits are patched and the
// renderer's one allocation of the array (the `call` at 0x14047b47b in FUN_14047b450, size 0xb40000) is answered with a
// mod-owned array of that size (VirtualAlloc: the game's heap there is a scoped engine heap that may have a budget; the
// game never frees the array). A runtime pointer swap was rejected: the frame's render-prep jobs start at render begin, before the kick.
// gowrvr.ini render_records_scale 1 = off. The frame's peak use is logged (eye 0's part, measured between the eyes).
constexpr uint64_t kRecordsCountVa = 0x143d59938;  // (the array pointer itself: *0x143d59940)
constexpr uint32_t kRecordsGame = 0x7800, kRecordBytes = 0x180;
constexpr uint64_t kRecordLimitSites[] = {0x14047c453, 0x14047ed94, 0x14048255d, 0x140488348};  // cmp eax, imm32
constexpr uint64_t kRecordLimitGetter = 0x14047b4e0;                                            // mov eax, imm32; ret
uint32_t g_recordsCap = kRecordsGame;  // the limits as patched
void* g_records = nullptr;             // the mod's array (g_recordsCap records)
std::atomic<uint32_t> g_recordsPeak0{0};
// FUN_14047b450's `call FUN_140365440(heap, 0xb40000, 0x40, 0)` (5 bytes; DetourCallSite: our function forwards itself)
constexpr HookSite kRecordsAllocCall{"RecordsAlloc", 0x14047b47b, 5,
    {0xe8, 0xc0, 0x9f, 0xee, 0xff, 0x48, 0x89, 0x05, 0xb9, 0xe4, 0x8d, 0x03, 0x45, 0x33, 0xc9, 0x45}};
constexpr uint64_t kHeapAlloc = 0x140365440;
using PFN_HeapAlloc = void*(__fastcall*)(void* heap, uint32_t size, uint32_t align, uint64_t p4);
std::atomic<int> g_recordsGiven{0};
void* __fastcall hk_RecordsAlloc(void* heap, uint32_t size, uint32_t align, uint64_t p4) {
    if (g_records && size == kRecordsGame * kRecordBytes) {
        if (g_recordsGiven.fetch_add(1) < 4)
            Log("records: the renderer's record array is the mod's %u-record array (%p)", g_recordsCap, g_records);
        return g_records;  // (zeroed by VirtualAlloc; the game clears each record as it takes it)
    }
    return ((PFN_HeapAlloc)GameVa(kHeapAlloc))(heap, size, align, p4);
}

bool PatchImm32(uint64_t va, uint8_t opcode, uint32_t expect, uint32_t value) {
    uint8_t* p = (uint8_t*)GameVa(va);
    if (!p || p[0] != opcode) return false;
    uint32_t cur;
    memcpy(&cur, p + 1, 4);
    if (cur != expect) return false;
    DWORD old = 0;
    if (!VirtualProtect(p + 1, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(p + 1, &value, 4);
    VirtualProtect(p + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    return true;
}

void RecordsInstall() {
    const float sc = config::GetFloat("render_records_scale", 2.f);
    const uint32_t scale = sc >= 1.5f ? 2u : 1u;
    if (scale == 1) { Log("records: render-object records as the game has them (render_records_scale 1)"); return; }
    const uint32_t cap = kRecordsGame * scale;
    // all sites first, then patch: either every limit is raised or none
    bool ok = true;
    for (uint64_t va : kRecordLimitSites) {
        const uint8_t* p = (const uint8_t*)GameVa(va);
        uint32_t cur = 0;
        if (p) memcpy(&cur, p + 1, 4);
        ok = ok && p && p[0] == 0x3d && cur == kRecordsGame;
    }
    if (!ok) { Log("records: a record limit site is not as recorded - left as the game has it"); return; }
    void* mem = VirtualAlloc(nullptr, (SIZE_T)cap * kRecordBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { Log("records: %u MB for the record array not available - left as the game has it", cap * kRecordBytes >> 20); return; }
    int n = 0;
    for (uint64_t va : kRecordLimitSites) n += PatchImm32(va, 0x3d, kRecordsGame, cap) ? 1 : 0;
    PatchImm32(kRecordLimitGetter, 0xb8, kRecordsGame, cap);  // (the game's own "how many" getter, no caller found)
    if (n != 4) {  // (cannot happen after the check above; put back what was changed)
        for (uint64_t va : kRecordLimitSites) PatchImm32(va, 0x3d, cap, kRecordsGame);
        PatchImm32(kRecordLimitGetter, 0xb8, cap, kRecordsGame);
        VirtualFree(mem, 0, MEM_RELEASE);
        Log("records: patching the limits failed - left as the game has it");
        return;
    }
    g_records = mem;
    g_recordsCap = cap;
    if (!DetourCallSite(kRecordsAllocCall, (void*)&hk_RecordsAlloc, kHeapAlloc)) {  // the array must come with the limits
        g_records = nullptr;
        g_recordsCap = kRecordsGame;
        for (uint64_t va : kRecordLimitSites) PatchImm32(va, 0x3d, cap, kRecordsGame);
        PatchImm32(kRecordLimitGetter, 0xb8, cap, kRecordsGame);
        VirtualFree(mem, 0, MEM_RELEASE);
        Log("records: the record array allocation could not be taken over - left as the game has it");
        return;
    }
    Log("records: render-object record array %u -> %u records (%.1f MB) for two eyes per frame (2018 D-223)",
        kRecordsGame, cap, cap * (double)kRecordBytes / 1048576.0);
}

}  // namespace

void RecordsNoteEye0() {
    const volatile uint32_t* count = (const volatile uint32_t*)GameVa(kRecordsCountVa);
    if (!count) return;
    const uint32_t c = *count;
    uint32_t p = g_recordsPeak0.load();
    while (c > p && !g_recordsPeak0.compare_exchange_weak(p, c)) {}
    static ULONGLONG tLog = 0;
    const ULONGLONG now = GetTickCount64();
    if (!tLog) tLog = now;
    if (now - tLog >= 60000) {
        tLog = now;
        const uint32_t pk = g_recordsPeak0.exchange(0);
        Log("records: last minute - eye 0 used up to %u render-object records (both eyes ~%u) of %u%s", pk, pk * 2,
            g_recordsCap, pk * 2 > kRecordsGame ? " - above the game's own 30720: the raise is in use" : "");
    }
}

bool FrameAllocInstall() {
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    const bool ok = DetourInstall(kFrameAllocCreate, (void*)&hk_Create, (void**)&o_Create);
    Log("framealloc: group creation hook %s", ok ? "installed" : "FAILED (stereo may overrun the render-pass allocator)");
    RecordsInstall();
    return ok;
}

void FrameAllocWatch() {
    static uint64_t frames = 0;
    if (++frames % 60) return;
    static uint32_t warnedPeak[3] = {0, 0, 0};
    for (int gi = 0; gi < 3; ++gi) {
        const uint8_t* g = ((uint8_t*)GameVa(kGroups + 0x50ull * gi));
        const uint32_t size = *(const uint32_t*)(g + 0x38), peak = *(const uint32_t*)(g + 0x34);
        if (size && peak > size / 100 * 85 && peak > warnedPeak[gi] + size / 20) {
            warnedPeak[gi] = peak;
            Log("framealloc: WARNING group %d peak %.2f MB of a %.2f MB buffer (%.0f %%)", gi, peak / 1048576.0,
                size / 1048576.0, 100.0 * peak / size);
        }
    }
}

}  // namespace gowvr::stereo
