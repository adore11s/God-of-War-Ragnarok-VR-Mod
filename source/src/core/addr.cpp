// D-187: game addresses for any build of GoWR.exe - see addr.h.
#include "addr.h"
#include "log.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace gowvr {
namespace {

struct Entry {
    uint64_t va;
    char type;        // f a function's start / p a place inside a function / d data / s a section's start
    const char* sec;  // the section it is in
    uint64_t files;   // the source files that use it (kFiles' bits)
};
struct Sig {
    int kind, dispOff, insnEnd, delta, anchor;
    const char* pat;
};
#define F(name) name,
#define A(va, type, sec, files)
#define S(kind, disp, end, delta, anchor, pat)
const char* const kFiles[] = {
#include "addrsigs.inc"
};
#undef F
#undef A
#define F(name)
#define A(va, type, sec, files) {va, type, sec, files},
const Entry kEntries[] = {
#include "addrsigs.inc"
};
#undef A
#undef S
#define A(va, type, sec, files) {-1, 0, 0, 0, 0, nullptr},  // the next address' signatures follow
#define S(kind, disp, end, delta, anchor, pat) {kind, disp, end, delta, anchor, pat},
const Sig kSigs[] = {
#include "addrsigs.inc"
};
#undef F
#undef A
#undef S
constexpr int kN = (int)(sizeof(kEntries) / sizeof(kEntries[0]));
constexpr int kNSig = (int)(sizeof(kSigs) / sizeof(kSigs[0]));

// The addresses only one feature needs: missing = that feature off, the mod runs
struct Optional { uint64_t va; const char* what; };
const Optional kOptional[] = {
#include "addropt.inc"
};

struct Parsed {
    std::vector<uint8_t> b, m;  // bytes; mask 0 open / 1 must match / 2 open, the byte is the recorded value
};

AddrState g_state = AddrState::kOff;
bool g_recorded = false;
int g_pretend = 0;  // (AddrPretend)
char g_buildText[224] = "not checked yet";
uintptr_t g_base = 0;
std::atomic<uintptr_t> g_found[kN] = {};     // 0 = not found
std::atomic<uintptr_t> g_answer[kN] = {};    // what GameVa gives: the found place, or the harmless stand-in
AddrResult g_result[kN] = {};

const Optional* OptionalOf(uint64_t va) {
    for (const Optional& o : kOptional)
        if (o.va == va) return &o;
    return nullptr;
}

int Hex(char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }
Parsed Parse(const char* s) {
    Parsed p;
    while (*s) {
        if (*s == ' ') { ++s; continue; }
        if (*s == '?') { p.b.push_back(0); p.m.push_back(0); s += 2; continue; }
        const bool soft = *s == '~';
        if (soft) ++s;
        p.b.push_back((uint8_t)(Hex(s[0]) << 4 | Hex(s[1])));
        p.m.push_back(soft ? 2 : 1);
        s += 2;
    }
    return p;
}

// ---- the image ---------------------------------------------------------------------------------------------------------
struct Image {
    uintptr_t base = 0;
    const IMAGE_NT_HEADERS64* nt = nullptr;
    const uint8_t* text = nullptr;
    size_t textLen = 0;
    const IMAGE_RUNTIME_FUNCTION_ENTRY* fn = nullptr;  // .pdata, sorted by address
    size_t nFn = 0;

