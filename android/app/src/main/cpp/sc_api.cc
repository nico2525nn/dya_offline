// SPDX-License-Identifier: GPL-3.0-or-later
#include "sc_api.h"

#include <android/api-level.h>
#include <dlfcn.h>

#include <type_traits>

namespace rt {

ScApi F;

bool scSupported() {
  static int ok = -1;
  if (ok >= 0) return ok == 1;
  ok = 0;
  if (android_get_device_api_level() < 29) return false;
  void* h = dlopen("libandroid.so", RTLD_NOW);
  if (!h) return false;
  bool all = true;
  auto sym = [&](auto& dst, const char* name) {
    dst = (std::remove_reference_t<decltype(dst)>)dlsym(h, name);
    if (!dst) {
      all = false;
      LOGW("no %s", name);
    }
  };
  sym(F.createFromWindow, "ASurfaceControl_createFromWindow");
  sym(F.create, "ASurfaceControl_create");
  sym(F.release, "ASurfaceControl_release");
  sym(F.txCreate, "ASurfaceTransaction_create");
  sym(F.txDelete, "ASurfaceTransaction_delete");
  sym(F.txApply, "ASurfaceTransaction_apply");
  sym(F.setOnComplete, "ASurfaceTransaction_setOnComplete");
  sym(F.reparent, "ASurfaceTransaction_reparent");
  sym(F.setVisibility, "ASurfaceTransaction_setVisibility");
  sym(F.setZOrder, "ASurfaceTransaction_setZOrder");
  sym(F.setBuffer, "ASurfaceTransaction_setBuffer");
  sym(F.setGeometry, "ASurfaceTransaction_setGeometry");
  sym(F.setBufferTransparency, "ASurfaceTransaction_setBufferTransparency");
  sym(F.getControls, "ASurfaceTransactionStats_getASurfaceControls");
  sym(F.releaseControls, "ASurfaceTransactionStats_releaseASurfaceControls");
  sym(F.latchTime, "ASurfaceTransactionStats_getLatchTime");
  sym(F.presentFence, "ASurfaceTransactionStats_getPresentFenceFd");
  sym(F.prevReleaseFence, "ASurfaceTransactionStats_getPreviousReleaseFenceFd");
  F.setFrameTimeline = (void (*)(STx*, int64_t))dlsym(h, "ASurfaceTransaction_setFrameTimeline");  // optional
  F.setScale = (void (*)(STx*, SC*, float, float))dlsym(h, "ASurfaceTransaction_setScale");        // optional
  ok = all ? 1 : 0;
  LOGI("SurfaceControl presentation: %s", ok ? "available" : "unavailable");
  return ok == 1;
}

}  // namespace rt
