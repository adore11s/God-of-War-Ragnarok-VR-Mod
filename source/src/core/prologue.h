#pragma once
#include <cstdint>

// The length of the instructions a compiler puts at a function's start (D-187, 2026-12-27): a hook copies the first whole
// instructions of a function elsewhere, so it must know where one ends. On a build whose function starts with other
// instructions than the recorded ones the count is taken from the code itself. Only instructions that work anywhere are
// known here - nothing relative to its own place (a branch, a call, a RIP-relative operand) and nothing rare: 0 = do not
// touch. tools/addrtest checks it against a disassembler on every function of the game.
namespace gowvr::prologue {

// one instruction's length, 0 = not known / may not be moved
inline int InsnLength(const uint8_t* p) {
    int i = 0;
    bool opsize = false, wide = false;
    for (; i < 4; ++i) {
        if (p[i] == 0x66) opsize = true;
        else if (p[i] != 0xf2 && p[i] != 0xf3) break;
    }
    if ((p[i] & 0xf0) == 0x40) { wide = (p[i] & 8) != 0; ++i; }
    const int immz = opsize && !wide ? 2 : 4;
    const uint8_t op = p[i++];
    bool modrm = false;
    int imm = 0;
    if (op == 0x0f) {
        const uint8_t o2 = p[i++];
        if (o2 == 0x38) { ++i; modrm = true; }
        else if (o2 == 0x3a) { ++i; modrm = true; imm = 1; }
        else if (o2 == 0xa2) {}  // cpuid
        else if ((o2 >= 0x10 && o2 <= 0x17) || o2 == 0x18 || o2 == 0x0d || o2 == 0x1f || (o2 >= 0x28 && o2 <= 0x2f) ||
                 (o2 >= 0x40 && o2 <= 0x6f) || (o2 >= 0x74 && o2 <= 0x76) || o2 == 0x7e || o2 == 0x7f ||
                 (o2 >= 0x90 && o2 <= 0x9f) || o2 == 0xa3 || o2 == 0xab || o2 == 0xaf || o2 == 0xb0 || o2 == 0xb1 || o2 == 0xb3 ||
                 o2 == 0xb6 || o2 == 0xb7 || (o2 >= 0xbb && o2 <= 0xc1) || (o2 >= 0xd0 && o2 <= 0xfe)) modrm = true;
        else if ((o2 >= 0x70 && o2 <= 0x73) || o2 == 0xa4 || o2 == 0xac || o2 == 0xba || o2 == 0xc2 || (o2 >= 0xc4 && o2 <= 0xc6)) {
            modrm = true;
            imm = 1;
        } else return 0;
    } else if (op < 0x40 && (op & 7) < 6) {  // add or adc sbb and sub xor cmp
        if ((op & 7) < 4) modrm = true;
        else imm = (op & 7) == 4 ? 1 : immz;
    } else if (op >= 0x50 && op <= 0x5f) {   // push / pop
    } else if (op == 0x63 || (op >= 0x84 && op <= 0x8b) || op == 0x8d || (op >= 0xd0 && op <= 0xd3)) {
        modrm = true;
    } else if (op == 0x80 || op == 0x83 || op == 0xc0 || op == 0xc1 || op == 0x6b || op == 0xc6) {
        modrm = true;
        imm = 1;
    } else if (op == 0x81 || op == 0x69 || op == 0xc7) {
        modrm = true;
        imm = immz;
    } else if (op == 0xf6 || op == 0xf7) {
        modrm = true;
        if (((p[i] >> 3) & 7) < 2) imm = op == 0xf6 ? 1 : immz;
    } else if (op == 0xfe || op == 0xff) {
        const int r = (p[i] >> 3) & 7;
        if (r > 1 && !(op == 0xff && r == 6)) return 0;  // inc / dec / push only
        modrm = true;
    } else if (op == 0x90 || op == 0x98 || op == 0x99) {
    } else if (op == 0xa8 || op == 0x6a || (op >= 0xb0 && op <= 0xb7)) {
        imm = 1;
    } else if (op == 0xa9 || op == 0x68) {
        imm = immz;
    } else if (op >= 0xb8 && op <= 0xbf) {
        imm = wide ? 8 : immz;
    } else {
        return 0;
    }
    if (modrm) {
        const uint8_t m = p[i++];
        const int mod = m >> 6, rm = m & 7;
        if (mod != 3) {
            if (rm == 4) {
                const uint8_t sib = p[i++];
                if (mod == 0 && (sib & 7) == 5) i += 4;
            } else if (mod == 0 && rm == 5) {
                return 0;  // relative to its own place
            }
            i += mod == 1 ? 1 : mod == 2 ? 4 : 0;
        }
    }
    return i + imm;
}

// whole instructions from p on, at least `need` bytes; 0 = one of them may not be moved, or more than `most` bytes
inline int Movable(const uint8_t* p, int need, int most = 16) {
    int n = 0;
    while (n < need) {
        const int k = InsnLength(p + n);
        if (!k) return 0;
        n += k;
    }
    return n <= most ? n : 0;
}

}  // namespace gowvr::prologue
