// SPDX-License-Identifier: GPL-3.0-or-later
// After loading: gives back what only loading needed. Files, decoded images and parsed models leave free lists,
// garbage and code pages behind that would otherwise stay for the whole game.
#include <malloc.h>
#include <unistd.h>

#include <thread>

#include "runtime.h"

namespace rt {

constexpr double kQuietMs = 2500;  // no loading for that long
constexpr double kWindowMs = 300;  // the window soon: it takes some ms, which are not noticed among slow frames

static double gLoaded = 0;   // when something was loaded last; 0: nothing since the last time
static bool gSpare = false;  // the window may have a buffer too many

void settleLater() {
  gLoaded = monoMs();
  gSpare = true;
}

void settleReset() { gLoaded = 0; }

void settle(double now) {
  if (gSpare && now - gLoaded > kWindowMs) {
    gSpare = false;
    if (gDiag.settle & 8) presentSpareBuffers();
  }
  if (gLoaded == 0 || now - gLoaded < kQuietMs) return;
  gLoaded = 0;
  if (gDebugLog) LOGI("settling");
  if (gDiag.settle & 1) gRt->iso->MemoryPressureNotification(v8::MemoryPressureLevel::kModerate);  // no pause
  if (gDiag.settle & 2) callHost("collectGarbage", "()V");
  int what = gDiag.settle;
  std::thread([what] {
    sleep(1);  // after the collections
    if (what & 4) mallopt(-101 /* M_PURGE, API 28; ignored before */, 0);
  }).detach();
}

}  // namespace rt
