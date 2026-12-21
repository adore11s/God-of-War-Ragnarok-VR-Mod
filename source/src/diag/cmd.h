#pragma once

namespace gowvr::diag {

// Starts the developer command channel thread (see cmd.cpp for the file protocol).
void StartCommandChannel();
// Any thread: VR on / off as F9 (the VR settings panel's "Off")
void RequestVr(bool on);

}  // namespace gowvr::diag
