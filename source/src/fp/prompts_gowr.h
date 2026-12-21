#pragma once
namespace gowvr::fp {
// GoW 2018 D-312 (v0.3.0; owner 2018: "the message 'Press [button] to equip the Leviathan Axe' should say 'Reach over your
// right shoulder to equip the Leviathan Axe' - only in first person with motion controls on"). STATIC (GoWR decompile,
// 2026-11-17): FUN_140bf4440 hashes "MSGS_TXT" (0x141df1680), loads that record of the language wad (r_lang_<lang>.wad,
// LZ4) and parses its "*<id>*\n<text>" lines into 16-byte records {char* text; int32 id @8; u16 lines @0xc} at
// *0x1460162e8, count *0x146016338 (int32), sorted by id - 2018's layout exactly; every prompt asks FUN_140bf5840(id,
// &text), a bsearch over that table, when it is shown. The mod points the matching records' text at its own wording while
// gameplay first person with motion controls is on, and back at the game's own text otherwise. Any thread (called from
// the pad poll).
void PromptTextTick();
}  // namespace gowvr::fp