    bool Open(uintptr_t b) {
        base = b;
        const auto* dos = (const IMAGE_DOS_HEADER*)b;
        if (!b || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        nt = (const IMAGE_NT_HEADERS64*)(b + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return false;
        const IMAGE_SECTION_HEADER* t = Section(".text");
        if (!t) {  // (named differently: the largest section that holds code)
            const auto* s = IMAGE_FIRST_SECTION(nt);
            for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
                if ((s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) && (!t || s[i].Misc.VirtualSize > t->Misc.VirtualSize)) t = &s[i];
        }
        if (!t) return false;
        text = (const uint8_t*)b + t->VirtualAddress;
        textLen = t->Misc.VirtualSize;
        const auto& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (d.VirtualAddress && d.VirtualAddress + (size_t)d.Size <= nt->OptionalHeader.SizeOfImage) {
            fn = (const IMAGE_RUNTIME_FUNCTION_ENTRY*)(b + d.VirtualAddress);
            nFn = d.Size / sizeof(*fn);
            while (nFn && !fn[nFn - 1].BeginAddress) --nFn;
        }
        return true;
    }
    const IMAGE_SECTION_HEADER* Section(const char* name) const {
        const auto* s = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
            if (strncmp((const char*)s[i].Name, name, 8) == 0) return &s[i];
        return nullptr;
    }
    bool InText(uintptr_t a) const { return a >= (uintptr_t)text && a < (uintptr_t)text + textLen; }
    bool InImage(uintptr_t a) const { return a >= base + 0x1000 && a < base + nt->OptionalHeader.SizeOfImage; }
    const IMAGE_RUNTIME_FUNCTION_ENTRY* FunctionAt(uintptr_t a) const {
        const uint32_t rva = (uint32_t)(a - base);
        size_t lo = 0, hi = nFn;
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (fn[mid].BeginAddress <= rva) lo = mid + 1; else hi = mid;
        }
        return lo && rva < fn[lo - 1].EndAddress ? &fn[lo - 1] : nullptr;
    }
    // the start of the function that holds `a` (a part moved away from its function leads back to it); 0 = none known
    uintptr_t FunctionStart(uintptr_t a) const {
        const IMAGE_RUNTIME_FUNCTION_ENTRY* f = FunctionAt(a);
        for (int i = 0; f && i < 8; ++i) {
            const uint32_t u = f->UnwindData & ~1u;
            if (!u || u + 4u > nt->OptionalHeader.SizeOfImage) break;
            const uint8_t* ui = (const uint8_t*)base + u;
            if (!((ui[0] >> 3) & 4)) break;  // UNW_FLAG_CHAININFO
            f = (const IMAGE_RUNTIME_FUNCTION_ENTRY*)(ui + 4 + ((ui[2] + 1) & ~1) * 2);
        }
        return f ? base + f->BeginAddress : 0;
    }
};

// ---- the search --------------------------------------------------------------------------------------------------------
struct Hit {
    uintptr_t place = 0;         // where it leads (0 = no match)
    const uint8_t* at = nullptr;  // the match
    bool several = false;         // to more than one place: no vote
};

uintptr_t LeadsTo(const Image& im, const Sig& s, const uint8_t* match) {
    switch (s.kind) {
    case 0: return (uintptr_t)match + s.dispOff;
    case 1: {
        int32_t d;
        memcpy(&d, match + s.dispOff, 4);
        return (uintptr_t)match + s.insnEnd + d + s.delta;
    }
    case 3: return im.FunctionStart((uintptr_t)match + s.dispOff);
    }
    return 0;
}

// one pass over the code for all signatures: at every byte pair, the signatures whose rarest pair it is
void Scan(const Image& im, const std::vector<Parsed>& parsed, std::vector<Hit>& hits) {
    std::unique_ptr<int[]> head(new int[65536]), next(new int[kNSig]);
    std::fill_n(head.get(), 65536, -1);
    for (int i = 0; i < kNSig; ++i) {
        const Parsed& p = parsed[i];
        const int a = kSigs[i].anchor;
        if (a < 0 || (size_t)a + 1 >= p.b.size()) continue;
        const int key = p.b[a] << 8 | p.b[a + 1];
        next[i] = head[key];
        head[key] = i;
    }
    const uint8_t* const lo = im.text;
    const size_t len = im.textLen;
    for (size_t pos = 0; pos + 1 < len; ++pos) {
        int i = head[lo[pos] << 8 | lo[pos + 1]];
        for (; i >= 0; i = next[i]) {
            const Parsed& p = parsed[i];
            const size_t a = (size_t)kSigs[i].anchor, n = p.b.size();
            if (pos < a || pos - a + n > len) continue;
            const uint8_t* at = lo + pos - a;
            size_t k = 0;
            while (k < n && (p.m[k] != 1 || at[k] == p.b[k])) ++k;
            if (k < n) continue;
            const uintptr_t t = LeadsTo(im, kSigs[i], at);
            if (!t) continue;
            Hit& h = hits[i];
            if (!h.place) { h.place = t; h.at = at; }
            else if (h.place != t) h.several = true;
        }
    }
}

// is the place the right kind of thing?
bool RightKind(const Image& im, const Entry& e, uintptr_t a) {
    if (!im.InImage(a)) return false;
    if (e.type == 'd') return !im.InText(a);
    if (!im.InText(a)) return false;
    if (e.type == 'f') {  // a function's start - or code .pdata does not know (a small function without a frame)
        const uintptr_t s = im.FunctionStart(a);
        return !s || s == a;
    }
    return true;
}

AddrState Resolve(uintptr_t imageBase) {
    g_base = imageBase;
    g_recorded = false;
    Image im;
    if (!im.Open(imageBase)) {
        Log("addr: the game's program image cannot be read");
        return AddrState::kOff;
    }
    std::vector<Parsed> parsed((size_t)kNSig);
    for (int i = 0; i < kNSig; ++i)
        if (kSigs[i].pat && kSigs[i].kind != 2 && kSigs[i].kind != 4) parsed[i] = Parse(kSigs[i].pat);
    std::vector<Hit> hits((size_t)kNSig);
    Scan(im, parsed, hits);

    int same = 0, moved = 0, missingNeeded = 0, missingOptional = 0, sigsTried = 0, sigsHit = 0, dissent = 0, changed = 0;
    int si = 0;
    std::vector<uintptr_t> lone((size_t)kN, 0), places((size_t)kN, 0);
    std::vector<int> firstSig((size_t)kN + 1, kNSig);
    for (int e = 0; e < kN; ++e) {
        const Entry& en = kEntries[e];
        const int first = ++si;  // (past the address' own row)
        firstSig[e] = first;
        while (si < kNSig && kSigs[si].kind >= 0) ++si;
        struct Vote { uintptr_t place; int weight, count; } v[16] = {};
        int nv = 0, total = 0;
        for (int i = first; i < si; ++i) {
            const Sig& s = kSigs[i];
            uintptr_t place = 0;
            int w = s.delta ? 1 : 2;  // (a neighbour's address says less: the distance may have changed)
            ++total;
            if (s.kind == 2) {
                const IMAGE_SECTION_HEADER* sec = im.Section(s.pat);
                place = sec ? im.base + sec->VirtualAddress : 0;
            } else if (s.kind == 4) {
                const auto& d = im.nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
                if (d.VirtualAddress) {
                    const auto* t = (const IMAGE_TLS_DIRECTORY64*)(im.base + d.VirtualAddress);
                    uintptr_t a = (uintptr_t)t->AddressOfIndex;
                    if (!im.InImage(a)) a = a - (uintptr_t)im.nt->OptionalHeader.ImageBase + im.base;  // (an unrelocated copy)
                    place = im.InImage(a) ? a : 0;
                }
                w = 8;
            } else {
                ++sigsTried;
                if (hits[i].place) ++sigsHit;
                if (hits[i].several) continue;
                place = hits[i].place;
            }
            if (!place || (en.type != 's' && !RightKind(im, en, place))) continue;
            int k = 0;
            while (k < nv && v[k].place != place) ++k;
            if (k == nv) { if (nv == 16) continue; v[nv++] = {place, 0, 0}; }
            v[k].weight += w;
            ++v[k].count;
        }
        std::sort(v, v + nv, [](const Vote& a, const Vote& b) { return a.weight > b.weight; });
        const int second = nv > 1 ? v[1].weight : 0;
        int against = 0;
        for (int k = 1; k < nv; ++k) against += v[k].count;
        // clearly more votes than any other place; a lone vote has to pass the check below
        const bool ok = nv > 0 && v[0].weight >= second * 2 && v[0].weight >= 3;
        places[e] = ok ? v[0].place : 0;
        if (!ok && nv == 1) lone[e] = v[0].place;
        g_result[e] = {en.va, places[e], nv ? v[0].count : 0, against, total, en.type, OptionalOf(en.va) != nullptr};
        if (against) ++dissent;
    }
    // one vote only, none against: taken when the place moved as its neighbours did - between the nearest well-found
    // addresses of the same section, and as far as they (a build keeps its order; a mistaken match lands anywhere)
    for (int e = 0; e < kN; ++e) {
        if (!lone[e]) continue;
        int64_t lo = INT64_MAX, hi = INT64_MIN;
        bool inOrder = true;
        for (int dir = -1; dir <= 1; dir += 2)
            for (int n = e + dir; n >= 0 && n < kN; n += dir) {
                if (strcmp(kEntries[n].sec, kEntries[e].sec) != 0) break;
                if (!places[n]) continue;
                const int64_t its = (int64_t)(places[n] - im.base) - (int64_t)(kEntries[n].va - 0x140000000ull);
                lo = (std::min)(lo, its);
                hi = (std::max)(hi, its);
                inOrder = inOrder && (dir < 0 ? places[n] < lone[e] : places[n] > lone[e]);
                break;
            }
        const int64_t mine = (int64_t)(lone[e] - im.base) - (int64_t)(kEntries[e].va - 0x140000000ull);
        // (neighbours that moved very differently say nothing about what lies between them)
        if (lo > hi || hi - lo > 0x10000 || !inOrder || mine < lo - 0x1000 || mine > hi + 0x1000) lone[e] = 0;
    }
    // a variable nothing led to, close between two well-found ones that both moved by exactly the same distance: nothing
    // was put in or taken out between them, so it moved by that distance as well
    std::vector<uintptr_t> between((size_t)kN, 0);
    int deduced = 0;
    for (int e = 1; e + 1 < kN; ++e) {
        if (places[e] || lone[e] || kEntries[e].type != 'd') continue;
        int a = e - 1, b = e + 1;
        while (a >= 0 && !places[a]) --a;
        while (b < kN && !places[b]) ++b;
        if (a < 0 || b >= kN || kEntries[a].type != 'd' || kEntries[b].type != 'd' || strcmp(kEntries[a].sec, kEntries[b].sec) != 0 ||
            kEntries[b].va - kEntries[a].va > 0x1000 || places[b] - places[a] != (uintptr_t)(kEntries[b].va - kEntries[a].va)) continue;
        between[e] = places[a] + (uintptr_t)(kEntries[e].va - kEntries[a].va);
        ++deduced;
    }
    if (deduced) Log("addr: %d variables placed by the ones round them", deduced);
    for (int e = 0; e < kN; ++e) {
        const Entry& en = kEntries[e];
        if (lone[e]) g_result[e].found = places[e] = lone[e];
        if (between[e]) g_result[e].found = places[e] = between[e];
        const uintptr_t place = places[e];
        const int first = firstSig[e];
        si = e + 1 < kN ? firstSig[e + 1] - 1 : kNSig;
        g_found[e] = place;
        g_answer[e] = place;
        const Optional* opt = OptionalOf(en.va);
        const uintptr_t recorded = im.base + (uintptr_t)(en.va - 0x140000000ull);
        if (!place) {
            if (opt) ++missingOptional; else ++missingNeeded;
        } else if (place == recorded) {
            ++same;
        } else {
            ++moved;
        }
        // the soft bytes of the signatures that led here: a frame size or an offset into a game object that changed
        if (place && place != recorded)
            for (int i = first; i < si; ++i) {
                if (hits[i].place != place || hits[i].several) continue;
                const Parsed& p = parsed[i];
                for (size_t k = 0; k < p.b.size(); ++k)
                    if (p.m[k] == 2 && hits[i].at[k] != p.b[k]) {
                        if (++changed <= 24)
                            Log("addr:   changed at 0x%llx (for 0x%llx): byte %zu is %02x, recorded %02x",
                                (unsigned long long)((uintptr_t)hits[i].at - im.base + 0x140000000ull), (unsigned long long)en.va, k,
                                hits[i].at[k], p.b[k]);
                        break;
                    }
            }
    }
    // nothing of the code is there: packed, and unpacked only when the game itself starts
    if (sigsHit * 20 < sigsTried) {
        const uintptr_t entry = im.base + im.nt->OptionalHeader.AddressOfEntryPoint;
        _snprintf_s(g_buildText, _TRUNCATE, "mod off: only %d of %d signatures found in the game's code", sigsHit, sigsTried);
        Log("addr: only %d of %d signatures are in the game's code%s", sigsHit, sigsTried,
            im.InText(entry) ? "" : " - it is not unpacked yet");
        return im.InText(entry) ? AddrState::kOff : AddrState::kNotReadable;
    }
    int shown = 0;
    if (missingNeeded || missingOptional || dissent)
        for (int e = 0; e < kN && shown < 60; ++e) {
            const AddrResult& r = g_result[e];
            if (r.found && !r.against) continue;
            ++shown;
            char who[160] = "";
            for (int f = 0; f < (int)(sizeof(kFiles) / sizeof(kFiles[0])); ++f)
                if (kEntries[e].files >> f & 1) { if (*who) strncat_s(who, ", ", _TRUNCATE); strncat_s(who, kFiles[f], _TRUNCATE); }
            const Optional* o = OptionalOf(r.va);
            Log("addr:   0x%llx %s: %d of %d signatures agree, %d against (%s)%s%s", (unsigned long long)r.va,
                r.found ? "found" : "NOT FOUND", r.votes, r.sigs, r.against, who, r.found ? "" : o ? " - switched off: " : " - NEEDED",
                !r.found && o ? o->what : "");
        }
    if (g_pretend) {
        for (int e = 0; e < kN; ++e)
            if (g_pretend & 4 && OptionalOf(kEntries[e].va)) { g_found[e] = 0; g_answer[e] = 0; ++missingOptional; }
        Log("addr: TEST (addr_test %d): treated as another build, %d addresses given up", g_pretend, missingOptional);
    }
    g_recorded = same == kN && !g_pretend;
    const bool on = missingNeeded == 0;
    Log("addr: %d addresses from %d signatures (%d in the code) - %d as recorded, %d moved, %d not found (%d needed); %d changed "
        "fields -> %s", kN, sigsTried, sigsHit, same, moved, missingNeeded + missingOptional, missingNeeded, changed,
        !on ? "the mod stays off (flat game untouched)" : missingOptional ? "the mod runs without the features named above"
                                                                         : "all found, the mod runs");
    _snprintf_s(g_buildText, _TRUNCATE, "%s: %d addresses found by signature - %d as recorded, %d moved, %d not found (%d needed), "
                "%d changed fields", on ? "mod on" : "mod off", kN, same, moved, missingNeeded + missingOptional, missingNeeded, changed);
    return on ? AddrState::kOn : AddrState::kOff;
}

// harmless answers for what was not found: code that returns 0 (int / pointer / float), and a zeroed page per data address
void MakeStandIns() {
    int nd = 0;
    bool any = false;
    for (int e = 0; e < kN; ++e)
        if (!g_found[e]) { any = true; nd += kEntries[e].type == 'd'; }
    if (!any) return;
    constexpr size_t kPage = 4096;
    uint8_t* code = (uint8_t*)VirtualAlloc(nullptr, kPage, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint8_t* data = nd ? (uint8_t*)VirtualAlloc(nullptr, kPage * nd, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) : nullptr;
    if (!code || (nd && !data)) { g_state = AddrState::kOff; return; }
    memset(code, 0xcc, kPage);
    static const uint8_t kRet0[] = {0x33, 0xc0, 0x0f, 0x57, 0xc0, 0xc3};  // xor eax,eax; xorps xmm0,xmm0; ret
    memcpy(code + 64, kRet0, sizeof(kRet0));
    DWORD old;
    VirtualProtect(code, kPage, PAGE_EXECUTE_READ, &old);
    int k = 0;
    for (int e = 0; e < kN; ++e)
        if (!g_found[e]) g_answer[e] = kEntries[e].type == 'd' ? (uintptr_t)data + kPage * k++ + kPage / 4 : (uintptr_t)code + 64;
}

int Find(uint64_t va) {
    int lo = 0, hi = kN;  // sorted by address (the generator writes it so)
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (kEntries[mid].va < va) lo = mid + 1; else hi = mid;
    }
    return lo < kN && kEntries[lo].va == va ? lo : -1;
}

}  // namespace

AddrState AddrInit() {
    const ULONGLONG t0 = GetTickCount64();
    Log("addr: finding the game's %d addresses by their signatures", kN);
    g_state = Resolve((uintptr_t)GetModuleHandleW(nullptr));
    if (g_state == AddrState::kOn) MakeStandIns();
    Log("addr: the search took %llu ms%s", (unsigned long long)(GetTickCount64() - t0),
        g_recorded ? " - every address at its recorded place" : "");
    return g_state;
}

bool AddrUsable() { return g_state == AddrState::kOn; }
bool AddrAsRecorded() { return g_recorded; }
void AddrPretend(int bits) { g_pretend = bits & 6; }
const char* AddrBuildText() { return g_buildText; }

uintptr_t GameVa(uint64_t staticVa) {
    if (g_recorded) return g_base + (uintptr_t)(staticVa - 0x140000000ull);
    const int i = Find(staticVa);
    if (i >= 0) return g_answer[i].load(std::memory_order_relaxed);
    // an address computed from a recorded one (a table + index * stride, a struct field): relative to the nearest
    // recorded address at or below it, within 64 KB
    int lo = 0, hi = kN;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (kEntries[mid].va <= staticVa) lo = mid + 1; else hi = mid;
    }
    if (lo > 0 && g_found[lo - 1] && staticVa - kEntries[lo - 1].va < 0x10000)
        return g_found[lo - 1] + (uintptr_t)(staticVa - kEntries[lo - 1].va);
    static LONG logged = 0;
    if (InterlockedIncrement(&logged) <= 20)
        Log("addr: 0x%llx is not in the signature table - not usable on this build", (unsigned long long)staticVa);
    return 0;
}

bool AddrHave(std::initializer_list<uint64_t> vas) {
    for (uint64_t va : vas) {
        const int i = Find(va);
        if (i < 0 || !g_found[i]) return false;
    }
    return true;
}

bool AddrConfirm(uint64_t staticVa, uintptr_t target) {
    const int i = Find(staticVa);
    if (i < 0) return false;
    const uintptr_t have = g_found[i];
    if (have) return have == target;
    Log("addr: 0x%llx known from the call to it", (unsigned long long)staticVa);
    g_answer[i] = target;
    g_found[i] = target;
    return true;
}

int AddrCount() { return kN; }
AddrResult AddrResultAt(int i) { return g_result[i]; }
AddrState AddrTestImage(uintptr_t imageBase) { return g_state = Resolve(imageBase); }

}  // namespace gowvr
