// panel_preview.exe (playbook 11: "render the real panel.cpp offline ... and show the owner that picture first"; GoW 2018
// does the same): the VR settings panel drawn by the mod's own src/vr/panel_gowr.cpp (included below, so the drawing is
// exactly the headset's), the game callbacks stubbed, saved as PNGs - the panel as it opens, and with a button hovered.
//   panel_preview.exe [output folder]   (default: docs\visuals next to this build's source, else the current folder)
#include "../../src/vr/panel_gowr.cpp"
#include <wincodec.h>
#include <cstdarg>
#include <string>
#include <vector>

namespace gowvr {
void Log(const char* fmt, ...) {  // the panel's log lines go to the console
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
}
namespace config {
float GetFloat(const char* key, float def) {  // the shipped defaults; Native rendering (2026-12-01), the manual rows off
    (void)key;
    return def;
}
void SetFloat(const char*, float) {}
}  // namespace config
namespace fp {
bool FpEnabled(int which) { return which == 1; }  // walking on, cutscenes off (the release defaults)
void FpSet(int, bool) {}
float HandAngle() { return 0.f; }
void HandAngleAdjust(float) {}
bool InCinematic() { return false; }
// (2026-12-09: the ENABLE CHEATS window's settings - fp/cheats_gowr.cpp's, without the game)
int g_cheatDmg = 100, g_cheatHp = 100;
int CheatDamagePct() { return g_cheatDmg; }
int CheatHealthPct() { return g_cheatHp; }
void CheatSetDamagePct(int pct) { g_cheatDmg = cheats::StepValue(cheats::StepIndex((float)pct)); }
void CheatSetHealthPct(int pct) { g_cheatHp = cheats::StepValue(cheats::StepIndex((float)pct)); }
void CheatsRestoreDefaults() { g_cheatDmg = g_cheatHp = 100; }
bool CheatsHooked() { return true; }
}  // namespace fp
namespace input {
void SetPadMode(int) {}
int PadMode() { return 0; }
bool PadConfirmHeld() { return false; }
}  // namespace input
namespace frame { int AutoRenderSize() { return 2560; } }
namespace stereo {
bool PauseMenuOpen() { return true; }
bool FrontEndOptionsOpen() { return false; }  // (the welcome windows' main menu rule, 2026-12-09)
bool R1MainMenu() { return false; }
}  // namespace stereo
namespace vr { void XrHaptic(int, float, float, float) {} }
}  // namespace gowvr

