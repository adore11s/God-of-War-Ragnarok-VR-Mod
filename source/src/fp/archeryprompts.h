#pragma once
// GoWR owner 2026-12-07 ("find in language pack where bow is mentioned in tutorials and change the messages there (i think we
// did this, but im not sure if we did it right and also if there is anywhere said about the mechanic of holding the right
// trigger to 'Blue' attack"): the 2026-11-28 lines said "let go of the GRIP" - since 2026-11-29 the arrow hand's TRIGGER
// holds the arrow (input/archery.h: taken over the left shoulder with the trigger, nocked, drawn - the game's aim from
// aimAt of a full draw -, let go of the trigger = the shot, the draw held = the charge; the runic arrow (R2) = the
// archery_runic_button held before the aim point: the bow hand's trigger by default - owner 2026-11-30 16:30), and no line
// told the runic one. STATIC (r_lang_en.wad MSGS_TXT, every line of Atreus' own bow with a button token; each "from" occurs
// once in the 53249 texts - tools/finishertest checks it on the language pack): 63146, 11558, 24443 (three parts), 11550,
// 11855, 20009, 60965, 34778, 34780, 10377, 48906, 37207, 46229, 33120. Kratos' commands to Atreus
// ([CompanionActionButton]) stay the game's. The hands follow gowrvr.ini bow_hand (1: the bow in the right hand, the arrow in
// the left) and archery_runic_button (1 the bow hand's trigger, 2 the right grip button, 3 the left grip button, 0 = no
// runic lines changed). Texts with the game's escapes (\n, \x{A0}) are matched in pieces that hold none, or in both forms.
// Plus the Mask (owner: "make it say in language pack 'Reach over left hip and equip Mask of guidance'"): 28295.
// GoWR owner 2026-12-09: + the bow's equip gesture in 63146, the charge line 63149 (the blue runic charge on the right
// trigger), and the spear's equip lines (SpearPromptSwaps, moved here from prompts_gowr.cpp).
// Pure (shared by fp/prompts_gowr.cpp and tools/finishertest).
#include <string>
#include <vector>

