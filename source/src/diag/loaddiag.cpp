// Start-up loader log: every message box GoWR.exe shows (e.g. its own "The libScePad runtime is missing" at start,
// which comes from the game's PlayStation PC SDK layer and appears with and without the mod), plus its DLL loads / version reads naming libScePad, with the result and
// GetLastError. Logging only: every call goes to the original function unchanged - except the game's two libScePad
// dialogs (GoWR owner 2026-10-22: "it constantly shows me errors that I need to install libScePad - can you make it stop
// erroring every time I boot up?"): STATIC (sm::JediPad vfunc_1 0x140604130 / the PS PC SDK loader wrappers 0x1406946xx,
// which return 0x8a80010d while the library is not loaded) both are OK-only and the game goes on the same way after OK
// (Xbox pad, XInput); they are answered OK unseen and logged. gowrvr.ini hide_pad_errors 0 = shown as before.
// The cause (GoWR owner 2026-10-22: "the playstation buttons still don't work"): the game's PlayStation PC SDK runtime
// is not installed on that PC; without it the game never loads libScePad, so no PlayStation pad (and the mod's pad_mode 1 PlayStation pad) reaches it. The log says so
#include <windows.h>
#include <atomic>
#include <cstring>
#include <cwchar>
#include "loaddiag.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace gowvr::diag {
namespace {

std::atomic<int> g_lines{0};
constexpr int kMaxLines = 200;

bool Note() { return g_lines.fetch_add(1) < kMaxLines; }
bool PadA(const char* s) { return s && (strstr(s, "ScePad") || strstr(s, "scepad") || strstr(s, "SCEPAD")); }
bool PadW(const wchar_t* s) { return s && (wcsstr(s, L"ScePad") || wcsstr(s, L"scepad") || wcsstr(s, L"SCEPAD")); }

using PFN_LLA = HMODULE(WINAPI*)(LPCSTR);
using PFN_LLW = HMODULE(WINAPI*)(LPCWSTR);
using PFN_LLEA = HMODULE(WINAPI*)(LPCSTR, HANDLE, DWORD);
using PFN_LLEW = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
using PFN_GFVISA = DWORD(WINAPI*)(LPCSTR, LPDWORD);
using PFN_GFVIA = BOOL(WINAPI*)(LPCSTR, DWORD, DWORD, LPVOID);
using PFN_GFVIW = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
using PFN_VQVA = BOOL(WINAPI*)(LPCVOID, LPCSTR, LPVOID*, PUINT);
using PFN_MBA = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
using PFN_MBW = int(WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT);
using PFN_GFAW = DWORD(WINAPI*)(LPCWSTR);
using PFN_GFAEW = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using PFN_CFW = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using PFN_GMHW = HMODULE(WINAPI*)(LPCWSTR);
using PFN_GMHA = HMODULE(WINAPI*)(LPCSTR);
using PFN_GPA = FARPROC(WINAPI*)(HMODULE, LPCSTR);

PFN_LLA o_LLA = nullptr;
PFN_LLW o_LLW = nullptr;
PFN_LLEA o_LLEA = nullptr;
PFN_LLEW o_LLEW = nullptr;
PFN_GFVISA o_GFVISA = nullptr;
PFN_GFVIA o_GFVIA = nullptr;
PFN_GFVIW o_GFVIW = nullptr;
PFN_VQVA o_VQVA = nullptr;
PFN_MBA o_MBA = nullptr;
PFN_MBW o_MBW = nullptr;
PFN_GFAW o_GFAW = nullptr;
PFN_GFAEW o_GFAEW = nullptr;
PFN_CFW o_CFW = nullptr;
PFN_GMHW o_GMHW = nullptr;
PFN_GMHA o_GMHA = nullptr;
PFN_GPA o_GPA = nullptr;
std::atomic<bool> g_versionNext{false};  // a version read of libScePad is in progress (VerQueryValueA follows)

HMODULE WINAPI hk_LLA(LPCSTR n) {
    HMODULE r = o_LLA(n);
    const DWORD e = GetLastError();
    if (PadA(n) && Note()) Log("loaddiag: LoadLibraryA(\"%s\") = %p (error %lu)", n, (void*)r, r ? 0ul : e);
    SetLastError(e);
    return r;
}
HMODULE WINAPI hk_LLW(LPCWSTR n) {
    HMODULE r = o_LLW(n);
    const DWORD e = GetLastError();
    if (PadW(n) && Note()) Log("loaddiag: LoadLibraryW(\"%ls\") = %p (error %lu)", n, (void*)r, r ? 0ul : e);
    SetLastError(e);
    return r;
}
HMODULE WINAPI hk_LLEA(LPCSTR n, HANDLE f, DWORD fl) {
    HMODULE r = o_LLEA(n, f, fl);
    const DWORD e = GetLastError();
    if (PadA(n) && Note()) Log("loaddiag: LoadLibraryExA(\"%s\", flags 0x%lx) = %p (error %lu)", n, fl, (void*)r, r ? 0ul : e);
    SetLastError(e);
    return r;
}
HMODULE WINAPI hk_LLEW(LPCWSTR n, HANDLE f, DWORD fl) {
    HMODULE r = o_LLEW(n, f, fl);
    const DWORD e = GetLastError();
    if (PadW(n) && Note()) Log("loaddiag: LoadLibraryExW(\"%ls\", flags 0x%lx) = %p (error %lu)", n, fl, (void*)r, r ? 0ul : e);
    SetLastError(e);
    return r;
}
DWORD WINAPI hk_GFVISA(LPCSTR n, LPDWORD h) {
    DWORD r = o_GFVISA(n, h);
    const DWORD e = GetLastError();
    if (PadA(n)) {
        g_versionNext = true;
        if (Note()) Log("loaddiag: GetFileVersionInfoSizeA(\"%s\") = %lu (error %lu)", n, r, r ? 0ul : e);
    }
    SetLastError(e);
    return r;
}
BOOL WINAPI hk_GFVIA(LPCSTR n, DWORD h, DWORD len, LPVOID d) {
    BOOL r = o_GFVIA(n, h, len, d);
    const DWORD e = GetLastError();
    if (PadA(n) && Note()) Log("loaddiag: GetFileVersionInfoA(\"%s\", %lu bytes) = %d (error %lu)", n, len, r, r ? 0ul : e);
    SetLastError(e);
    return r;
}
BOOL WINAPI hk_GFVIW(LPCWSTR n, DWORD h, DWORD len, LPVOID d) {
    BOOL r = o_GFVIW(n, h, len, d);
    const DWORD e = GetLastError();
    if (PadW(n)) {
        g_versionNext = true;
        if (Note()) Log("loaddiag: GetFileVersionInfoW(\"%ls\", %lu bytes) = %d (error %lu)", n, len, r, r ? 0ul : e);
    }
    SetLastError(e);
    return r;
}
BOOL WINAPI hk_VQVA(LPCVOID b, LPCSTR sub, LPVOID* out, PUINT len) {
    BOOL r = o_VQVA(b, sub, out, len);
    const DWORD e = GetLastError();
    if (g_versionNext.load() && Note()) {
        if (r && sub && strcmp(sub, "\\") == 0 && out && *out && len && *len >= sizeof(VS_FIXEDFILEINFO)) {
            const VS_FIXEDFILEINFO* v = (const VS_FIXEDFILEINFO*)*out;
            Log("loaddiag: VerQueryValueA(\"\\\") = file version %u.%u.%u.%u product %u.%u.%u.%u",
                HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS), HIWORD(v->dwFileVersionLS),
                LOWORD(v->dwFileVersionLS), HIWORD(v->dwProductVersionMS), LOWORD(v->dwProductVersionMS),
                HIWORD(v->dwProductVersionLS), LOWORD(v->dwProductVersionLS));
        } else {
            Log("loaddiag: VerQueryValueA(\"%s\") = %d (error %lu)", sub ? sub : "(null)", r, r ? 0ul : e);
        }
    }
    SetLastError(e);
    return r;
}
bool PadDialog(const char* t) {
    return t && (strstr(t, "The libScePad runtime is missing") || strstr(t, "libScePad.dll failed"));
}
int WINAPI hk_MBA(HWND w, LPCSTR t, LPCSTR c, UINT f) {
    static const bool hide = config::GetFloat("hide_pad_errors", 1.f) > 0.5f;
    const bool skip = hide && PadDialog(t) && (f & 0xf) == MB_OK;
    if (Note())
        Log("loaddiag: MessageBoxA(\"%s\", \"%s\", 0x%x)%s", c ? c : "", t ? t : "", f,
            skip ? " - not shown, answered OK (hide_pad_errors; the PlayStation PC SDK runtime is not installed)" : "");
    static std::atomic<bool> told{false};
    if (PadDialog(t) && !told.exchange(true))
        Log("loaddiag: PlayStation buttons need the game's PlayStation PC SDK runtime - run install_pspc_sdk_runtime.bat "
            "in the game folder once (normally run by the store at the game's first start)");
    if (skip) return IDOK;
    return o_MBA(w, t, c, f);
}
int WINAPI hk_MBW(HWND w, LPCWSTR t, LPCWSTR c, UINT f) {
    if (Note()) Log("loaddiag: MessageBoxW(\"%ls\", \"%ls\", 0x%x)", c ? c : L"", t ? t : L"", f);
    return o_MBW(w, t, c, f);
}
DWORD WINAPI hk_GFAW(LPCWSTR n) {
    DWORD r = o_GFAW(n);
    const DWORD e = GetLastError();
    if (PadW(n) && Note()) Log("loaddiag: GetFileAttributesW(\"%ls\") = 0x%lx (error %lu)", n, r, r == INVALID_FILE_ATTRIBUTES ? e : 0ul);
    SetLastError(e);
    return r;
}
BOOL WINAPI hk_GFAEW(LPCWSTR n, GET_FILEEX_INFO_LEVELS l, LPVOID d) {
    BOOL r = o_GFAEW(n, l, d);
    const DWORD e = GetLastError();
    if (PadW(n) && Note()) Log("loaddiag: GetFileAttributesExW(\"%ls\") = %d (error %lu)", n, r, r ? 0ul : e);
    SetLastError(e);
    return r;
}
HANDLE WINAPI hk_CFW(LPCWSTR n, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl, HANDLE t) {
    HANDLE r = o_CFW(n, acc, share, sa, disp, fl, t);
    const DWORD e = GetLastError();
    if (PadW(n) && Note())
        Log("loaddiag: CreateFileW(\"%ls\", access 0x%lx) = %p (error %lu)", n, acc, (void*)r, r == INVALID_HANDLE_VALUE ? e : 0ul);
    SetLastError(e);
    return r;
}
HMODULE WINAPI hk_GMHW(LPCWSTR n) {
    HMODULE r = o_GMHW(n);
    const DWORD e = GetLastError();
    if (PadW(n) && Note()) Log("loaddiag: GetModuleHandleW(\"%ls\") = %p", n, (void*)r);
    SetLastError(e);
    return r;
}
HMODULE WINAPI hk_GMHA(LPCSTR n) {
    HMODULE r = o_GMHA(n);
    const DWORD e = GetLastError();
    if (PadA(n) && Note()) Log("loaddiag: GetModuleHandleA(\"%s\") = %p", n, (void*)r);
    SetLastError(e);
    return r;
}
// look-ups of the loader functions themselves (an obfuscated caller may not use the import table)
FARPROC WINAPI hk_GPA(HMODULE m, LPCSTR n) {
    FARPROC r = o_GPA(m, n);
    const DWORD e = GetLastError();
    if (n && !IS_INTRESOURCE(n) &&
        (strstr(n, "LoadLibrary") || strstr(n, "FileVersionInfo") || strstr(n, "VerQueryValue") || strstr(n, "MessageBox") ||
         strncmp(n, "scePadInit", 10) == 0) && Note()) {
        char mod[MAX_PATH] = "?";
        if (m) GetModuleFileNameA(m, mod, MAX_PATH);
        const char* b = strrchr(mod, '\\');
        Log("loaddiag: GetProcAddress(%s, \"%s\") = %p", b ? b + 1 : mod, n, (void*)r);
    }
    SetLastError(e);
    return r;
}


