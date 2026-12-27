// Square VR picture (rendersize_gowr.h). STATIC (decompile, win_platform, GoWR):
//   - the game window's object is its GWLP_USERDATA (DAT_1460c7a78: +0 HWND, +0xc client width, +0x10 client height);
//     the window procedure FUN_140eb7d00 writes +0xc / +0x10 from WM_SIZE (LOWORD / HIWORD of lParam) - GoWR does not
//     poll GetClientRect as GoW 2018 did;
//   - the per-frame display update (FUN_140e8c...: "Failed buffer resize!") compares +0xc / +0x10 with the swap chain's
//     size 0x1460c76a8 / ac and resizes the buffers to it (FUN_140e913d0);
//   - the render resolution FUN_140382210 takes the swap chain size (FUN_140e8d780) and fits the AspectRatio setting
//     into it: the .rdata table 0x141d657f0 {Auto 0, 16:9, 16:10, 17:9, 21:9, 21.5:9, 32:9} indexed by 0x14377fe50, and
//     "Auto" (FUN_140376820) picks the table entry nearest to the window's own aspect - a square window rendered 16:10,
//     letterboxed. While square every entry is 1.0: the game renders the whole N x N.
// So while VR runs: the window object's size is N x N (and WM_SIZE is rewritten to it while the window is small), the
// aspect entries are 1.0, and the window on the monitor is a desktop_window square. The settings save takes the window
// from GetWindowPlacement (WM_DESTROY): while small it reports the window as the player had it, and on WM_CLOSE /
// WM_DESTROY the window object gets its own size back first, so settings.ini keeps the player's window.
#include "rendersize_gowr.h"
#include "../core/addr.h"
#include "../core/config.h"
#include "../core/detour.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../vr/panel_gowr.h"
#include <windows.h>
#include <dxgi.h>
#include <atomic>
#include <cmath>
#include <cstdio>

