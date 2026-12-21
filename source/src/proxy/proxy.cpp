// Fills the export-stub pointers from the real System32 xinput1_4.dll (GoWR: the mod is an xinput1_4.dll proxy).
#include <windows.h>
#include "../core/log.h"

#define REAL(name) extern "C" void* g_real_##name = nullptr;
REAL(XInputGetState) REAL(XInputSetState) REAL(XInputGetCapabilities) REAL(XInputEnable)
REAL(XInputGetBatteryInformation) REAL(XInputGetKeystroke) REAL(XInputGetAudioDeviceIds)
REAL(ord100) REAL(ord101) REAL(ord102) REAL(ord103) REAL(ord104) REAL(ord108) REAL(ord109)
#undef REAL

namespace proxy {

bool LoadReal() {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n > MAX_PATH - 16) return false;
    wcscat_s(path, L"\\xinput1_4.dll");
    HMODULE real = LoadLibraryW(path);
    if (!real) return false;
    int missing = 0;
#define RESOLVE(name)                                                     \
    g_real_##name = (void*)GetProcAddress(real, #name);                   \
    if (!g_real_##name) { ++missing; gowvr::Log("proxy: missing export %s", #name); }
#define RESOLVE_ORD(ord)                                                  \
    g_real_ord##ord = (void*)GetProcAddress(real, MAKEINTRESOURCEA(ord)); \
    if (!g_real_ord##ord) { ++missing; gowvr::Log("proxy: missing ordinal %d", ord); }
    RESOLVE(XInputGetState) RESOLVE(XInputSetState) RESOLVE(XInputGetCapabilities) RESOLVE(XInputEnable)
    RESOLVE(XInputGetBatteryInformation) RESOLVE(XInputGetKeystroke) RESOLVE(XInputGetAudioDeviceIds)
    RESOLVE_ORD(100) RESOLVE_ORD(101) RESOLVE_ORD(102) RESOLVE_ORD(103) RESOLVE_ORD(104) RESOLVE_ORD(108)
    RESOLVE_ORD(109)
#undef RESOLVE
#undef RESOLVE_ORD
    gowvr::Log("proxy: real xinput1_4.dll=%ls missing_exports=%d", path, missing);
    // the game itself uses ordinals 2 and 3 only
    return g_real_XInputGetState && g_real_XInputSetState;
}

}  // namespace proxy
