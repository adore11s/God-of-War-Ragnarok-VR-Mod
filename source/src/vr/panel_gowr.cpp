// VR settings panel (panel_gowr.h). Drawn with GDI into a 32-bit DIB (redrawn only when a value or the hovered button
// changes), shown by xr.cpp as its own quad layer to the right of the flat screen, turned toward the head. Port of
// gowvr vr/panel.cpp (same layout and behaviour). GoW 2018 v0.3.0 (D-317 / D-317b, playbook 11 GOW_STYLE V6): the
// patterned grey background and the built-in Montserrat; the accent is the owner's Ragnarok blue (2026-11-17: header bar,
// selected buttons, pointer ring). Also the welcome windows' logic (D-318 / D-331, playbook 11.4; drawing: welcome_draw).
#include "panel_gowr.h"
#include "welcome_draw.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../diag/cmd.h"
#include "../fp/fp_gowr.h"
#include "../fp/cheats_gowr.h"
#include "../fp/cheatrules.h"
#include "../input/vpad_gowr.h"
#include "../frame/rendersize_gowr.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "welcomerules.h"

namespace gowvr::stereo { bool PauseMenuOpen(); bool FrontEndOptionsOpen(); bool R1MainMenu(); }

namespace gowvr::vr {
namespace {
using namespace welcome;  // D-328: the welcome drawing (welcome_draw.cpp)

// panel pixels (GoW 2018 D-292: 13 rows of kRow + two hint lines; 2026-11-08, 2018's newest panel - D-295 Axe weight, D-307
// Manual climbing, D-308 Manual rowing in, D-298 Health bars out: 15 rows = 122 + 15 x 120 + 116; 2026-11-17 GoW 2018
// v0.2.9 D-311 Compass (first person) in: 16 rows = 122 + 16 x 120 + 116, 2018's kH; 2026-11-28 playbook 11.5 "Camera
// closer (third person)" in: 17 rows = 122 + 17 x 120 + 116; 2026-11-28 owner "remove from vr panel the axe weight option
// and just make it on by default": "Axe weight" out - 16 rows = 122 + 16 x 120 + 116; 2026-12-09 owner "add to vr panel a
// button to show 'VR Controls' and it will play just those welcome windows about first person vr controls again": 17 rows)
constexpr int kW = 1000, kH = 2278;
constexpr int kTop = 122, kRow = 120;  // D-253: the first row's label, the row pitch (D-288: label 40 + 4 + button 64 + 12)
constexpr int kButtonY = 44, kButtonH = 64;
constexpr float kPanelW = 1.2f;        // metres (D-253: 11 rows)
constexpr float kGap = 0.15f;                            // between the screen and the panel
constexpr int kCursorPx = 64;

const float kSpeeds[] = {0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1.0f};
const int kSnaps[] = {15, 30, 45, 60, 90};
const int kSizes[] = {1440, 1728, 2048, 2304, 2560, 2816};
// playbook 11.5 revision 35 / 38 (owner, every port): "Camera closer (third person)" - Off .. 2 m in 25 cm steps, then
// 2.5 .. 5 m in 50 cm steps; default 2 m (gowrvr.ini camera_forward, metres; stereo/rvseam ThirdPersonPushTick)
const float kCamSteps[] = {0.f, 0.25f, 0.5f, 0.75f, 1.f, 1.25f, 1.5f, 1.75f, 2.f, 2.5f, 3.f, 3.5f, 4.f, 4.5f, 5.f};
constexpr int kCamCount = (int)(sizeof(kCamSteps) / sizeof(kCamSteps[0]));

enum Action {
    kNone, kTurnSmooth, kTurnSnap, kStepDown, kStepUp, kPadXbox, kPadPs, kWallsOn, kWallsOff, kSizeDown, kSizeUp,
    kFinisherFp, kFinisherTp, kAfrOn, kAfrOff, kMotionOn, kMotionOff, kF1On, kF1Off, kF3On, kF3Off,
    kBarsHead, kBarsHand, kAimHold, kAimPress, kHandDown, kHandUp, kAxeWeightOn, kAxeWeightOff, kClimbOn, kClimbOff,
    kRowOn, kRowOff, kCompassAlways, kCompassHead, kMonoOn, kCamDown, kCamUp, kShowControls,
    // GoWR owner 2026-12-09: the ENABLE CHEATS window (left of the screen)
    kDmgDown, kDmgUp, kHpDown, kHpUp, kCheatsRestore
};
// GoWR owner 2026-12-09 ("Add a window on the left, when a vr panel shows up also this shows up on left. It will be called
// ENABLE CHEATS"; "it should be the same desing as the vr menu panel"): the panel's own look - the same width, pattern,
// title bar, fonts, rows (kTop / kRow / kButtonY / kButtonH) and hint lines - with three rows: Damage multiplier, Health
// multiplier (steppers: 100 % .. 200 % - owner, that evening: "+200% max" -, then Invincible - fp/cheatrules.h kSteps) and
// Restore game defaults
constexpr int kCheatRows = 3;
constexpr int kCH = kTop + kCheatRows * kRow + 116;  // 598 px (as the panel: the rows, then two hint lines)
struct Button { RECT r; Action a; const wchar_t* text; bool selected; };

// GoW 2018 D-317 (V6) palette with the owner's accent (2026-11-17, "Ragnarok blue"): the header bar and the selected
// buttons RGB(30,88,160) (2018: red 178,28,28), selected hover RGB(52,116,196) (2018: 210,50,50); everything else is
// 2018's V6 - buttons 66,66,70 / hover 96,96,102, value box 30,30,32, white 245, labels 225,225,230, hints 165,165,170
// (brighter over the pattern). The background is the pattern (MakeBackground), no flat fill any more.
const COLORREF kTitle = RGB(30, 88, 160), kButton = RGB(66, 66, 70), kHover = RGB(96, 96, 102), kSelected = RGB(30, 88, 160),
               kSelectedHover = RGB(52, 116, 196), kValueBox = RGB(30, 30, 32), kWhite = RGB(245, 245, 245),
               kLabel = RGB(225, 225, 230), kHint = RGB(165, 165, 170);

// GDI surface (render thread)
HDC g_dc = nullptr;
HBITMAP g_bmp = nullptr;
uint32_t* g_bits = nullptr;
HFONT g_fTitle = nullptr, g_fLabel = nullptr, g_fButton = nullptr, g_fHint = nullptr;
uint32_t g_out[kW * kH];
uint32_t g_cursor[kCursorPx * kCursorPx];
bool g_cursorMade = false;

Button g_buttons[40];  // (D-286: 24 was 12 rows)
int g_nButtons = 0;
Action g_hover = kNone;
bool g_needDraw = true;
char g_lastState[160] = "";

std::atomic<bool> g_capture[2] = {false, false};
bool g_armed[2] = {true, true};
uint64_t g_clicks = 0;

// the ENABLE CHEATS window's own GDI surface (the same fonts; render thread)
HDC g_cDc = nullptr;
HBITMAP g_cBmp = nullptr;
uint32_t* g_cBits = nullptr;
uint32_t g_cOut[kW * kCH];
Button g_cButtons[8];
int g_cNButtons = 0;
Action g_cHover = kNone;
bool g_cNeedDraw = true;
char g_cLastState[64] = "";
std::atomic<bool> g_cCapture[2] = {false, false};
bool g_cArmed[2] = {true, true};
HDC g_cur = nullptr;  // the surface Fill / Text draw on (the panel's or the cheats window's)

template <class T, size_t N> int Nearest(const T (&list)[N], float v) {
    int best = 0;
    for (int i = 1; i < (int)N; ++i)
        if (fabsf((float)list[i] - v) < fabsf((float)list[best] - v)) best = i;
    return best;
}

bool Snap() { return config::GetFloat("turn_snap", 0.f) > 0.5f; }
// D-241 / D-243 "Rendering Method". Owner 2026-12-01 ("remove afr from vr panel, keep the code in mod"): AFR is only
// gowrvr.ini afr_rendering=1 (and the console) any more, so Native is the default (D-326 had AFR)
bool Afr() { return config::GetFloat("afr_rendering", 0.f) > 0.5f; }
bool Mono() { return config::GetFloat("mono_rendering", 0.f) > 0.5f; }  // GoW 2018 D-294 (r1gowr: it wins over AFR)
bool Walls() { return config::GetFloat("walls_f1", 1.f) > 0.5f; }
// GoW 2018 owner 2026-10-18: finishers / executions in first person (as before) or third person (the game's camera;
// D-274: third person by default, as fp_gowr reads it)
bool FinisherTp() { return config::GetFloat("finisher_third_person", 1.f) > 0.5f; }
bool Motion() { return config::GetFloat("motion_controls", 1.f) > 0.5f; }  // D-244 (combat_gowr / fp_gowr read it live)
// GoW 2018 D-284 / D-291: the health / Rage / runic bars in first person at the head or on the left hand (default)
bool BarsHand() { return config::GetFloat("hud_bars_hand", 1.f) > 0.5f; }
bool AimPress() { return config::GetFloat("aim_toggle", 0.f) > 0.5f; }  // D-286 (input/vrmap_gowr reads it live)
bool ClimbManual() { return config::GetFloat("manual_climb", 0.f) > 0.5f; }   // GoW 2018 D-307 (fp/manual_gowr)
bool RowManual() { return config::GetFloat("manual_row", 0.f) > 0.5f; }       // GoW 2018 D-308 (fp/manual_gowr)
bool CompassHead() { return config::GetFloat("compass_fp", 0.f) > 0.5f; }     // GoW 2018 D-311 (stereo/rvseam CompassTick)

void Apply(Action a) {
    switch (a) {
        case kTurnSmooth: config::SetFloat("turn_snap", 0.f); break;
        case kTurnSnap: config::SetFloat("turn_snap", 1.f); break;
        case kStepDown:
        case kStepUp: {
            const int d = a == kStepUp ? 1 : -1;
            if (Snap()) {
                const int n = (int)(sizeof(kSnaps) / sizeof(kSnaps[0]));
                int i = Nearest(kSnaps, config::GetFloat("snap_turn_degrees", 45.f)) + d;
                i = i < 0 ? 0 : i >= n ? n - 1 : i;
                config::SetFloat("snap_turn_degrees", (float)kSnaps[i]);
            } else {
                const int n = (int)(sizeof(kSpeeds) / sizeof(kSpeeds[0]));
                int i = Nearest(kSpeeds, config::GetFloat("turn_speed", 1.f)) + d;
                i = i < 0 ? 0 : i >= n ? n - 1 : i;
                config::SetFloat("turn_speed", kSpeeds[i]);
            }
            break;
        }
        case kPadXbox: input::SetPadMode(0); break;
        // GoWR owner 2026-12-09 ("when you press the playstation button in vr panel, it will create a welcome message"): the
        // PLAYSTATION BUTTONS window (the touchpad, the PSVR2 Toolkit) - shown once the game's 3D view is back
        case kPadPs:
            input::SetPadMode(1);
            WelcomeShowPlayStation();
            Log("panel: PlayStation buttons - the PLAYSTATION BUTTONS window asked (shown in the game)");
            break;
        case kWallsOn: config::SetFloat("walls_f1", 1.f); break;
        case kWallsOff: config::SetFloat("walls_f1", 0.f); break;
        case kFinisherFp: config::SetFloat("finisher_third_person", 0.f); break;
        case kFinisherTp: config::SetFloat("finisher_third_person", 1.f); break;
        // GoW 2018 D-294: Native / AFR / Mono - one choice, both keys written (mono_rendering wins over afr_rendering). AFR
        // has no button since 2026-12-01 (Rows): either button left switches an ini-set AFR off
        case kAfrOff: config::SetFloat("afr_rendering", 0.f); config::SetFloat("mono_rendering", 0.f); break;
        case kAfrOn: config::SetFloat("afr_rendering", 1.f); config::SetFloat("mono_rendering", 0.f); break;
        case kMonoOn: config::SetFloat("afr_rendering", 0.f); config::SetFloat("mono_rendering", 1.f); break;
        case kMotionOn: config::SetFloat("motion_controls", 1.f); break;
        case kMotionOff: config::SetFloat("motion_controls", 0.f); break;
        case kBarsHead: config::SetFloat("hud_bars_hand", 0.f); break;  // D-284 (rvseam / xr read it live)
        case kBarsHand: config::SetFloat("hud_bars_hand", 1.f); break;
        // D-307 / D-308 (owner 2018: "in VR settings a manual climbing option" / "a manual boat rowing option")
        case kClimbOn: config::SetFloat("manual_climb", 1.f); break;
        case kClimbOff: config::SetFloat("manual_climb", 0.f); break;
        case kRowOn: config::SetFloat("manual_row", 1.f); break;
        case kRowOff: config::SetFloat("manual_row", 0.f); break;
        case kCompassAlways: config::SetFloat("compass_fp", 0.f); break;  // D-311
        case kCompassHead: config::SetFloat("compass_fp", 1.f); break;
        case kCamDown:  // playbook 11.5: saved at once, clamped to the range when read (rvseam)
        case kCamUp: {
            int i = Nearest(kCamSteps, config::GetFloat("camera_forward", 2.f)) + (a == kCamUp ? 1 : -1);
            i = i < 0 ? 0 : i >= kCamCount ? kCamCount - 1 : i;
            config::SetFloat("camera_forward", kCamSteps[i]);
            break;
        }
        // GoWR owner 2026-12-09: the controls windows (FIRST PERSON, ATREUS' BOW, VR CONTROLS) again, once the game is back
        case kShowControls: WelcomeReplayControls(); Log("panel: the VR controls windows asked again - shown in the game"); break;
        // GoWR owner 2026-12-09: the ENABLE CHEATS window - a step down / up (fp/cheatrules.h kSteps), the defaults back
        case kDmgDown:
        case kDmgUp:
            fp::CheatSetDamagePct(fp::cheats::StepValue(fp::cheats::StepIndex((float)fp::CheatDamagePct()) + (a == kDmgUp ? 1 : -1)));
            g_cNeedDraw = true;
            return;
        case kHpDown:
        case kHpUp:
            fp::CheatSetHealthPct(fp::cheats::StepValue(fp::cheats::StepIndex((float)fp::CheatHealthPct()) + (a == kHpUp ? 1 : -1)));
            g_cNeedDraw = true;
            return;
        case kCheatsRestore:
            fp::CheatsRestoreDefaults();
            g_cNeedDraw = true;
            return;
        case kAimHold: config::SetFloat("aim_toggle", 0.f); break;  // D-286
        case kAimPress: config::SetFloat("aim_toggle", 1.f); break;
        case kHandDown: fp::HandAngleAdjust(-5.f); break;  // D-288
        case kHandUp: fp::HandAngleAdjust(5.f); break;
        case kF1On: fp::FpSet(1, true); break;  // D-253 (the same switch as O / B at the head, D-252)
        case kF1Off: fp::FpSet(1, false); break;
        case kF3On: fp::FpSet(3, true); break;
        case kF3Off: fp::FpSet(3, false); break;
        case kSizeDown:
        case kSizeUp: {
            // "Auto" (the size the runtime asks for, rendersize_gowr) is the step above the largest size
            const int count = (int)(sizeof(kSizes) / sizeof(kSizes[0]));
            if (const int autoPx = frame::AutoRenderSize()) {
                if (a == kSizeUp) break;
                int i = count - 1;
                while (i > 0 && kSizes[i] >= autoPx) --i;  // the largest size below Auto
                config::SetFloat("render_size_auto", 0.f);
                config::SetFloat("render_size", (float)kSizes[i]);
                break;
            }
            int i = Nearest(kSizes, config::GetFloat("render_size", 2048.f)) + (a == kSizeUp ? 1 : -1);
            if (i >= count) { config::SetFloat("render_size_auto", 1.f); break; }
            i = i < 0 ? 0 : i;
            config::SetFloat("render_size", (float)kSizes[i]);
            break;
        }
        default: return;
    }
    g_needDraw = true;
    Log("panel: %d -> turning %s, speed %.0f%%, snap %.0f deg, pad %s, walls %s, picture %.0f%s, finishers %s, "
        "rendering %s, motion controls %s, climbing %s, rowing %s, compass %s", (int)a, Snap() ? "snap" : "smooth",
        config::GetFloat("turn_speed", 1.f) * 100.f, config::GetFloat("snap_turn_degrees", 45.f),
        input::PadMode() ? "PlayStation" : "Xbox", Walls() ? "on" : "off", config::GetFloat("render_size", 2048.f),
        frame::AutoRenderSize() ? " (auto)" : "", FinisherTp() ? "third person" : "first person", Mono() ? "mono" : Afr() ? "AFR" : "native",
        Motion() ? "on" : "off", ClimbManual() ? "manual" : "game", RowManual() ? "manual" : "game",
        CompassHead() ? "head" : "always");
    if (a == kCamDown || a == kCamUp)
        Log("panel: camera closer (third person) %.2f m (camera_forward)", config::GetFloat("camera_forward", 2.f));
}

// D-317 (GoW 2018 owner: "redo the VR panel with that kind of background - light shapes on the grey, your own shapes"):
// the background is a dark grey with faint light shapes running up-right at 30 deg in staggered streams (welcome_draw.cpp
// PatternPixel, shared with the welcome windows), computed once and copied under every redraw
uint32_t g_bgPix[kW * kH];
bool g_bgMade = false;
void MakeBackground() {
    if (g_bgMade) return;
    g_bgMade = true;
    for (int py = 0; py < kH; ++py)
        for (int px = 0; px < kW; ++px) g_bgPix[py * kW + px] = PatternPixel(px, py);
}

// D-317b: the built-in Montserrat (RCDATA 3101..3103 of this module) added as private fonts for this process only (nothing
// is installed; gone when the game closes); true = all three loaded
bool LoadEmbeddedFonts() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)&LoadEmbeddedFonts, &mod))
        return false;
    int ok = 0;
    for (int id = 3101; id <= 3103; ++id) {
        HRSRC r = FindResourceW(mod, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));  // RT_RCDATA
        HGLOBAL g = r ? LoadResource(mod, r) : nullptr;
        void* p = g ? LockResource(g) : nullptr;
        DWORD n = 0;
        if (p && AddFontMemResourceEx(p, SizeofResource(mod, r), nullptr, &n) && n > 0) ++ok;
    }
    return ok == 3;
}

