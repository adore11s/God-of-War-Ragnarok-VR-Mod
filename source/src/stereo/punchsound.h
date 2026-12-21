#pragma once
// GoWR owner 2026-12-09 ("fix punching in first person motion controls ... because we disabled combos for the R1 button, it
// could never do the punch sound effect cuz only in the second hit of combo you can hear the punch ... decompile and find
// out what is the second R1 combo sound effect and just make that sound effect default when you punch an enemy"; then "the
// fighting sound when punching into air is all good dont change that, change only the fighting sound when you hit the
// enemy").
//
// STATIC (tools/re/fisthitsound_gowr.py, docs/FIST_HIT_SOUND.md): bare-handed, R1 is the game's attShieldComboLight combo -
// L02a -> R1 -> L03a -> R1 -> L04a -> R1 -> L02a (wad_r_heroa.dcb move graph; L01 only after a landing). Each move's hit
// record names a material-FX attack type (kMFX_Switch_AttackType_*, the game's switch table in wad_r_perm.dcb): L02a
// "bash", L03a "punch" (+ a "bash" record), L04a "bash" / "shield". The game's hit-sound tree (wad_r_perm.dcb, Source_melee /
// State_JustIn / CharacterType_Hero / AttackType_*) gives bash -> SND_WPN_Shield_Bash_Enemy_Hit, shield -> the same,
// punch -> SND_CHR_Kratos_Punch, kick -> SND_CHR_Kratos_Melee_Impact_Kick. The mod's attack gate sends every punch as the
// combo's FIRST hit (D-062, no combos), so a motion punch always played L02a's "bash" impact - the owner's logs: every
// "at a hit (+0 ms)" of attShieldComboLightL02a is cf7711b0 SND_WPN_Shield_Bash_Enemy_Hit (7 sessions), never the punch.
// The swings' own sounds (the timeline's whoosh, grunt, foley) are not touched: only the event the hit posts.
//
// Rule: in first person with motion controls, playing Kratos, during the bare-handed R1 combo (attShieldComboLight*) and
// without block (L1) reaching the game (a real shield bash keeps its sound), the hit's SND_WPN_Shield_Bash_Enemy_Hit is
// posted as SND_CHR_Kratos_Punch - the impact the combo's second hit plays. gowrvr.ini fist_hit_sound 0 = the game's.
// Pure (stereo/audio_gowr.cpp hk_PostEvent, tools/fixtest).
#include <cctype>
#include <cstdint>

namespace gowvr::stereo {

constexpr uint32_t kSndBashHit = 0xcf7711b0;   // SND_WPN_Shield_Bash_Enemy_Hit (FNV-1 32 of its name without "SND_")
constexpr uint32_t kSndPunchHit = 0xdb8ae5f2;  // SND_CHR_Kratos_Punch

struct PunchHitCtx {
    bool on = true;          // gowrvr.ini fist_hit_sound
    bool f1 = false;         // gameplay first person
    bool motion = false;     // the VR settings' motion controls
    bool kratos = false;     // the player is Kratos
    bool blockHeld = false;  // L1 reaches the game (a block / a real shield bash)
    const char* anim = "";   // Kratos' primary animation ("move#clip")
};

// the bare-handed R1 combo's moves (attShieldComboLightL01 / L02a / L03a / L04a), case-insensitive
inline bool BareR1ComboAnim(const char* a) {
    static const char k[] = "attshieldcombolight";
    if (!a) return false;
    for (int i = 0; k[i]; ++i)
        if (!a[i] || std::tolower((unsigned char)a[i]) != k[i]) return false;
    return true;
}

// the event to post instead of `id` (id itself = unchanged)
inline uint32_t PunchHitSound(uint32_t id, const PunchHitCtx& c) {
    if (id != kSndBashHit || !c.on || !c.f1 || !c.motion || !c.kratos || c.blockHeld) return id;
    return BareR1ComboAnim(c.anim) ? kSndPunchHit : id;
}

}  // namespace gowvr::stereo