namespace gowvr::frame {
namespace {

using PFN_GetWindowPlacement = BOOL(WINAPI*)(HWND, WINDOWPLACEMENT*);
PFN_GetWindowPlacement o_GetWindowPlacement = nullptr;

uint8_t* g_base = nullptr;
std::atomic<HWND> g_wnd{nullptr};
WNDPROC g_origProc = nullptr;
bool g_unicode = false;
std::atomic<uint64_t> g_spoof{0};     // the client size the game is told (w << 32 | h), 0 = its real one
bool g_square = false;
std::atomic<int> g_ownW{0}, g_ownH{0};  // the window's client size before it was made small (D-329: also set on the window's thread)
std::atomic<bool> g_shrunk{false};
SRWLOCK g_savedLock = SRWLOCK_INIT;
WINDOWPLACEMENT g_saved{};
int g_windowPx = 720;                 // desktop_window: the window's client HEIGHT (0 = leave the window alone)
std::atomic<uint64_t> g_rewrites{0};
// GoW 2018 D-329b (v0.3.0; owner 2018: "make the default size HD"): the default window is 16:9 - 720 -> 1280 x 720
int DefaultW() { return (g_windowPx * 16 + 4) / 9; }

constexpr uint64_t kAspectTableVa = 0x141d657f0;  // float[7] render aspects of the AspectRatio setting (.rdata)
constexpr float kAspects[7] = {0.f, 1.7777778f, 1.6f, 1.8888888f, 2.3333333f, 2.3888888f, 3.5555556f};
bool g_aspectSquare = false;
bool g_squareFailed = false;

float* AspectTable() { return (float*)(((uint8_t*)GameVa(kAspectTableVa))); }

bool SetSquareAspect(bool square) {
    if (square == g_aspectSquare) return true;
    float* t = AspectTable();
    for (int i = 1; i < 7; ++i) {
        const float want = square ? kAspects[i] : 1.f;  // what the table must hold now
        if (fabsf(t[i] - want) > 1e-3f) {
            static bool logged = false;
            if (!logged)
                Log("rendersize: aspect table %.4f %.4f %.4f %.4f %.4f %.4f is not the game's - left alone", t[1], t[2], t[3],
                    t[4], t[5], t[6]);
            logged = true;
            if (square) g_squareFailed = true;
            return false;
        }
    }
    DWORD old = 0;
    if (!VirtualProtect(t, 7 * sizeof(float), PAGE_READWRITE, &old)) { if (square) g_squareFailed = true; return false; }
    for (int i = 1; i < 7; ++i) t[i] = square ? 1.f : kAspects[i];
    VirtualProtect(t, 7 * sizeof(float), old, &old);
    g_aspectSquare = square;
    Log("rendersize: render aspect %s", square ? "1.0 (square, every AspectRatio setting)" : "the game's own again");
    return true;
}

// the game window's object (GWLP_USERDATA) if it really is one: +0 holds the window itself
uint8_t* WindowObject(HWND w) {
    uint8_t* o = (uint8_t*)GetWindowLongPtrW(w, GWLP_USERDATA);
    __try {
        if (o && *(HWND*)o == w) return o;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

void TellGame(HWND w, int cw, int ch) {
    if (uint8_t* o = WindowObject(w)) {
        *(int*)(o + 0xc) = cw;
        *(int*)(o + 0x10) = ch;
    }
}

// ---- GoW 2018 D-329 (v0.3.0, playbook 08.4): the desktop window can be resized by the player while VR runs -----------
// Owner 2018 (2026-11-15): "make it so the window can be resized by the user; nothing may break (the UI, the 2D screens)",
// "make the default size HD", "the 16:9 lock with crop". The game never sees the window's size in VR (GoWR: its window
// object's size comes from WM_SIZE, rewritten below to the spoof - N x N, or its own size on flat screens), so any window
// size is safe for the game; the picture is fitted into it (frame/desktopview12.cpp). The window belongs to the game's
// main thread: every change to it (sizing border, size, giving it back) is made THERE, in this window procedure, on a
// message posted by the render thread (never a synchronous call into another thread's window from the render thread).
// The player's size is kept in gowrvr.ini (desktop_window_w / _h) and used at the next VR start; the game's settings.ini
// still gets the player's own window (hk_GetWindowPlacement).
constexpr int kMinClientPx = 160;
constexpr LONG_PTR kSizingStyle = WS_THICKFRAME | WS_MAXIMIZEBOX;
UINT g_msg = 0;                             // RegisterWindowMessageW: "update the window" (posted, render thread)
std::atomic<bool> g_wantOwn{false};         // render thread: the window should be the mod's (VR, Windowed)
std::atomic<bool> g_posted{false};          // an update message is on its way
std::atomic<bool> g_sizing{false};          // the player drags the window's edge / title bar right now
std::atomic<int> g_userW{-1}, g_userH{-1};  // the player's client size (-1 = not read yet, 0 = desktop_window HD)
std::atomic<uint64_t> g_userResizes{0};
LONG_PTR g_addedStyle = 0;                  // (window thread) the style bits added, taken away again when VR ends
bool g_placed = false;                      // (window thread) the window was put in the middle of its monitor this time

void ReadUserSize() {
    if (g_userW.load() >= 0) return;
    const int w = (int)config::GetFloat("desktop_window_w", 0.f), h = (int)config::GetFloat("desktop_window_h", 0.f);
    const bool ok = w >= kMinClientPx && h >= kMinClientPx && w <= 16384 && h <= 16384;
    g_userH = ok ? h : 0;
    g_userW = ok ? w : 0;
}

// D-329c (owner 2018: "the window always 16:9"): every client size the mod sets or keeps is 16:9, from its height
int W169(int h) { return (h * 16 + 4) / 9; }
int H169(int w) { return (w * 9 + 8) / 16; }
void FrameSize(HWND w, int* fw, int* fh) {  // the window's frame (outer minus client) for its current style
    RECT f{0, 0, 0, 0};
    AdjustWindowRectEx(&f, (DWORD)GetWindowLongPtrW(w, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(w, GWL_EXSTYLE));
    *fw = f.right - f.left;
    *fh = f.bottom - f.top;
}
// the largest 16:9 client that fits the monitor's work area (false: no monitor)
// GoWR owner 2026-11-28 ("fix desktop window, when i try to resize it kind of break"; owner log: the window dragged to
// 3612 x 2032 - the game's swap chain shows its back buffer unscaled (DXGI_SCALING_NONE), so of a 2560-wide back buffer
// only the top-left 2560 x 2032 carried the picture, squeezed, and the rest of the window was undefined): the window is
// never larger than the smallest back buffer seen while it is the mod's window (the square stereo view 2560, a 2D screen
// 2048 - sizes under 1024 ignored); gowrvr.ini desktop_window_cap 0 = the monitor only, as before
std::atomic<ULONGLONG> g_closingAt{0};  // the game's window got WM_CLOSE / WM_DESTROY / WM_QUERYENDSESSION (then)
std::atomic<int> g_bbCapW{0}, g_bbCapH{0};
void NoteBackBufferSizeImpl(uint32_t w, uint32_t h, bool unscaled) {
    static const bool on = config::GetFloat("desktop_window_cap", 1.f) > 0.5f;
    if (!on || !unscaled || w < 1024 || h < 1024 || w > 16384 || h > 16384) return;
    const int cw = g_bbCapW.load(), ch = g_bbCapH.load();
    if (cw > 0 && (int)w >= cw && (int)h >= ch) return;
    const int nw = cw > 0 && cw < (int)w ? cw : (int)w, nh = ch > 0 && ch < (int)h ? ch : (int)h;
    g_bbCapW = nw;
    g_bbCapH = nh;
    Log("rendersize: the desktop window shows the game's back buffer unscaled - at most %dx%d of it (its 16:9 part: the "
        "window's largest size)", nw, nh);
}
bool MaxClient169(HWND w, int* cw, int* ch, MONITORINFO* out = nullptr) {
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)) return false;
    int fw = 0, fh = 0;
    FrameSize(w, &fw, &fh);
    int mw = (mi.rcWork.right - mi.rcWork.left) - fw, mh = (mi.rcWork.bottom - mi.rcWork.top) - fh;
    if (g_bbCapW.load() > 0 && mw > g_bbCapW.load()) mw = g_bbCapW.load();
    if (g_bbCapH.load() > 0 && mh > g_bbCapH.load()) mh = g_bbCapH.load();
    if (mw < kMinClientPx || mh < kMinClientPx) return false;
    if (W169(mh) > mw) mh = H169(mw);
    *cw = W169(mh);
    *ch = mh;
    if (out) *out = mi;
    return true;
}
// the client size the window should have now: 16:9 at the player's height, else at desktop_window (HD); never above the
// monitor
void TargetClient(HWND w, int* cw, int* ch) {
    ReadUserSize();
    int th = g_userH.load();
    if (th <= 0 || g_userW.load() <= 0) th = g_windowPx;
    int tw = W169(th);
    int mw = 0, mh = 0;
    if (MaxClient169(w, &mw, &mh) && th > mh) { tw = mw; th = mh; }
    *cw = tw;
    *ch = th;
}

// window thread: the window becomes (or stays) the mod's small, resizable window
void OwnWindowNow(HWND w) {
    if (!g_shrunk.load()) {
        WINDOWPLACEMENT p{sizeof(p)};
        if (!(o_GetWindowPlacement ? o_GetWindowPlacement : &GetWindowPlacement)(w, &p)) return;
        RECT c{};
        GetClientRect(w, &c);
        AcquireSRWLockExclusive(&g_savedLock);
        g_saved = p;
        ReleaseSRWLockExclusive(&g_savedLock);
        if (c.right - c.left >= 320 && c.bottom - c.top >= 200 && !g_spoof.load()) {
            g_ownW = c.right - c.left;
            g_ownH = c.bottom - c.top;
        }
        g_placed = false;
        g_shrunk = true;
        if (IsZoomed(w)) ShowWindow(w, SW_RESTORE);
    }
    const LONG_PTR st = GetWindowLongPtrW(w, GWL_STYLE);
    if ((st & kSizingStyle) != kSizingStyle) {  // (again if the game set its style anew)
        g_addedStyle |= kSizingStyle & ~st;
        SetWindowLongPtrW(w, GWL_STYLE, st | kSizingStyle);
        SetWindowPos(w, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    if (g_sizing.load() || IsZoomed(w) || IsIconic(w)) return;  // the player's own doing: left alone
    int tw = 0, th = 0;
    TargetClient(w, &tw, &th);
    RECT c{};
    GetClientRect(w, &c);
    const int cw = c.right - c.left, ch = c.bottom - c.top;
    if (abs(cw - tw) <= 1 && abs(ch - th) <= 1) { g_placed = true; return; }  // (WM_SIZING's rounding)
    RECT r{0, 0, tw, th};
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrW(w, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(w, GWL_EXSTYLE));
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    if (!g_placed) {  // the first time: in the middle of its monitor
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
        const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ww) / 2;
        const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - wh) / 2;
        SetWindowPos(w, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
        g_placed = true;
    } else {  // later (the game set its window again): the size only, where the player put it
        SetWindowPos(w, nullptr, 0, 0, ww, wh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    static int logs = 0;
    if (logs++ < 5)
        Log("rendersize: desktop window %dx%d, resizable (was %dx%d; the headset still gets the full picture) (D-329)", tw, th,
            cw, ch);
}

// window thread: the player's window back as it was before VR (position, size, maximized), the sizing border taken away
void ReleaseWindowNow(HWND w) {
    if (!g_shrunk.load()) return;
    if (g_addedStyle) {
        SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) & ~g_addedStyle);
        g_addedStyle = 0;
        SetWindowPos(w, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    AcquireSRWLockShared(&g_savedLock);
    WINDOWPLACEMENT p = g_saved;
    ReleaseSRWLockShared(&g_savedLock);
    p.length = sizeof(p);
    p.flags = 0;
    p.showCmd = p.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
    g_sizing = false;
    g_shrunk = false;  // (before the placement: its WM_SIZE is the player's own size again)
    SetWindowPlacement(w, &p);
    const RECT& r = p.rcNormalPosition;
    Log("rendersize: desktop window back to %ldx%ld%s (D-329)", r.right - r.left, r.bottom - r.top,
        p.showCmd == SW_SHOWMAXIMIZED ? " (maximized)" : "");
}

// window thread: the player let go of the window's edge - that size is theirs (kept in gowrvr.ini for the next VR start)
void RememberUserSize(HWND w) {
    if (!g_shrunk.load() || IsZoomed(w) || IsIconic(w)) return;
    RECT c{};
    GetClientRect(w, &c);
    const int cw = c.right - c.left, ch = c.bottom - c.top;
    if (cw < kMinClientPx || ch < kMinClientPx) return;
    int tw = 0, th = 0;
    TargetClient(w, &tw, &th);
    if (abs(ch - th) <= 1) return;  // only moved (the height is what the player chose; the width is 16:9 of it)
    // (a window snapped to half the screen is not 16:9: its height is kept, the size check makes the width 16:9)
    const int uh = ch, uw = W169(ch);
    g_userW = uw;
    g_userH = uh;
    ++g_userResizes;
    config::SetFloats({{"desktop_window_w", (float)uw}, {"desktop_window_h", (float)uh}});
    Log("rendersize: the player resized the desktop window to %dx%d (16:9; kept: gowrvr.ini desktop_window_w / _h) (D-329)",
        uw, uh);
}

// window thread, WM_SIZING (the player drags an edge or a corner): the dragged rectangle kept 16:9 - the edge dragged
// decides, a corner by whichever side moved further; the opposite edge / corner stays where it is
void Sizing169(HWND w, WPARAM edge, RECT* r) {
    int fw = 0, fh = 0;
    FrameSize(w, &fw, &fh);
    int cw = (r->right - r->left) - fw, ch = (r->bottom - r->top) - fh;
    const bool byWidth = edge == WMSZ_LEFT || edge == WMSZ_RIGHT ||
                         ((edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT || edge == WMSZ_BOTTOMLEFT ||
                           edge == WMSZ_BOTTOMRIGHT) && cw * 9 > ch * 16);
    if (byWidth) ch = H169(cw);
    else cw = W169(ch);
    if (ch < kMinClientPx) { ch = kMinClientPx; cw = W169(ch); }
    int mw = 0, mh = 0;
    if (MaxClient169(w, &mw, &mh) && ch > mh) { cw = mw; ch = mh; }
    const int ww = cw + fw, wh = ch + fh;
    const bool left = edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT;
    const bool top = edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT;
    if (left) r->left = r->right - ww;
    else r->right = r->left + ww;
    if (top) r->top = r->bottom - wh;
    else r->bottom = r->top + wh;
}

LRESULT CallOrig(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    return g_unicode ? CallWindowProcW(g_origProc, w, msg, wp, lp) : CallWindowProcA(g_origProc, w, msg, wp, lp);
}

LRESULT CALLBACK hk_WndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_msg && msg == g_msg) {  // D-329: the render thread asked for the window to be updated
        g_posted = false;
        if (g_wantOwn.load()) OwnWindowNow(w);
        else ReleaseWindowNow(w);
        return 0;
    }
    switch (msg) {  // D-329: the player resizing the mod's window
    case WM_ENTERSIZEMOVE:
        if (g_shrunk.load()) g_sizing = true;
        break;
    case WM_EXITSIZEMOVE:
        if (g_sizing.exchange(false)) RememberUserSize(w);
        break;
    case WM_SIZING: {
        const LRESULT r = CallOrig(w, msg, wp, lp);
        if (!g_shrunk.load() || !lp) return r;
        Sizing169(w, wp, (RECT*)lp);  // D-329c
        return TRUE;
    }
    case WM_GETMINMAXINFO: {
        const LRESULT r = CallOrig(w, msg, wp, lp);
        if (g_shrunk.load() && lp) {
            auto* mm = (MINMAXINFO*)lp;
            int fw = 0, fh = 0;
            FrameSize(w, &fw, &fh);
            mm->ptMinTrackSize.x = W169(kMinClientPx) + fw;
            mm->ptMinTrackSize.y = kMinClientPx + fh;
            // D-329c: maximized = the largest 16:9 window on its monitor, centred in the work area. ptMaxPosition is
            // relative to the monitor's own corner (Windows moves it onto the monitor the window maximizes on)
            MONITORINFO mi{sizeof(mi)};
            int cw = 0, ch = 0;
            if (MaxClient169(w, &cw, &ch, &mi)) {
                const int ww = cw + fw, wh = ch + fh;
                const int ax = (mi.rcWork.right - mi.rcWork.left - ww) / 2, ay = (mi.rcWork.bottom - mi.rcWork.top - wh) / 2;
                mm->ptMaxSize.x = ww;
                mm->ptMaxSize.y = wh;
                mm->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left + ax;
                mm->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top + ay;
                mm->ptMaxTrackSize.x = ww;  // (the drag never past it - the back buffer cap included)
                mm->ptMaxTrackSize.y = wh;
            }
        }
        return r;
    }
    default:
        break;
    }
    // D-217: F10 (the Xbox pad key) is a Windows system key - on its release a windowed game enters its menu mode and
    // stalls until the next key; it never reaches the game's window procedure
    if ((msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wp == VK_F10) return 0;
    // GoW 2018 D-331b (v0.3.0; owner 2018: "I pressed Enter and it activated something in the game"): while a welcome
    // window takes Enter (and until it is released after the last window closed) the game does not get it. STATIC (GoWR
    // decompile, 2026-11-17): the game's window procedure FUN_140eb7d00 queues the keyboard from WM_KEYDOWN / WM_KEYUP /
    // WM_SYSKEYDOWN / WM_SYSKEYUP only (its key queue DAT_14613e2f0.., vkey = wParam); its WM_INPUT path reads mouse
    // records only (RID_HEADER dwType 0) - so dropping the window messages here is the whole keyboard route (2018 also
    // rewrote raw input; GoWR's game never reads keyboard raw input). WM_CHAR '\r' dropped as 2018 does (unused by GoWR)
    if ((((msg == WM_KEYDOWN || msg == WM_KEYUP) && wp == VK_RETURN) || (msg == WM_CHAR && wp == '\r')) &&
        vr::WelcomeTakesEnter())
        return 0;
    if (msg == WM_SIZE && wp != SIZE_MINIMIZED) {
        const uint64_t s = g_spoof.load();
        if (s) {
            lp = MAKELPARAM((WORD)(s >> 32), (WORD)(s & 0xffff));
            g_rewrites.fetch_add(1);
        }
    } else if (msg == WM_CLOSE || msg == WM_DESTROY) {
        // GoWR owner 2026-11-30 21:38 (crash on closing the game; crash report: GoWR.exe+0xe92690 writing 0x0, rbx
        // 0x887a0001): STATIC - the game leaves WM_CLOSE to DefWindowProc, which destroys the window at once (its
        // WM_DESTROY case only caches GetWindowPlacement and posts quit), and the render thread's display update
        // (FUN_140e8c000 LAB_140e8cb34) resizes the swap chain whenever the window object's +0xc / +0x10 differ from it.
        // The mod used to give the window object the player's size here (for the settings save) - so the game resized
        // the DESTROYED window's swap chain: ResizeBuffers E_ACCESSDENIED, every GetBuffer then DXGI_ERROR_INVALID_CALL
        // (FUN_140e91760 -> the game's ThrowIfFailed FUN_140e8da20 -> "D3D Device Crash" box -> its deliberate write to
        // 0). Reproduced outside the game (tools/closetest: the same calls, the same HRESULTs; without the resize every
        // call succeeds). Now nothing about the game's size changes once the window closes - as in the unmodded game -
        // and the settings save gets the player's own window through its own read (hk_SaveWindowSize)
        g_closingAt = GetTickCount64();
    }
    return CallOrig(w, msg, wp, lp);
}

bool Subclass(HWND w) {
    if (g_origProc) return true;
    g_unicode = IsWindowUnicode(w) != 0;
    g_origProc = g_unicode ? (WNDPROC)SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)&hk_WndProc)
                           : (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)&hk_WndProc);
    if (g_origProc && !g_msg) g_msg = RegisterWindowMessageW(L"gowrvr_desktop_window");  // D-329
    Log("rendersize: game window %p subclassed (%s)%s", (void*)w, g_origProc ? (g_unicode ? "unicode" : "ansi") : "FAILED",
        g_msg ? " - the desktop window is resizable while VR runs (D-329)" : "");
    return g_origProc != nullptr;
}

// GoWR owner 2026-11-30 (the close crash, WM_CLOSE above): STATIC - the settings save FUN_1409208d0 writes "WindowSize"
// from FUN_140e8d6f0 = the window object's +0xc / +0x10 (that save's one call of it is at 0x140920a0e; the getter's
// first instruction is RIP-relative, so the CALL is replaced). While the mod tells the game another size (the VR square,
// or a flat screen's own size) every save - at closing and the pause menu's - gets the player's own window, without the
// window object (and so the swap chain) ever changing for it. The Lua getters (FUN_140afbfa0 / FUN_140afc250) keep the
// game's value.
constexpr HookSite kSaveWindowSize{"SaveWindowSize", 0x140920a0e, 5,  // call FUN_140e8d6f0 (5)
    {0xe8, 0xdd, 0xcc, 0x56, 0x00, 0x44, 0x8b, 0x44, 0x24, 0x48, 0x45, 0x85, 0xc0, 0x7e, 0x41, 0x44}};
constexpr uint64_t kWindowSizeGetVa = 0x140e8d6f0;
using PFN_WindowSizeGet = void(__fastcall*)(int* w, int* h);
std::atomic<int> g_saveFixes{0};
void __fastcall hk_SaveWindowSize(int* w, int* h) {
    ((PFN_WindowSizeGet)GameVa(kWindowSizeGetVa))(w, h);
    const int ow = g_ownW.load(), oh = g_ownH.load();
    if (!w || !h || !g_spoof.load() || ow <= 0 || oh <= 0 || (*w == ow && *h == oh)) return;
    if (g_saveFixes.fetch_add(1) < 5)
        Log("rendersize: the settings save writes the player's window %dx%d (the game has %dx%d for VR)", ow, oh, *w, *h);
    *w = ow;
    *h = oh;
}

BOOL WINAPI hk_GetWindowPlacement(HWND w, WINDOWPLACEMENT* p) {
    const BOOL ok = o_GetWindowPlacement(w, p);
    if (ok && p && w && w == g_wnd.load() && g_shrunk.load()) {
        AcquireSRWLockShared(&g_savedLock);
        p->rcNormalPosition = g_saved.rcNormalPosition;
        p->showCmd = g_saved.showCmd;
        ReleaseSRWLockShared(&g_savedLock);
    }
    return ok;
}

std::atomic<int> g_eyePx{0};
int AutoSize() {
    const int v = g_eyePx.load();
    if (v <= 0 || config::GetFloat("render_size_auto", 1.f) < 0.5f) return 0;
    const int n = (v + 7) & ~7;
    return n < 512 ? 512 : n > 8192 ? 8192 : n;
}
int ConfiguredSize() {
    if (config::GetFloat("square_picture", 1.f) < 0.5f) return 0;
    if (const int a = AutoSize()) return a;
    const int v = (int)config::GetFloat("render_size", 2048.f);
    return v >= 512 && v <= 8192 ? (v & ~7) : 0;
}

bool Windowed(HWND w) { return (GetWindowLongPtrW(w, GWL_STYLE) & WS_CAPTION) == WS_CAPTION; }

// D-329: only the fallback now (the window procedure / its message could not be set): the HD window, not resizable
void Shrink(HWND w) {
    RECT c{};
    GetClientRect(w, &c);
    if (c.right - c.left == DefaultW() && c.bottom - c.top == g_windowPx) return;
    if (!g_shrunk.load()) {
        WINDOWPLACEMENT p{sizeof(p)};
        if (!(o_GetWindowPlacement ? o_GetWindowPlacement : &GetWindowPlacement)(w, &p)) return;
        AcquireSRWLockExclusive(&g_savedLock);
        g_saved = p;
        ReleaseSRWLockExclusive(&g_savedLock);
        g_shrunk = true;
        if (p.showCmd == SW_SHOWMAXIMIZED) ShowWindowAsync(w, SW_RESTORE);
    }
    RECT r{0, 0, DefaultW(), g_windowPx};
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrW(w, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(w, GWL_EXSTYLE));
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ww) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - wh) / 2;
    SetWindowPos(w, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    static int logs = 0;
    if (logs++ < 5)
        Log("rendersize: desktop window %dx%d (was %ldx%ld; the headset still gets the full square)", DefaultW(), g_windowPx,
            c.right - c.left, c.bottom - c.top);
}

void Restore(HWND w) {
    g_shrunk = false;
    AcquireSRWLockShared(&g_savedLock);
    const WINDOWPLACEMENT p = g_saved;
    ReleaseSRWLockShared(&g_savedLock);
    const RECT& r = p.rcNormalPosition;
    SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    if (p.showCmd == SW_SHOWMAXIMIZED) ShowWindowAsync(w, SW_MAXIMIZE);
    Log("rendersize: desktop window back to %ldx%ld", r.right - r.left, r.bottom - r.top);
}

}  // namespace

