// GoW 2018 D-318 / D-328 (v0.3.0): the welcome windows' drawing (see welcome_draw.h) - 2018's welcome_draw.cpp, so the
// mod and tools/welcome_preview draw with the same code. GoWR changes only (playbook 11.4): the game's name, the
// panel examples line "(first person, motion controls and more)", the playbook's three windows plus 2018's FIRST PERSON
// window (D-328, third of four - the owner asked for it 2026-11-17; GoWR's controls are 2018's: input/vrmap_gowr ShoulderGrab /
// AxeToggle / BladesToggle, the aimed throw, finger-rest fists, Meta Quest's Y) and the owner's accent: Ragnarok blue (2026-11-17)
// instead of 2018's red - the balls RGB(52,116,196) (the panel's selected hover), the section labels RGB(84,146,222).
#include "welcome_draw.h"
#include "../core/log.h"
#include <d2d1.h>
#include <dwrite_3.h>
#include <wincodec.h>
// windowscodecs.dll's own factory entry (exported, in windowscodecs.lib; not in the SDK headers)
extern "C" HRESULT WINAPI WICCreateImagingFactory_Proxy(UINT SDKVersion, IWICImagingFactory** ppIWICImagingFactory);
#include <cmath>
#include <cstring>

namespace gowvr::vr::welcome {
uint32_t g_wOut[kWW * kWH];
RECT g_wBtn{};
namespace {
uint32_t g_wBg[kWW * kWH];    // the window's pattern, rounded corners (premultiplied)
// Direct2D / DirectWrite (render thread)
ID2D1Factory* g_d2d = nullptr;
IDWriteFactory* g_dw = nullptr;
IDWriteFontCollection* g_wFonts = nullptr;  // the built-in Montserrat (null: the system's Segoe UI)
IWICImagingFactory* g_wic = nullptr;
IWICBitmap* g_wBmp = nullptr;
ID2D1RenderTarget* g_wRt = nullptr;

uint32_t Hash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
float Rnd(uint32_t h) { return (float)(h & 0xffffu) / 65535.f; }
float SegDist(float px, float py, float ax, float ay, float bx, float by) {
    const float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    const float t = fminf(fmaxf((wx * vx + wy * vy) / fmaxf(vx * vx + vy * vy, 1e-6f), 0.f), 1.f);
    const float dx = wx - vx * t, dy = wy - vy * t;
    return sqrtf(dx * dx + dy * dy);
}
// distance (pixels) from p to the shape of `kind`, size s, centred at the origin of the stream frame (x along the stream)
float ShapeDist(int kind, float x, float y, float s) {
    const float h = 0.5f * s;
    switch (kind) {
        case 0:  // open chevron pointing along the stream
            return fminf(SegDist(x, y, -0.35f * s, -h, 0.35f * s, 0.f), SegDist(x, y, -0.35f * s, h, 0.35f * s, 0.f));
        case 1: {  // double chevron
            const float a = fminf(SegDist(x, y, -0.6f * s, -h, 0.1f * s, 0.f), SegDist(x, y, -0.6f * s, h, 0.1f * s, 0.f));
            const float b = fminf(SegDist(x, y, -0.1f * s, -h, 0.6f * s, 0.f), SegDist(x, y, -0.1f * s, h, 0.6f * s, 0.f));
            return fminf(a, b);
        }
        case 2: {  // diamond outline, long along the stream
            const float rx = 0.9f * s, ry = 0.45f * s;
            const float k = fabsf(x) / rx + fabsf(y) / ry - 1.f;
            return fabsf(k) * (rx * ry) / sqrtf(rx * rx + ry * ry);
        }
        case 3: {  // a long dash ending in a dot (a rune stroke)
            const float dash = SegDist(x, y, -1.6f * s, 0.f, 0.9f * s, 0.f);
            const float dot = sqrtf((x - 1.45f * s) * (x - 1.45f * s) + y * y) - 0.12f * s;
            return fminf(dash, fmaxf(dot, 0.f) - 0.f);
        }
        default: {  // three loose dots
            const float d1 = sqrtf((x + 0.5f * s) * (x + 0.5f * s) + y * y);
            const float d2 = sqrtf(x * x + (y - 0.25f * s) * (y - 0.25f * s));
            const float d3 = sqrtf((x - 0.5f * s) * (x - 0.5f * s) + y * y);
            return fmaxf(fminf(fminf(d1, d2), d3) - 0.09f * s, 0.f);
        }
    }
}
}  // namespace
// one pixel of the pattern (0x00RRGGBB)
uint32_t PatternPixel(int px, int py) {
    const float bgR = 42.f, bgG = 45.f, bgB = 48.f;  // the panel grey
    const float inkR = 53.f, inkG = 56.f, inkB = 60.f;  // the shapes: a faint light grey (owner: less visible - labels unreadable at 76)
    const float ca = 0.8660254f, sa = 0.5f;          // 30 deg, rising to the right
    const float cellU = 200.f, cellV = 92.f, stroke = 6.f;
    const float u = px * ca - py * sa, v = px * sa + py * ca;  // along / across the streams
    const int row = (int)floorf(v / cellV);
    const float uo = u + Rnd(Hash((uint32_t)row * 7919u + 13u)) * cellU;  // rows staggered
    const int col = (int)floorf(uo / cellU);
    const uint32_t h = Hash((uint32_t)row * 73856093u ^ (uint32_t)col * 19349663u);
    float cov = 0.f;
    const int kind = (int)(h % 6u);  // 5 = an empty cell
    if (kind < 5) {
        const float s = (kind == 3 ? 34.f : 44.f) + Rnd(h >> 8) * 16.f;
        const float cx = (col + 0.5f) * cellU + (Rnd(h >> 4) - 0.5f) * 30.f;
        const float cy = (row + 0.5f) * cellV + (Rnd(h >> 12) - 0.5f) * 16.f;
        const float d = ShapeDist(kind, uo - cx, v - cy, s);
        const float w = kind == 4 ? 0.f : 0.5f * stroke;
        cov = fminf(fmaxf(w + 0.75f - d, 0.f), 1.5f) / 1.5f;  // anti-aliased edge
    }
    const float r = bgR + (inkR - bgR) * cov, g = bgG + (inkG - bgG) * cov, b = bgB + (inkB - bgB) * cov;
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}
static const void* FontRes(int id, DWORD* size) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)&FontRes, &mod))
        return nullptr;
    HRSRC r = FindResourceW(mod, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));  // RT_RCDATA
    HGLOBAL g = r ? LoadResource(mod, r) : nullptr;
    *size = r ? SizeofResource(mod, r) : 0;
    return g ? LockResource(g) : nullptr;
}

