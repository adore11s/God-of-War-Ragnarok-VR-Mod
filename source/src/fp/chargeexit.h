#pragma once
// GoWR owner 2026-11-30 23:00 ("make the atreus bow so that when i pull the string 80 percent or more and dont shoot like
// keep on pulling and then stop pulling like less than 80 percent, then make it so that it will not shoot, cuz rn when i get
// under 80 percent it will shoot because maybe the aiming mode turns off").
//
// What happened (his logs): since the charge (R1 / R2 held while the string is held drawn, 14:00) easing the string off let
// L2 go and R1 150 ms later - and the game's aim ended only 164 .. 177 ms after the ease, right behind that R1 (before the
// charge existed: 14 ms after L2, no shot). STATIC (r_atreus00's move data, tools/re/bowgraph_gowr.py; GoWR.exe):
//  - his charge moves (BowChargeShotEnter, BowAimIdleCharged, their runic twins, the two BowAimEnter that lead in) have NO
//    branch that leaves them when L2 is let go; every one has "R1 / R2 up -> a shot" (+0x42 the button, +0x47 kind 8, no
//    button needed held - L2 plays no part): a charge can only end in a shot (or a hit, an evade, a block ...). Whatever the
//    order the buttons are let go in, letting R1 go is the shot;
//  - the plain aim (BowAimUpDown, hash a862604a58e2ae8f) does have the exit: its last branch - no target, flags 0x80407,
//    command 0x34 (none), L2 in the buttons that must be UP (+0x28 = 0x40). FUN_140b3b930: a branch without a target (or with
//    flag 0x80000) ends the action (FUN_140b3a9d0) and starts nothing;
//  - a branch list is an array of pointers (move +0x00) and a count (move +0x08, u32); FUN_140b37e20 walks it every frame,
//    FUN_140b37320 keeps the highest priority (a priority > 0 counts 2000 + it), among equals one at random by weight.
//  - FUN_140d98ff0 runs the actions, takes their chosen branch, and - no action left - runs the STANDING list (the set's
//    +0x18 / +0x20) in the SAME frame: "R1 held for a time, L2 up" there (0x38dbf0, prio 8) starts his hold-R1 attack, R2 the
//    same (0x38deb8). So an R1 still down when the aim ends would swing; and an R1 let go before L2 is the shot. Both
//    buttons come from one pad sample a frame (FUN_14070d020: the word at +0x28, the masks and "let go" read that word).
// So the charge moves get the game's OWN exit: a copy of BowAimUpDown's branch, its priority 990 (above every shot's 6 .. 8 -
// the shot loses although R1 goes up in the same frame - and below the game's own aborts 1000 / 1005), appended to a copy of
// each move's list; and archery.h lets L2 and R1 / R2 go TOGETHER. The action ends, no shot, no arrow, no runic meter. A shot
// is as before: R1 goes up while L2 is still held (archery.h keeps L2 until the game is out of the charge).
// Only while Atreus' VR archery is on (fp/combat_gowr ChargeExitTick); taken back when it is off. The rules run on any
// accessor: the game's memory, or the wad file (tools/chargetest runs the game's branch rules on it).
#include "fastshots.h"
#include <cstring>

