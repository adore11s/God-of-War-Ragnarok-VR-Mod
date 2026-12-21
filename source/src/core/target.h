#pragma once
#include <cstdint>

namespace gowvr {

// The running GoWR.exe's PE header, for the log and the crash report. The mod does not tie itself to any one release of
// the game: every address it uses is found by its byte signature (core/addr.h).
struct TargetInfo {
    uintptr_t base = 0;
    uint32_t timeDateStamp = 0, sizeOfImage = 0, entryRva = 0;
};

TargetInfo InspectTarget();

}  // namespace gowvr