bool MakeD2D() {
    static int state = 0;  // 1 ready, -1 failed
    if (state) return state > 0;
    state = -1;
    // (the WIC factory without COM: this is the game's render thread - no CoInitialize may be left on it)
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw)) ||
        FAILED(WICCreateImagingFactory_Proxy(WINCODEC_SDK_VERSION, &g_wic)) ||
        FAILED(g_wic->CreateBitmap(kWW, kWH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &g_wBmp))) {
        Log("welcome: Direct2D / WIC not available - no welcome windows (D-318)");
        return false;
    }
    const D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(g_d2d->CreateWicBitmapRenderTarget(g_wBmp, rp, &g_wRt))) { Log("welcome: no render target (D-318)"); return false; }
    g_wRt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    // the built-in Montserrat for DirectWrite (an in-memory font set; Windows 10 1703+)
    IDWriteFactory5* f5 = nullptr;
    if (SUCCEEDED(g_dw->QueryInterface(IID_PPV_ARGS(&f5)))) {
        IDWriteInMemoryFontFileLoader* ld = nullptr;
        IDWriteFontSetBuilder1* b = nullptr;
        if (SUCCEEDED(f5->CreateInMemoryFontFileLoader(&ld)) && SUCCEEDED(f5->RegisterFontFileLoader(ld)) &&
            SUCCEEDED(f5->CreateFontSetBuilder(&b))) {
            int n = 0;
            for (int id = 3101; id <= 3103; ++id) {
                DWORD sz = 0;
                const void* p = FontRes(id, &sz);
                IDWriteFontFile* ff = nullptr;
                if (p && SUCCEEDED(ld->CreateInMemoryFontFileReference(f5, p, sz, nullptr, &ff))) {
                    if (SUCCEEDED(b->AddFontFile(ff))) ++n;
                    ff->Release();
                }
            }
            IDWriteFontSet* set = nullptr;
            IDWriteFontCollection1* c = nullptr;
            if (n == 3 && SUCCEEDED(b->CreateFontSet(&set)) && SUCCEEDED(f5->CreateFontCollectionFromFontSet(set, &c)))
                g_wFonts = c;
            if (set) set->Release();
        }
        if (b) b->Release();
        f5->Release();  // (the loader stays registered: the collection's files live in it)
    }
    Log("welcome: drawing ready, font %s (D-318)", g_wFonts ? "Montserrat (built in)" : "Segoe UI");
    // the pattern with rounded corners, premultiplied
    const float rad = 44.f;
    for (int y = 0; y < kWH; ++y)
        for (int x = 0; x < kWW; ++x) {
            const float qx = fmaxf(fabsf(x + 0.5f - kWW * 0.5f) - (kWW * 0.5f - rad), 0.f);
            const float qy = fmaxf(fabsf(y + 0.5f - kWH * 0.5f) - (kWH * 0.5f - rad), 0.f);
            const float a = fminf(fmaxf(rad + 0.5f - sqrtf(qx * qx + qy * qy), 0.f), 1.f);
            const uint32_t c = PatternPixel(x, y);
            const uint32_t r = (uint32_t)lrintf(((c >> 16) & 255) * a), g = (uint32_t)lrintf(((c >> 8) & 255) * a),
                           bl = (uint32_t)lrintf((c & 255) * a);
            g_wBg[y * kWW + x] = (uint32_t)lrintf(a * 255.f) << 24 | r << 16 | g << 8 | bl;
        }
    state = 1;
    return true;
}

