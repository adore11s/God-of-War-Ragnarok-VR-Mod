#include "target.h"
#include <windows.h>

namespace gowvr {

TargetInfo InspectTarget() {
    TargetInfo t;
    auto base = (uint8_t*)GetModuleHandleW(nullptr);
    t.base = (uintptr_t)base;
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    t.timeDateStamp = nt->FileHeader.TimeDateStamp;
    t.sizeOfImage = nt->OptionalHeader.SizeOfImage;
    t.entryRva = nt->OptionalHeader.AddressOfEntryPoint;
    return t;
}

}  // namespace gowvr
