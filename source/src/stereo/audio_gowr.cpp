// GoWR port of GoW 2018 D-159 (the sound listener = the head in F1 / F3) and D-162 (Kratos' own sounds centred in F1) -
// stereo/mutate.cpp there; rules, defaults and log lines as 2018.
//
// D-159 (owner 2018: "the 8D audio doesn't work as I wanted - I want it based on where I look: standing still, a voice
// is always in my left ear even when I look at it"). GoWR (STATIC 2026-10-20, docs/RE_AUDIO_WALLS.md): Wwise 2021.1 has
// no SetListenerPosition - the listener is game object 0 ("Primary Listener", the only default listener). Once a
// frame the WWiseServer job (FUN_140642aa0) builds its transform from the game camera and calls
// AK::SoundEngine::SetPosition 0x141740b20 (id, AkSoundPosition*, flags; reads only rcx / rdx / r8b - a C hook is
// exact). AkSoundPosition = front (x y z), top (x y z), position (x y z) in Wwise space = the game's mirrored in x (the
// game's converter FUN_1403bfaa0: position (-x, y, z), front = mirror(-back)). In F1 / F3 the camera is the game's
// third-person camera, which does not turn with the headset, so the hook hands Wwise the head camera instead (the eye
// midpoint view 0 got this frame, rvseam RvHeadCamera), by 2018's formula (front horizontal, top (0, 1, 0)). The game's
// own distance positions (the listener's +0xb0 .. +0xe0) are left alone. gowrvr.ini audio_head_f1 / audio_head_f3 0 =
// the game's listener.
//
// D-162 (owner 2018: "8D audio - Kratos' grunts and attacks should not be 8D in F1"): with the listener on the head,
// Kratos' own sounds came from his emitters around the headset and panned as the player turned the head. 2018 sent one
// more SetPosition after the game's per-emitter update. GoWR: the per-frame emitter position goes through the sound
// propagation path (FUN_140639870 -> ... -> SetMultiplePositions 0x141748ac0 with one virtual source per portal path),
// so an extra SetPosition would be overwritten in the same update. Instead every emitter position update of an
// emitter owned by Kratos (or an item hanging on him - the axe while not thrown, the shield) records the emitter's game
// object id (emitter +0x1a8, owner emitter +0x28), and the SetPosition / SetMultiplePositions calls for those ids are
// handed one position 0.25 m (audio_self_ahead) straight in front of the head listener, facing as the head - heard
// centred, in both ears. F1 only; gowrvr.ini audio_self_centre 0 = off.
#include "audio_gowr.h"
#include "punchsound.h"
#include "rvseam.h"
#include "../fp/fp_gowr.h"
#include "../fp/combat_gowr.h"
#include "../fp/drawplan.h"
#include "../input/vpad_gowr.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/log.h"
#include <windows.h>
#include <intrin.h>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>

namespace gowvr::stereo {
namespace {

// tools/re/hookgen.py: mov [rsp+0x10], rbx (5 bytes) / mov [rsp+8], rbx (5) / mov r11, rsp; push rbp; push rbx (5)
constexpr HookSite kWwiseSetPosition{"WwiseSetPosition", 0x141740b20, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x40, 0x41}};
constexpr HookSite kWwiseSetMultiplePositions{"WwiseSetMultiplePositions", 0x141748ac0, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57}};
constexpr HookSite kEmitterSetPosition{"EmitterSetPosition", 0x140639870, 5,
    {0x4c, 0x8b, 0xdc, 0x55, 0x53, 0x49, 0x8d, 0xab, 0x28, 0xfe, 0xff, 0xff, 0x48, 0x81, 0xec, 0xc8}};
constexpr uint64_t kPlayerRecord = 0x145b923f0;

using PFN_SetPosition = int(__fastcall*)(uint64_t id, const float* pos, uint8_t flags);
using PFN_SetMultiple = int(__fastcall*)(uint64_t id, const float* arr, uint16_t n, int type, uint8_t flags);
using PFN_Emitter = void(__fastcall*)(uint8_t* e);
PFN_SetPosition o_setPosition = nullptr;
PFN_SetMultiple o_setMultiple = nullptr;
PFN_Emitter o_emitter = nullptr;
int g_audioHeadF1 = -1, g_audioHeadF3 = -1, g_selfCentre = -1;