bool MakeSurface() {
    if (g_dc) return g_bits != nullptr;
    g_dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = kW;
    bi.bmiHeader.biHeight = -kH;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    g_bmp = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!g_bmp || !bits) { Log("panel: DIB section failed"); return false; }
    g_bits = (uint32_t*)bits;
    SelectObject(g_dc, g_bmp);
    auto font = [](int px, int weight, const wchar_t* face) {
        return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
    };
    // D-317b (GoW 2018 owner: "a similar font that is free to use, like Gotham"): Montserrat (SIL OFL 1.1), built into the
    // DLL - the same on every PC. GDI faces: "Montserrat" Bold / Regular, "Montserrat SemiBold" (its own family)
    const bool mont = LoadEmbeddedFonts();
    if (mont) {
        g_fTitle = font(50, FW_BOLD, L"Montserrat");
        g_fLabel = font(32, FW_SEMIBOLD, L"Montserrat SemiBold");
        g_fButton = font(34, FW_BOLD, L"Montserrat");
        g_fHint = font(26, FW_NORMAL, L"Montserrat");
    } else {
        g_fTitle = font(54, FW_BOLD, L"Segoe UI");
        g_fLabel = font(36, FW_SEMIBOLD, L"Segoe UI");
        g_fButton = font(38, FW_SEMIBOLD, L"Segoe UI");
        g_fHint = font(28, FW_NORMAL, L"Segoe UI");
    }
    Log("panel: font %s (D-317b)", mont ? "Montserrat (built in)" : "Segoe UI (the built-in Montserrat did not load)");
    MakeBackground();
    SetBkMode(g_dc, TRANSPARENT);
    return true;
}