namespace gowvr::fp::chargeexit {

using fastshots::Mem;

constexpr uint64_t kAimHeld = 0xa862604a58e2ae8full;  // BowAimUpDown: the plain aim (the game's exit branch is in its list)
// the moves that let R1 / R2 go into a shot (found by scanning every move of r_atreus00 - tools/re, 12 moves)
constexpr uint64_t kCharge[] = {
    0x9e4b2aecbb357963ull,  // BowChargeShotEnter
    0x1ae38a107cc6b640ull, 0x798ab2a946e7e066ull, 0x798ab2a946e7fc15ull,                          // BowAimIdleCharged
    0xf245c169cae0c041ull,  // BowChargeShotEnterRunic
    0xeb01ebe4028d8090ull, 0xb4110e1e756e1489ull, 0x66afef91c097b9bfull, 0xf526dba3f5358cc6ull,
    0x66afef91c097464eull,                                                                        // BowAimIdleChargedRunic
    0x2d621248c594ee94ull, 0x2c3df19027ae4e1bull};                                                // BowAimEnter (R2 / R1 held)
constexpr int kMaxMoves = (int)(sizeof(kCharge) / sizeof(kCharge[0]));
constexpr uint32_t kMaxList = 80;       // (the longest has 30 branches)
constexpr uint32_t kRecBytes = 0x50;    // a type-0 branch record
constexpr int16_t kPrio = 990;
constexpr uint8_t kCmdR2 = 0x1f, kCmdNone = 0x34;
constexpr uint32_t kL2Up = 0x40, kEndsAction = 0x80000, kAtOnce = 0x400;

inline bool IsCharge(uint64_t h) {
    for (uint64_t c : kCharge)
        if (c == h) return true;
    return false;
}
// the charge held at its charged end (the game's "charged aim": BowAimIdleCharged[Runic])
inline bool IsCharged(uint64_t h) { return IsCharge(h) && h != kCharge[0] && h != kCharge[4] && h != kCharge[10] && h != kCharge[11]; }
inline bool IsRelevant(uint64_t h) { return IsCharge(h) || h == kAimHeld; }

// the game's exit branch: a direct entry without a target that ends the action when L2 is up, unconditional
inline bool IsExit(const Mem& m, uint64_t br) {
    return br && m.Ok(br, kRecBytes) && m.B(br + 0x1c) == 0 && m.Q(br) == 0 && m.Q(br + 0x08) == 0 && m.Q(br + 0x10) == 0 &&
           (m.U(br + 0x20) & (kEndsAction | kAtOnce)) == (kEndsAction | kAtOnce) && m.H(br + 0x42) == kCmdNone &&
           m.U(br + 0x24) == 0 && m.U(br + 0x28) == kL2Up;
}
// a branch that lets R1 / R2 go into a bow shot
inline bool IsLetGoShot(const Mem& m, uint64_t br) {
    if (!br || !m.Ok(br, kRecBytes) || m.B(br + 0x1c) == fastshots::kTypeGroup) return false;
    const uint16_t cmd = m.H(br + 0x42);
    if ((cmd != fastshots::kCmdR1 && cmd != kCmdR2) || m.B(br + 0x47) != fastshots::kKindLetGo) return false;
    return fastshots::IsShot(fastshots::detail::TargetHash(m, br));
}

struct Target { uint64_t move = 0, list = 0; uint32_t count = 0; };
struct Plan {
    uint64_t exit = 0;          // the game's exit branch (0 = not found: nothing is changed)
    Target t[kMaxMoves];        // the charge moves without the exit yet
    int n = 0;
    int already = 0;            // ... with it (any exit branch already in their list)
};
// moves: the records of the set (any order, irrelevant ones skipped)
inline void Find(const Mem& m, const uint64_t* moves, int nMoves, Plan* p) {
    *p = Plan{};
    for (int i = 0; i < nMoves; ++i) {
        const uint64_t mv = moves[i];
        if (!mv || !m.Ok(mv, 0x70) || m.Q(mv + 0x68) != kAimHeld || p->exit) continue;
        const uint64_t lst = m.Ptr(mv);
        const uint32_t n = m.U(mv + 8);
        if (!lst || n == 0 || n > kMaxList || !m.Ok(lst, (size_t)n * 8)) continue;
        for (uint32_t k = 0; k < n; ++k) {
            const uint64_t br = m.Ptr(lst + 8ull * k);
            if (IsExit(m, br)) { p->exit = br; break; }
        }
    }
    for (int i = 0; i < nMoves && p->n < kMaxMoves; ++i) {
        const uint64_t mv = moves[i];
        if (!mv || !m.Ok(mv, 0x70) || !IsCharge(m.Q(mv + 0x68))) continue;
        const uint64_t lst = m.Ptr(mv);
        const uint32_t n = m.U(mv + 8);
        if (!lst || n == 0 || n >= kMaxList || !m.Ok(lst, (size_t)n * 8)) continue;
        bool shot = false, exit = false;
        for (uint32_t k = 0; k < n; ++k) {
            const uint64_t br = m.Ptr(lst + 8ull * k);
            shot |= IsLetGoShot(m, br);
            exit |= IsExit(m, br);
        }
        if (exit) ++p->already;
        else if (shot) p->t[p->n++] = Target{mv, lst, n};
    }
}
// the copy of the game's exit branch that goes into the charge moves' lists
inline bool BuildExit(const Mem& m, uint64_t exit, uint8_t out[kRecBytes]) {
    if (!IsExit(m, exit)) return false;
    for (uint32_t i = 0; i < kRecBytes; ++i) out[i] = m.B(exit + i);
    memcpy(out + 0x2c, &kPrio, 2);
    return true;
}

}  // namespace gowvr::fp::chargeexit
