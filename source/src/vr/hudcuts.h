#pragma once
// GoWR owner 2026-12-10 ("the hud ui is broken when in dlc there is something on top saying atlas out 0/6 thats is like broken maybe
// cuz of some cropping out you did, and also the selecting of of upgrades ui is messed up i think the upper left corner and
// bottom"). The headset's HUD is CUT into blocks (vr/xr.cpp): the objective block (top left, hud_obj_w x hud_obj_h = 0.22 x
// 0.25 of the HUD) moved in, the compass band (the rest of the top band) moved down, the bars' two bottom corner blocks
// (hud_peek_w x hud_peek_h = 0.35 x 0.34) onto the left hand; stereo/hud12.cpp lifts the boss bar's box (|x| <= 10.5, y 6.0 ..
// 9.6 UI units). Those cuts were placed for the game's normal HUD. The DLC's (Valhalla's) screens are skeletal UI objects of
// r_ui.wad driven by its own UI scripts (tools/re/hudcuts_gowr.py decodes them):
//  - valhallachallengehud.lua: the challenge list (root DLC_Message_Challenge_Root) - 9.15 UI units wide = 0.269 of the HUD,
//    wider than the objective block: a list in that corner was cut at its edge, half moved in and down, half down with the band;
//  - challengehud.lua: the trial HUD - Challenge_Group, the meter eventMeter, timer_group, goal_group, GoalText_Group (the goal
//    count, "0 / 6"), TrialText_Group - at the top, in the band / the boss box;
//  - WorldInfoCards (the upgrade choice, EVT_VALHALLA_EQUIPMENT / CHALLENGE_CHOICE_SHOW, and the base game's chest compare,
//    EVT_WORLD_COMPARE_SHOW): WorldChoice - its cards x -10.25 .. 10.55 = 0.20 .. 0.81 of the HUD, across the corner blocks'
//    edges - ChoiceCard_Tooltip_Root, ChoiceInfo_Offset_Group.
// The rule: while one of them is drawn (drawbody HudObjectNote: its render instance's root scale > 0.01 and a joint on the HUD's
// canvas - the boss bar's own test, which logs "up" only at boss fights), the HUD is not cut where it lies - a challenge HUD
// keeps the top band whole (no moved objective block / compass band; the bars stay on the left hand) and no boss box lift while
// one of its joints is in that box; the choice cards keep the whole HUD whole (no corner blocks either). gowrvr.ini
// hud_dlc_whole 0 = the cuts as before. Pure, shared with tools/hudcuttest.
#include <cstdint>

namespace gowvr::vr::hudcuts {

enum Group { kNone = 0, kChallenge = 1, kChoice = 2 };
struct Piece { uint64_t hash; Group group; const char* name; };
// the root joints' hashes (the game's joint hash: per char, a-z upper-cased, h = (c + h) * 0x401, h ^= h >> 6)
constexpr Piece kPieces[] = {
    {0xb3434d1d2fc0451eull, kChallenge, "the challenge list (DLC_Message_Challenge_Root)"},
    {0x90c756e921580766ull, kChallenge, "the trial HUD (Challenge_Group)"},
    {0xf36f374e153c9679ull, kChallenge, "the trial meter (eventMeter)"},
    {0x7fc1387ba11f07f6ull, kChallenge, "the trial timer (timer_group)"},
    {0xa2630475d0fe4b5dull, kChallenge, "the trial goal (goal_group)"},
    {0xd459377b9659c3e1ull, kChallenge, "the goal count (GoalText_Group)"},
    {0xd6f774ac8c77954full, kChallenge, "the trial text (TrialText_Group)"},
    {0x0dd07ee30aa6da68ull, kChoice, "the choice cards (WorldChoice)"},
    {0xfa33a885369f5b71ull, kChoice, "the choice tooltip (ChoiceCard_Tooltip_Root)"},
    {0xf75c588185083b6full, kChoice, "the choice info (ChoiceInfo_Offset_Group)"},
};
constexpr int kNumPieces = (int)(sizeof(kPieces) / sizeof(kPieces[0]));
inline const Piece* Find(uint64_t rootHash) {
    for (const Piece& p : kPieces)
        if (p.hash == rootHash) return &p;
    return nullptr;
}
// the game's joint hash (tools/re/rigcheck_gowr.py H) - for the test
inline uint64_t JointHash(const char* s) {
    uint64_t h = 0;
    for (; *s; ++s) {
        uint64_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z') c -= 32;
        h = (c + h) * 0x401ull;
        h ^= h >> 6;
    }
    return h;
}
// a joint's place in UI units: the render instance's joint matrices (row 3 = the joint's place in the root's frame) through the
// root's world matrix (inst[3] joint 0 = its UI spot) - drawbody's CompassExtentNote rule
inline void JointUi(const float* root, const float* joint, float* x, float* y) {
    *x = root[12] + joint[12] * root[0] + joint[13] * root[4] + joint[14] * root[8];
    *y = root[13] + joint[12] * root[1] + joint[13] * root[5] + joint[14] * root[9];
}
// the HUD's canvas: x +-17.01 UI units (the square HUD target's width, 34.02), y +-9.57 (its 16:9 middle), a little margin
inline bool OnCanvas(float x, float y) { return x >= -17.2f && x <= 17.2f && y >= -9.8f && y <= 9.8f; }
// the boss bar's box hud12 lifts (|x| <= 10.5, y 6.0 .. 9.6), one unit of margin
inline bool InBossBox(float x, float y) { return x >= -11.5f && x <= 11.5f && y >= 5.0f && y <= 10.6f; }

struct Cuts { bool objMove, compassMove, corners, bossLift; };
// what the headset's HUD cuts this frame: the wanted cuts (as xr.cpp / hud12 decide them for the normal HUD) less those a DLC
// screen on the HUD lies across
inline Cuts Decide(bool objMove, bool compassMove, bool corners, bool bossLift, bool challengeUp, bool challengeInBossBox,
                   bool choiceUp) {
    Cuts c{objMove, compassMove, corners, bossLift};
    if (challengeUp || choiceUp) c.objMove = c.compassMove = false;
    if (choiceUp) c.corners = false;
    if (challengeInBossBox || choiceUp) c.bossLift = false;
    return c;
}

}  // namespace gowvr::vr::hudcuts