void Fill(const RECT& r, COLORREF c, int round = 0) {
    HDC dc = g_cur ? g_cur : g_dc;
    HBRUSH b = CreateSolidBrush(c);
    if (round > 0) {
        HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, round, round);
        SelectObject(dc, ob);
        SelectObject(dc, op);
    } else {
        FillRect(dc, &r, b);
    }
    DeleteObject(b);
}

void Text(const wchar_t* s, RECT r, HFONT f, COLORREF c, UINT fmt) {
    HDC dc = g_cur ? g_cur : g_dc;
    SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
}

void AddButton(int x, int y, int w, int h, Action a, const wchar_t* text, bool selected) {
    if (g_nButtons < 40) g_buttons[g_nButtons++] = {{x, y, x + w, y + h}, a, text, selected};
}

// GoW 2018 D-253 (owner: "add First Person (walking) and First Person (cutscenes) on / off, and reorder the VR settings -
// it's all over the place; rendering methods next to each other, no labels needed"): one row table - first person
// (walking, cutscenes, finishers, motion controls, walls, turning), the controller buttons, the picture (size, rendering),
// VR. A row is a label, then two choices or "- value +"
struct Row {
    const wchar_t* label;
    Action a, b;            // the two choices, or the stepper's down / up
    const wchar_t *ta, *tb; // their texts (nullptr: a stepper)
    bool selA;              // the first choice is the selected one (two choices only)
    int value;              // stepper: 0 = turning step, 1 = picture size, 2 = hand angle, 3 = camera closer
    Action c = kNone;       // GoW 2018 D-294: a third choice (no row has one since AFR left the panel, 2026-12-01)
    const wchar_t* tc = nullptr;
    int sel = 0;            // with a third choice: the selected one (0 a, 1 b, 2 c)
    bool none = false;      // two choices: neither is the selected one (Rendering method with AFR on through the ini)
    bool single = false;    // one button across the row (2026-12-09: "VR controls - Show again")
};
int Rows(Row* r) {
    const bool snap = Snap();
    int n = 0;
    r[n++] = {L"First person (walking)", kF1On, kF1Off, L"On", L"Off", fp::FpEnabled(1), 0};
    r[n++] = {L"First person (cutscenes)", kF3On, kF3Off, L"On", L"Off", fp::FpEnabled(3), 0};
    r[n++] = {L"Finishers perspective", kFinisherFp, kFinisherTp, L"First person", L"Third person", !FinisherTp(), 0};
    r[n++] = {L"Motion controls (first person)", kMotionOn, kMotionOff, L"On", L"Off", Motion(), 0};
    // (GoW 2018 D-298, owner: "remove the option of health UI" - gowrvr.ini hud_bars_hand still works; 2018's newest order)
    r[n++] = {L"Hand angle (tilt the hands and the axe)", kHandDown, kHandUp, nullptr, nullptr, false, 2};  // D-288
    // (D-295's "Axe weight" row removed 2026-11-28, owner: "just make it on by default" - every weapon has its weight,
    // stereo/headcam_gowr WeaponWeight; gowrvr.ini weapon_weight 0 = off)
    r[n++] = {L"Manual climbing (first person)", kClimbOn, kClimbOff, L"On", L"Off", ClimbManual(), 0};  // D-307
    r[n++] = {L"Manual rowing (first person)", kRowOn, kRowOff, L"On", L"Off", RowManual(), 0};        // D-308
    // GoW 2018 D-311: Always = the game's own compass; Head = only while the left hand is held at the left side of the head.
    // (D-298 removed the health UI row; D-311 removed the head UI code itself - the bars are always on the left hand)
    // (GoWR owner 2026-12-09: "Head" read as a compass on the head - the button says what it does: "Hand at head")
    r[n++] = {L"Compass (first person)", kCompassAlways, kCompassHead, L"Always", L"Hand at head", !CompassHead(), 0};
    r[n++] = {L"Aiming mode (left trigger)", kAimHold, kAimPress, L"Hold", L"Press", !AimPress(), 0};  // D-286
    r[n++] = {L"Wall collision (first person)", kWallsOn, kWallsOff, L"On", L"Off", Walls(), 0};
    r[n++] = {L"Turning (first person)", kTurnSmooth, kTurnSnap, L"Smooth", L"Snap", !snap, 0};
    r[n++] = {snap ? L"Snap angle" : L"Turning speed", kStepDown, kStepUp, nullptr, nullptr, false, 0};
    // playbook 11.5 (revision 35, the owner's "z axis"): the game's own third-person camera moved toward the player's
    // character, at most to 0.75 m in front of him, never in menus or first person - after the turning rows
    r[n++] = {L"Camera closer (third person)", kCamDown, kCamUp, nullptr, nullptr, false, 3};
    r[n++] = {L"Controller buttons", kPadXbox, kPadPs, L"Xbox", L"PlayStation", input::PadMode() == 0, 0};
    r[n++] = {L"VR picture size (per eye)", kSizeDown, kSizeUp, nullptr, nullptr, false, 1};
    // GoW 2018 D-294 without AFR (owner 2026-12-01: "remove afr from vr panel, keep the code in mod"; gowrvr.ini
    // afr_rendering=1 and the console's "afr on" still work: then neither button is lit, and either one leaves AFR)
    r[n++] = {L"Rendering method", kAfrOff, kMonoOn, L"Native", L"Mono", !Mono(), 0, kNone, nullptr, 0, Afr() && !Mono()};
    // (D-292, owner 2018: "remove On and Off for VR in the VR settings panel" - F9 still switches VR)
    // GoWR owner 2026-12-09: the first-person controls windows of the welcome set shown again (the last row)
    r[n++] = {L"VR controls (first person)", kShowControls, kNone, L"Show again", nullptr, false, 0, kNone, nullptr, 0, false, true};
    return n;
}

