// SPDX-License-Identifier: GPL-3.0-or-later
// Measurement (gDiag.frameLog, debuggable builds): when each frame started, when it was handed to the
// system and when the display showed it. With the touch samples (NativeRuntime.touchLog) and what
// the page drew, tools/lab/latency.py computes how far the picture lags behind the finger.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <deque>
#include <mutex>

#include "runtime.h"

namespace rt {

struct FrameRec { int id; double vsync, start, submit = 0, present = 0; EGLuint64KHR eglFrame = 0; bool hasEgl = false; };
static std::mutex gMu;
static std::deque<FrameRec> gFrames;   // the newest last
static int gNextId = 1;

static FrameRec* find(int id) {
  for (auto it = gFrames.rbegin(); it != gFrames.rend(); ++it) if (it->id == id) return &*it;
  return nullptr;
}

void flogBegin(double vsync, double start) {
  if (!gDiag.frameLog) return;
  std::lock_guard<std::mutex> lk(gMu);
  FrameRec r{gNextId++, vsync, start};
  gFrames.push_back(r);
  if (gFrames.size() > 4000) gFrames.pop_front();
}

int flogSubmit() {
  if (!gDiag.frameLog) return 0;
  std::lock_guard<std::mutex> lk(gMu);
  if (gFrames.empty()) return 0;
  gFrames.back().submit = monoMs();
  return gFrames.back().id;
}

void flogPresentFence(int id, int fd) {
  if (fd < 0) return;
  pollfd p{fd, POLLIN, 0};
  sync_fence_info fences[4] = {};
  sync_file_info info = {};
  info.num_fences = 4;
  info.sync_fence_info = (uint64_t)(uintptr_t)fences;
  double ms = 0;
  if (poll(&p, 1, 100) > 0 && ioctl(fd, SYNC_IOC_FILE_INFO, &info) == 0)
    for (uint32_t i = 0; i < info.num_fences && i < 4; i++) ms = std::max(ms, fences[i].timestamp_ns / 1e6);
  close(fd);
  std::lock_guard<std::mutex> lk(gMu);
  if (FrameRec* r = find(id)) r->present = ms;
}

// Swapping path: EGL_ANDROID_get_frame_timestamps, collected a few frames later.
static PFNEGLGETNEXTFRAMEIDANDROIDPROC pNextId = nullptr;
static PFNEGLGETFRAMETIMESTAMPSANDROIDPROC pTimestamps = nullptr;
void flogSwap(EGLDisplay dpy, EGLSurface surface, int id) {
  if (!id) return;
  static EGLSurface enabled = EGL_NO_SURFACE;
  if (!pNextId) {
    pNextId = (PFNEGLGETNEXTFRAMEIDANDROIDPROC)eglGetProcAddress("eglGetNextFrameIdANDROID");
    pTimestamps = (PFNEGLGETFRAMETIMESTAMPSANDROIDPROC)eglGetProcAddress("eglGetFrameTimestampsANDROID");
    if (!pNextId || !pTimestamps) { LOGW("no EGL frame timestamps"); return; }
  }
  if (!pTimestamps) return;
  if (enabled != surface) { eglSurfaceAttrib(dpy, surface, EGL_TIMESTAMPS_ANDROID, EGL_TRUE); enabled = surface; }
  std::lock_guard<std::mutex> lk(gMu);
  if (FrameRec* r = find(id)) r->hasEgl = pNextId(dpy, surface, &r->eglFrame);
  int back = 0;
  for (auto it = gFrames.rbegin(); it != gFrames.rend() && back < 30; ++it, ++back) {
    if (!it->hasEgl || it->present > 0) continue;
    EGLint what = EGL_DISPLAY_PRESENT_TIME_ANDROID;
    EGLnsecsANDROID ns = 0;
    if (pTimestamps(dpy, surface, it->eglFrame, 1, &what, &ns) && ns > 0) it->present = ns / 1e6;
  }
}

// frames() -> [vsync, start, submit, present (0: not known), ...] in CLOCK_MONOTONIC ms, and forgets them
void H_frames(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::deque<FrameRec> f;
  { std::lock_guard<std::mutex> lk(gMu); f.swap(gFrames); }
  auto out = v8::Array::New(iso, (int)f.size() * 4);
  uint32_t i = 0;
  for (auto& r : f) for (double v : {r.vsync, r.start, r.submit, r.present}) out->Set(ctx, i++, v8::Number::New(iso, v)).Check();
  a.GetReturnValue().Set(out);
}

}  // namespace rt
