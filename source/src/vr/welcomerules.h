#pragma once
// When the welcome windows show, and to whom. GoW 2018 D-318: ~3 s (welcome_delay_s) into the game's 3D view, a flat frame and a
// cutscene start the count again. Ragnarok's main menu is a flat picture with the cinematic flag on, so window 1 came 59 / 67 s
// in, 3 s into the loaded save (owner 2026-12-09 "the welcome cards showed up late", "welcome cards late again"); from that day
// the main menu counted too (1 s), every other flat screen still took them away.
// GoWR owner 2026-12-23 ("the welcome cards should show up even in flat screen like fahrenheit vr mod does it"): the Fahrenheit
// VR mod's rule - up from the first frame the headset shows, on any screen (the start logos, loading, menus, videos, cutscenes,
// the 3D view), and nothing takes them away until START. Every frame that reaches the headset draws them (vr/xr.cpp
// WelcomeQuads: the 3D view, the flat screen, the last picture shown again between the two).
// And who sees them (the same day: "dont make the welcome cards show to people who have already seen it"): the version stays 2.
// Pure, shared by vr/panel_gowr.cpp, stereo/r1gowr.cpp (the main menu's state, now only told in the log) and tools/welcometest
// (the owner's sessions replayed with every rule there was).
#include <cstring>

namespace gowvr::vr::welcomegate {

// gowrvr.ini welcome_seen below this = shown; START on the last window writes it. 1 = GoWR's first welcome set (2026-11-17);
// 2 = the PERFORMANCE and ATREUS' BOW windows added (owner 2026-12-09) - playbook 11.4: a new window raises the version, so
// players who saw the older set see the new set once
constexpr int kWelcomeVersion = 2;
inline bool Seen(float welcomeSeen) { return welcomeSeen >= (float)kWelcomeVersion; }

// how long a window waits after the first frame the headset shows: gowrvr.ini welcome_delay_s (0, as in the Fahrenheit VR mod); a
// window asked from the VR panel at most 1.5 s
constexpr double kDelayDefaultS = 0.0;
inline double DelayS(bool asked, double delayS) {
    const double d = delayS < 0.0 ? 0.0 : delayS;
    return asked && d > 1.5 ? 1.5 : d;
}

// the main menu's state from the scripts' named events and the game's state signals
struct MainMenu {
    bool on = false;
    double gameplaySince = -1.0;
    // a named event (stereo/r1gowr.cpp hk_VsNamedEvent): true = the main menu has just come up
    bool Event(const char* name) {
        if (!name || strcmp(name, "UI_Hooks_OnFrontEndShellLoadedEvent") != 0) return false;
        const bool was = on;
        on = true;
        gameplaySince = -1.0;
        return !was;
    }
    // the game state (stereo/r1gowr.cpp ReadSignals; now in seconds): true = the main menu has just been left
    bool Signals(double now, bool noHero, bool pauseMenu, bool cinematic, bool faded) {
        if (!on) return false;
        if (noHero || pauseMenu) {  // a loading screen (the player not posed) / the pause menu: in the game now
            on = false;
            return true;
        }
        if (!cinematic && !faded) {  // the player posed in plain view: gameplay (5 s of it)
            if (gameplaySince < 0.0) gameplaySince = now;
            if (now - gameplaySince >= 5.0) {
                on = false;
                return true;
            }
        } else {
            gameplaySince = -1.0;
        }
        return false;
    }
};

}  // namespace gowvr::vr::welcomegate