void Layout(wchar_t* stepText, wchar_t* sizeText, wchar_t* handText, wchar_t* camText) {
    g_nButtons = 0;
    Row rows[20];
    const int n = Rows(rows);
    for (int i = 0; i < n; ++i) {
        const Row& r = rows[i];
        const int y = kTop + i * kRow + kButtonY;
        if (r.single) {  // one button across (asked: lit, with what happens next)
            const bool asked = WelcomeReplayPending();
            AddButton(40, y, 920, kButtonH, r.a, asked ? L"Shown when you're back in the game" : r.ta, asked);
        } else if (r.tc) {  // GoW 2018 D-294: three choices across the same width (40 .. 960, gaps 40)
            AddButton(40, y, 280, kButtonH, r.a, r.ta, r.sel == 0);
            AddButton(360, y, 280, kButtonH, r.b, r.tb, r.sel == 1);
            AddButton(680, y, 280, kButtonH, r.c, r.tc, r.sel == 2);
        } else if (r.ta) {
            AddButton(40, y, 440, kButtonH, r.a, r.ta, r.selA && !r.none);
            AddButton(520, y, 440, kButtonH, r.b, r.tb, !r.selA && !r.none);
        } else {
            // playbook 11.5: the camera row's "-" greyed at Off, "+" at the largest step (kNone: not pointable)
            const float cam = config::GetFloat("camera_forward", 2.f);
            const bool camRow = r.value == 3;
            const bool downOff = camRow && cam <= 0.001f, upOff = camRow && cam >= kCamSteps[kCamCount - 1] - 0.001f;
            AddButton(40, y, 140, kButtonH, downOff ? kNone : r.a, L"\x2212", false);
            AddButton(820, y, 140, kButtonH, upOff ? kNone : r.b, L"+", false);
        }
    }
    swprintf_s(handText, 32, L"%.0f\x00b0", fp::HandAngle());
    {
        const float cam = config::GetFloat("camera_forward", 2.f);
        if (cam <= 0.001f) swprintf_s(camText, 32, L"Off");
        else swprintf_s(camText, 32, L"%.2f m", cam);
    }
    if (Snap()) swprintf_s(stepText, 32, L"%.0f\x00b0", config::GetFloat("snap_turn_degrees", 45.f));
    else swprintf_s(stepText, 32, L"%.0f %%", config::GetFloat("turn_speed", 1.f) * 100.f);
    if (const int autoPx = frame::AutoRenderSize()) {
        swprintf_s(sizeText, 32, L"Auto (%d x %d)", autoPx, autoPx);
    } else {
        const int px = (int)config::GetFloat("render_size", 2048.f);
        swprintf_s(sizeText, 32, L"%d x %d", px, px);
    }
}

void Draw() {
    if (!MakeSurface()) return;
    wchar_t stepText[32], sizeText[32], handText[32], camText[32];
    Layout(stepText, sizeText, handText, camText);
    GdiFlush();
    memcpy(g_bits, g_bgPix, sizeof(g_bgPix));  // D-317: the patterned grey
    Fill({0, 0, kW, 100}, kTitle);
    Text(L"VR SETTINGS", {40, 0, kW - 40, 100}, g_fTitle, kWhite, DT_LEFT | DT_VCENTER);
    Row rows[20];
    const int n = Rows(rows);
    for (int i = 0; i < n; ++i) {
        const int y = kTop + i * kRow;
        Text(rows[i].label, {40, y, kW - 40, y + 44}, g_fLabel, kLabel, DT_LEFT | DT_VCENTER);
        if (!rows[i].ta) {  // the stepper's value box
            const int by = y + kButtonY;
            Fill({200, by, 800, by + kButtonH}, kValueBox, 14);
            Text(rows[i].value == 1 ? sizeText : rows[i].value == 2 ? handText : rows[i].value == 3 ? camText : stepText,
                 {200, by, 800, by + kButtonH}, g_fButton,
                 kWhite, DT_CENTER | DT_VCENTER);
        }
    }
    for (int i = 0; i < g_nButtons; ++i) {
        const Button& b = g_buttons[i];
        const bool hv = b.a == g_hover && b.a != kNone;
        Fill(b.r, b.selected ? (hv ? kSelectedHover : kSelected) : (hv ? kHover : kButton), 14);
        Text(b.text, b.r, g_fButton, b.a == kNone ? kHint : kWhite, DT_CENTER | DT_VCENTER);  // greyed: a stepper's end
    }
    Text(L"Point a controller at an option and pull its trigger.", {40, kH - 106, kW - 40, kH - 66}, g_fHint, kHint,
         DT_LEFT | DT_VCENTER);
    // D-253 (owner: "instead of the picture-size line: for a quick switch between first person cutscenes or walking
    // press O / Y near your head") - the right upper button: PS VR2 O, Meta / Index B (D-252)
    Text(L"Quick first-person switch: press \x25CB (PS VR2) / B near your head.", {40, kH - 62, kW - 40, kH - 22}, g_fHint,
         kHint, DT_LEFT | DT_VCENTER);
    GdiFlush();
    for (int i = 0; i < kW * kH; ++i) g_out[i] = g_bits[i] | 0xff000000u;  // GDI leaves alpha 0: opaque
}

// ---- GoWR owner 2026-12-09: the ENABLE CHEATS window (left of the screen), drawn like the panel (Draw above) ------------
bool MakeCheatsSurface() {
    if (g_cDc) return g_cBits != nullptr;
    if (!MakeSurface()) return false;  // the panel's fonts and pattern
    g_cDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = kW;
    bi.bmiHeader.biHeight = -kCH;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    g_cBmp = CreateDIBSection(g_cDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!g_cBmp || !bits) { Log("panel: the cheats window's DIB section failed"); return false; }
    g_cBits = (uint32_t*)bits;
    SelectObject(g_cDc, g_cBmp);
    SetBkMode(g_cDc, TRANSPARENT);
    return true;
}

// a cheat step as the value box shows it
void CheatText(int pct, wchar_t* out, size_t cap) {
    if (pct == fp::cheats::kInvincible) swprintf_s(out, cap, L"Invincible");
    else if (pct == 100) swprintf_s(out, cap, L"100 %% (game default)");
    else swprintf_s(out, cap, L"%d %%", pct);
}

