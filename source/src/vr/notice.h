#pragma once
// GoWR owner 2026-12-01 ("f8 didnt do anything, why?" - the dev tools' Ctrl+F8 run turned on and off 11 times with nothing
// to see -> "Yes, do both"): a short notice card in the headset, ~2.5 s, in front of the head where it looked when the
// notice came (the 3D view and the flat screen alike). Posted from any thread - the mod's own code or, through the exported
// gowrvr_Notice (src/proxy/xinput1_4.def), the owner's dev DLL. Drawn by vr/welcome_draw NoticeDraw.
#include "xr.h"

namespace gowvr::vr {

// any thread: show `title` / `line` (UTF-16, copied) for `seconds`; on = the accent dots blue (else grey). A new notice
// replaces the one up
void NoticePost(const wchar_t* title, const wchar_t* line, bool on, float seconds);

// the card's place: `dist` m ahead of the head along its level forward, `drop` m below the eyes, turned to face the head
// (pure; tools/welcome_preview checks it). head / fwd: LOCAL space
Pose NoticePlace(const float head[3], const float fwd[3], float dist, float drop);

struct NoticeLayer {
    Pose pose{};
    float w = 0.f, h = 0.f;           // metres
    const uint32_t* pixels = nullptr;  // kNW x kNH, 0xAARRGGBB premultiplied
    int pw = 0, ph = 0;
    bool dirty = false;               // new pixels (upload)
};
// render thread, every frame that submits layers: the card for this frame (false = none up). head / fwd: LOCAL space
bool NoticeFrame(const float head[3], const float fwd[3], NoticeLayer* out);

}  // namespace gowvr::vr

// the export for the dev DLL (GetProcAddress "gowrvr_Notice"): on != 0 = the blue dots
extern "C" void __cdecl gowrvr_Notice(const wchar_t* title, const wchar_t* line, int on, float seconds);
