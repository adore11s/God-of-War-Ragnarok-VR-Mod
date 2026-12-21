#pragma once
// GoW 2018 D-318 / D-328 (v0.3.0), playbook 11.4: the welcome windows' DRAWING - the panel's pattern, the built-in
// Montserrat, the pages' text - shared by the mod (vr/panel_gowr.cpp: when and where the windows show) and
// tools/welcome_preview (PNGs of every window from this exact code, to check a new or changed window before the headset).
// GoWR: the playbook's three windows (WELCOME / KO-FI SUPPORTER / VR CONTROLS) plus 2018's FIRST PERSON window (third of
// four, owner 2026-11-17: "yes"), in the owner's Ragnarok blue (2026-11-17). GoWR owner 2026-12-09: two more - PERFORMANCE
// (the Low preset, shader compiling) after KO-FI SUPPORTER, ATREUS' BOW (drawing, shooting, the charge, the runic R2) after
// FIRST PERSON; laid out like FIRST PERSON (playbook 11.4: a game-specific controls window)
#include <windows.h>
#include <cstdint>

namespace gowvr::vr::welcome {
constexpr int kWW = 1200, kWH = 820;  // the window's pixels
constexpr int kWelPages = 6;          // WELCOME, KO-FI SUPPORTER, PERFORMANCE, FIRST PERSON, ATREUS' BOW, VR CONTROLS
// GoWR owner 2026-12-09 ("when you press the playstation button in vr panel, it will create a welcome message"): a window of
// its own after the set (not part of the first start, no page dots, an OK bubble) - the touchpad and the PSVR2 Toolkit
constexpr int kPsPage = kWelPages;
extern uint32_t g_wOut[kWW * kWH];    // the last drawn window, 0xAARRGGBB premultiplied
extern RECT g_wBtn;                   // the CONTINUE / START bubble in g_wOut's pixels
uint32_t PatternPixel(int px, int py);  // one pixel of the VR panel's background pattern (0x00RRGGBB)
bool MakeD2D();                         // Direct2D / DirectWrite / WIC and the fonts (once); false = unavailable
// page 0..kWelPages-1 (or kPsPage) into g_wOut (hover = the bubble pointed at); firstPage: the first page of the set shown
// (the page dots count from it - 2026-12-09: the panel's replay of the controls windows shows three)
void WelcomeDraw(int page, bool hover, int firstPage = 0);
// GoWR owner 2026-12-01 ("f8 didnt do anything" -> "Yes, do both"): a short notice card (vr/notice.cpp - the dev tools'
// Ctrl+F8 on / off, through the mod's gowrvr_Notice export): the panel's pattern, a title and one line, into g_nOut
constexpr int kNW = 900, kNH = 200;
extern uint32_t g_nOut[kNW * kNH];
void NoticeDraw(const wchar_t* title, const wchar_t* line, bool on);  // on: the accent dot blue, else grey
}  // namespace gowvr::vr::welcome