void DrawCheats() {
    if (!MakeCheatsSurface()) return;
    const int dIdx = fp::cheats::StepIndex((float)fp::CheatDamagePct()), hIdx = fp::cheats::StepIndex((float)fp::CheatHealthPct());
    const bool defaults = dIdx == 0 && hIdx == 0;
    wchar_t dmgText[48], hpText[48];
    CheatText(fp::cheats::StepValue(dIdx), dmgText, 48);
    CheatText(fp::cheats::StepValue(hIdx), hpText, 48);
    // the buttons (as the panel's Layout: a stepper's "-" / "+" greyed - not pointable - at its ends; the single button
    // across the row)
    g_cNButtons = 0;
    auto add = [](int x, int y, int w, int h, Action a, const wchar_t* t, bool sel) {
        if (g_cNButtons < 8) g_cButtons[g_cNButtons++] = {{x, y, x + w, y + h}, a, t, sel};
    };
    const int last = fp::cheats::kStepCount - 1;
    int by = kTop + 0 * kRow + kButtonY;
    add(40, by, 140, kButtonH, dIdx > 0 ? kDmgDown : kNone, L"\x2212", false);
    add(820, by, 140, kButtonH, dIdx < last ? kDmgUp : kNone, L"+", false);
    by = kTop + 1 * kRow + kButtonY;
    add(40, by, 140, kButtonH, hIdx > 0 ? kHpDown : kNone, L"\x2212", false);
    add(820, by, 140, kButtonH, hIdx < last ? kHpUp : kNone, L"+", false);
    by = kTop + 2 * kRow + kButtonY;
    add(40, by, 920, kButtonH, defaults ? kNone : kCheatsRestore,
        defaults ? L"Already the game's defaults" : L"Restore", false);
    GdiFlush();
    memcpy(g_cBits, g_bgPix, sizeof(uint32_t) * kW * kCH);  // the panel's patterned grey (its top rows)
    g_cur = g_cDc;
    Fill({0, 0, kW, 100}, kTitle);
    Text(L"ENABLE CHEATS", {40, 0, kW - 40, 100}, g_fTitle, kWhite, DT_LEFT | DT_VCENTER);
    const wchar_t* labels[kCheatRows] = {L"Damage multiplier (your hits on enemies)", L"Health multiplier (the hits you take)",
                                         L"Restore to default (game default)"};
    const wchar_t* values[2] = {dmgText, hpText};
    for (int i = 0; i < kCheatRows; ++i) {
        const int y = kTop + i * kRow;
        Text(labels[i], {40, y, kW - 40, y + 44}, g_fLabel, kLabel, DT_LEFT | DT_VCENTER);
        if (i < 2) {  // the stepper's value box
            const int vy = y + kButtonY;
            Fill({200, vy, 800, vy + kButtonH}, kValueBox, 14);
            Text(values[i], {200, vy, 800, vy + kButtonH}, g_fButton, kWhite, DT_CENTER | DT_VCENTER);
        }
    }
    for (int i = 0; i < g_cNButtons; ++i) {
        const Button& b = g_cButtons[i];
        const bool hv = b.a == g_cHover && b.a != kNone;
        Fill(b.r, b.selected ? (hv ? kSelectedHover : kSelected) : (hv ? kHover : kButton), 14);
        Text(b.text, b.r, g_fButton, b.a == kNone ? kHint : kWhite, DT_CENTER | DT_VCENTER);
    }
    Text(L"Point a controller at an option and pull its trigger.", {40, kCH - 106, kW - 40, kCH - 66}, g_fHint, kHint,
         DT_LEFT | DT_VCENTER);
    Text(fp::CheatsHooked() ? L"Invincible: enemies fall in one hit / you cannot die (but by a fall)."
                            : L"The cheats could not be hooked in this game build.",
         {40, kCH - 62, kW - 40, kCH - 22}, g_fHint, kHint, DT_LEFT | DT_VCENTER);
    GdiFlush();
    for (int i = 0; i < kW * kCH; ++i) g_cOut[i] = g_cBits[i] | 0xff000000u;  // opaque
    g_cur = nullptr;
}

void MakeCursor() {
    if (g_cursorMade) return;
    g_cursorMade = true;
    const float c = (kCursorPx - 1) * 0.5f;
    for (int y = 0; y < kCursorPx; ++y)
        for (int x = 0; x < kCursorPx; ++x) {
            const float d = sqrtf((x - c) * (x - c) + (y - c) * (y - c)) / c;  // 0 centre .. 1 edge
            float a = 0.f, r = 0.f, g = 0.f, b = 0.f;
            if (d < 0.55f) { a = 1.f; r = g = b = 1.f; }                        // white dot
            // the ring in the owner's accent (2018: 191,31,31 next to its accent 178,28,28 -> RGB(36,100,180) here)
            else if (d < 0.85f) { a = 1.f; r = 0.141f; g = 0.392f; b = 0.706f; }
            else if (d < 1.f) { a = (1.f - d) / 0.15f; r = 0.141f * a; g = 0.392f * a; b = 0.706f * a; }  // soft edge
            auto u8 = [](float v) { return (uint32_t)lrintf(fminf(fmaxf(v, 0.f), 1.f) * 255.f); };
            g_cursor[y * kCursorPx + x] = u8(a) << 24 | u8(r) << 16 | u8(g) << 8 | u8(b);
        }
}

void Rotate(const float q[4], const float v[3], float out[3]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float tx = 2.f * (y * v[2] - z * v[1]), ty = 2.f * (z * v[0] - x * v[2]), tz = 2.f * (x * v[1] - y * v[0]);
    out[0] = v[0] + w * tx + (y * tz - z * ty);
    out[1] = v[1] + w * ty + (z * tx - x * tz);
    out[2] = v[2] + w * tz + (x * ty - y * tx);
}

// D-263 (GoW 2018 owner: "my hand was jittering even in the VR menu panel"): the pointer ray came straight from the
// controller, and 2 m away a tremble of the hand is a jumping dot. It goes through the drawn hands' One Euro filter
// (hand_smoothing, hand_smooth_cutoff 3 Hz, hand_smooth_beta 6): still at rest, a fast sweep passes. The direction's
// change counts at the panel's ~2 m
// Playbook 17.1.2 / 17.2 (revision 13): the pointer is ALWAYS smoothed - hand_smoothing switches only the drawn hands'
// filter (stereo/headcam_gowr), never this one, so with hand_smoothing=0 the cursor is still steady. Its tuning stays the
// drawn hands' (hand_smooth_cutoff / hand_smooth_beta).
void SmoothAim(int hand, float p[3], float d[3]) {
    static bool have[2] = {false, false};
    static float sp[2][3], sd[2][3];
    static LARGE_INTEGER last[2] = {}, qf{};
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const float dt = last[hand].QuadPart ? (float)(now.QuadPart - last[hand].QuadPart) / (float)qf.QuadPart : 0.f;
    last[hand] = now;
    if (!have[hand] || dt <= 0.f || dt > 0.1f) {
        memcpy(sp[hand], p, sizeof(sp[hand]));
        memcpy(sd[hand], d, sizeof(sd[hand]));
        have[hand] = true;
        return;
    }
    static const float minCut = config::GetFloat("hand_smooth_cutoff", 3.f), beta = config::GetFloat("hand_smooth_beta", 6.f);
    float dp2 = 0.f, dd2 = 0.f;
    for (int i = 0; i < 3; ++i) {
        dp2 += (p[i] - sp[hand][i]) * (p[i] - sp[hand][i]);
        dd2 += (d[i] - sd[hand][i]) * (d[i] - sd[hand][i]);
    }
    const float speed = (sqrtf(dp2) + 2.f * sqrtf(dd2)) / dt;
    const float cutoff = minCut + beta * speed;
    const float a = 1.f / (1.f + 1.f / (6.2831853f * cutoff * dt));
    for (int i = 0; i < 3; ++i) {
        sp[hand][i] += (p[i] - sp[hand][i]) * a;
        sd[hand][i] += (d[i] - sd[hand][i]) * a;
    }
    const float n = sqrtf(sd[hand][0] * sd[hand][0] + sd[hand][1] * sd[hand][1] + sd[hand][2] * sd[hand][2]);
    if (n > 1e-6f)
        for (int i = 0; i < 3; ++i) sd[hand][i] /= n;
    memcpy(p, sp[hand], sizeof(sp[hand]));
    memcpy(d, sd[hand], sizeof(sd[hand]));
}

