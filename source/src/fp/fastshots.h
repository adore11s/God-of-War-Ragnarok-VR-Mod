#pragma once
// GoWR owner 2026-11-30 ("also make it so that i can spam the bow shooting cuz rn i think there is a bit of cooldown between
// shooting and then again shooting, might be because of the animations or idk"). Two cooldowns are the GAME's own, in
// Atreus' move data (r_atreus00, exec/dc/pc_le/wad_r_atreus00.dcb; tools/re: the moves' branches with their windows - see
// docs/handoff_20261130 bowmoves / bowbranches):
//  - R1 starts BowChargeShotEnter; R1 let go leaves it for BowAimShot (the shot: its "Shooting" flag frames 0 .. 3, the arrow
//    events from 0) - but only from frame 8 or 12 of the charge (two branches, prio 7, for the bow skills the player has; a
//    third one at 0, prio 6, needs all of them);
//  - from a shot (BowAimShot - two records -, BowAimRunicChargedShot, BowAimChargedShot) the next BowChargeShotEnter on R1 is
//    queued only within frames 12 .. 23 and taken at once only from 23 (0.77 s) - a press before frame 12 is lost.
// STATIC (decompile): FUN_140b37e20 walks the current move's branch list (move +0x00 list of branch POINTERS, +0x08 count;
// absolute pointers in memory - the file has them self-relative), a branch's window is two half floats at +0x18 / +0x1a
// (FUN_140c82c70: a value > 1 is frames at 30 fps, else a share of the clip), +0x1c type (0x0e = a group: +0x20 -> {list,
// count} of branches, the window on the group), +0x20 flags (0x400 = taken at once, to the move's end; else queued), +0x2c
// priority, +0x42 the command (0x1e R1), +0x47 its kind (8 = let go). This header finds the window fields to change and
// what to change them to - the shot from frame 0 of the charge, the next charge queued from frame 0 and taken from frame 3
// of the shot (after the arrow has left) - on any accessor: the game's memory (fp/combat_gowr.cpp FastShotsTick, every
// write checked against the old value) or the wad file (tools/fastshotstest, offline). Nothing is cached between calls.
#include <cstddef>
#include <cstdint>

