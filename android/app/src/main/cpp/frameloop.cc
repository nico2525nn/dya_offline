// SPDX-License-Identifier: GPL-3.0-or-later
// The frame loop: the display's vsync wakes the JS thread, which draws a frame. The thread is a Java
// HandlerThread, whose looper also serves Android's native Choreographer: a frame then runs without a
// line of Java (the Java Choreographer cost a message, several locks and calls into interpreted code
// for each of 60 to 120 vsyncs a second).
#include <android/choreographer.h>
#include <dlfcn.h>
#include <errno.h>
#include <time.h>

#include <atomic>
#include <cmath>

#include "runtime.h"

namespace rt {

struct Api {
  void (*post64)(AChoreographer*, AChoreographer_frameCallback64, void*);                              // API 29
  void (*postVsync)(AChoreographer*, void (*)(const AChoreographerFrameCallbackData*, void*), void*);  // API 33
  int64_t (*frameTime)(const AChoreographerFrameCallbackData*);
  size_t (*preferred)(const AChoreographerFrameCallbackData*);
  int64_t (*vsyncId)(const AChoreographerFrameCallbackData*, size_t);
};

static Api gApi = {};
static AChoreographer* gChoreographer = nullptr;
static bool gPosted = false, gPaused = false;
static bool gWants = false;      // the last frame asked for another
static bool gJavaHints = false;  // Java holds an ADPF session (API 31 and 32)
static bool gTouches = false;    // Java's queue has touches for the next frame
// Which runtime a callback belongs to: one that is still due when its page ends must not run the next page's.
static std::atomic<intptr_t> gGeneration{0};

static void frame(int64_t frameTimeNanos, int64_t vsyncId, void* generation) {
  if ((intptr_t)generation != gGeneration || !gRt) return;
  gPosted = false;
  if (gPaused) {
    gPosted = true;  // asked for again on resume
    return;
  }
  double vsync = frameTimeNanos / 1e6, period = displayInfo().vsyncMs;
  // The thread was busy for a period or more: the frame belongs to the last vsync that has been, as
  // Java's Choreographer has it. (The id would name one that is over.)
  double late = monoMs() - vsync;
  if (period > 0 && late >= period) {
    vsync += late - std::fmod(late, period);
    vsyncId = 0;
  }
  double wait = scActive() ? lateWait(period) : 0;
  if (wait > 0) {
    if (gWants) loopRequest();  // now: this frame may still be at work at the next vsync
    int64_t until = (int64_t)((vsync + wait) * 1e6);
    timespec t{(time_t)(until / 1000000000), (long)(until % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
  }
  JNIEnv* e = env();
  if (e->PushLocalFrame(16) != 0) e->ExceptionClear();  // (out of memory: goes on in the outer frame)
  double t0 = monoMs();
  if (gTouches) {
    gTouches = false;
    callHost("deliverTouches", "()V");
  }
  scSetVsync(vsyncId, vsync);
  gWants = runFrame(vsync);
  if (gJavaHints && gDiag.adpf == 0) callHost("reportWork", "(J)V", (jlong)((monoMs() - t0) * 1e6));
  e->PopLocalFrame(nullptr);
  if (gWants) loopRequest();
}

static void onVsync(const AChoreographerFrameCallbackData* d, void* generation) {
  frame(gApi.frameTime(d), gApi.vsyncId(d, gApi.preferred(d)), generation);
}

static void onFrame64(int64_t frameTimeNanos, void* generation) { frame(frameTimeNanos, 0, generation); }

static void onFrame(long frameTimeNanos, void* generation) { frame(frameTimeNanos, 0, generation); }

void loopStart() {
  if (void* h = dlopen("libandroid.so", RTLD_NOW)) {
    auto find = [h](auto& f, const char* name) { f = (std::remove_reference_t<decltype(f)>)dlsym(h, name); };
    find(gApi.post64, "AChoreographer_postFrameCallback64");
    find(gApi.postVsync, "AChoreographer_postVsyncCallback");
    find(gApi.frameTime, "AChoreographerFrameCallbackData_getFrameTimeNanos");
    find(gApi.preferred, "AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex");
    find(gApi.vsyncId, "AChoreographerFrameCallbackData_getFrameTimelineVsyncId");
  }
  gGeneration++;
  gChoreographer = AChoreographer_getInstance();
  gPosted = gPaused = gWants = false;
  gTouches = gJavaHints = false;
}

void loopStop() {
  gGeneration++;
  gChoreographer = nullptr;
}

void loopRequest() {
  if (gPosted || !gChoreographer) return;
  gPosted = true;
  void* g = (void*)gGeneration.load();
  if (gApi.postVsync && gApi.frameTime && gApi.preferred && gApi.vsyncId)
    gApi.postVsync(gChoreographer, onVsync, g);
  else if (gApi.post64)
    gApi.post64(gChoreographer, onFrame64, g);
  else
    AChoreographer_postFrameCallback(gChoreographer, onFrame, g);
}

void loopPause(bool paused) {
  gPaused = paused;
  if (paused || !gPosted) return;
  gPosted = false;
  loopRequest();
}

void loopTouches() { gTouches = true; }

void loopReportWork(bool on) { gJavaHints = on; }

}  // namespace rt