// ---- GoW 2018 D-318 welcome windows (v0.3.0; playbook 11.4) ----------------------------------------------------------
// GoW 2018 owner (2026-11-14): "when you open the VR mod for the first time (from my new update; a variable is written once
// you've seen it, so the next update no longer shows it): ~3 seconds after it gets to the 3D environment it pops up one
// window at a time - WELCOME / KO-FI SUPPORTER / VR CONTROLS - with CONTINUE / START bubbles; the windows follow the view
// slowly and are mandatory". Drawn with Direct2D + DirectWrite (colour emoji, the built-in Montserrat) into a
// premultiplied bitmap, the panel's pattern behind, rounded (welcome_draw.cpp, shared with tools/welcome_preview).
constexpr float kWelW = 1.3f, kWelDist = 1.6f;  // metres wide, metres in front of the head
// gowrvr.ini welcome_seen below this = shown. 1 = GoWR's first welcome set (2026-11-17); 2 = the PERFORMANCE and
// ATREUS' BOW windows added (owner 2026-12-09) - playbook 11.4: a new window raises the version, so players who saw the
// older set see the new set once
constexpr int kWelcomeVersion = 2;
int g_wPage = 0, g_wDrawnPage = -1;
bool g_wHover = false, g_wDrawnHover = false;
std::atomic<bool> g_wActive{false};
bool g_wDone = false, g_wPlaced = false;
float g_wYaw = 0.f, g_wPos[3] = {};
double g_wStereoSince = 0.0, g_wLastT = 0.0;
bool g_wAltArmed = false;  // D-331: the keyboard / gamepad press counts only once released since the window showed
// GoWR owner 2026-12-09 (the panel's "VR controls - Show again"): the controls windows FIRST PERSON, ATREUS' BOW, VR CONTROLS
// replayed - asked by the panel (a 2D screen), shown once the game's 3D view is back; welcome_seen is not written by it
constexpr int kControlsFirstPage = 3;  // FIRST PERSON (welcome_draw.h: then ATREUS' BOW, VR CONTROLS - the last page)
std::atomic<bool> g_wReplayAsked{false};
bool g_wReplay = false;
int g_wFirst = 0;  // the first page of the set being shown (the page dots)
// GoWR owner 2026-12-09: the panel's PlayStation button - the PLAYSTATION BUTTONS window (welcome_draw.h kPsPage), a window
// of its own; a set that was still being shown (the first start, the panel's replay) goes on after its OK
std::atomic<bool> g_wPsAsked{false};
bool g_wPs = false;
struct WelcomeResume { int page, first; bool replay, done; } g_wResume{};

// D-331: the next window (CONTINUE) or the end (START). False = all windows seen, nothing shown any more
bool WelcomeNext(const char* how) {
    if (g_wPs) {  // (the PLAYSTATION BUTTONS window: OK closes it; nothing written)
        g_wPs = false;
        g_wPage = g_wResume.page;
        g_wFirst = g_wResume.first;
        g_wReplay = g_wResume.replay;
        g_wDone = g_wResume.done;
        g_wActive = false;
        g_wDrawnPage = -1;
        g_wStereoSince = 0.0;
        g_capture[0] = g_capture[1] = false;
        Log("welcome: OK (%s) - the PLAYSTATION BUTTONS window closed%s", how,
            g_wDone ? "" : " (the windows that were being shown go on)");
        return false;
    }
    if (g_wReplay && g_wPage + 1 >= kWelPages) {  // (the panel's replay: nothing written)
        g_wReplay = false;
        g_wDone = true;
        g_wActive = false;
        g_capture[0] = g_capture[1] = false;
        Log("welcome: START (%s) - the VR controls windows seen again (the panel)", how);
        return false;
    }
    if (++g_wPage >= kWelPages) {
        config::SetFloat("welcome_seen", (float)kWelcomeVersion);
        g_wDone = true;
        g_wActive = false;
        g_capture[0] = g_capture[1] = false;
        Log("welcome: START (%s) - all windows seen, gowrvr.ini welcome_seen %d (D-318)", how, kWelcomeVersion);
        return false;
    }
    Log("welcome: CONTINUE (%s) - window %d of %d (D-318)", how, g_wPage + 1, kWelPages);
    return true;
}

// D-331: the game's window (or another window of the game process) is in front - keys typed elsewhere never count
bool GameInFront() {
    DWORD pid = 0;
    const HWND f = GetForegroundWindow();
    return f && GetWindowThreadProcessId(f, &pid) && pid == GetCurrentProcessId();
}

double NowS() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}

}  // namespace

bool WelcomeActive() { return g_wActive.load(); }
void WelcomeReplayControls() { g_wReplayAsked = true; }
void WelcomeShowPlayStation() { g_wPsAsked = true; }
bool WelcomeReplayPending() { return g_wReplayAsked.load() || (g_wReplay && !g_wActive.load()); }

bool WelcomeTakesEnter() {
    static std::atomic<bool> held{false};  // Enter still down from a welcome window
    if (g_wActive.load()) {
        held = true;
        return true;
    }
    if (held.load()) {
        if (GetAsyncKeyState(VK_RETURN) & 0x8000) return true;
        held = false;
    }
    return false;
}

void WelcomeFlatFrame() {
    g_wStereoSince = 0.0;  // the 3 s count starts again at the next 3D frames
    if (g_wActive.exchange(false)) Log("welcome: a 2D screen - window %d hidden until the 3D view is back (D-318)", g_wPage + 1);
    g_wPlaced = false;
    g_capture[0] = g_capture[1] = false;
}

