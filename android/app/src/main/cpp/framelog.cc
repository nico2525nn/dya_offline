// SPDX-License-Identifier: GPL-3.0-or-later
// When each frame started, when it was handed to the system and when the display showed it. While a finger
// is down finger.cc needs to know the last. With gDiag.frameLog (debuggable builds) all of it is kept for
// measuring: tools/lab/latency.py computes how far the picture lags behind the finger.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <unistd.h>

#include <deque>
#include <mutex>

#include "runtime.h"

namespace rt {

struct FrameRec {
  int id;
  double vsync, start, submit = 0, ready = 0, present = 0;
  int fence = -1;  // signals when it is on the display (SurfaceControl)
  EGLuint64KHR eglFrame = 0;
  bool hasEgl = false;
};

static std::mutex gMu;
static std::deque<FrameRec> gFrames;  // the newest last
static int gNextId = 1;
static constexpr size_t kLogged = 4000, kFollowed = 32;  // frames kept: for measuring, for finger.cc

static EGLSurface gTimed = EGL_NO_SURFACE;  // the surface that records frame times

static FrameRec* find(int id) {
  for (auto it = gFrames.rbegin(); it != gFrames.rend(); ++it)
    if (it->id == id) return &*it;
  return nullptr;
}

static void shown(FrameRec* r, double ms) {
  r->present = ms;
  fingerShown(ms - r->vsync);
}

static void forget(FrameRec& r) {
  if (r.fence >= 0) close(r.fence);
  r.fence = -1;
}

// Which frames are on the display by now; never waits.
static void collectFences() {
  for (auto& r : gFrames) {
    double ms = r.fence >= 0 ? fenceSignalMs(r.fence, 0) : 0;
    if (ms <= 0) continue;
    forget(r);
    shown(&r, ms);
  }
}

// Another window: the old one's frames say nothing about it, and it does not record times yet.
void flogReset() {
  std::lock_guard<std::mutex> lk(gMu);
  for (auto& r : gFrames) forget(r);
  gFrames.clear();
  gTimed = EGL_NO_SURFACE;
}

void flogBegin(double vsync, double start) {
  if (!gDiag.frameLog && !fingerDown()) return;
  std::lock_guard<std::mutex> lk(gMu);
  collectFences();
  FrameRec r{gNextId++, vsync, start};
  gFrames.push_back(r);
  while (gFrames.size() > (gDiag.frameLog ? kLogged : kFollowed)) {
    forget(gFrames.front());
    gFrames.pop_front();
  }
}

int flogSubmit() {
  if (!gDiag.frameLog && !fingerDown()) return 0;
  std::lock_guard<std::mutex> lk(gMu);
  if (gFrames.empty()) return 0;
  gFrames.back().submit = monoMs();
  return gFrames.back().id;
}

void flogReady(int id, double ms) {
  if (!id) return;
  std::lock_guard<std::mutex> lk(gMu);
  if (FrameRec* r = find(id)) r->ready = ms;
}

void flogPresentFence(int id, int fd) {
  if (fd < 0) return;
  std::lock_guard<std::mutex> lk(gMu);
  FrameRec* r = find(id);
  if (r && r->fence < 0)
    r->fence = fd;
  else
    close(fd);
}

// Swapping path: EGL_ANDROID_get_frame_timestamps, collected a few frames later.
static PFNEGLGETNEXTFRAMEIDANDROIDPROC pNextId = nullptr;
static PFNEGLGETFRAMETIMESTAMPSANDROIDPROC pTimestamps = nullptr;

void flogSwap(EGLDisplay dpy, EGLSurface surface, int id) {
  if (!id) return;
  if (!pNextId) {
    pNextId = (PFNEGLGETNEXTFRAMEIDANDROIDPROC)eglGetProcAddress("eglGetNextFrameIdANDROID");
    pTimestamps = (PFNEGLGETFRAMETIMESTAMPSANDROIDPROC)eglGetProcAddress("eglGetFrameTimestampsANDROID");
    if (!pNextId || !pTimestamps) {
      LOGW("no EGL frame timestamps");
      return;
    }
  }
  if (!pTimestamps) return;
  std::lock_guard<std::mutex> lk(gMu);
  if (gTimed != surface) {
    eglSurfaceAttrib(dpy, surface, EGL_TIMESTAMPS_ANDROID, EGL_TRUE);
    gTimed = surface;
  }
  if (FrameRec* r = find(id)) r->hasEgl = pNextId(dpy, surface, &r->eglFrame);
  int back = 0;
  for (auto it = gFrames.rbegin(); it != gFrames.rend() && back < 30; ++it, ++back) {
    if (!it->hasEgl || it->present > 0) continue;
    EGLint what = EGL_DISPLAY_PRESENT_TIME_ANDROID;
    EGLnsecsANDROID ns = 0;
    if (pTimestamps(dpy, surface, it->eglFrame, 1, &what, &ns) && ns > 0) shown(&*it, ns / 1e6);
  }
}

// frames() -> [vsync, start, submit, GPU done, present (0: not known), ...] in CLOCK_MONOTONIC ms, and forgets them
void H_frames(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::deque<FrameRec> f;
  {
    std::lock_guard<std::mutex> lk(gMu);
    collectFences();
    f.swap(gFrames);
  }
  for (auto& r : f) forget(r);
  auto out = v8::Array::New(iso, (int)f.size() * 5);
  uint32_t i = 0;
  for (auto& r : f)
    for (double v : {r.vsync, r.start, r.submit, r.ready, r.present})
      out->Set(ctx, i++, v8::Number::New(iso, v)).Check();
  a.GetReturnValue().Set(out);
}

}  // namespace rt
