// SPDX-License-Identifier: GPL-3.0-or-later
// Measuring (debuggable builds): switches and counters behind __host.diag() and __host.stats(), and the logs of frames,
// of the cursor and of the start.
#pragma once
#include "rt.h"

namespace rt {

// Switches for measuring and testing on a device (__host.diag() in debuggable builds; release builds keep the
// defaults). A change that is tried out does not stay here: it becomes how things are, or goes.
struct Diag {
  bool frameLog = false;   // when frames start, are submitted and are shown (framelog.cc)
  bool query = false;      // GPU time of each stage with GL_TIME_ELAPSED queries
  bool c2dVerify = false;  // 2D canvases redrawn in parts are drawn again as a whole and compared (c2dWrong)
  bool sc = true;          // SurfaceControl layers where the device can; false: composed here, as elsewhere
  bool scFail = false;     // pretend SurfaceControl cannot be made (tests the fallback)
  bool slowCores = false;  // the runtime's threads only on the slow cores (stands in for a cheap phone)
  int cursorWay = -1;      // the bat cursor: CursorWay, -1 as the device can and the player wants
};

extern Diag gDiag;

struct Stats {
  double paced = 0, empty = 0, frames = 0, composites = 0, frameMs = 0, compositeMs = 0, cpuFrame = 0, cpuJs = 0,
         cpuComposite = 0, cpuMicro = 0, renderFrames = 0, cpuRender = 0, slow8 = 0, slow12 = 0, wallMax = 0,
         canvasSize = 0, canvasSameSize = 0;
  double lagHist[200] = {0};  // frame start after the vsync, 0.5 ms bins
};

extern Stats gStats;

struct DiagStats {
  double frames = 0, jsMs = 0, compMs = 0, swapMs = 0, gpuDrawMs = 0, gpu2dMs = 0, gpuCompMs = 0, gpuFrames = 0,
         invalidated = 0, unsafe = 0, c2dDraws = 0, c2dPixels = 0, c2dWrong = 0, unchanged = 0;
};

void diagQueryBegin(int stage);  // 0: the frame's WebGL drawing, 1: a 2D canvas, 2: composition
void diagQueryEnd();
extern DiagStats gDiagStats;

// framelog.cc (gDiag.frameLog)
void flogBegin(double vsync, double start);
int flogSubmit();                                           // the frame's id for what follows (0: not logging)
void flogReady(int id, double ms);                          // the GPU was done with it
void flogPresentFence(int id, int fd);                      // takes the fd over
void flogReset();                                           // another window
void flogSwap(EGLDisplay dpy, EGLSurface surface, int id);  // before eglSwapBuffers

// cursor_log.cc (gDiag.frameLog)
constexpr int kCursorNoLog = -1, kCursorRefresh = -2;
void cursorLogDrawn(double t, float x, float y, double took);
int cursorLogMove(float x, float y);            // the id of the transaction that shows it there
void cursorLogShown(int id, int presentFence);  // takes the fence over, any thread. id also kCursorRefresh
void H_cursorLog(const v8::FunctionCallbackInfo<v8::Value>& a);

// boottrace.cc: the timeline of the start (off unless asked for)
bool bootTraceOn();
void bootMark(const char* what, const char* arg = "");

}  // namespace rt
