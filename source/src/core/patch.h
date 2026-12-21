#pragma once
#include <windows.h>

namespace gowvr {

// Replaces module's import slot dll!func with hook. Returns false (and patches nothing) if not imported.
bool PatchImport(HMODULE module, const char* dll, const char* func, void* hook, void** original);
// GoW 2018 D-287: every import slot of a dll whose name starts with dllPrefix, by ordinal, holding another module's pointer
// (not hook, not the importing module, not skip's module) is written back to hook; the first such pointer goes to *foreign.
int ReclaimImportOrdinal(HMODULE module, const char* dllPrefix, unsigned short ordinal, void* hook, void* skipModule, void** foreign);
// Replaces vtable[index] with hook unless it already is hook. Stores the previous entry in *original once.
bool PatchVtable(void* object, int index, void* hook, void** original);

}  // namespace gowvr
