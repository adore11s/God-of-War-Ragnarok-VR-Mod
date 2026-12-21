#pragma once
// GoW 2018 D-307 manual climbing: climbing kinds from Kratos' animation names (2018's names, the same in GoWR), as pure
// logic - shared by fp/manual_gowr.cpp and tools/fixtest. Enter = the move that puts him on (played fast); Other = what plays
// by itself (exits to the top, corners, the HOD jump poses / gap jumps - owner 2018: "keep it as it is").
//
// GoWR owner 2026-12-01 ("remove rope/chain climbing from manual climbing please"): a rope / chain (navRopeVertical*: idle,
// up / down, the slide, getting on and off) is the game's own climb - Other: no hands on it, no fast getting on;
// combat_gowr ClassifyContext's climbing rule plays it (both arms from the animation, body on the game's facing, plain
// buttons - 2018's "a rope climb should play the animation normally"). ropeByHand (gowrvr.ini manual_climb_rope 1) = by hand
// again, as before.
#include <cctype>
#include <cstring>

namespace gowvr::fp {

enum class Climb { None, Rope, Wall, Ledge, Enter, Other };

inline Climb ClassifyClimbAnim(const char* a, bool ropeByHand) {
    if (!a || !a[0]) return Climb::None;
    char s[96];
    size_t i = 0;
    for (; a[i] && a[i] != '#' && i < sizeof(s) - 1; ++i) s[i] = (char)tolower((unsigned char)a[i]);
    s[i] = 0;
    auto starts = [&](const char* p) { return strncmp(s, p, strlen(p)) == 0; };
    auto has = [&](const char* p) { return strstr(s, p) != nullptr; };
    const bool enter = has("enter") && !has("hod") && !has("jump") && !has("traverse");
    if (starts("navropevertical")) {
        if (!ropeByHand) return Climb::Other;
        if (enter) return Climb::Enter;
        if (has("exit")) return Climb::Other;
        return Climb::Rope;  // idle, up / down (start, loop, stop), the slide
    }
    if (starts("navclimbwall") && has("face")) {
        if (enter) return Climb::Enter;
        if (has("exit") || has("trans")) return Climb::Other;
        return Climb::Ledge;  // navClimbWallFaceL/R (start, loop, stop), idles
    }
    if (starts("navclimbwall") || starts("navclimboverhang") || starts("navclimbenter")) {
        if (enter) return Climb::Enter;
        if (has("exit") || has("hod") || has("trans") || has("45") || has("90") || has("peekover") || has("traverse") ||
            has("jump"))
            return Climb::Other;
        return Climb::Wall;  // up / down / left / right / diagonals (start, loop, stop), idles, the overhang
    }
    if (starts("navclimb")) return Climb::Other;  // navClimbTrans*, navClimbTraverseJump*, navClimbHammerLeap
    return Climb::None;
}
// a climb Kratos is on that manual climbing takes by hand (rope / wall / ledge)
inline bool ClimbByHand(Climb k) { return k == Climb::Rope || k == Climb::Wall || k == Climb::Ledge; }

}  // namespace gowvr::fp
