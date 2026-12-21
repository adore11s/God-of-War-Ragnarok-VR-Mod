// GoW 2018 D-328 (v0.3.0, ported to GoWR 2026-11-17): welcome_preview.exe - every welcome window drawn by the mod's own code (src/vr/welcome_draw.cpp, the same
// built-in Montserrat as RCDATA 3101..3103) and saved as PNGs, to check a new or changed window before the headset.
//   welcome_preview.exe [output folder]   (default: docs\visuals next to this build's source, else the current folder)
// Writes welcome_<n>_<title>.png (each window over black, as it floats in the headset; the bubble also pointed at) and
// welcome_all.png (all windows in one sheet). Nothing of the game is needed.
#include "../../src/vr/notice.h"
#include "../../src/vr/welcome_draw.h"
#include <wincodec.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace gowvr {
void Log(const char* fmt, ...) {  // the drawing code's log lines go to the console
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
}
}  // namespace gowvr

using namespace gowvr::vr::welcome;

// (+ 2026-12-09: the PLAYSTATION BUTTONS window of the panel's PlayStation button, kPsPage - a window of its own)
static const wchar_t* kNames[kPsPage + 1] = {L"welcome", L"kofi_supporter", L"performance", L"first_person", L"atreus_bow",
                                             L"vr_controls", L"playstation_buttons"};

// a premultiplied 0xAARRGGBB window over a solid background colour -> 0xFFRRGGBB
static void Over(const uint32_t* src, int w, int h, uint32_t bg, uint32_t* dst, int dstW, int ox, int oy) {
    const int br = (bg >> 16) & 255, bgc = (bg >> 8) & 255, bb = bg & 255;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t c = src[y * w + x];
            const int a = c >> 24;
            const int r = ((c >> 16) & 255) + br * (255 - a) / 255, g = ((c >> 8) & 255) + bgc * (255 - a) / 255,
                      b = (c & 255) + bb * (255 - a) / 255;
            dst[(oy + y) * dstW + ox + x] = 0xff000000u | (uint32_t)(r > 255 ? 255 : r) << 16 |
                                            (uint32_t)(g > 255 ? 255 : g) << 8 | (uint32_t)(b > 255 ? 255 : b);
        }
}

static bool SavePng(IWICImagingFactory* wic, const std::wstring& path, const uint32_t* px, int w, int h) {
    IWICStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(wic->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
              SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&fmt)) &&
         SUCCEEDED(fr->WritePixels(h, w * 4, w * h * 4, (BYTE*)px)) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    std::wstring out = argc > 1 ? argv[1] : L"";
    if (out.empty()) {
#ifdef GOWVR_VISUALS_DIR
        out = GOWVR_VISUALS_DIR;
#else
        out = L".";
#endif
    }
    CreateDirectoryW(out.c_str(), nullptr);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) { std::printf("COM failed\n"); return 1; }
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        std::printf("WIC failed\n");
        return 1;
    }
    if (!MakeD2D()) { std::printf("Direct2D / DirectWrite not available\n"); return 1; }
    const uint32_t black = 0x000000u, sheetBg = 0x101010u;
    const int gap = 40, cols = 2, rows = (kPsPage + 1 + cols - 1) / cols;
    const int sw = cols * kWW + (cols + 1) * gap, sh = rows * kWH + (rows + 1) * gap;
    std::vector<uint32_t> sheet((size_t)sw * sh, 0xff000000u | sheetBg);
    std::vector<uint32_t> one((size_t)kWW * kWH);
    int fails = 0;
    for (int p = 0; p <= kPsPage; ++p) {
        for (int hover = 0; hover < 2; ++hover) {
            WelcomeDraw(p, hover != 0);
            Over(g_wOut, kWW, kWH, black, one.data(), kWW, 0, 0);
            wchar_t name[160];
            swprintf_s(name, L"%s\\welcome_%d_%s%s.png", out.c_str(), p + 1, kNames[p], hover ? L"_pointed" : L"");
            if (SavePng(wic, name, one.data(), kWW, kWH)) std::wprintf(L"wrote %s\n", name);
            else { std::wprintf(L"FAILED %s\n", name); ++fails; }
            if (!hover)
                Over(g_wOut, kWW, kWH, sheetBg, sheet.data(), sw, gap + (p % cols) * (kWW + gap), gap + (p / cols) * (kWH + gap));
        }
    }
    // 2026-12-01: the notice card (vr/notice.cpp) - a short on / off message in front of the head - and its place there
    // (2026-12-10: sample texts, so the published source names no local tool)
    {
        struct N { const wchar_t* file; const wchar_t* title; const wchar_t* line; bool on; };
        const N ns[] = {
            {L"notice_on", L"SAMPLE NOTICE ON", L"A short line about what was switched on \x00B7 a second detail", true},
            {L"notice_off", L"SAMPLE NOTICE OFF", L"A short line about what was switched off", false}};
        std::vector<uint32_t> card((size_t)kNW * kNH);
        for (const N& n : ns) {
            NoticeDraw(n.title, n.line, n.on);
            Over(g_nOut, kNW, kNH, black, card.data(), kNW, 0, 0);
            const std::wstring name = out + L"\\" + n.file + L".png";
            if (SavePng(wic, name, card.data(), kNW, kNH)) std::wprintf(L"wrote %s\n", name.c_str());
            else { std::wprintf(L"FAILED %s\n", name.c_str()); ++fails; }
        }
        // the place: 1.4 m ahead on the level, 0.25 m below the eyes, its +Z (the shown side) toward the head
        const float head[3] = {0.3f, 1.6f, -0.2f};
        const float fwds[][3] = {{0.f, 0.f, -1.f}, {1.f, 0.f, 0.f}, {0.6f, -0.5f, 0.6f}, {0.f, 1.f, 0.f}};
        for (const auto& f : fwds) {
            const gowvr::vr::Pose p = gowvr::vr::NoticePlace(head, f, 1.4f, 0.25f);
            const float x = p.q[0], y = p.q[1], z = p.q[2], w = p.q[3];
            const float nz[3] = {2.f * (x * z + w * y), 2.f * (y * z - w * x), 1.f - 2.f * (x * x + y * y)};  // q * +Z
            const float d[3] = {head[0] - p.p[0], 0.f, head[2] - p.p[2]};
            const float dl = std::sqrt(d[0] * d[0] + d[2] * d[2]);
            const float facing = (nz[0] * d[0] + nz[2] * d[2]) / (dl > 1e-6f ? dl : 1.f);
            const bool ok = std::fabs(dl - 1.4f) < 1e-3f && std::fabs(p.p[1] - 1.35f) < 1e-4f && facing > 0.9999f &&
                            std::fabs(nz[1]) < 1e-5f;
            std::printf("notice place: forward (%.1f %.1f %.1f) -> %.2f m ahead, %.2f m high, facing the head %.4f %s\n", f[0],
                        f[1], f[2], dl, p.p[1], facing, ok ? "ok" : "FAILED");
            if (!ok) ++fails;
        }
    }
    const std::wstring all = out + L"\\welcome_all.png";
    if (SavePng(wic, all, sheet.data(), sw, sh)) std::wprintf(L"wrote %s\n", all.c_str());
    else { std::wprintf(L"FAILED %s\n", all.c_str()); ++fails; }
    wic->Release();
    CoUninitialize();
    return fails ? 1 : 0;
}