// the head as an AkSoundPosition (front, top, position in Wwise space), by the game's own formula
bool HeadListenerPose(float p[9]) {
    Mat4 hw;
    if (!RvHeadCamera(&hw)) return false;
    // the back row's horizontal part gives the facing; looking almost straight down / up it vanishes - then the up
    // row's horizontal part does (looking down the up row points forward, looking up it points back)
    float bx = hw.m[2][0], bz = hw.m[2][2];
    if (bx * bx + bz * bz < 0.04f) {
        const float s = hw.m[2][1] > 0.f ? -1.f : 1.f;
        bx = s * hw.m[1][0];
        bz = s * hw.m[1][2];
    }
    const float l = sqrtf(bx * bx + bz * bz);
    const float* t = hw.m[3];
    if (!(l > 1e-3f) || !std::isfinite(l) || !std::isfinite(t[0]) || !std::isfinite(t[1]) || !std::isfinite(t[2])) return false;
    const float q[9] = {bx / l, 0.f, -bz / l, 0.f, 1.f, 0.f, -t[0], t[1], t[2]};
    memcpy(p, q, sizeof(q));
    return true;
}

bool ListenerOnHead() {
    const int fpm = fp::FpMode();
    return (fpm == 1 && g_audioHeadF1 > 0) || (fpm == 3 && g_audioHeadF3 > 0);
}
bool SelfCentreOn() { return g_selfCentre > 0 && g_audioHeadF1 > 0 && fp::FpMode() == 1; }

// Kratos' own emitters' Wwise game object ids, seen in the last 2 s (lock-free: the WWiseServer job and PostEvent threads)
struct OwnId { std::atomic<uint64_t> id{0}; std::atomic<ULONGLONG> at{0}; };
constexpr unsigned kOwn = 128;
OwnId g_own[kOwn];
unsigned OwnSlot(uint64_t id) { return (unsigned)((id * 0x9E3779B97F4A7C15ull) >> 57); }  // 0..127
void NoteOwn(uint64_t id) {
    const ULONGLONG now = GetTickCount64();
    for (unsigned k = 0, s = OwnSlot(id); k < 8; ++k, s = (s + 1) % kOwn) {
        uint64_t cur = g_own[s].id.load();
        if (cur == id) { g_own[s].at = now; return; }
        if (cur == 0 || now - g_own[s].at.load() > 10000) {  // empty, or a stale id: take it
            if (g_own[s].id.compare_exchange_strong(cur, id) || cur == id) { g_own[s].at = now; return; }
        }
    }
}
bool IsOwn(uint64_t id) {
    const ULONGLONG now = GetTickCount64();
    for (unsigned k = 0, s = OwnSlot(id); k < 8; ++k, s = (s + 1) % kOwn)
        if (g_own[s].id.load() == id) return now - g_own[s].at.load() < 2000;
    return false;
}

