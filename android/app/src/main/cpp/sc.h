// SPDX-License-Identifier: GPL-3.0-or-later
// Presentation through SurfaceControl (API 29+): each layer is a child surface with the canvas' buffer; SurfaceFlinger
// or the display composes them, no composite pass, no swap (sc.cc). The cursor's surface: sc_front.cc.
#pragma once
#include "rt.h"

namespace rt {

struct ScLayer {
  CompRef ref;
  void* ahb;
  int bw, bh;
  float x, y, w, h;
  bool opaque;
  int transform;
};

bool scSupported();
bool scActive();  // a SurfaceControl tree exists for the window
// Creates (or with nullptr tears down) the tree. stretched: win shows its buffers so much larger, which must not
// happen to the layers.
bool scSetWindow(ANativeWindow* win, int stretched = 1);
bool scCanScale();
// Shows the layers (refs are taken over); returns refs that can be released now (already shown).
// then: gets a fence of the frame's GL work of its own (-1: it is done), on the thread that hands the frame over.
std::vector<CompRef> scPresent(const std::vector<ScLayer>& layers, std::function<void(int fence)> then = nullptr);
// The cursor's layer above all others (cursor.cc), at: window px.
bool scFrontPlace(void* ahb, const ARect& at, int bw, int bh, int transform);
// It once more, with this buffer. logId: what cursorLogShown gets (gDiag.frameLog)
void scFrontShow(void* ahb, int logId);
void scFrontHide();
int scFrontReader();  // 1: the display reads the cursor's buffer, 2: the GPU does first, 0: not known yet
void scSetVsync(int64_t id, double time);  // the frame's vsync: id (0: none) and time (ms)

void scEarlyFlush();    // the GPU starts on what was drawn so far, which may be all of the frame
void scOutdateFence();  // something the frame shows is drawn after that

struct ScStats {
  double txns = 0, buffers = 0, ms = 0, releaseWaits = 0, fenceWaits = 0;
};

ScStats scStats(bool reset);
void scForceOldest();  // a completion that does not come: its buffers are taken back

}  // namespace rt