bool WelcomeFrame(const InputSnapshot& in, const float head[3], const float headFwd[3], PanelLayer* out) {
    const double now = NowS();
    const float dt = g_wLastT > 0.0 ? (float)fmin(now - g_wLastT, 0.1) : 0.f;
    g_wLastT = now;
    if (g_wReplayAsked.exchange(false)) {  // (the panel's "Show again": from FIRST PERSON)
        g_wReplay = true;
        g_wDone = false;
        g_wActive = false;
        g_wPage = g_wFirst = kControlsFirstPage;
        g_wDrawnPage = -1;
        g_wStereoSince = 0.0;
        Log("welcome: the VR controls windows (%d of %d on) asked again from the panel", kControlsFirstPage + 1, kWelPages);
    }
    if (g_wPsAsked.exchange(false) && !g_wPs) {  // (the panel's PlayStation button)
        g_wResume = {g_wPage, g_wFirst, g_wReplay, g_wDone};
        g_wPs = true;
        g_wDone = false;
        g_wActive = false;
        g_wPage = g_wFirst = kPsPage;
        g_wDrawnPage = -1;
        g_wStereoSince = 0.0;
        Log("welcome: the PLAYSTATION BUTTONS window asked from the panel - shown once the game's 3D view is back");
    }
    if (g_wDone) return false;
    if (!g_wReplay && !g_wPs && config::GetFloat("welcome_seen", 0.f) >= (float)kWelcomeVersion) {
        g_wDone = true;
        Log("welcome: already seen (gowrvr.ini welcome_seen %.0f) - not shown (D-318)", config::GetFloat("welcome_seen", 0.f));
        return false;
    }
    // ~3 s into the 3D view (not during a cutscene: GoWR fp::InCinematic, the game's IsInCinematicMode). GoWR owner 2026-12-09
    // ("the welcome cards showed up late: they showed when i loaded an save and not in main menu"): the main menu counts too -
    // the game's cinematic flag is on there and its frames are the game's flat picture (vr/welcomerules.h; xr.cpp draws the
    // window over that screen)
    if (!g_wActive.load()) {
        welcomegate::Frame wf;
        wf.rendering = true;
        wf.cinematic = fp::InCinematic();
        wf.mainMenu = stereo::R1MainMenu();
        wf.menuOptions = stereo::FrontEndOptionsOpen();
        if (!welcomegate::Counts(wf)) { g_wStereoSince = 0.0; return false; }
        if (g_wStereoSince == 0.0) g_wStereoSince = now;
        // (GoWR owner 2026-12-09 17:44, "welcome cards late again": at the main menu 1 s, its Options counting too)
        static const double delay = config::GetFloat("welcome_delay_s", 3.f);
        static const double menuDelay = config::GetFloat("welcome_menu_delay_s", 1.f);
        if (now - g_wStereoSince < welcomegate::DelayS(wf.mainMenu, g_wReplay || g_wPs, delay, menuDelay)) return false;
        if (!MakeD2D()) { g_wDone = true; g_wPs = false; return false; }
        g_wActive = true;
        g_wDrawnPage = -1;
        g_wAltArmed = false;  // D-331: a key / pad button already held (in play) does not count
        if (g_wPs) Log("welcome: the PLAYSTATION BUTTONS window shown (the panel's PlayStation button)");
        else Log("welcome: window %d of %d shown (D-318)", g_wPage + 1, kWelPages);
    }
    // follows the view slowly: its direction eases toward the head's (yaw, 0.6 s), its height with the head's (0.4 s)
    float fx = headFwd[0], fz = headFwd[2];
    const float fn = sqrtf(fx * fx + fz * fz);
    if (fn > 0.2f) { fx /= fn; fz /= fn; }
    else { fx = -sinf(g_wYaw); fz = -cosf(g_wYaw); }
    const float target = atan2f(-fx, -fz);  // the direction the head looks (0 = -Z)
    if (!g_wPlaced) {
        g_wYaw = target;
        g_wPos[1] = head[1] - 0.08f;
        g_wPlaced = true;
    } else {
        float d = target - g_wYaw;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        g_wYaw += d * (1.f - expf(-dt / 0.6f));
        g_wPos[1] += (head[1] - 0.08f - g_wPos[1]) * (1.f - expf(-dt / 0.4f));
    }
    g_wPos[0] = head[0] - sinf(g_wYaw) * kWelDist;
    g_wPos[2] = head[2] - cosf(g_wYaw) * kWelDist;
    const float c[3] = {g_wPos[0], g_wPos[1], g_wPos[2]};
    const float yaw = atan2f(head[0] - c[0], head[2] - c[2]);  // the quad's +Z toward the head
    Pose p{};
    p.q[1] = sinf(0.5f * yaw);
    p.q[3] = cosf(0.5f * yaw);
    memcpy(p.p, c, sizeof(c));
    const float h = kWelW * (float)kWH / (float)kWW;
    const float nrm[3] = {sinf(yaw), 0.f, cosf(yaw)}, rgt[3] = {cosf(yaw), 0.f, -sinf(yaw)};
    bool hover = false, cursor = false;
    float hitP[3] = {};
    for (int hand = 1; hand >= 0; --hand) {  // the right hand first
        const HandState& hs = in.hand[hand];
        bool hit = false;
        if (hs.active && hs.aimValid) {
            float d[3], ap[3] = {hs.aim.p[0], hs.aim.p[1], hs.aim.p[2]};
            const float fwd[3] = {0.f, 0.f, -1.f};
            Rotate(hs.aim.q, fwd, d);
            SmoothAim(hand, ap, d);
            const float dn = d[0] * nrm[0] + d[1] * nrm[1] + d[2] * nrm[2];
            if (dn < -1e-3f) {
                const float t = ((c[0] - ap[0]) * nrm[0] + (c[1] - ap[1]) * nrm[1] + (c[2] - ap[2]) * nrm[2]) / dn;
                if (t > 0.f && t < 20.f) {
                    const float q[3] = {ap[0] + d[0] * t, ap[1] + d[1] * t, ap[2] + d[2] * t};
                    const float lx = (q[0] - c[0]) * rgt[0] + (q[2] - c[2]) * rgt[2], ly = q[1] - c[1];
                    const float u = lx / kWelW + 0.5f, v = 0.5f - ly / h;
                    if (u >= 0.f && u <= 1.f && v >= 0.f && v <= 1.f) {
                        hit = true;
                        if (!cursor) {
                            cursor = true;
                            memcpy(hitP, q, sizeof(q));
                            const int px = (int)(u * kWW), py = (int)(v * kWH);
                            hover = px >= g_wBtn.left && px < g_wBtn.right && py >= g_wBtn.top && py < g_wBtn.bottom;
                            if (hs.trigger < 0.35f) g_armed[hand] = true;
                            if (g_armed[hand] && hs.trigger > 0.75f) {
                                g_armed[hand] = false;
                                if (hover) {
                                    XrHaptic(hand, 0.5f, 0.05f);
                                    if (!WelcomeNext("trigger")) return false;
                                }
                            }
                        }
                    }
                }
            }
        }
        g_capture[hand] = hit;
        if (!hit && hs.trigger < 0.35f) g_armed[hand] = true;
    }
    // D-331 (GoW 2018 owner: "a way to close the welcome windows without VR controllers - keyboard or gamepad; make it work
    // with Steam Input"): Enter on the keyboard (the game in front; Steam Input's keyboard bindings arrive the same way; not
    // Space - a game action) or a gamepad's A / Cross (input::PadConfirmHeld: a real Xbox pad, Steam Input's virtual pad, a
    // PlayStation pad; taken from the game meanwhile) press the button too - a gamepad player, or one whose controllers
    // lie on the desk, is never stuck behind the windows with no HUD. A press counts once released since the window
    // showed (a button held in play is not taken)
    {
        const bool key = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0 && GameInFront();
        const bool pad = input::PadConfirmHeld();
        if (!key && !pad) {
            g_wAltArmed = true;
        } else if (g_wAltArmed) {
            g_wAltArmed = false;
            if (!WelcomeNext(key ? "keyboard" : "gamepad")) return false;
        }
    }
    if (hover && !g_wHover) XrHaptic(cursor ? 1 : 0, 0.15f, 0.02f);
    g_wHover = hover;
    out->dirty = false;
    if (g_wPage != g_wDrawnPage || hover != g_wDrawnHover) {
        WelcomeDraw(g_wPage, hover, g_wFirst);
        g_wDrawnPage = g_wPage;
        g_wDrawnHover = hover;
        out->dirty = true;
    }
    out->pose = p;
    out->w = kWelW;
    out->h = h;
    out->pixels = g_wOut;
    out->pw = kWW;
    out->ph = kWH;
    out->cursor = cursor;
    if (cursor) {
        out->cursorPose = p;
        for (int j = 0; j < 3; ++j) out->cursorPose.p[j] = hitP[j] + nrm[j] * 0.01f;
        out->cursorSize = 0.035f;
    }
    return true;
}

bool PanelFrame(const InputSnapshot& in, const Pose& screen, float screenW, const float head[3], PanelLayer* out) {
    static const bool on = config::GetFloat("vr_panel", 1.f) > 0.5f;
    // playbook 10.6: beside the pause screen, and beside the game's Options opened from the main menu (r1gowr)
    // (GoWR owner 2026-12-09 17:44: a welcome window may now show over the main menu's Options - it is mandatory, the controllers
    // drive only it, so the panel steps aside while it is up)
    if (!on || !(stereo::PauseMenuOpen() || stereo::FrontEndOptionsOpen()) || g_wActive.load()) { PanelHidden(); return false; }
    // to the right of the screen, the same height, turned toward the head (yaw only)
    float right[3];
    const float x1[3] = {1.f, 0.f, 0.f};
    Rotate(screen.q, x1, right);
    const float off = 0.5f * screenW + kGap + 0.5f * kPanelW;
    const float c[3] = {screen.p[0] + right[0] * off, screen.p[1], screen.p[2] + right[2] * off};
    const float tx = head[0] - c[0], tz = head[2] - c[2];  // panel -> head: the quad's +Z
    const float yaw = atan2f(tx, tz);
    Pose p{};
    p.q[0] = 0.f; p.q[1] = sinf(0.5f * yaw); p.q[2] = 0.f; p.q[3] = cosf(0.5f * yaw);
    memcpy(p.p, c, sizeof(c));
    const float h = kPanelW * (float)kH / (float)kW;
    // pointing: each hand's aim ray against the panel's plane
    const float nrm[3] = {sinf(yaw), 0.f, cosf(yaw)};   // +Z
    const float rgt[3] = {cosf(yaw), 0.f, -sinf(yaw)};  // +X
    Action hover = kNone;
    bool cursor = false;
    float hitP[3] = {};
    for (int hand = 1; hand >= 0; --hand) {  // the right hand first
        const HandState& hs = in.hand[hand];
        bool hit = false;
        if (hs.active && hs.aimValid) {
            float d[3], ap[3] = {hs.aim.p[0], hs.aim.p[1], hs.aim.p[2]};
            const float fwd[3] = {0.f, 0.f, -1.f};
            Rotate(hs.aim.q, fwd, d);
            SmoothAim(hand, ap, d);  // D-263
            const float dn = d[0] * nrm[0] + d[1] * nrm[1] + d[2] * nrm[2];
            if (dn < -1e-3f) {  // pointing at the panel's front
                const float t = ((c[0] - ap[0]) * nrm[0] + (c[1] - ap[1]) * nrm[1] + (c[2] - ap[2]) * nrm[2]) / dn;
                if (t > 0.f && t < 20.f) {
                    const float q[3] = {ap[0] + d[0] * t, ap[1] + d[1] * t, ap[2] + d[2] * t};
                    const float lx = (q[0] - c[0]) * rgt[0] + (q[2] - c[2]) * rgt[2], ly = q[1] - c[1];
                    const float u = lx / kPanelW + 0.5f, v = 0.5f - ly / h;
                    if (u >= 0.f && u <= 1.f && v >= 0.f && v <= 1.f) {
                        hit = true;
                        if (!cursor) {
                            cursor = true;
                            memcpy(hitP, q, sizeof(q));
                            const int px = (int)(u * kW), py = (int)(v * kH);
                            for (int i = 0; i < g_nButtons; ++i) {
                                const RECT& r = g_buttons[i].r;
                                if (px >= r.left && px < r.right && py >= r.top && py < r.bottom) hover = g_buttons[i].a;
                            }
                            // the trigger: a pull (past 0.75, again after below 0.35) clicks the hovered button
                            if (hs.trigger < 0.35f) g_armed[hand] = true;
                            if (g_armed[hand] && hs.trigger > 0.75f) {
                                g_armed[hand] = false;
                                if (hover != kNone) { ++g_clicks; Apply(hover); }
                            }
                        }
                    }
                }
            }
        }
        g_capture[hand] = hit;
        if (!hit && hs.trigger < 0.35f) g_armed[hand] = true;
    }
    // redraw when a value or the hovered button changed (values: also changed with a gowrvr.ini edit)
    char state[160];
    sprintf_s(state, "%d %.2f %.0f %d %d %.0f %d %d %d %d %d %d %d %d %.0f %d %d %d %d %.2f %d", Snap() ? 1 : 0,
              config::GetFloat("turn_speed", 1.f),
              config::GetFloat("snap_turn_degrees", 45.f), input::PadMode(), Walls() ? 1 : 0,
              config::GetFloat("render_size", 2048.f), frame::AutoRenderSize(), FinisherTp() ? 1 : 0, Afr() ? 1 : 0,
              Motion() ? 1 : 0, fp::FpEnabled(1) ? 1 : 0, fp::FpEnabled(3) ? 1 : 0, BarsHand() ? 1 : 0, AimPress() ? 1 : 0,
              fp::HandAngle(), ClimbManual() ? 1 : 0, RowManual() ? 1 : 0, CompassHead() ? 1 : 0,
              Mono() ? 1 : 0, config::GetFloat("camera_forward", 2.f), WelcomeReplayPending() ? 1 : 0);
    if (hover != g_hover || strcmp(state, g_lastState) != 0 || g_needDraw) {
        g_hover = hover;
        strcpy_s(g_lastState, state);
        g_needDraw = false;
        Draw();
        out->dirty = true;
        static int shown = 0;
        if (!shown++) Log("panel: VR settings panel shown (%dx%d px, %.2f m wide, right of the screen)", kW, kH, kPanelW);
    } else {
        out->dirty = false;
    }
    out->pose = p;
    out->w = kPanelW;
    out->h = h;
    out->pixels = g_out;
    out->pw = kW;
    out->ph = kH;
    out->cursor = cursor;
    if (cursor) {
        out->cursorPose = p;
        for (int j = 0; j < 3; ++j) out->cursorPose.p[j] = hitP[j] + nrm[j] * 0.01f;  // just in front of the panel
        out->cursorSize = 0.035f;
    }
    return true;
}