void NoteBackBufferSize(uint32_t w, uint32_t h, bool unscaled) { NoteBackBufferSizeImpl(w, h, unscaled); }
bool RenderSizeClosing() { const ULONGLONG t = g_closingAt.load(); return t && GetTickCount64() - t < 30000; }

void InstallRenderSize() {
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    const int dw = (int)config::GetFloat("desktop_window", 720.f);
    g_windowPx = dw >= 240 && dw <= 4096 ? dw : 0;
    const bool b = PatchImport((HMODULE)g_base, "user32.dll", "GetWindowPlacement", (void*)&hk_GetWindowPlacement,
                               (void**)&o_GetWindowPlacement);
    const bool s = DetourCallSite(kSaveWindowSize, (void*)&hk_SaveWindowSize, kWindowSizeGetVa);
    Log("rendersize: installed (GetWindowPlacement %s, the settings save's window size %s) - square picture %s, desktop "
        "window %d", b ? "hooked" : "NOT hooked", s ? "hooked" : "NOT hooked",
        config::GetFloat("square_picture", 1.f) > 0.5f ? "in VR" : "off", g_windowPx);
}

void RenderSizeTick(IDXGISwapChain* sc, bool vrRunning, bool flat2D) {
    if (!sc) return;
    DXGI_SWAP_CHAIN_DESC d{};
    if (FAILED(sc->GetDesc(&d)) || !d.OutputWindow) return;
    HWND w = d.OutputWindow;
    g_wnd = w;
    // GoWR owner 2026-11-30 21:38 (the close crash - window procedure, WM_CLOSE): once the window closes, nothing about
    // the game's size changes any more (a 2D screen switch there would still resize the destroyed window's swap chain)
    if (RenderSizeClosing() || !IsWindow(w)) return;
    const bool windowed = Windowed(w);
    const int cfg = vrRunning && windowed ? ConfiguredSize() : 0;
    if (!Subclass(w) && cfg) return;
    // the window's own client size (before the small square), for the flat 2D screen and for the way back
    if (!g_shrunk.load() && !g_spoof.load()) {
        RECT c{};
        GetClientRect(w, &c);
        if (c.right - c.left >= 320 && c.bottom - c.top >= 200) { g_ownW = c.right - c.left; g_ownH = c.bottom - c.top; }
    }
    // GoWR owner 2026-11-03 ("a lag every time I load the save and get into first person"; owner log: the load's 2D screen at the
    // window's own 3840x2054, then the stereo square 2048 - ResizeBuffers, the game's render targets and DLSS rebuilt, the next 5 s
    // at half rate): the 2D screens (loading, pause menu) stay in the square too - nothing is resized on the way in or out; they
    // render square (the screen in the headset keeps the 16:9 height, xr). gowrvr.ini flat_screen_square 0 = the window's size
    // (owner, same day: "2D things in VR are now rendering wrong, they're not 16:9" - off by default again; the load lag is back)
    static const bool keepSquare = config::GetFloat("flat_screen_square", 0.f) > 0.5f;
    const bool flat = cfg && flat2D && !keepSquare;
    bool square = cfg && !flat;
    if (square != g_aspectSquare && !SetSquareAspect(square)) square = false;
    uint64_t spoof = 0;
    if (square) spoof = (uint64_t)cfg << 32 | (uint32_t)cfg;
    else if (cfg && g_ownW > 0 && g_ownH > 0) spoof = (uint64_t)g_ownW << 32 | (uint32_t)g_ownH;  // flat while small
    if (spoof != g_spoof.load()) {
        g_spoof = spoof;
        if (spoof) TellGame(w, (int)(spoof >> 32), (int)(spoof & 0xffffffffu));
        else if (g_ownW > 0 && g_ownH > 0) TellGame(w, g_ownW, g_ownH);
        if (square) Log("rendersize: square %dx%d for the stereo view (the game renders and resizes to it)", cfg, cfg);
        else if (flat) Log("rendersize: flat 2D screen at the window's own size %dx%d", g_ownW.load(), g_ownH.load());
        else Log("rendersize: the game's own size again (VR %s)", vrRunning ? "on, square picture off" : "off");
    }
    g_square = square;
    static ULONGLONG check = 0;
    const ULONGLONG now = GetTickCount64();
    const bool own = cfg && g_windowPx;
    if (g_origProc && g_msg) {  // D-329: every change made on the window's own thread
        g_wantOwn = own;
        // once a second while owned (the game sets its window again when its resolution or display mode changes), at once
        // when VR starts or ends
        if (own != g_shrunk.load() || (own && now - check >= 1000)) {
            check = now;
            if (!g_posted.exchange(true) && !PostMessageW(w, g_msg, 0, 0)) g_posted = false;
        }
        return;
    }
    if (own) {
        if (now - check >= 1000) { check = now; Shrink(w); }  // the game sets its window again on a settings change
    } else if (g_shrunk.load()) {
        Restore(w);
    }
}