struct Imp { const char* dll; const char* fn; void* hook; void** orig; };

}  // namespace

void InstallLoadDiag() {
    HMODULE exe = GetModuleHandleW(nullptr);
    const Imp imps[] = {
        {"KERNEL32.dll", "LoadLibraryA", (void*)&hk_LLA, (void**)&o_LLA},
        {"KERNEL32.dll", "LoadLibraryW", (void*)&hk_LLW, (void**)&o_LLW},
        {"KERNEL32.dll", "LoadLibraryExA", (void*)&hk_LLEA, (void**)&o_LLEA},
        {"KERNEL32.dll", "LoadLibraryExW", (void*)&hk_LLEW, (void**)&o_LLEW},
        {"KERNEL32.dll", "GetFileAttributesW", (void*)&hk_GFAW, (void**)&o_GFAW},
        {"KERNEL32.dll", "GetFileAttributesExW", (void*)&hk_GFAEW, (void**)&o_GFAEW},
        {"KERNEL32.dll", "CreateFileW", (void*)&hk_CFW, (void**)&o_CFW},
        {"KERNEL32.dll", "GetModuleHandleW", (void*)&hk_GMHW, (void**)&o_GMHW},
        {"KERNEL32.dll", "GetModuleHandleA", (void*)&hk_GMHA, (void**)&o_GMHA},
        {"KERNEL32.dll", "GetProcAddress", (void*)&hk_GPA, (void**)&o_GPA},
        {"VERSION.dll", "GetFileVersionInfoSizeA", (void*)&hk_GFVISA, (void**)&o_GFVISA},
        {"VERSION.dll", "GetFileVersionInfoA", (void*)&hk_GFVIA, (void**)&o_GFVIA},
        {"VERSION.dll", "GetFileVersionInfoW", (void*)&hk_GFVIW, (void**)&o_GFVIW},
        {"VERSION.dll", "VerQueryValueA", (void*)&hk_VQVA, (void**)&o_VQVA},
        {"USER32.dll", "MessageBoxA", (void*)&hk_MBA, (void**)&o_MBA},
        {"USER32.dll", "MessageBoxW", (void*)&hk_MBW, (void**)&o_MBW},
    };
    int ok = 0;
    for (const Imp& i : imps) ok += PatchImport(exe, i.dll, i.fn, i.hook, i.orig) && *i.orig ? 1 : 0;
    Log("loaddiag: %d of %d start-up loader imports logged (libScePad loading, version reads, message boxes)", ok,
        (int)(sizeof(imps) / sizeof(imps[0])));
}

}  // namespace gowvr::diag