// GoWR owner 2026-12-09: the ENABLE CHEATS window - whenever the panel shows (the same switch and moments), to the LEFT of
// the screen: the panel's place mirrored (the same gap, width and height of its centre), turned toward the head; pointing
// and clicking as on the panel
bool CheatsFrame(const InputSnapshot& in, const Pose& screen, float screenW, const float head[3], PanelLayer* out) {
    static const bool on = config::GetFloat("vr_panel", 1.f) > 0.5f && config::GetFloat("cheats_window", 1.f) > 0.5f;
    if (!on || !(stereo::PauseMenuOpen() || stereo::FrontEndOptionsOpen()) || g_wActive.load()) {  // (a welcome window up: aside)
        g_cCapture[0] = g_cCapture[1] = false;
        g_cHover = kNone;
        g_cNeedDraw = true;
        return false;
    }
    float right[3];
    const float x1[3] = {1.f, 0.f, 0.f};
    Rotate(screen.q, x1, right);
    const float off = -(0.5f * screenW + kGap + 0.5f * kPanelW);
    const float c[3] = {screen.p[0] + right[0] * off, screen.p[1], screen.p[2] + right[2] * off};
    const float tx = head[0] - c[0], tz = head[2] - c[2];
    const float yaw = atan2f(tx, tz);
    Pose p{};
    p.q[1] = sinf(0.5f * yaw);
    p.q[3] = cosf(0.5f * yaw);
    memcpy(p.p, c, sizeof(c));
    const float h = kPanelW * (float)kCH / (float)kW;
    const float nrm[3] = {sinf(yaw), 0.f, cosf(yaw)}, rgt[3] = {cosf(yaw), 0.f, -sinf(yaw)};
    Action hover = kNone;
    bool cursor = false;
    float hitP[3] = {};
    for (int hand = 1; hand >= 0; --hand) {  // the right hand first
        const HandState& hs = in.hand[hand];
        bool hit = false;
        if (hs.active && hs.aimValid) {
            float d[3], ap[3] = {hs.aim.p[0], hs.aim.p[1], hs.aim.p[2]};
            const float fwd[3] = {0.f, 0.f, -1.f};
            Rotate(hs.aim.q, fwd, d);
            SmoothAim(hand, ap, d);  // D-263 (the same filter as the panel's pointer)
            const float dn = d[0] * nrm[0] + d[1] * nrm[1] + d[2] * nrm[2];
            if (dn < -1e-3f) {
                const float t = ((c[0] - ap[0]) * nrm[0] + (c[1] - ap[1]) * nrm[1] + (c[2] - ap[2]) * nrm[2]) / dn;
                if (t > 0.f && t < 20.f) {
                    const float q[3] = {ap[0] + d[0] * t, ap[1] + d[1] * t, ap[2] + d[2] * t};
                    const float lx = (q[0] - c[0]) * rgt[0] + (q[2] - c[2]) * rgt[2], ly = q[1] - c[1];
                    const float u = lx / kPanelW + 0.5f, v = 0.5f - ly / h;
                    if (u >= 0.f && u <= 1.f && v >= 0.f && v <= 1.f) {
                        hit = true;
                        if (!cursor) {
                            cursor = true;
                            memcpy(hitP, q, sizeof(q));
                            const int px = (int)(u * kW), py = (int)(v * kCH);
                            for (int i = 0; i < g_cNButtons; ++i) {
                                const RECT& r = g_cButtons[i].r;
                                if (px >= r.left && px < r.right && py >= r.top && py < r.bottom) hover = g_cButtons[i].a;
                            }
                            if (hs.trigger < 0.35f) g_cArmed[hand] = true;
                            if (g_cArmed[hand] && hs.trigger > 0.75f) {
                                g_cArmed[hand] = false;
                                if (hover != kNone) { ++g_clicks; Apply(hover); }
                            }
                        }
                    }
                }
            }
        }
        g_cCapture[hand] = hit;
        if (!hit && hs.trigger < 0.35f) g_cArmed[hand] = true;
    }
    char state[64];
    sprintf_s(state, "%d %d %d", fp::CheatDamagePct(), fp::CheatHealthPct(), fp::CheatsHooked() ? 1 : 0);
    if (hover != g_cHover || strcmp(state, g_cLastState) != 0 || g_cNeedDraw) {
        g_cHover = hover;
        strcpy_s(g_cLastState, state);
        g_cNeedDraw = false;
        DrawCheats();
        out->dirty = true;
        static int shown = 0;
        if (!shown++) Log("panel: the ENABLE CHEATS window shown (%dx%d px, %.2f m wide, left of the screen)", kW, kCH, kPanelW);
    } else {
        out->dirty = false;
    }
    out->pose = p;
    out->w = kPanelW;
    out->h = h;
    out->pixels = g_cOut;
    out->pw = kW;
    out->ph = kCH;
    out->cursor = cursor;
    if (cursor) {
        out->cursorPose = p;
        for (int j = 0; j < 3; ++j) out->cursorPose.p[j] = hitP[j] + nrm[j] * 0.01f;
        out->cursorSize = 0.035f;
    }
    return true;
}

void PanelHidden() {
    g_capture[0] = g_capture[1] = false;
    g_hover = kNone;
    g_needDraw = true;
    g_cCapture[0] = g_cCapture[1] = false;
    g_cHover = kNone;
    g_cNeedDraw = true;
}

const uint32_t* PanelCursorPixels() {
    MakeCursor();
    return g_cursor;
}

bool PanelCapturesTrigger(int hand) {
    return g_capture[hand & 1].load(std::memory_order_relaxed) || g_cCapture[hand & 1].load(std::memory_order_relaxed);
}

}  // namespace gowvr::vr