static IDWriteTextFormat* WFmt(float size, DWRITE_FONT_WEIGHT w) {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(g_wFonts ? L"Montserrat" : L"Segoe UI", g_wFonts, w, DWRITE_FONT_STYLE_NORMAL,
                           DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    if (f) {
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
    return f;
}
// a centred text block from y across the window's text width; returns its height (pixels)
static float WText(const wchar_t* s, float y, float size, DWRITE_FONT_WEIGHT w, D2D1_COLOR_F col, float spacing = 0.f,
            float width = kWW - 180.f) {
    IDWriteTextFormat* f = WFmt(size, w);
    if (!f) return 0.f;
    IDWriteTextLayout* l = nullptr;
    float h = 0.f;
    if (SUCCEEDED(g_dw->CreateTextLayout(s, (UINT32)wcslen(s), f, width, 1000.f, &l))) {
        // the PlayStation button marks (U+25A0..25FF shapes, U+2715 cross) from Segoe UI Symbol at full size (the
        // automatic fallback picked a font with tiny ones)
        IDWriteFontCollection* sys = nullptr;
        for (UINT32 i = 0, n = (UINT32)wcslen(s); i < n; ++i)
            if ((s[i] >= 0x25A0 && s[i] <= 0x25FF) || s[i] == 0x2715) {
                if (!sys) g_dw->GetSystemFontCollection(&sys);
                if (sys) l->SetFontCollection(sys, {i, 1});
                l->SetFontFamilyName(L"Segoe UI Symbol", {i, 1});
            }
        if (sys) sys->Release();
        if (spacing != 0.f) {
            IDWriteTextLayout1* l1 = nullptr;
            if (SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&l1)))) {
                l1->SetCharacterSpacing(0.f, spacing, 0.f, {0, (UINT32)wcslen(s)});
                l1->Release();
            }
        }
        DWRITE_TEXT_METRICS m{};
        l->GetMetrics(&m);
        h = m.height;
        ID2D1SolidColorBrush* br = nullptr;
        g_wRt->CreateSolidColorBrush(col, &br);
        if (br) {
            g_wRt->DrawTextLayout({(kWW - width) * 0.5f, y}, l, br, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
            br->Release();
        }
        l->Release();
    }
    f->Release();
    return h;
}

