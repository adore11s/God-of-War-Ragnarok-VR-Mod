#pragma once

namespace gowvr::stereo {

// Stereo capacity for the game's render-pass frame allocator (see framealloc.cpp). Install in DllMain (before game
// init); FrameAllocWatch from the kick hook (warns when a group's peak passes 85 % of a buffer).
bool FrameAllocInstall();
void FrameAllocWatch();
// GoW 2018 D-223 for GoWR: the render-object record array sized for two eyes (see framealloc.cpp). RecordsNoteEye0: the
// double kick, between the eyes (eye 0's recording is done) - the frame's record use so far, for the log
void RecordsNoteEye0();

}  // namespace gowvr::stereo