namespace gowvr::fp {

struct DynSwap { std::string from, to; };
// bowRight: bow_hand 1; runicButton: archery_runic_button (0 = off); archery / maskHip: those features on. The triggers are
// named "the left / right trigger" with either controller buttons (owner 2026-12-09, after the welcome windows: "remove the
// L2 ... just say left trigger" - an L2 / R2 wording by the panel's buttons was built and taken out again)
inline std::vector<DynSwap> ArcheryPromptSwaps(bool bowRight, int runicButton, bool archery, bool maskHip) {
    std::vector<DynSwap> s;
    const std::string arrowTrig = std::string("the ") + (bowRight ? "left" : "right") + " trigger";
    const std::string bowTrig = std::string("the ") + (bowRight ? "right" : "left") + " trigger";
    const std::string runic = runicButton == 1 ? bowTrig
                              : runicButton == 2 ? "the right grip button" : runicButton == 3 ? "the left grip button" : "";
    const std::string take = "Take an arrow over your left shoulder (" + arrowTrig + ")";
    const std::string letGo = "let go of the trigger";
    if (archery) {
        // GoWR owner 2026-12-09 ("do some new messages for spear and bow, just like for the equipping"): the first bow line
        // also says how the bow is equipped - either hand's grip over the right shoulder (input/vrmap_gowr, GUIDE)
        s.push_back({"Press [AimButton] + [LightAttackButton] to use Regular Arrows.",
                     "Reach over your right shoulder to equip the bow. " + take + ", bring it to the bow, pull the string back and " +
                         letGo + " to use Regular Arrows."});
        s.push_back({"Press [AimButton] + [LightAttackButton] to use unlimited [style=Highlight]Regular Arrows[/style]",
                     take + ", draw and " + letGo + " to use unlimited [style=Highlight]Regular Arrows[/style]"});
        s.push_back({"Press [AimButton]+[LightAttackButton] to fire Unlimited Standard Arrows",
                     take + ", draw and let go to fire unlimited Standard Arrows"});
        s.push_back({"Hold to [style=Highlight]CHARGE[/style] shots.", "Keep the string drawn to [style=Highlight]CHARGE[/style] shots."});
        s.push_back({"Aim and Hold [LightAttackButton] for longer to charge up an even stronger arrow",
                     "Keep the string drawn for longer to charge up an even stronger arrow"});
        s.push_back({"Press [LightAttackButton] to shoot an arrow.", "Let go of the trigger to shoot the arrow."});
        // (GoWR 2026-12-09: the charge line the 12-07 round missed - 63149; owner: "for blue charge shots you need to hold
        // right trigger")
        s.push_back({"Hold [AimButton] + [LightAttackButton] or [HeavyAttackButton] to CHARGE shots.",
                     runic.empty() ? "Keep the string drawn to CHARGE shots."
                                   : "Keep the string drawn to CHARGE shots - hold " + runic + " while you draw for the blue runic charge."});
        if (!runic.empty()) {
            const std::string held = runic + " held while you draw";
            s.push_back({"Press [AimButton]+[HeavyAttackButton] to fire Sonic Arrows", "Hold " + runic + " while you draw to fire Sonic Arrows"});
            s.push_back({"Press [AimButton]+[HeavyAttackButton] for Sonic Arrows.", "Hold " + runic + " while you draw for Sonic Arrows."});
            s.push_back({"Heavy ranged attacks [AimButton] + [HeavyAttackButton] use", "Heavy ranged attacks (" + held + ") use"});
            s.push_back({"[AimButton] + [HeavyAttackButton]\\x{A0}) to flare", held + "\\x{A0}) to flare"});
            s.push_back({"[AimButton] + [HeavyAttackButton]\xC2\xA0) to flare", held + "\xC2\xA0) to flare"});
            s.push_back({"Use [AimButton] + [HeavyAttackButton] to release arrows imbued with magic properties.",
                         "Hold " + runic + " while you draw to release arrows imbued with magic properties."});
            s.push_back({"Aim and Hold [HeavyAttackButton] for longer to shoot an even bigger barrage of Runic Arrows upon release.",
                         "Hold " + runic + " and keep the string drawn for longer to shoot an even bigger barrage of Runic Arrows when you let go."});
            s.push_back({"Aim [AimButton] at the Ore and Press [HeavyAttackButton] to shoot a",
                         "Draw at the Ore with " + runic + " held and let go to shoot a"});
            s.push_back({"with [HeavyAttackButton] [style=Highlight]Sigil[/style] or [style=Highlight]Sonic[/style] Arrows.",
                         "with [style=Highlight]Sigil[/style] or [style=Highlight]Sonic[/style] Arrows (" + held + ")."});
            s.push_back({"vulnerable to [HeavyAttackButton] [style=Highlight]Sigil[/style] or [style=Highlight]Sonic[/style] Arrows.",
                         "vulnerable to [style=Highlight]Sigil[/style] or [style=Highlight]Sonic[/style] Arrows (" + held + ")."});
            s.push_back({"Use basic [LightAttackButton] arrows to damage them.", "Use basic arrows (without " + runic + ") to damage them."});
        }
    }
    if (maskHip) {
        s.push_back({"Press [SecondaryWeaponButton] to Equip the Mask", "Reach over your left hip to equip the Mask of Guidance"});
        // GoWR owner 2026-12-09 ("add to language pack messages about the mask equping from left hip if that wasnt done
        // already"): 28295 above is the only Mask line with a button (STATIC, every Mask text of the 53249); the Mask's tutorial
        // card (24438 "Mask Guidance") gets the hip too. (The new text no longer holds the old sentence: never applied twice)
        s.push_back({"will radiate light when he is following the correct path.",
                     "will radiate light when he is following the correct path - reach over your left hip to equip it."});
    }
    return s;
}

// GoWR owner 2026-11-28 (the spear's sentences: r_lang_en.wad MSGS_TXT 21795, 22192, 63139 - [TertiaryWeaponButton] = D-pad
// down) and 2026-12-09 ("do some new messages for spear ... you need to hold X button if youre on playstation and ? button
// when youre playing with xbox controls (this will show based off whats in vr panel selected)"; every spear text with its
// equip button, STATIC on the language pack: + 13822 "...to equip the Spear." and the Valhalla line 80424 that names all
// three weapons' buttons): the VR button - ✕ / A held (input/vrmap_gowr spear_button 1) or pressed (2). [XButton] is the
// game's own token: STATIC (GoWR FUN_140a44d50, the physical button -> icon tables: "XButton" in the PlayStation one,
// "XboxAButton" in the Xbox one) the game draws it as ✕ with the PlayStation buttons and A with the Xbox buttons the VR
// panel selects (input::PadMode). spearButton 0 = none. Pure (fp/prompts_gowr.cpp, tools/finishertest)
inline std::vector<DynSwap> SpearPromptSwaps(int spearButton) {
    std::vector<DynSwap> s;
    if (spearButton != 1 && spearButton != 2) return s;
    const bool hold = spearButton == 1;
    const std::string b = "[XButton]";
    s.push_back({"Press [TertiaryWeaponButton] to equip the Draupnir Spear.",
                 (hold ? "Hold " : "Press ") + b + " to equip the Draupnir Spear."});
    s.push_back({"Switch weapons to the Draupnir Spear at any time by Pressing [TertiaryWeaponButton].",
                 "Switch weapons to the Draupnir Spear at any time by " + std::string(hold ? "holding " : "pressing ") + b + "."});
    s.push_back({"Press [TertiaryWeaponButton] to switch to the spear.", (hold ? "Hold " : "Press ") + b + " to switch to the spear."});
    s.push_back({"Press [TertiaryWeaponButton] to equip the Spear.", (hold ? "Hold " : "Press ") + b + " to equip the Spear."});
    s.push_back({"Unleash the [PrimaryWeaponButton] Leviathan Axe, [SecondaryWeaponButton] Blades of Chaos, and "
                 "[TertiaryWeaponButton] Draupnir Spear in battle.",
                 "Unleash the Leviathan Axe (reach over your right shoulder), the Blades of Chaos (reach over your left shoulder) "
                 "and the Draupnir Spear (" + std::string(hold ? "hold " : "press ") + b + ") in battle."});
    return s;
}
// one text through the swaps (every occurrence; the search moves past each replacement). True = changed
inline bool ApplyDynSwaps(std::string& s, const std::vector<DynSwap>& v) {
    bool hit = false;
    for (const DynSwap& w : v)
        for (size_t p = 0; (p = s.find(w.from, p)) != std::string::npos; p += w.to.size(), hit = true) s.replace(p, w.from.size(), w.to);
    return hit;
}

}  // namespace gowvr::fp