void WelcomeDraw(int page, bool hover, int firstPage) {
    if (!MakeD2D()) return;
    {   // the pattern under everything
        WICRect r{0, 0, kWW, kWH};
        IWICBitmapLock* lk = nullptr;
        if (SUCCEEDED(g_wBmp->Lock(&r, WICBitmapLockWrite, &lk))) {
            UINT stride = 0, sz = 0;
            BYTE* p = nullptr;
            lk->GetStride(&stride);
            lk->GetDataPointer(&sz, &p);
            for (int y = 0; y < kWH && p; ++y) memcpy(p + (size_t)y * stride, g_wBg + (size_t)y * kWW, (size_t)kWW * 4);
            lk->Release();
        }
    }
    // GoWR (owner 2026-11-17: Ragnarok blue): `red` (2018 RGB(209,43,43), the balls) -> RGB(52,116,196); `accent` (2018
    // RGB(230,77,71), the section labels) -> RGB(84,146,222) - the same relation to the panel's accent RGB(30,88,160)
    const D2D1_COLOR_F white{1.f, 1.f, 1.f, 1.f}, body{0.92f, 0.92f, 0.94f, 1.f}, dim{0.68f, 0.68f, 0.71f, 1.f},
                       red{52.f / 255.f, 116.f / 255.f, 196.f / 255.f, 1.f}, accent{84.f / 255.f, 146.f / 255.f, 222.f / 255.f, 1.f};
    g_wRt->BeginDraw();
    ID2D1SolidColorBrush* br = nullptr;
    g_wRt->CreateSolidColorBrush(white, &br);
    if (br) {
        // the window's thin edge
        br->SetOpacity(0.22f);
        g_wRt->DrawRoundedRectangle({{1.5f, 1.5f, kWW - 1.5f, kWH - 1.5f}, 43.f, 43.f}, br, 3.f);
        // the title, a line under it ending in a red dot
        static const wchar_t* titles[kWelPages] = {L"WELCOME",      L"KO-FI SUPPORTER", L"PERFORMANCE",
                                                   L"FIRST PERSON", L"ATREUS' BOW",     L"VR CONTROLS"};
        if (page < 0 || page > kPsPage) page = 0;
        WText(page == kPsPage ? L"PLAYSTATION BUTTONS" : titles[page], 52.f, 58.f, DWRITE_FONT_WEIGHT_BOLD, white, 4.f);
        // (owner: "the old line with the ball was better, but put the red ball on the left too")
        br->SetOpacity(0.85f);
        g_wRt->DrawLine({104.f, 150.f}, {kWW - 104.f, 150.f}, br, 4.f);
        br->SetColor(red);
        br->SetOpacity(1.f);
        g_wRt->FillEllipse({{90.f, 150.f}, 8.f, 8.f}, br);
        g_wRt->FillEllipse({{kWW - 90.f, 150.f}, 8.f, 8.f}, br);
        // the page
        float y = 200.f;
        // a section: its label (blue Bold 26 px caps) and its line(s) (Regular 32 px) - FIRST PERSON's / VR CONTROLS' layout
        auto section = [&](const wchar_t* label, const wchar_t* text, float gap) {
            y += WText(label, y, 26.f, DWRITE_FONT_WEIGHT_BOLD, accent, 2.f);
            y += 4.f;
            y += WText(text, y, 32.f, DWRITE_FONT_WEIGHT_NORMAL, body);
            y += gap;
        };
        if (page == 0) {
            y += 85.f;  // (centred between the line and the bubble)
            y += WText(L"You're about to experience\nmy God of War Ragnar\x00F6k VR mod.\nHope you have fun! \U0001F60E", y, 42.f,
                       DWRITE_FONT_WEIGHT_SEMI_BOLD, body);
            y += 40.f;
            WText(L"Note: the mod is still a work in progress.", y, 32.f, DWRITE_FONT_WEIGHT_NORMAL, dim);
        } else if (page == 1) {
            // GoW 2018 D-337 (owner 2026-11-24: a second supporter under ZarDomain, with a snowflake; playbook revision 40):
            // the names 84 -> 64 px and the gaps smaller so both fit above the bubble (preview)
            y += 20.f;
            y += WText(L"A special shoutout to the person who contributed\nto help me make more great VR mods.\n"
                       L"Thank you very much! \U0001F64F", y, 38.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, body);
            y += 30.f;
            y += WText(L"ZarDomain \U0001F4AA", y, 64.f, DWRITE_FONT_WEIGHT_BOLD, white);
            WText(L"YouGotColdYogurt \x2744\xFE0F", y, 64.f, DWRITE_FONT_WEIGHT_BOLD, white);
        } else if (page == 2) {
            // GoWR owner 2026-12-09 ("make a new welcome message where it says to keep settings at low preset cuz thats where
            // it lags the less, also say that if shaders start to compile let them compile, sometimes randomly i think after
            // driver updates they have to recompile")
            // (owner 2026-12-09, after the preview: "the message about driver updates needs to better explain that random part")
            // (owner 2026-12-09 22:40: "add to performance: that you can change dlss but i dont recommend changing the low
            // preset" - in GRAPHICS PRESET; the sections moved up to stay centred)
            y += 4.f;  // (centred between the line and the bubble - preview)
            section(L"GRAPHICS PRESET",
                    L"Keep the game's graphics preset on Low -\nthat is where VR lags the least.\n"
                    L"You can change DLSS, but I don't recommend\nchanging the Low preset.", 34.f);
            section(L"SHADER COMPILATION",
                    L"If the game starts compiling shaders, let it finish.\nIt may need to compile them again now and then,\nfor example after a graphics driver update.",
                    0.f);
        } else if (page == 3) {
            // D-328 (GoW 2018 owner 2026-11-15: a third window, not the last - first person: the axe, the Blades, throwing)
            // (owner 2018: "like VR CONTROLS, design-wise and Meta Quest-wise": red section labels, each control named per
            // controller; D-328d: less text - one short line per section, the VR CONTROLS sizes 26 / 32 px)
            y -= 8.f;  // (preview: the room above the bubble as on VR CONTROLS)
            section(L"EQUIPPING AXE", L"Reach over your right shoulder and squeeze the grip", 16.f);
            section(L"EQUIPPING BLADES", L"Reach over your left shoulder and squeeze the grip", 16.f);
            // (owner 2026-12-09: "remove the L2 and headsets line, just say left trigger")
            section(L"THROWING AXE / BLADES", L"Hold the left trigger, then throw", 16.f);
            section(L"FIST COMBAT", L"PS VR2 / Index: rest your fingers on the grips\nMeta Quest: press Y", 16.f);
        } else if (page == 4) {
            // GoWR owner 2026-12-09 ("make new welcome message for bow how it works you know the holding R2 for different
            // charge attack, how you draw an arrow and such"): Atreus' bow with its defaults (input/archery.h, GUIDE: bow_hand
            // 1 - the bow in the right hand -, archery_runic_button 1 - the bow hand's trigger -, the game's aim from
            // archery_aim_at of a full draw, the charge while the draw is held, fp/archeryprompts.h's in-game lines)
            // (owner 2026-12-09 22:40: the rest of DRAWING AN ARROW and the SHOOTING section removed; three sections,
            // centred between the line and the bubble - preview)
            y += 54.f;
            section(L"EQUIPPING THE BOW", L"Reach over your right shoulder and squeeze the grip", 30.f);
            section(L"DRAWING AN ARROW", L"Hold the left trigger over your left shoulder", 30.f);
            section(L"RUNIC ATTACK", L"Hold the right trigger while you draw", 16.f);  // (owner 2026-12-09: no "(R2)")
        } else if (page == kPsPage) {
            // GoWR owner 2026-12-09 ("when you press the playstation button in vr panel, it will create a welcome message
            // that will tell you something like this: that touchpad is holding the 4 buttons; When PSVR2 toolkit is installed,
            // this mod supports haptics and adaptive triggers"). The touchpad: input/vrmap_gowr's four-button chord (D-162 /
            // D-237) - held = the touchpad (View); the PSVR2 Toolkit: input/triggerrules.h / psvr2tk (the adaptive triggers over
            // its IPC, the Sense controllers' haptics). (owner 2026-12-09, after the first build: "remove the Options part")
            // (owner 2026-12-10: "write that haptics require v1.0.0" - the haptics need the toolkit's v1.0.0 C API
            // (input/hapticsfwd Psvr2PcmReady), older toolkits give the adaptive triggers only, and without the haptics the
            // game's ordinary rumble plays; one line longer, so the sections start higher - preview)
            y += 38.f;  // (two sections: centred between the line and the bubble - preview)
            section(L"TOUCHPAD", L"Hold all four face buttons together\n\x2715 \x25CB \x25B3 \x25A1", 40.f);
            section(L"HAPTICS AND ADAPTIVE TRIGGERS",
                    L"Adaptive triggers need PSVR2 Toolkit.\nHaptics need PSVR2 Toolkit v1.0.0 or newer -\n"
                    L"without it you feel normal rumble.", 0.f);
        } else {
            y += WText(L"In the game's Options menu you'll find the VR panel,\nwhere you can tinker with lots of settings\n"
                       L"(first person, motion controls and more).", y, 33.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, body);
            y += 30.f;
            y += WText(L"FIRST PERSON SHORTCUT", y, 26.f, DWRITE_FONT_WEIGHT_BOLD, accent, 2.f);
            y += 4.f;
            y += WText(L"Press B (Quest / Index) or \x25CB (PS VR2) next to your head", y, 32.f, DWRITE_FONT_WEIGHT_NORMAL, body);
            y += 22.f;
            y += WText(L"OPTIONS SHORTCUT", y, 26.f, DWRITE_FONT_WEIGHT_BOLD, accent, 2.f);
            y += 4.f;
            WText(L"Press all four face buttons together\nA B X Y (Quest / Index) or \x2715 \x25CB \x25B3 \x25A1 (PS VR2)", y,
                  32.f, DWRITE_FONT_WEIGHT_NORMAL, body);
        }
        // the bubble: transparent fill, white stroke (hovered: a light fill)
        const float bw = 420.f, bh = 92.f, bx = (kWW - bw) * 0.5f, by = kWH - 178.f;
        g_wBtn = {(LONG)bx, (LONG)by, (LONG)(bx + bw), (LONG)(by + bh)};
        const D2D1_ROUNDED_RECT pill{{bx, by, bx + bw, by + bh}, bh * 0.5f, bh * 0.5f};
        br->SetColor(white);
        if (hover) {
            br->SetOpacity(0.16f);
            g_wRt->FillRoundedRectangle(pill, br);
        }
        br->SetOpacity(1.f);
        g_wRt->DrawRoundedRectangle(pill, br, hover ? 5.f : 4.f);
        WText(page == kPsPage ? L"OK" : page == kWelPages - 1 ? L"START" : L"CONTINUE", by + (bh - 46.f) * 0.5f - 2.f, 36.f,
              DWRITE_FONT_WEIGHT_BOLD, white, 4.f, bw);
        // which window (the dots centred under the bubble; one per window of the set shown - none for a window of its own)
        const int first = firstPage < 0 || firstPage >= kWelPages ? 0 : firstPage, shown = page == kPsPage ? 0 : kWelPages - first;
        for (int i = 0; i < shown; ++i) {
            br->SetOpacity(first + i == page ? 1.f : 0.3f);
            g_wRt->FillEllipse({{kWW * 0.5f + ((float)i - 0.5f * (float)(shown - 1)) * 30.f, kWH - 50.f}, 7.f, 7.f}, br);
        }
        br->Release();
    }
    const HRESULT hr = g_wRt->EndDraw();
    if (FAILED(hr)) Log("welcome: drawing failed 0x%08lx (D-318)", (unsigned long)hr);
    WICRect r{0, 0, kWW, kWH};
    IWICBitmapLock* lk = nullptr;
    if (SUCCEEDED(g_wBmp->Lock(&r, WICBitmapLockRead, &lk))) {
        UINT stride = 0, sz = 0;
        BYTE* p = nullptr;
        lk->GetStride(&stride);
        lk->GetDataPointer(&sz, &p);
        for (int y = 0; y < kWH && p; ++y) memcpy(g_wOut + (size_t)y * kWW, p + (size_t)y * stride, (size_t)kWW * 4);
        lk->Release();
    }
}

