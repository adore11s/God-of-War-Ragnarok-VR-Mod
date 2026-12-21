// The notice card in the headset (see notice.h).
#include "notice.h"
#include "welcome_draw.h"
#include "../core/log.h"
#include <windows.h>
#include <cmath>
#include <cstring>
#include <cwchar>

namespace gowvr::vr {
namespace {
SRWLOCK g_lock = SRWLOCK_INIT;
wchar_t g_title[96] = L"", g_line[160] = L"";
bool g_on = false;
unsigned g_seq = 0;          // a new notice posted
ULONGLONG g_until = 0;       // shown until (GetTickCount64)
}  // namespace

void NoticePost(const wchar_t* title, const wchar_t* line, bool on, float seconds) {
    AcquireSRWLockExclusive(&g_lock);
    wcsncpy_s(g_title, title ? title : L"", _TRUNCATE);
    wcsncpy_s(g_line, line ? line : L"", _TRUNCATE);
    g_on = on;
    ++g_seq;
    g_until = GetTickCount64() + (ULONGLONG)(fminf(fmaxf(seconds, 0.5f), 10.f) * 1000.f);
    ReleaseSRWLockExclusive(&g_lock);
    Log("notice: '%ls' - %ls (%.1f s)", title ? title : L"", line ? line : L"", seconds);
}

Pose NoticePlace(const float head[3], const float fwd[3], float dist, float drop) {
    float fx = fwd[0], fz = fwd[2];
    const float n = sqrtf(fx * fx + fz * fz);
    if (n < 1e-4f) { fx = 0.f; fz = -1.f; } else { fx /= n; fz /= n; }  // (looking straight up / down: -Z)
    Pose p{};
    p.p[0] = head[0] + fx * dist;
    p.p[1] = head[1] - drop;
    p.p[2] = head[2] + fz * dist;
    // a quad shows its +Z side: +Z turned to -forward (toward the head), about Y only (level)
    const float yaw = atan2f(-fx, -fz);
    p.q[0] = 0.f; p.q[1] = sinf(0.5f * yaw); p.q[2] = 0.f; p.q[3] = cosf(0.5f * yaw);
    return p;
}

bool NoticeFrame(const float head[3], const float fwd[3], NoticeLayer* out) {
    static unsigned shownSeq = 0;
    static Pose pose{};
    static bool drawn = false;
    wchar_t title[96], line[160];
    bool on;
    unsigned seq;
    ULONGLONG until;
    AcquireSRWLockShared(&g_lock);
    seq = g_seq;
    until = g_until;
    on = g_on;
    memcpy(title, g_title, sizeof(title));
    memcpy(line, g_line, sizeof(line));
    ReleaseSRWLockShared(&g_lock);
    if (!seq || GetTickCount64() >= until) return false;
    out->dirty = false;
    if (seq != shownSeq) {  // a new notice: drawn once, placed where the head looks now (then it stays put)
        shownSeq = seq;
        welcome::NoticeDraw(title, line, on);
        drawn = true;
        pose = NoticePlace(head, fwd, 1.4f, 0.25f);
        out->dirty = true;
    }
    if (!drawn) return false;
    out->pose = pose;
    out->w = 0.6f;
    out->h = 0.6f * (float)welcome::kNH / (float)welcome::kNW;
    out->pixels = welcome::g_nOut;
    out->pw = welcome::kNW;
    out->ph = welcome::kNH;
    return true;
}

}  // namespace gowvr::vr

extern "C" void __cdecl gowrvr_Notice(const wchar_t* title, const wchar_t* line, int on, float seconds) {
    gowvr::vr::NoticePost(title, line, on != 0, seconds);
}