// 2018 IsKratosSoundOwner: Kratos himself, or an item hanging on him (GoWR: the obj +0x140 parent chain, as the drawing's
// HeroLink - the axe while thrown hangs on nothing of his)
bool IsKratosSoundOwnerSeh(uint8_t* obj) {
    __try {
        uint8_t* rec = *(uint8_t**)GameVa(kPlayerRecord);
        uint8_t* xf = rec ? *(uint8_t**)(rec + 8) : nullptr;
        uint8_t* hero = xf ? *(uint8_t**)(xf + 8) : nullptr;
        if (!hero || !obj) return false;
        for (int d = 0; d < 6 && obj; ++d) {
            if (obj == hero) return true;
            obj = *(uint8_t**)(obj + 0x140);
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// GoWR owner 2026-11-02 ("I don't want to hear the shield sound during that attack, only Kratos' grunt"). STATIC:
// FUN_140633eb0(emitter, sound, ...) is the game's "play this sound on this emitter" (sound +0x40 = the Wwise event id,
// emitter +0x28 = its owner, then PostEvent FUN_14173f360); its callers take 0 as "not played". While the fold holds the
// shield closed, the shield object's own emitters and the two shield events are not played; Kratos' grunts stay. The ids are
// SND_WPN_Shield_Draw / SND_WPN_Shield_Stow
constexpr uint32_t kSndShieldDraw = 0xeb9482a3, kSndShieldStow = 0xb4c72176;  // (the event table's ids)
constexpr HookSite kEmitterPlay{"EmitterPlay", 0x140633eb0, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57}};
// GoWR owner 2026-11-02 ("I heard both the grunt and the shield"). STATIC, no more elimination: exec/wad/pc_le/soundbanks/*.sbp (LZ4 frames) hold the game's event table,
// records of 88 bytes: name, 64 bytes on the key (8) and the id (4). The grunt dfe744d0 = SND_vo_glb_cbt_exrt_atk_bare_swing_breath_000_kra, in vo_kratos_efforts_combat: voice
// only, no shield in it. The shield of a punch = 0d516497 SND_plr_kratos_wpn_melee_shield_combo1 (owner logs: ~13 ms BEFORE "attack started", while the anim still reads the
// last move, which is why no rule on the attack's anim or busy state saw it), then ...shield_close ~450 ms in. None of the family plays unless L1 reaches the game (a block, a
// shield bash with the grip held); the close also within 1.5 s of a held block. The first of each logged. gowrvr.ini shield_mute_sound 0 = off
struct ShieldSoundDef { uint32_t id; const char* name; bool afterBlock; };
constexpr ShieldSoundDef kShieldSounds[] = {
    {0x0d516497, "melee_shield_combo1", false}, {0x0d516494, "melee_shield_combo2", false}, {0x0d516495, "melee_shield_combo3", false},
    {0xac940a58, "melee_shield_sprint_r1", false}, {0xac940a5b, "melee_shield_sprint_r2", false},
    {0xb789371c, "melee_shield_ledgegrappleattack", false}, {0xb55740cf, "melee_shield_ledgegrappleattack_open", false},
    {0x4d682191, "shield_bareattack04_windup", false}, {0xb57cb72d, "shield_open", false}, {0xcf26c0eb, "shield_close", true},
    {0xede07449, "WPN_Shield_Shake_FS", false}, {0x49ec4b87, "FOLY_Kratos_Shield_Raise", false},
    // GoWR owner 2026-11-08 ("when fist hitting an enemy I hear the shield sound - like the shield getting hit against the
    // enemy; keep the fist attack's hit sound"). The game's event table (chr_kratos.sbp) has the shield's impacts as
    // events of their own - SND_WPN_Shield_Impact_Generic / _Impact_Magic, SND_WPN_Shield_Bash_Enemy_Hit / _Whoosh,
    // SND_WPN_Shield_Concussion - apart from the fist's (SND_CHR_Kratos_Melee_Impact_Punch_Torso d099169e / _Face c420e852,
    // SND_CHR_Kratos_Punch db8ae5f2), which stay. The bare-handed R1 combo is the game's attShieldComboLight*, so its hits
    // post the shield's impact too. Same rule as the rest: off unless L1 reaches the game (a real block / shield bash)
    {0x5c6005d1, "WPN_Shield_Impact_Generic", false}, {0xd922ff5b, "WPN_Shield_Impact_Magic", false},
    {0xc4fa4df7, "WPN_Shield_Bash_Enemy_Whoosh", false},
    // GoWR owner 2026-11-28, from <game>\fist_hit_sounds (tools/re/sound_export.py): "unmute 34-37, 97-100" -
    // WPN_Shield_Concussion (8c7c3b91, 97-100) plays again; WPN_Shield_Bash_Enemy_Hit (cf7711b0) plays again but holds only
    // its short hits 34-37 (hk_EventInit below drops its shield clang 31-33 and the shield impact 25-28)
};
static_assert(sizeof(kShieldSounds) / sizeof(kShieldSounds[0]) <= 32, "g_shieldSoundTold is a 32-bit mask");
std::atomic<uint32_t> g_shieldSoundTold{0};
// GoWR owner 2026-11-30 ("also please unmute the impact fist sounds we muted, do not unmute the rtegular mute we did for non
// impact fist/shield punches"): the IMPACTS play again - SND_WPN_Shield_Impact_Generic / _Impact_Magic (muted 2026-11-08), the
// whole of SND_WPN_Shield_Bash_Enemy_Hit (its shield clang 31-33 and impact 25-28 were cut 2026-11-28: shield_bash_hit_only
// now defaults to 0) and SND_WPN_Shield_Concussion - also when the shield's own emitter posts them while the fold holds the
// shield. The punch's non-impact shield sounds stay muted (melee_shield_combo1 / 2 / 3, sprint_r1 / r2, the ledge grapple
// attacks, bareattack04_windup, shield_open / close, Shake_FS, Shield_Raise, Bash_Enemy_Whoosh, draw / stow, the cloth + foot
// pair). gowrvr.ini fist_impact_sounds 0 = the impacts muted as before
constexpr uint32_t kImpactSounds[] = {0x5c6005d1, 0xd922ff5b, 0xcf7711b0, 0x8c7c3b91};
bool FistImpactSoundsOn() {
    static const bool on = config::GetFloat("fist_impact_sounds", 1.f) > 0.5f;
    return on;
}
bool ImpactSoundPlays(uint32_t id) {
    if (!FistImpactSoundsOn()) return false;
    for (uint32_t s : kImpactSounds)
        if (s == id) return true;
    return false;
}
bool ShieldNamedSoundOff(uint32_t id) {
    static const bool on = config::GetFloat("shield_mute_sound", 1.f) > 0.5f;
    if (!on || input::GameBlockHeld() || ImpactSoundPlays(id)) return false;
    int k = 0;
    for (const ShieldSoundDef& d : kShieldSounds) {
        if (d.id == id) {
            if (d.afterBlock && fp::ShieldCloseIsReal()) return false;
            if (!(g_shieldSoundTold.fetch_or(1u << k) & (1u << k))) Log("audio: the shield's sound %s (%08x) not played: no block", d.name, id);
            return true;
        }
        ++k;
    }
    return false;
}
// Fists, on the shield combo's animations while the fold holds the shield closed: Kratos' cloth (40e71820 SND_FOLY_Kratos_FS) and a foot (112eb593 SND_char_gbl_med_fs_foot)
// are not played either, owner: "only the grunt". Axe attacks and block keep theirs. gowrvr.ini shield_mute_pair 0 = off
constexpr uint32_t kSndFoleyFs = 0x40e71820, kSndFootGlobal = 0x112eb593;
using PFN_EmitterPlay = void*(__fastcall*)(uint8_t*, uint8_t*, uint32_t, char, char);
PFN_EmitterPlay o_emitterPlay = nullptr;
// the joint an emitter hangs on (FUN_1405f2df0 reads the link at e +0x60: +0xa0 parent, +0xa8 type, +0xac joint, as hk_LinkWorld)
// and that joint's name hash (the parent's skeleton +0x1b0, its hashes +0x70)
int EmitterJointSeh(uint8_t* e, uint64_t* hash) {
    __try {
        uint8_t* link = e + 0x60;
        const int type = *(const int*)(link + 0xa8);
        if (type != 2 && type != 3) return -1;
        uint8_t* parent = *(uint8_t**)(link + 0xa0);
        const int j = *(const int16_t*)(link + 0xac);
        uint8_t* sk = parent ? *(uint8_t**)(parent + 0x1b0) : nullptr;
        const uint64_t* h = sk ? *(const uint64_t**)(sk + 0x70) : nullptr;
        if (h && j >= 0 && j < *(const short*)(sk + 0xba)) *hash = h[j];
        return j;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool ContainsNoCase(const char* a, const char* p) {
    if (!a) return false;
    for (; *a; ++a) {
        size_t k = 0;
        while (p[k] && a[k] && tolower((unsigned char)a[k]) == tolower((unsigned char)p[k])) ++k;
        if (!p[k]) return true;
    }
    return false;
}
bool ShieldSoundSeh(uint8_t* e, uint8_t* snd, bool* kratos, uint8_t** ownerOut, uint32_t* idOut, uint64_t* keyOut) {
    __try {
        uint8_t* owner = *(uint8_t**)(e + 0x28);
        const uint32_t id = *(const uint32_t*)(snd + 0x40);
        *ownerOut = owner;
        *idOut = id;
        *keyOut = *(const uint64_t*)(snd + 0x38);
        *kratos = IsKratosSoundOwnerSeh(owner);
        return fp::IsShieldObject(owner) || id == kSndShieldDraw || id == kSndShieldStow;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// GoWR owner 2026-11-02 ("I still hear the shield opening during the attack"; owner log: neither shield event plays, the
// attack's sounds on Kratos have ids no name table holds, and one of them is his grunt, which must stay). Block (L1) opens
// the same shield without a punch. So the shield's sound is one that plays when block opens or closes it and never away from
// a block or an attack (footsteps, foley do). Learned per session: after one block such a sound is not played during attacks.
// Each sound is logged with the class it was seen in, to name it for good. gowrvr.ini shield_mute_sound 0 = off
constexpr uint8_t kSndAttack = 1, kSndBlock = 2, kSndElsewhere = 4, kSndMuteLogged = 8;
struct SoundSeen { uint32_t id; uint8_t flags; };
SoundSeen g_sndSeen[256];
int g_nSndSeen = 0;
SRWLOCK g_sndLock = SRWLOCK_INIT;
ULONGLONG g_sndLastBusy = 0;
// returns whether this sound is the shield's, as far as this session has learned
bool NoteKratosSound(uint32_t id, uint64_t key, uint8_t* owner, bool namedShield, bool holdMute) {
    const ULONGLONG now = GetTickCount64();
    const bool busy = fp::CombatBusy();
    AcquireSRWLockExclusive(&g_sndLock);
    if (busy) g_sndLastBusy = now;
    const bool attack = busy || (g_sndLastBusy && now - g_sndLastBusy < 1500);
    const bool block = !busy && fp::ShieldBlockWindow();
    SoundSeen* s = nullptr;
    for (int i = 0; i < g_nSndSeen && !s; ++i)
        if (g_sndSeen[i].id == id) s = &g_sndSeen[i];
    if (!s && g_nSndSeen < 256) {
        s = &g_sndSeen[g_nSndSeen++];
        *s = {id, 0};
    }
    bool learned = false;
    if (s) {
        const uint8_t bit = block ? kSndBlock : attack ? kSndAttack : kSndElsewhere;
        if (!(s->flags & bit)) {
            const char* nm = fp::WwiseEventName(id);
            const char* nk = nm ? nullptr : fp::SoundNameFromKey(key);
            if (bit != kSndElsewhere)
                Log("audio: during %s - sound %08x '%s' key %016llx on %s (anim '%s')", bit == kSndBlock ? "a block" : "an attack", id,
                    nm ? nm : nk ? nk : "?", (unsigned long long)key, fp::IsShieldObject(owner) ? "the shield" : "Kratos / an item",
                    fp::FpAnimName());
            s->flags |= bit;
        }
        learned = (s->flags & kSndBlock) && !(s->flags & kSndElsewhere);
        if (learned && !(s->flags & kSndMuteLogged)) {  // (evidence only)
            s->flags |= kSndMuteLogged;
            Log("audio: sound %08x plays with block and attacks, never elsewhere", id);
        }
        (void)namedShield;
        (void)holdMute;
    }
    ReleaseSRWLockExclusive(&g_sndLock);
    return learned && attack;
}
// GoWR owner 2026-11-02 ("I heard both the shield and the grunt", with all the other sounds of a punch off): the shield's sound does not come through
// the emitter function above. FUN_14173ced0(id, game object, flags, callback, cookie, externals, playing id) is what every AK PostEvent form ends in. During
// attacks each event is logged once per kind of attack, with whether it came through the emitter function, whether its game object is one of
// Kratos' own emitters, and the caller. The shield's named sounds are off here too, for a post that does not come through the emitter function
constexpr HookSite kPostEvent{"WwisePostEvent", 0x14173ced0, 5,
    {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48}};
using PFN_PostEvent = uint32_t(__fastcall*)(uint32_t, uint64_t, uint32_t, void*, void*, void*, uint32_t);
PFN_PostEvent o_postEvent = nullptr;
thread_local bool t_viaEmitter = false;
// Evidence for the hit sounds (owner 2026-11-08): every event posted within 0.6 s of a hit Kratos landed, once per id per
// session (the first 80), by the game's own name (gowrvr_sounds.txt) and whether it was played. Cheap: a small table.
void HitSoundCensus(uint32_t id, bool muted) {
    const ULONGLONG hit = fp::CombatLastHitMs();
    if (!hit) return;
    const ULONGLONG now = GetTickCount64();
    if (now - hit > 600) return;
    static uint32_t seen[80];
    static std::atomic<int> nSeen{0};
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    bool known = false;
    const int n = nSeen.load();
    for (int i = 0; i < n && !known; ++i) known = seen[i] == id;
    if (!known && n < 80) seen[nSeen++] = id;
    ReleaseSRWLockExclusive(&lock);
    if (known || n >= 80) return;
    const char* nm = fp::WwiseEventName(id);
    Log("audio: at a hit (+%llu ms) - %08x '%s' %s (anim '%s', weapon '%s')", (unsigned long long)(now - hit), id, nm ? nm : "?",
        muted ? "NOT PLAYED (the shield's)" : "played", fp::FpAnimName(), fp::CurrentWeaponName());
}
// GoWR owner 2026-12-09 (stereo/punchsound.h): a motion punch's hit plays the R1 combo's second hit's impact
// (SND_CHR_Kratos_Punch) instead of the first hit's "bash" one (SND_WPN_Shield_Bash_Enemy_Hit); the swing's own sounds stay
PunchHitCtx PunchCtxNow() {
    static const bool on = config::GetFloat("fist_hit_sound", 1.f) > 0.5f;
    PunchHitCtx c;
    c.on = on;
    c.f1 = fp::FpMode() == 1;
    c.motion = fp::CombatMotionControls();
    c.kratos = fp::PlayerIsKratos();
    c.blockHeld = input::GameBlockHeld();
    c.anim = fp::FpAnimName();
    return c;
}
uint32_t PunchHitSwap(uint32_t id) {
    if (id != kSndBashHit) return id;  // (cheap: only the one event builds the context)
    const PunchHitCtx c = PunchCtxNow();
    const uint32_t to = PunchHitSound(id, c);
    if (to != id) {
        static std::atomic<uint64_t> n{0};
        const uint64_t k = ++n;
        if (k <= 5 || k % 100 == 0)
            Log("audio: a punch hit an enemy (anim '%s') - the game's 'bash' impact SND_WPN_Shield_Bash_Enemy_Hit played as "
                "SND_CHR_Kratos_Punch, the R1 combo's second hit's 'punch' impact (fist_hit_sound; %llu so far)", c.anim,
                (unsigned long long)k);
    }
    return to;
}
uint32_t __fastcall hk_PostEvent(uint32_t id, uint64_t obj, uint32_t flags, void* cb, void* cookie, void* ext, uint32_t pid) {
    if (fp::FpMode() == 1) {
        const bool off = !t_viaEmitter && ShieldNamedSoundOff(id);
        if (off) {
            HitSoundCensus(id, true);
            return 0;
        }
        id = PunchHitSwap(id);  // (through the emitter function too: every post form ends here)
        if (!t_viaEmitter) HitSoundCensus(id, false);
    }
    return o_postEvent(id, obj, flags, cb, cookie, ext, pid);
}
void* __fastcall hk_EmitterPlay(uint8_t* e, uint8_t* snd, uint32_t a, char b, char c) {
    if (e && snd && fp::FpMode() == 1) {
        bool kratos = false;
        uint8_t* owner = nullptr;
        uint32_t id = 0;
        uint64_t key = 0;
        const bool shield = ShieldSoundSeh(e, snd, &kratos, &owner, &id, &key);
        const bool holdMute = fp::ShieldSoundMuted();
        // (the block's sounds are only logged now, not muted: a block's foley may share the grunt's sounds)
        const char* anim = kratos ? fp::FpAnimName() : "";
        uint64_t jh = 0;
        if (kratos) EmitterJointSeh(e, &jh);
        const char* jn = jh ? fp::SoundNameFromKey(jh) : nullptr;
        static const bool pairOn = config::GetFloat("shield_mute_pair", 1.f) > 0.5f;
        const bool head = ContainsNoCase(jn, "head") || ContainsNoCase(jn, "neck") || ContainsNoCase(jn, "jaw");
        const bool pair = pairOn && kratos && holdMute && (id == kSndFoleyFs || id == kSndFootGlobal) && !head &&
                          _strnicmp(anim, "attShield", 9) == 0;
        // (GoWR 2026-11-30: an impact plays even on the shield's own emitter while the fold holds it - ImpactSoundPlays)
        // (GoWR 2026-12-09: a motion punch's "bash" hit is posted as the punch impact below, hk_PostEvent - never muted here)
        const uint32_t played = id == kSndBashHit ? PunchHitSound(id, PunchCtxNow()) : id;
        const bool mute = played == id && ((shield && holdMute && !ImpactSoundPlays(id)) || pair || ShieldNamedSoundOff(id));
        if (id) HitSoundCensus(played, mute);
        if (mute) return nullptr;
    }
    t_viaEmitter = true;
    void* const played = o_emitterPlay(e, snd, a, b, c);
    t_viaEmitter = false;
    return played;
}

// GoWR owner 2026-11-28 ("unmute 34-37" of fist_hit_sounds - SND_WPN_Shield_Bash_Enemy_Hit's own short hits - while its
// 31-33 and the shield impacts 25-28 stay off). STATIC (chr_kratos.sbp HIRC, tools/re/sound_export.py): the event is three
// play actions - 214911df -> random 3f7f12ec (31-33, the shield's clang), 1155a72b -> random 21797362 (34-37), 0eea8274 ->
// random 396ad4fb (25-28, the sounds of WPN_Shield_Impact_Generic). Wwise's CAkEvent::SetInitialValues FUN_141805be0
// (event, data, size) reads data +4 = the action count (7-bit varint), then the u32 action ids, and links the actions the
// bank already loaded (HIRC case 4 of FUN_141792710). For such an event it is handed id + 1 + the kept action: from the
// bank's load on the event plays only that action (in a real shield bash too). gowrvr.ini shield_bash_hit_only 0 = off
constexpr HookSite kWwiseEventInit{"WwiseEventInit", 0x141805be0, 5,
    {0x40, 0x55, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x57, 0x48, 0x83, 0xec, 0x20, 0x0f, 0xb6, 0x42}};
using PFN_EventInit = uint32_t(__fastcall*)(void* ev, const uint8_t* data, uint32_t size);
PFN_EventInit o_eventInit = nullptr;
struct EventKeep { uint32_t event, action; const char* what; };
constexpr EventKeep kEventKeep[] = {
    {0xcf7711b0, 0x1155a72b, "WPN_Shield_Bash_Enemy_Hit: only its short hits (fist_hit_sounds 34-37)"},
};
// the event's own action list holds `action` (the bytes as the game's bank has them)
bool EventHasActionSeh(const uint8_t* data, uint32_t action) {
    __try {
        uint32_t n = data[4] & 0x7f;
        const uint8_t* p = data + 5;
        for (uint8_t b = data[4]; b & 0x80; b = *p++) n = (n << 7) | (*p & 0x7f);
        for (uint32_t i = 0; i < n && i < 64; ++i)
            if (*(const uint32_t*)(p + 4 * i) == action) return true;
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint32_t __fastcall hk_EventInit(void* ev, const uint8_t* data, uint32_t size) {
    // (GoWR owner 2026-11-30: the impacts play again - the whole event by default; fist_impact_sounds 0 = the 28 Nov cut)
    static const bool on = config::GetFloat("shield_bash_hit_only", FistImpactSoundsOn() ? 0.f : 1.f) > 0.5f;
    if (on && data) {
        uint32_t id = 0;
        memcpy(&id, data, 4);
        for (const EventKeep& k : kEventKeep) {
            if (id != k.event || !EventHasActionSeh(data, k.action)) continue;
            uint8_t buf[9];
            memcpy(buf, &id, 4);
            buf[4] = 1;  // one action
            memcpy(buf + 5, &k.action, 4);
            const uint32_t r = o_eventInit(ev, buf, sizeof(buf));
            Log("audio: event %08x loaded with one play action %08x - %s (result %u)", id, k.action, k.what, r);
            return r;
        }
    }
    return o_eventInit(ev, data, size);
}

void __fastcall hk_Emitter(uint8_t* e) {
    if (e && SelfCentreOn()) {
        __try {
            uint8_t* owner = *(uint8_t**)(e + 0x28);
            const uint64_t id = *(const uint64_t*)(e + 0x1a8);
            if (id != 0 && id != ~0ull && IsKratosSoundOwnerSeh(owner)) NoteOwn(id);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    o_emitter(e);
}

// the head pose 0.25 m ahead (Wwise space: front and position alike)
bool AheadPose(float p[9]) {
    if (!HeadListenerPose(p)) return false;
    static const float ahead = config::GetFloat("audio_self_ahead", 0.25f);
    p[6] += p[0] * ahead;
    p[7] += p[1] * ahead;
    p[8] += p[2] * ahead;
    return true;
}
void SelfLog(uint64_t id) {
    static std::atomic<uint64_t> n{0};
    const uint64_t k = ++n;
    if (k == 1 || k % 20000 == 0)
        Log("audio: Kratos' own sound centred in front of the head (game object %llx, %llu updates)", (unsigned long long)id,
            (unsigned long long)k);
}

int __fastcall hk_SetPosition(uint64_t id, const float* pos, uint8_t flags) {
    if (pos && id == 0 && ListenerOnHead()) {  // the Primary Listener (game object 0)
        float p[9];
        if (HeadListenerPose(p)) {
            static std::atomic<uint64_t> n{0};
            const uint64_t k = ++n;
            if (k == 1 || k % 5400 == 0)
                Log("audio: listener = head (F%d, %llu frames) - head front %.2f %.2f pos %.2f %.2f %.2f | game's camera front "
                    "%.2f %.2f pos %.2f %.2f %.2f", fp::FpMode(), (unsigned long long)k, p[0], p[2], p[6], p[7], p[8], pos[0],
                    pos[2], pos[6], pos[7], pos[8]);
            return o_setPosition(id, p, flags);
        }
    } else if (pos && id == 0) {
        // playbook 11.5: with the third-person camera moved closer (rvseam), the Primary Listener hears from where the eyes
        // are - the game's own listener pose moved by the same world offset (Wwise space: X negated, as HeadListenerPose)
        float off[3];
        if (RvThirdPersonPush(off)) {
            float p[9];
            memcpy(p, pos, sizeof(p));
            p[6] -= off[0];
            p[8] += off[2];
            return o_setPosition(id, p, flags);
        }
    } else if (pos && id != 0 && SelfCentreOn() && IsOwn(id)) {
        float p[9];
        if (AheadPose(p)) {
            SelfLog(id);
            return o_setPosition(id, p, flags);
        }
    }
    return o_setPosition(id, pos, flags);
}

int __fastcall hk_SetMultiple(uint64_t id, const float* arr, uint16_t n, int type, uint8_t flags) {
    if (arr && n && id != 0 && SelfCentreOn() && IsOwn(id)) {
        float p[9];
        if (AheadPose(p)) {
            SelfLog(id);
            return o_setMultiple(id, p, 1, type, flags);  // one position (the portal paths of his own voice dropped)
        }
    }
    return o_setMultiple(id, arr, n, type, flags);
}

}  // namespace

void AudioInstall() {
    g_audioHeadF1 = config::GetFloat("audio_head_f1", 1.f) > 0.5f ? 1 : 0;
    g_audioHeadF3 = config::GetFloat("audio_head_f3", 1.f) > 0.5f ? 1 : 0;
    g_selfCentre = config::GetFloat("audio_self_centre", 1.f) > 0.5f ? 1 : 0;
    Log("audio: every posted event watched during attacks: %s", DetourInstall(kPostEvent, (void*)&hk_PostEvent, (void**)&o_postEvent) ? "installed" : "FAILED");
    Log("audio: a motion punch's hit on an enemy plays %s (fist_hit_sound; the swing's own sounds unchanged)",
        config::GetFloat("fist_hit_sound", 1.f) > 0.5f ? "SND_CHR_Kratos_Punch, the R1 combo's second hit's impact"
                                                        : "the game's SND_WPN_Shield_Bash_Enemy_Hit");
    Log("audio: sound play hook %s (the shield's sounds while it is held closed, shield_mute_sound)",
        DetourInstall(kEmitterPlay, (void*)&hk_EmitterPlay, (void**)&o_emitterPlay) ? "installed" : "FAILED");
    Log("audio: Wwise event load hook %s (SND_WPN_Shield_Bash_Enemy_Hit: %s - shield_bash_hit_only; the fist / shield impact "
        "sounds %s - fist_impact_sounds)", DetourInstall(kWwiseEventInit, (void*)&hk_EventInit, (void**)&o_eventInit) ? "installed" : "FAILED",
        config::GetFloat("shield_bash_hit_only", FistImpactSoundsOn() ? 0.f : 1.f) > 0.5f ? "its short hits only" : "the whole event",
        FistImpactSoundsOn() ? "PLAYED" : "muted");
    if (!g_audioHeadF1 && !g_audioHeadF3) return;
    Log("audio: listener hook %s (the head is the listener in%s%s)",
        DetourInstall(kWwiseSetPosition, (void*)&hk_SetPosition, (void**)&o_setPosition) ? "installed" : "FAILED",
        g_audioHeadF1 ? " F1" : "", g_audioHeadF3 ? " F3" : "");
    if (g_selfCentre && g_audioHeadF1) {
        const bool a = DetourInstall(kEmitterSetPosition, (void*)&hk_Emitter, (void**)&o_emitter);
        const bool b = DetourInstall(kWwiseSetMultiplePositions, (void*)&hk_SetMultiple, (void**)&o_setMultiple);
        Log("audio: Kratos' own sounds centred in F1 - emitter hook %s", a && b ? "installed" : "FAILED");
    }
}

}  // namespace gowvr::stereo
