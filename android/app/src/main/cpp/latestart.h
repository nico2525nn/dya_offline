// SPDX-License-Identifier: GPL-3.0-or-later
// Starting frames as late as they can afford (latestart.cc).
#pragma once
#include <string>

namespace rt {

double fenceSignalMs(int fd, int timeoutMs);  // when the sync fence signalled (CLOCK_MONOTONIC), 0: not yet
void lateReset();                             // other frames, other times
void lateBegin(double vsync, double start);   // a frame starts
void lateEnd(double end, bool drew);
void lateVsync(double interval, double period);
double latePlanned();                                        // when the current frame was to start; < 0: none
void lateSubmitted(int fenceFd, double planned, int logId);  // its GPU work; takes the fd over
void lateLatched(double vsync, double latch);                // SurfaceFlinger picked it up
bool lateHurry();                // the GPU should have the 3D scene before the 2D canvases are done
double lateWait(double period);  // ms the next frame can wait after its vsync
double latePickUp();             // ms from a frame's vsync to when SurfaceFlinger takes its buffers, < 0: not known
std::string lateState();         // measurement

}  // namespace rt