static bool SavePng(IWICImagingFactory* wic, const std::wstring& path, const uint32_t* px, int w, int h) {
    IWICStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(wic->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
              SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&fmt)) && SUCCEEDED(fr->WritePixels(h, w * 4, w * h * 4, (BYTE*)px)) &&
         SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    using namespace gowvr::vr;
    std::wstring out = argc > 1 ? argv[1] : L"";
    if (out.empty()) {
#ifdef GOWVR_VISUALS_DIR
        out = GOWVR_VISUALS_DIR;
#else
        out = L".";
#endif
    }
    CreateDirectoryW(out.c_str(), nullptr);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return 1;
    int fails = 0;
    // 1: as it opens; 2: the pointer on "Third person" of the Finishers row (a selected button hovered) and on "Snap"
    for (int pass = 0; pass < 2; ++pass) {
        g_hover = pass ? kFinisherTp : kNone;
        Draw();
        const std::wstring name = out + (pass ? L"\\panel_hover.png" : L"\\panel.png");
        if (SavePng(wic, name, g_out, kW, kH)) std::wprintf(L"wrote %s (%dx%d)\n", name.c_str(), kW, kH);
        else { std::wprintf(L"FAILED %s\n", name.c_str()); ++fails; }
    }
    // GoWR owner 2026-12-09: the ENABLE CHEATS window (CheatsFrame's DrawCheats) - at the game's defaults; set (damage 200 %,
    // health Invincible) with "+" pointed; and "Restore" pointed
    struct CheatPass { const wchar_t* file; int dmg, hp; Action hover; };
    const CheatPass cps[] = {{L"cheats.png", 100, 100, kNone}, {L"cheats_set.png", 200, gowvr::fp::cheats::kInvincible, kDmgUp},
                             {L"cheats_restore_pointed.png", 200, gowvr::fp::cheats::kInvincible, kCheatsRestore}};
    for (const CheatPass& c : cps) {
        gowvr::fp::CheatSetDamagePct(c.dmg);
        gowvr::fp::CheatSetHealthPct(c.hp);
        g_cHover = c.hover;
        DrawCheats();
        const std::wstring name = out + L"\\" + c.file;
        if (SavePng(wic, name, g_cOut, kW, kCH)) std::wprintf(L"wrote %s (%dx%d)\n", name.c_str(), kW, kCH);
        else { std::wprintf(L"FAILED %s\n", name.c_str()); ++fails; }
    }
    {   // the arrangement as the headset shows it (to scale: 1000 px = kPanelW): the cheats window, the screen (3.4 m wide,
        // 16:9 - screen_width), the panel; the gaps kGap; the centres at the screen's height
        const float pxPerM = (float)kW / kPanelW;
        const int gap = (int)(kGap * pxPerM + 0.5f), sw = (int)(3.4f * pxPerM + 0.5f), sh = (int)(3.4f * 0.5625f * pxPerM + 0.5f);
        const int W = kW + gap + sw + gap + kW, H = kH, cy = H / 2;
        std::vector<uint32_t> img((size_t)W * H, 0xff0b0b0cu);
        auto put = [&](const uint32_t* src, int w, int h, int x0) {
            const int y0 = cy - h / 2;
            for (int y = 0; y < h; ++y) memcpy(&img[(size_t)(y0 + y) * W + x0], src + (size_t)y * w, (size_t)w * 4);
        };
        gowvr::fp::CheatSetDamagePct(100);
        gowvr::fp::CheatSetHealthPct(100);
        g_cHover = kNone;
        DrawCheats();
        g_hover = kNone;
        Draw();
        put(g_cOut, kW, kCH, 0);
        put(g_out, kW, kH, kW + gap + sw + gap);
        for (int y = cy - sh / 2; y < cy + sh / 2; ++y)  // the flat screen (the pause menu) as a plain grey frame
            for (int x = kW + gap; x < kW + gap + sw; ++x)
                img[(size_t)y * W + x] = (y < cy - sh / 2 + 8 || y >= cy + sh / 2 - 8 || x < kW + gap + 8 || x >= kW + gap + sw - 8)
                                             ? 0xff8a8a90u : 0xff2a2a2eu;
        // a third of the size (a box filter)
        const int w3 = W / 3, h3 = H / 3;
        std::vector<uint32_t> third((size_t)w3 * h3);
        for (int y = 0; y < h3; ++y)
            for (int x = 0; x < w3; ++x) {
                unsigned r = 0, g = 0, b = 0;
                for (int dy = 0; dy < 3; ++dy)
                    for (int dx = 0; dx < 3; ++dx) {
                        const uint32_t p = img[(size_t)(y * 3 + dy) * W + x * 3 + dx];
                        r += (p >> 16) & 255; g += (p >> 8) & 255; b += p & 255;
                    }
                third[(size_t)y * w3 + x] = 0xff000000u | (r / 9) << 16 | (g / 9) << 8 | (b / 9);
            }
        const std::wstring name = out + L"\\panel_and_cheats.png";
        if (SavePng(wic, name, third.data(), w3, h3)) std::wprintf(L"wrote %s (%dx%d)\n", name.c_str(), w3, h3);
        else { std::wprintf(L"FAILED %s\n", name.c_str()); ++fails; }
    }
    wic->Release();
    CoUninitialize();
    return fails ? 1 : 0;
}
