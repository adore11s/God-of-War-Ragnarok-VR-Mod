#pragma once
// GoWR owner 2026-12-09 ("also in ragnarok, the welcome cards showed up late: they showed when i loaded an save and not in main
// menu"). GoW 2018 D-318's rule, ported 1:1: a window waits for ~3 s (welcome_delay_s) of the game's 3D view - a flat frame and a
// cutscene (the game's IsInCinematicMode) start the count again. GoW 2018's main menu is such a 3D view; Ragnarok's is not.
// The owner's 16:12 log (gowrvr_logs/owner_20261209_1612.log): from the front end shell (the scripts' named event
// UI_Hooks_OnFrontEndShellLoadedEvent, 24.2 s) to the save's loading screen (50.2 s) the game reported cinematic=1 the whole
// time, and its frames reached the headset as the game's own flat picture (VR check 1: "flat backbuffer 1549", stereo 1) - every
// frame started the count again; window 1 came 59.3 s in, 3 s after the loaded save's gameplay began.
// Now the main menu counts too: from that event until the next loading screen (the player not posed), the pause menu, or
// gameplay (the player posed with neither the cinematic flag nor a fade for 5 s).
// GoWR owner 2026-12-09 17:44 ("welcome cards late again"; gowrvr_logs/owner_20261209_1743.log): the main menu came up at
// 21.67 s, the owner opened its Options at 23.83 s (2.16 s later) and stayed there until the save's loading screen (37.27 s) -
// the 17:08 rule counted only with the Options shut and waited 3 s, so window 1 came 67.75 s in, again 3 s into gameplay. Now
// the Options count too (the window shows over them; the VR panel and the cheats window step aside while it is up) and the
// main menu waits only welcome_menu_delay_s (1 s). Pure, shared by stereo/r1gowr.cpp (the state), vr/panel_gowr.cpp +
// vr/xr.cpp (the gate) and tools/welcometest (both owner logs replayed).
#include <cstring>

namespace gowvr::vr::welcomegate {

// one frame the headset shows
struct Frame {
    bool rendering = false;    // the runtime shows the game (session VISIBLE / FOCUSED: the frame is submitted)
    bool flat = false;         // the game's flat picture / a 2D screen this frame (no stereo eyes)
    bool cinematic = false;    // the game's IsInCinematicMode
    bool mainMenu = false;     // MainMenu::on
    bool menuOptions = false;  // the main menu's Options are open (r1gowr FrontEndOptionsOpen) - counts since 17:44
};
// may this frame count toward the window's delay (and show it)
inline bool Counts(const Frame& f) {
    if (!f.rendering) return false;
    if (f.mainMenu) return true;  // the main menu (its Options too): its own flat picture, the cinematic flag on
    return !f.flat && !f.cinematic;         // GoW 2018 D-318: the 3D view, not a cutscene
}

// how long a window waits: delayS (welcome_delay_s, 3 s; GoW 2018 D-318) in the 3D view, at most menuDelayS
// (welcome_menu_delay_s, 1 s) at the main menu; a window asked again from the panel at most 1.5 s
inline double DelayS(bool mainMenu, bool asked, double delayS, double menuDelayS) {
    double d = delayS < 0.0 ? 0.0 : delayS;
    if (asked && d > 1.5) d = 1.5;
    if (mainMenu && d > menuDelayS) d = menuDelayS < 0.0 ? 0.0 : menuDelayS;
    return d;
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
