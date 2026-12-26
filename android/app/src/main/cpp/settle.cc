// SPDX-License-Identifier: GPL-3.0-or-later
// After loading: gives back what only loading needed. Files, decoded images and parsed models leave free lists,
// garbage behind that would otherwise stay for the whole game.
#include <malloc.h>
#include <unistd.h>

#include <thread>

#include "runtime.h"

namespace rt {

constexpr double kQuietMs = 2500;  // no loading for that long

static double gLoaded = 0;  // when something was loaded last; 0: nothing since the last time

void settleLater() { gLoaded = monoMs(); }

void settleReset() { gLoaded = 0; }

void settle(double now) {
  if (gLoaded == 0 || now - gLoaded < kQuietMs) return;
  gLoaded = 0;
  if (gDebugLog) LOGI("settling");
  gRt->iso->MemoryPressureNotification(v8::MemoryPressureLevel::kModerate);  // no pause
  callHost("collectGarbage", "()V");
  std::thread([] {
    sleep(1);  // after the collections
    mallopt(-101 /* M_PURGE, API 28; ignored before */, 0);
  }).detach();
}

}  // namespace rt