bool SquareViewNow() { return g_square; }

bool DesktopWindowClient(int* w, int* h) {
    const HWND wnd = g_wnd.load();
    if (!wnd || !g_shrunk.load() || IsIconic(wnd)) return false;
    RECT c{};
    if (!GetClientRect(wnd, &c)) return false;
    *w = c.right - c.left;
    *h = c.bottom - c.top;
    return *w > 0 && *h > 0;
}

bool RenderSizeExpected(bool flatFrame, uint32_t* w, uint32_t* h) {
    const uint64_t s = g_spoof.load();
    if (!g_wnd.load() || !s) return false;
    if (!flatFrame) {
        if (!g_square) return false;
    } else if (g_square) {
        return false;
    }
    *w = (uint32_t)(s >> 32);
    *h = (uint32_t)(s & 0xffffffffu);
    return true;
}

void SetRuntimeEyeSize(int px) {
    if (px == g_eyePx.exchange(px)) return;
    if (px > 0) {
        const int a = AutoSize();
        if (a) Log("rendersize: the runtime asks for %dpx eye images - the picture is %dx%d (render_size_auto=1)", px, a, a);
        else Log("rendersize: the runtime asks for %dpx eye images - the picture stays render_size (render_size_auto=0)", px);
    }
}

int AutoRenderSize() { return AutoSize(); }

void RenderSizeDiagText(char* out, size_t n) {
    const uint64_t s = g_spoof.load();
    RECT c{};
    if (HWND w = g_wnd.load()) GetClientRect(w, &c);
    sprintf_s(out, n, "square picture %s (size %d%s), the game told %ux%u, desktop window %s %ldx%ld (desktop_window %d, "
              "own %dx%d, resized by the player %llu), WM_SIZE rewritten %llu", g_square ? "ON" : "off", ConfiguredSize(),
              AutoSize() ? ", auto" : "", (unsigned)(s >> 32), (unsigned)(s & 0xffffffffu),
              g_shrunk.load() ? "the mod's" : "the game's", c.right - c.left, c.bottom - c.top, g_windowPx, g_ownW.load(),
              g_ownH.load(), (unsigned long long)g_userResizes.load(), (unsigned long long)g_rewrites.load());
}

}  // namespace gowvr::frame