namespace gowvr::fp::fastshots {

constexpr uint64_t kChargeEnter = 0x9e4b2aecbb357963ull;   // BowChargeShotEnter's move hash (+0x68)
constexpr uint64_t kAimShot = 0xf501ba659f0825e4ull;       // BowAimShot (the record BowChargeShotEnter lets go into)
constexpr uint64_t kShots[4] = {0xf501ba659f0825e4ull,     // BowAimShot
                                0xe9f6c461c043a628ull,     // BowAimShot (the second record)
                                0x18af5812d772adefull,     // BowAimRunicChargedShot
                                0x9a37adb7f67bc4eaull};    // BowAimChargedShot
constexpr uint16_t kHalf0 = 0x0000, kHalf3 = 0x4200, kHalf8 = 0x4800, kHalf12 = 0x4a00, kHalf23 = 0x4dc0, kHalfEnd = 0x3c00;
constexpr uint8_t kCmdR1 = 0x1e, kKindLetGo = 8, kTypeGroup = 0x0e;

inline bool IsShot(uint64_t h) {
    for (uint64_t s : kShots)
        if (s == h) return true;
    return false;
}
inline bool IsRelevant(uint64_t h) { return h == kChargeEnter || IsShot(h); }

// the memory the move data is in: the game's (absolute pointers) or the wad file's (self-relative)
struct Mem {
    virtual ~Mem() = default;
    virtual bool Ok(uint64_t a, size_t n) const = 0;   // readable
    virtual uint64_t Ptr(uint64_t a) const = 0;        // a pointer field (0 = none)
    virtual uint64_t Q(uint64_t a) const = 0;
    virtual uint32_t U(uint64_t a) const = 0;
    virtual uint16_t H(uint64_t a) const = 0;
    virtual uint8_t B(uint64_t a) const = 0;
};

struct Edit {
    uint64_t at = 0;          // the half float's address
    uint16_t from = 0, to = 0;
    int rule = 0;             // 1 the charge's let-go (8 / 12 -> 0), 2 a shot's queued group (12 .. 23 -> 0 .. 3), 3 a
                              // shot's at-once group (23 -> 3), 4 a shot's at-once branch (23 -> 3)
};

namespace detail {
inline uint64_t TargetHash(const Mem& m, uint64_t br) {
    const uint64_t t = m.Ptr(br);
    if (!t || !m.Ok(t + 0x68, 8)) return 0;
    return m.Q(t + 0x68);
}
inline bool BranchOk(const Mem& m, uint64_t br) { return br && m.Ok(br, 0x48); }
// every entry of a group leads to BowChargeShotEnter on R1 (and there is at least one)
inline bool GroupAllCharge(const Mem& m, uint64_t grp) {
    const uint64_t g = m.Ptr(grp + 0x20);
    if (!g || !m.Ok(g, 16)) return false;
    const uint64_t lst = m.Ptr(g);
    const uint32_t n = m.U(g + 8);
    if (!lst || n == 0 || n > 64 || !m.Ok(lst, (size_t)n * 8)) return false;
    for (uint32_t k = 0; k < n; ++k) {
        const uint64_t e = m.Ptr(lst + 8ull * k);
        if (!BranchOk(m, e) || m.B(e + 0x1c) == kTypeGroup || m.B(e + 0x42) != kCmdR1 || TargetHash(m, e) != kChargeEnter)
            return false;
    }
    return true;
}
inline void Add(Edit* out, int cap, int* n, uint64_t at, uint16_t from, uint16_t to, int rule) {
    for (int i = 0; i < *n; ++i)
        if (out[i].at == at) return;  // (groups are shared by the shot moves)
    if (*n < cap) out[(*n)++] = Edit{at, from, to, rule};
}
}  // namespace detail

// the edits that make the ORIGINAL data fast (fields already changed are not found again); moves: the move records of the
// set (any order; the irrelevant ones are skipped)
inline int Find(const Mem& m, const uint64_t* moves, int nMoves, Edit* out, int cap) {
    using namespace detail;
    int n = 0;
    for (int i = 0; i < nMoves; ++i) {
        const uint64_t mv = moves[i];
        if (!mv || !m.Ok(mv, 0x70)) continue;
        const uint64_t h = m.Q(mv + 0x68);
        if (!IsRelevant(h)) continue;
        const uint64_t lst = m.Ptr(mv);
        const uint32_t cnt = m.U(mv + 8);
        if (!lst || cnt == 0 || cnt > 400 || !m.Ok(lst, (size_t)cnt * 8)) continue;
        for (uint32_t k = 0; k < cnt; ++k) {
            const uint64_t br = m.Ptr(lst + 8ull * k);
            if (!BranchOk(m, br)) continue;
            const uint8_t type = m.B(br + 0x1c);
            const uint16_t ws = m.H(br + 0x18), we = m.H(br + 0x1a);
            const uint32_t fl = m.U(br + 0x20);
            if (h == kChargeEnter) {
                // rule 1: R1 let go -> BowAimShot, at once to the end, from frame 8 / 12
                if (type != kTypeGroup && m.B(br + 0x42) == kCmdR1 && m.B(br + 0x47) == kKindLetGo && (fl & 0x400) &&
                    (ws == kHalf8 || ws == kHalf12) && we == kHalfEnd && TargetHash(m, br) == kAimShot)
                    Add(out, cap, &n, br + 0x18, ws, kHalf0, 1);
                continue;
            }
            if (type == kTypeGroup) {
                if (ws == kHalf12 && we == kHalf23 && GroupAllCharge(m, br)) {  // rule 2: queued 12 .. 23 -> 0 .. 3
                    Add(out, cap, &n, br + 0x18, ws, kHalf0, 2);
                    Add(out, cap, &n, br + 0x1a, we, kHalf3, 2);
                } else if (ws == kHalf23 && we == kHalfEnd && GroupAllCharge(m, br)) {  // rule 3: at once from 23 -> 3
                    Add(out, cap, &n, br + 0x18, ws, kHalf3, 3);
                }
            } else if (m.B(br + 0x42) == kCmdR1 && (fl & 0x400) && ws == kHalf23 && we == kHalfEnd &&
                       TargetHash(m, br) == kChargeEnter) {  // rule 4: a direct at-once branch from 23 -> 3
                Add(out, cap, &n, br + 0x18, ws, kHalf3, 4);
            }
        }
    }
    return n;
}

// whether `at` is a window field (+0x18 / +0x1a) of a branch or group of the relevant moves (an undo writes only there:
// the data the edits were made in may have been unloaded since)
inline bool Reachable(const Mem& m, const uint64_t* moves, int nMoves, uint64_t at) {
    for (int i = 0; i < nMoves; ++i) {
        const uint64_t mv = moves[i];
        if (!mv || !m.Ok(mv, 0x70) || !IsRelevant(m.Q(mv + 0x68))) continue;
        const uint64_t lst = m.Ptr(mv);
        const uint32_t cnt = m.U(mv + 8);
        if (!lst || cnt == 0 || cnt > 400 || !m.Ok(lst, (size_t)cnt * 8)) continue;
        for (uint32_t k = 0; k < cnt; ++k) {
            const uint64_t br = m.Ptr(lst + 8ull * k);
            if (br && (at == br + 0x18 || at == br + 0x1a)) return true;
        }
    }
    return false;
}

}  // namespace gowvr::fp::fastshots
