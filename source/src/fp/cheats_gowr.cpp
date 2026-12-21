// GoWR owner 2026-12-09: the ENABLE CHEATS window's cheats - damage and health multipliers, each up to Invincible (the
// maths and the decompile: fp/cheatrules.h). One hook: the game's meter setter FUN_140b1e360(node, value), the place every
// meter change of every creature ends (FUN_140b1df80 -> FUN_140d55310 -> FUN_140d556d0, its only caller). At the game's
// defaults (100 % / 100 %) it passes every call through unchanged.
//  - the player = the player record's game object (*(0x145b923f0) -> +8 -> +8) +0x198 (the creature, type 2 at +0x14):
//    Kratos, or Atreus while you play him
//  - an enemy = a creature the game's own hostility test puts against the player (FUN_140b5c100(creature, the player's
//    creature) - the faction table the game's FindEnemies reads): companions (Atreus, Freya, Mimir ...) never are
// Installed in DllMain, before the owner's dev plugin (gowrvr_dev.dll, dev_plugin=1) loads: its god mode then finds the
// setter taken and uses its own 5 ms give-back instead - both work, stacked.
#include "cheats_gowr.h"
#include "cheatrules.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/log.h"
#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <cstdint>

namespace gowvr::fp {
namespace {

// GoWR.exe FUN_140b1e360: push rsi; sub rsp,0x70; cmp byte [rcx+0x61],0 (6 bytes stolen; the dev tool's site)
constexpr HookSite kMeterSet{"MeterSet", 0x140b1e360, 6,
                             {0x40, 0x56, 0x48, 0x83, 0xec, 0x70, 0x80, 0x79, 0x61, 0x00, 0x48, 0x8b, 0xf1, 0x44, 0x0f, 0x29}};
using PFN_MeterSet = void(__fastcall*)(uint8_t* node, float value);
PFN_MeterSet o_meterSet = nullptr;
constexpr uint64_t kPlayerRecordVa = 0x145b923f0;
constexpr uint64_t kIsHostile = 0x140b5c100;
using PFN_IsHostile = bool(__fastcall*)(uint8_t* a, uint8_t* b);

std::atomic<bool> g_hooked{false};
std::atomic<int> g_damagePct{100}, g_healthPct{100};
std::atomic<ULONGLONG> g_readAt{0};
uint64_t g_healthHash = 0;
std::atomic<uint64_t> g_playerHits{0}, g_playerSaved{0}, g_enemyHits{0}, g_enemyDowned{0};

// the game's name hash (as the dev tool's / combat_gowr's MeterNameHash)
uint64_t NameHash(const char* s) {
    uint64_t h = 0;
    for (; *s; ++s) {
        uint8_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 0x20);
        h = (c + h) * 0x401ull;
        h ^= h >> 6;
    }
    return h;
}

int ReadPct(const char* key) { return cheats::StepValue(cheats::StepIndex(config::GetFloat(key, 100.f))); }

// gowrvr.ini read again at most once a second (a hand edit while the game runs), by whichever thread comes first
void Refresh() {
    const ULONGLONG now = GetTickCount64(), at = g_readAt.load(std::memory_order_relaxed);
    if (at && now - at < 1000) return;
    ULONGLONG expected = at;
    if (!g_readAt.compare_exchange_strong(expected, now)) return;
    const int d = ReadPct("cheat_damage"), h = ReadPct("cheat_health");
    const int od = g_damagePct.exchange(d), oh = g_healthPct.exchange(h);
    if ((od != d || oh != h) && at)
        Log("cheats: damage %d %%, health %d %% (gowrvr.ini; -1 = Invincible)", d, h);
}

uint8_t* PlayerCreature() {
    uint8_t* rec = *(uint8_t**)GameVa(kPlayerRecordVa);
    uint8_t* xf = rec ? *(uint8_t**)(rec + 8) : nullptr;
    uint8_t* obj = xf ? *(uint8_t**)(xf + 8) : nullptr;
    uint8_t* cr = obj ? *(uint8_t**)(obj + 0x198) : nullptr;
    return cr && *(int32_t*)(cr + 0x14) == 2 ? cr : nullptr;
}
uint8_t* PlayerCreatureSeh() {
    __try {
        return PlayerCreature();
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// ---- GoWR owner 2026-12-09 evening ("i just put myself during fight like invicible and i still died"): the deaths that do
// not go through the health bar (fp/cheatrules.h StopDeath: the life state machine, decompiled). GoWR.exe FUN_14099fcb0 "may
// this creature die?" (rcx the creature, rdx its life record; 1 = yes - the Lua KillPlayer, the gentle kills and the kill
// requests 1 .. 3 ask it), FUN_140d3ca40 "die now" (every death: the health zeroed, state 1 -> 2, the death move) and
// FUN_140d3cf40 "the death's end" (state 3). With Invincible, for the player: "no", and the two are skipped - unless he is
// falling (a pit / a kill zone: the game must kill him to put him back). Each stopped / let-through death is logged with the
// game function that asked for it
constexpr HookSite kMayDie{"MayDie", 0x14099fcb0, 7,
                           {0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x08, 0x55, 0x56, 0x57, 0x48, 0x81, 0xec, 0x80, 0x00, 0x00}};
constexpr HookSite kDieNow{"DieNow", 0x140d3ca40, 5,
                           {0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57}};
constexpr HookSite kDeathFinish{"DeathFinish", 0x140d3cf40, 5,
                                {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x83}};
using PFN_MayDie = uint64_t(__fastcall*)(uint8_t* creature, uint8_t* life);
using PFN_Die = void(__fastcall*)(uint8_t* creature, uint8_t* life);
PFN_MayDie o_mayDie = nullptr;
PFN_Die o_dieNow = nullptr, o_deathFinish = nullptr;
std::atomic<bool> g_deathHooks{false};
SRWLOCK g_fallLock = SRWLOCK_INIT;
cheats::FallHistory g_fall;  // under g_fallLock
std::atomic<ULONGLONG> g_fallAt{0};
std::atomic<uint64_t> g_deathsStopped{0}, g_deathsLet{0};
double QpcMsNow() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return (double)q.QuadPart * 1000.0 / (double)f.QuadPart;
}
bool PlayerHeightSeh(float* y) {
    __try {
        uint8_t* cr = PlayerCreature();
        if (!cr) return false;
        *y = *(const float*)(cr + 0x54);  // the creature's matrix (+0x20), row 3 = its place; y up
        return *y == *y;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// a height sample every 50 ms while Invincible (any thread: from the meter setter, which the game calls ~1500 times a second)
void FallSample(bool now) {
    const ULONGLONG t = GetTickCount64(), at = g_fallAt.load(std::memory_order_relaxed);
    if (!now && t - at < 50) return;
    g_fallAt.store(t, std::memory_order_relaxed);
    float y;
    if (!PlayerHeightSeh(&y)) return;
    AcquireSRWLockExclusive(&g_fallLock);
    g_fall.Add(QpcMsNow(), y);
    ReleaseSRWLockExclusive(&g_fallLock);
}
float FallDrop() {
    FallSample(true);
    AcquireSRWLockShared(&g_fallLock);
    const float d = g_fall.Drop(QpcMsNow());
    ReleaseSRWLockShared(&g_fallLock);
    return d;
}
uint64_t GameAddr(uintptr_t p) { return (uint64_t)(p - (uintptr_t)GetModuleHandleW(nullptr) + 0x140000000ull); }
// the player's death asked through `path`: stop it (true) or let it be
bool StopPlayerDeath(uint8_t* creature, const char* path, uintptr_t caller) {
    Refresh();
    if (g_healthPct.load(std::memory_order_relaxed) != cheats::kInvincible || !creature) return false;
    uint8_t* player = PlayerCreatureSeh();
    if (!player || creature != player) return false;
    const float fall = FallDrop();
    const bool stop = cheats::StopDeath(cheats::kInvincible, true, fall);
    (stop ? g_deathsStopped : g_deathsLet).fetch_add(1);
    static std::atomic<int> logs{0};
    if (logs.fetch_add(1) < 40)
        Log("cheats: Invincible - the game's %s for the player %s (asked from %llx; down %.1f m in the last 1.5 s%s)", path,
            stop ? "STOPPED" : "let through", (unsigned long long)GameAddr(caller), fall, stop ? "" : ": falling - a pit / a kill zone");
    return stop;
}
uint64_t __fastcall hk_MayDie(uint8_t* creature, uint8_t* life) {
    if (StopPlayerDeath(creature, "may-die check (FUN_14099fcb0)", (uintptr_t)_ReturnAddress())) return 0;
    return o_mayDie(creature, life);
}
void __fastcall hk_DieNow(uint8_t* creature, uint8_t* life) {
    if (StopPlayerDeath(creature, "die-now (FUN_140d3ca40)", (uintptr_t)_ReturnAddress())) return;
    o_dieNow(creature, life);
}
void __fastcall hk_DeathFinish(uint8_t* creature, uint8_t* life) {
    if (StopPlayerDeath(creature, "death's end (FUN_140d3cf40)", (uintptr_t)_ReturnAddress())) return;
    o_deathFinish(creature, life);
}

float CheatValue(uint8_t* node, float value) {
    Refresh();
    const int dp = g_damagePct.load(std::memory_order_relaxed), hp = g_healthPct.load(std::memory_order_relaxed);
    if (dp == 100 && hp == 100) return value;  // the game's defaults: untouched
    __try {
        if (!node || *(const uint64_t*)(node + 0x20) != g_healthHash) return value;
        const float cur = *(const float*)(node + 0x28);
        if (!(value < cur)) return value;  // only a drop (NaN-safe)
        uint8_t* cr = *(uint8_t**)(node + 0x10);
        uint8_t* player = PlayerCreature();
        if (!cr || !player) return value;
        if (cr == player) {
            if (hp == 100) return value;
            const float nv = cheats::PlayerHealthValue(cur, value, hp);
            g_playerHits.fetch_add(1, std::memory_order_relaxed);
            if (value <= 0.f && nv > 0.f) g_playerSaved.fetch_add(1, std::memory_order_relaxed);
            return nv;
        }
        if (dp == 100 || !((PFN_IsHostile)GameVa(kIsHostile))(cr, player)) return value;
        const float nv = cheats::EnemyHealthValue(cur, value, dp);
        g_enemyHits.fetch_add(1, std::memory_order_relaxed);
        if (nv <= 0.f && value > 0.f) g_enemyDowned.fetch_add(1, std::memory_order_relaxed);
        return nv;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return value;
    }
}

std::atomic<uint64_t> g_calls{0};
void __fastcall hk_MeterSet(uint8_t* node, float value) {
    g_calls.fetch_add(1, std::memory_order_relaxed);
    o_meterSet(node, CheatValue(node, value));
    if (g_healthPct.load(std::memory_order_relaxed) == cheats::kInvincible && g_deathHooks.load(std::memory_order_relaxed))
        FallSample(false);  // (the player's height, every 50 ms: is he falling when a death is asked for)
    {   // (diagnostic, 2026-12-09: how often the game sets a meter - once, 20 s after the first call)
        static std::atomic<ULONGLONG> first{0};
        static std::atomic<bool> told{false};
        const ULONGLONG t = GetTickCount64();
        ULONGLONG z = 0;
        first.compare_exchange_strong(z, t);
        if (!told.load(std::memory_order_relaxed) && t - first.load() > 20000 && !told.exchange(true))
            Log("cheats: the game set a meter %llu times in %llu s (%.0f a second) - every call passes the hook",
                (unsigned long long)g_calls.load(), (unsigned long long)(t - first.load()) / 1000ull,
                (double)g_calls.load() * 1000.0 / (double)(t - first.load()));
    }
    // the counts now and then (any thread; a relaxed check)
    static std::atomic<ULONGLONG> lastNote{0};
    const ULONGLONG now = GetTickCount64(), was = lastNote.load(std::memory_order_relaxed);
    if (now - was > 30000 && (g_playerHits.load(std::memory_order_relaxed) || g_enemyHits.load(std::memory_order_relaxed))) {
        ULONGLONG e = was;
        if (lastNote.compare_exchange_strong(e, now))
            Log("cheats: damage %d %%, health %d %% - hits on the player changed %llu (%llu of them would have emptied the bar), "
                "hits on enemies changed %llu (%llu of them took one down)", g_damagePct.load(), g_healthPct.load(),
                (unsigned long long)g_playerHits.load(), (unsigned long long)g_playerSaved.load(),
                (unsigned long long)g_enemyHits.load(), (unsigned long long)g_enemyDowned.load());
    }
}

void Store(const char* key, std::atomic<int>& slot, int pct) {
    pct = cheats::StepValue(cheats::StepIndex((float)pct));
    slot = pct;
    config::SetFloat(key, (float)pct);
    g_readAt = GetTickCount64();  // (the ini holds it now: no stale read-back in the next second)
}

}  // namespace

bool CheatsInstall() {
    g_healthHash = NameHash("Health");
    g_damagePct = ReadPct("cheat_damage");
    g_healthPct = ReadPct("cheat_health");
    g_readAt = GetTickCount64();
    g_hooked = DetourInstall(kMeterSet, (void*)&hk_MeterSet, (void**)&o_meterSet);
    Log("cheats: the game's meter setter %s - damage %d %%, health %d %% (gowrvr.ini cheat_damage / cheat_health; 100 = the "
        "game's, -1 = Invincible; the VR panel's ENABLE CHEATS window)", g_hooked.load() ? "hooked" : "NOT hooked (no cheats)",
        g_damagePct.load(), g_healthPct.load());
    // GoWR 2026-12-09 evening: the deaths that do not go through the health bar (Invincible: none but a fall)
    const bool a = DetourInstall(kMayDie, (void*)&hk_MayDie, (void**)&o_mayDie);
    const bool b = DetourInstall(kDieNow, (void*)&hk_DieNow, (void**)&o_dieNow);
    const bool c = DetourInstall(kDeathFinish, (void*)&hk_DeathFinish, (void**)&o_deathFinish);
    g_deathHooks = a && b && c;
    Log("cheats: the game's death functions %s (may-die %d, die-now %d, the death's end %d) - Invincible stops the player's "
        "deaths but a fall", g_deathHooks.load() ? "hooked" : "NOT all hooked", (int)a, (int)b, (int)c);
    return g_hooked;
}

int CheatDamagePct() { return g_damagePct.load(); }
int CheatHealthPct() { return g_healthPct.load(); }
void CheatSetDamagePct(int pct) {
    Store("cheat_damage", g_damagePct, pct);
    Log("cheats: damage multiplier %d %% (-1 = Invincible: every hit takes an enemy to its minimum)", g_damagePct.load());
}
void CheatSetHealthPct(int pct) {
    Store("cheat_health", g_healthPct, pct);
    Log("cheats: health multiplier %d %% (-1 = Invincible: no hit takes the player's health)", g_healthPct.load());
}
void CheatsRestoreDefaults() {
    config::SetFloats({{"cheat_damage", 100.f}, {"cheat_health", 100.f}});
    g_damagePct = 100;
    g_healthPct = 100;
    g_readAt = GetTickCount64();
    Log("cheats: restored to the game's defaults (damage 100 %%, health 100 %%)");
}
bool CheatsHooked() { return g_hooked.load(); }

}  // namespace gowvr::fp