// ---- the notice card (2026-12-01): its own small bitmap / target, the welcome windows' pattern, font and blue
uint32_t g_nOut[kNW * kNH];
void NoticeDraw(const wchar_t* title, const wchar_t* line, bool on) {
    if (!MakeD2D()) return;
    static IWICBitmap* bmp = nullptr;
    static ID2D1RenderTarget* rt = nullptr;
    if (!rt) {
        const D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(g_wic->CreateBitmap(kNW, kNH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)) ||
            FAILED(g_d2d->CreateWicBitmapRenderTarget(bmp, rp, &rt))) {
            Log("notice: no render target");
            return;
        }
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    {   // the pattern, rounded corners, premultiplied
        WICRect r{0, 0, kNW, kNH};
        IWICBitmapLock* lk = nullptr;
        if (SUCCEEDED(bmp->Lock(&r, WICBitmapLockWrite, &lk))) {
            UINT stride = 0, sz = 0;
            BYTE* p = nullptr;
            lk->GetStride(&stride);
            lk->GetDataPointer(&sz, &p);
            const float rad = 36.f;
            for (int y = 0; y < kNH && p; ++y)
                for (int x = 0; x < kNW; ++x) {
                    const float qx = fmaxf(fabsf(x + 0.5f - kNW * 0.5f) - (kNW * 0.5f - rad), 0.f);
                    const float qy = fmaxf(fabsf(y + 0.5f - kNH * 0.5f) - (kNH * 0.5f - rad), 0.f);
                    const float a = fminf(fmaxf(rad + 0.5f - sqrtf(qx * qx + qy * qy), 0.f), 1.f);
                    const uint32_t c = PatternPixel(x, y);
                    const uint32_t cr = (uint32_t)lrintf(((c >> 16) & 255) * a), cg = (uint32_t)lrintf(((c >> 8) & 255) * a),
                                   cb = (uint32_t)lrintf((c & 255) * a);
                    ((uint32_t*)(p + (size_t)y * stride))[x] = (uint32_t)lrintf(a * 255.f) << 24 | cr << 16 | cg << 8 | cb;
                }
            lk->Release();
        }
    }
    const D2D1_COLOR_F white{1.f, 1.f, 1.f, 1.f}, body{0.92f, 0.92f, 0.94f, 1.f},
                       blue{52.f / 255.f, 116.f / 255.f, 196.f / 255.f, 1.f}, grey{0.45f, 0.45f, 0.48f, 1.f};
    auto text = [&](const wchar_t* s, float y, float size, DWRITE_FONT_WEIGHT w, D2D1_COLOR_F col, ID2D1SolidColorBrush* br) {
        IDWriteTextFormat* f = WFmt(size, w);
        if (!f || !s || !s[0]) { if (f) f->Release(); return; }
        IDWriteTextLayout* l = nullptr;
        const float width = kNW - 140.f;
        if (SUCCEEDED(g_dw->CreateTextLayout(s, (UINT32)wcslen(s), f, width, 200.f, &l))) {
            br->SetColor(col);
            br->SetOpacity(1.f);
            rt->DrawTextLayout({(kNW - width) * 0.5f, y}, l, br);
            l->Release();
        }
        f->Release();
    };
    rt->BeginDraw();
    ID2D1SolidColorBrush* br = nullptr;
    rt->CreateSolidColorBrush(white, &br);
    if (br) {
        br->SetOpacity(0.22f);
        rt->DrawRoundedRectangle({{1.5f, 1.5f, kNW - 1.5f, kNH - 1.5f}, 35.f, 35.f}, br, 3.f);
        br->SetColor(on ? blue : grey);
        br->SetOpacity(1.f);
        rt->FillEllipse({{60.f, kNH * 0.5f}, 14.f, 14.f}, br);
        rt->FillEllipse({{kNW - 60.f, kNH * 0.5f}, 14.f, 14.f}, br);
        text(title, 38.f, 52.f, DWRITE_FONT_WEIGHT_BOLD, white, br);
        text(line, 114.f, 30.f, DWRITE_FONT_WEIGHT_NORMAL, body, br);
        br->Release();
    }
    const HRESULT hr = rt->EndDraw();
    if (FAILED(hr)) Log("notice: drawing failed 0x%08lx", (unsigned long)hr);
    WICRect r{0, 0, kNW, kNH};
    IWICBitmapLock* lk = nullptr;
    if (SUCCEEDED(bmp->Lock(&r, WICBitmapLockRead, &lk))) {
        UINT stride = 0, sz = 0;
        BYTE* p = nullptr;
        lk->GetStride(&stride);
        lk->GetDataPointer(&sz, &p);
        for (int y = 0; y < kNH && p; ++y) memcpy(g_nOut + (size_t)y * kNW, p + (size_t)y * stride, (size_t)kNW * 4);
        lk->Release();
    }
}

}  // namespace gowvr::vr::welcome
