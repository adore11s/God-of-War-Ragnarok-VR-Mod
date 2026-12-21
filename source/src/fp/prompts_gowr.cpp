// GoW 2018 fp/prompts.cpp (D-312, v0.3.0) for GoWR: the equip prompts' wording in first person with motion controls
// (prompts_gowr.h). Only the table's addresses and the sentences are GoWR's.
#include "prompts_gowr.h"
#include "archeryprompts.h"
#include "fp_gowr.h"
#include "combat_gowr.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../input/vpad_gowr.h"
#include <windows.h>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace gowvr::fp {
namespace {

// STATIC (GoWR decompile: FUN_140bf4440 fills them, FUN_140bf5840 bsearches them)
constexpr uint64_t kMsgTableVa = 0x1460162e8ull;  // char** -> records {char* text @0; int32 id @8; u16 lines @0xc}, 0x10 each
constexpr uint64_t kMsgCountVa = 0x146016338ull;  // int32 record count

// GoWR's English sentences (r_lang_en.wad MSGS_TXT, decompressed 2026-11-17: ids 3725 the axe, 9454 the Blades, 6331 the
// Blades + attach puzzle hint, 6333 the Blades + gas puzzle hint) and the first-person wording. [PrimaryWeaponButton] /
// [SecondaryWeaponButton] / [LeftButton] are the game's button tokens, replaced by the icon after the lookup. In GoWR's
// VR controls (input/vrmap_gowr AxeToggle / BladesToggle) the axe is drawn over the RIGHT shoulder (PrimaryWeaponToggle),
// the Blades over the LEFT (SecondaryWeaponToggle). The Spear (TertiaryWeaponButton) has no shoulder gesture - unchanged.
struct Swap { const char* from; const char* to; };
const Swap kSwaps[] = {
    {"Press [PrimaryWeaponButton] to equip the Leviathan Axe.", "Reach over your right shoulder to equip the Leviathan Axe."},
    {"Press [SecondaryWeaponButton] to equip the Blades of Chaos.", "Reach over your left shoulder to equip the Blades of Chaos."},
    {"Press [LeftButton] to equip the Blades of Chaos", "Reach over your left shoulder to equip the Blades of Chaos"},
    // (GoWR 2026-11-28: Atreus' arrow lines 63146, 11558, 24443 - now ArcherySwaps() below, owner 2026-12-07)
};

// GoWR owner 2026-12-07: Atreus' bow lines (the trigger, the runic arrow) and the Mask - fp/archeryprompts.h (2026-12-09: the
// triggers named "the left / right trigger" with either controller buttons - owner)
const std::vector<DynSwap>& ArcherySwaps() {
    static const std::vector<DynSwap> v = [] {
        int rb = (int)lrintf(config::GetFloat("archery_runic_button", 1.f));
        if (rb < 0 || rb > 3) rb = 1;                                    // (as input/vrmap_gowr ArcheryTick)
        if (config::GetFloat("archery_runic_grip", 1.f) < 0.5f) rb = 0;  // (the 15:00 key still turns it off)
        return ArcheryPromptSwaps(config::GetFloat("bow_hand", 1.f) > 0.5f, rb, config::GetFloat("archery", 1.f) > 0.5f,
                                  config::GetFloat("mask_hip", 1.f) > 0.5f);
    }();
    return v;
}
// GoWR owner 2026-11-28 ("fix language pack to make it say what button to press to equip it yk, like we did for blades and
// axe"; then "it should say the message only in first person motion controls on and when playstation or xbox controls is
// selected"): the spear's sentences (r_lang_en.wad MSGS_TXT 21795, 22192, 63139 - [TertiaryWeaponButton] = D-pad down) say
// the VR button: ✕ / A held (input/vrmap_gowr spear_button 1) or pressed (2), in the icons of the selected "Controller
// buttons" (input::PadMode): applied / re-applied on every change of first person, motion controls or the pad mode.
// STATIC (GoWR FUN_140a44d50 - the physical button -> icon token tables, "XButton" in the PlayStation one, "XboxAButton"
// in the Xbox one; r_lang_en.wad: the game's own texts use only the PlayStation names - [SquareButton] 27x, [CircleButton]
// 18x, [XButton] 3x, no Xbox token at all - and show them as the active controller's icons): [XButton] is ✕ with the
// PlayStation buttons, A with the Xbox buttons. spear_button 0: the game's text stays
// (the sentences: fp/archeryprompts.h SpearPromptSwaps - 2026-12-09 also 13822 and the Valhalla line 80424)
int SpearButtonMode() {
    static const int m = (int)config::GetFloat("spear_button", 1.f);
    return m;
}
const std::vector<DynSwap>& SpearSwaps() {
    static const std::vector<DynSwap> v = SpearPromptSwaps(SpearButtonMode());
    return v;
}

// mine[0]: with Xbox icons, mine[1]: with PlayStation icons (the same unless a spear sentence is in the text)
struct Patched { uint8_t* rec; char* orig; const char* mine[2]; int id; };
std::vector<Patched> g_patched;
std::deque<std::string> g_texts;  // our wordings (never freed: the game may hold a pointer it looked up)
uintptr_t g_table = 0;
int g_count = 0;
int g_state = 0;  // what the table holds: 0 the game's text, 1 ours with Xbox icons, 2 ours with PlayStation icons

bool ReadTable(uintptr_t* table, int* count) {
    __try {
        *table = *(const uintptr_t*)GameVa(kMsgTableVa);
        *count = *(const int*)GameVa(kMsgCountVa);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// one record: its text pointer, id and a copy of the text (len -1 = none / too long)
bool ReadRecord(uint8_t* rec, char** text, int* id, char* buf, size_t cap, int* len) {
    __try {
        *text = *(char**)rec;
        *id = *(const int*)(rec + 8);
        *len = -1;
        if (!*text) return true;
        const size_t n = strnlen(*text, cap);
        if (n >= cap) return true;
        memcpy(buf, *text, n);
        *len = (int)n;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// our wording when the text holds one of the sentences (empty = none); ps: PlayStation icons (else Xbox)
std::string Reword(const char* text, int len, bool ps) {
    std::string s(text, (size_t)len);
    bool hit = false;
    for (const Swap& w : kSwaps)
        for (size_t p; (p = s.find(w.from)) != std::string::npos; hit = true) s.replace(p, strlen(w.from), w.to);
    (void)ps;  // (the same words with either controller buttons; the spear's [XButton] the game draws as ✕ or A)
    if (ApplyDynSwaps(s, ArcherySwaps())) hit = true;  // GoWR owner 2026-12-07 / 12-09: Atreus' bow lines, the Mask
    // the spear: [XButton], which the game draws as ✕ or A by the active controller (the texts are per mode the same)
    if (ApplyDynSwaps(s, SpearSwaps())) hit = true;
    return hit ? s : std::string();
}

bool WriteText(uint8_t* rec, char* expect, char* to) {
    __try {
        if (*(char**)rec != expect) return false;  // the table changed under us
        *(char* volatile*)rec = to;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void Rescan(uintptr_t table, int count) {
    g_patched.clear();
    g_table = table;
    g_count = count;
    g_state = 0;
    if (!table || count <= 0 || count > 200000) return;
    static char buf[4096];
    for (int i = 0; i < count; ++i) {
        uint8_t* rec = (uint8_t*)table + (size_t)i * 0x10;
        char* text = nullptr;
        int id = 0, len = -1;
        if (!ReadRecord(rec, &text, &id, buf, sizeof(buf), &len)) return;
        if (len < 0) continue;
        std::string xb = Reword(buf, len, false);
        if (xb.empty()) continue;
        std::string pst = Reword(buf, len, true);
        g_texts.push_back(std::move(xb));
        const char* mx = g_texts.back().c_str();
        g_texts.push_back(std::move(pst));
        g_patched.push_back({rec, text, {mx, g_texts.back().c_str()}, id});
    }
    static int logs = 0;
    if (logs++ < 10) {
        std::string ids;
        for (const Patched& p : g_patched) ids += " " + std::to_string(p.id);
        Log("prompts: game text table %p (%d texts) - equip prompts found:%s (D-312)", (void*)table, count,
            g_patched.empty() ? " none (not English?)" : ids.c_str());
    }
}

}  // namespace

void PromptTextTick() {
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - last < 200) return;
    last = now;
    uintptr_t table = 0;
    int count = 0;
    if (!ReadTable(&table, &count)) return;
    if (table != g_table || count != g_count) Rescan(table, count);
    if (g_patched.empty()) return;
    // ours only in gameplay first person with motion controls, in the icons of the selected controller buttons
    const int want = FpMode() == 1 && CombatMotionControls() ? (input::PadMode() ? 2 : 1) : 0;
    if (want == g_state) return;
    bool ok = true;
    for (const Patched& p : g_patched) {
        char* cur = g_state == 0 ? p.orig : (char*)p.mine[g_state - 1];
        char* to = want == 0 ? p.orig : (char*)p.mine[want - 1];
        if (cur != to) ok &= WriteText(p.rec, cur, to);
    }
    if (!ok) { g_table = 0; g_count = 0; return; }  // rescan next time
    g_state = want;
    static int logs = 0;
    if (logs++ < 40)
        Log("prompts: equip prompts %s (D-312)", want == 0 ? "back to the game's own text"
            : want == 2 ? "say 'Reach over your right / left shoulder', the spear's ✕ and the bow's triggers (first person, "
                          "motion controls, PlayStation buttons)"
                        : "say 'Reach over your right / left shoulder', the spear's A and the bow's triggers (first person, motion "
                          "controls, Xbox buttons)");
}

}  // namespace gowvr::fp
