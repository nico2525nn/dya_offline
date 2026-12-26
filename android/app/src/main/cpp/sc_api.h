// SPDX-License-Identifier: GPL-3.0-or-later
// Android's SurfaceControl functions (API 29 and later), looked up when first asked for: the app also runs without.
#pragma once
#include <android/hardware_buffer.h>
#include <android/rect.h>

#include "sc.h"

namespace rt {

struct SC;      // ASurfaceControl
struct STx;     // ASurfaceTransaction
struct SStats;  // ASurfaceTransactionStats
typedef void (*OnComplete)(void* ctx, SStats* stats);

struct ScApi {
  SC* (*createFromWindow)(ANativeWindow*, const char*);
  SC* (*create)(SC*, const char*);
  void (*release)(SC*);
  STx* (*txCreate)();
  void (*txDelete)(STx*);
  void (*txApply)(STx*);
  void (*setOnComplete)(STx*, void*, OnComplete);
  void (*reparent)(STx*, SC*, SC*);
  void (*setVisibility)(STx*, SC*, int8_t);
  void (*setZOrder)(STx*, SC*, int32_t);
  void (*setBuffer)(STx*, SC*, AHardwareBuffer*, int);
  void (*setGeometry)(STx*, SC*, const ARect&, const ARect&, int32_t);
  void (*setBufferTransparency)(STx*, SC*, int8_t);
  void (*getControls)(SStats*, SC***, size_t*);
  void (*releaseControls)(SC**);
  int (*prevReleaseFence)(SStats*, SC*);
  int (*presentFence)(SStats*);
  int64_t (*latchTime)(SStats*);
  void (*setFrameTimeline)(STx*, int64_t);    // API 33
  void (*setScale)(STx*, SC*, float, float);  // API 31
};

extern ScApi F;  // filled in by scSupported()

// sc_front.cc, for sc.cc: the cursor's surface goes with the tree it is in
void scFrontGone(STx* t);
bool scFrontMoves();           // it has transactions of its own under way: frames are not to keep these waiting
void scFrontGpuFence(int fd);  // one that is the GPU's
SC* scParent();                // sc.cc: the surface all others are in, nullptr: none

}  // namespace rt
