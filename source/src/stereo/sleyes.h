#pragma once

namespace gowvr::stereo {

// Per-eye DLSS through Streamline (see sleyes.cpp). Installed at load (IAT of GoWR.exe on sl.interposer.dll).
bool SlEyesInstall();
void SlEyesCensus(int n);   // log the next n calls of each wrapped Streamline entry
void SlEyesPerEye(bool on);
// the game's DLSS runs (a Streamline DLSS evaluate in the last 2 s): the DLSS-only stereo fixes follow it live (D-242)
bool SlEyesDlssActive();  // `dlsseyes on|off`: eye 1 on its own Streamline viewport (own DLSS history)

}  // namespace gowvr::stereo
