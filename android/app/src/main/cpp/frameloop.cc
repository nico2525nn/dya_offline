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
static std::atomic<bool> gPosted{false};
static bool gPaused = false;
static bool gWants = false;                // the last frame asked for another
static bool gJavaHints = false;            // Java holds an ADPF session (API 31 and 32)
static std::atomic<bool> gTouches{false};  // Java's queue has touches for the next frame
// Which runtime a callback belongs to: one that is still due when its page ends must not run the next page's.
static std::atomic<intptr_t> gGeneration{0};

// When the next frame will look where the finger is, as the last one lets expect (CLOCK_MONOTONIC ms; 0: no
// frames), and the frames' interval.
static std::atomic<double> gNextLook{0}, gInterval{0}, gVsyncSeen{0};
static double gLastVsync = 0, gWait = 0;  // of the last frame the page ran
// ms: frames further apart than kSlowest are not a steady animation, and none are closer than kFastest
static constexpr double kFastest = 2, kSlowest = 40;

// A frame runs the page: the touches so far are for it. (Not on a vsync that is left out, see gDiag.pacing.)
void loopLook(double vsync) {
  double interval = vsync - gLastVsync;
  gLastVsync = gVsyncSeen = vsync;
  bool steady = interval > kFastest && interval < kSlowest;
  gInterval = steady ? interval : 0;
  gNextLook = steady ? vsync + gWait + interval : 0;
  if (gTouches.exchange(false)) callHost("deliverTouches", "()V");
}

static void sleepUntil(double ms) {
  int64_t until = (int64_t)(ms * 1e6);
  timespec t{(time_t)(until / 1000000000), (long)(until % 1000000000)};
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
}

static void frame(int64_t frameTimeNanos, int64_t vsyncId, void* generation) {
  if ((intptr_t)generation != gGeneration || !gRt) return;
  gPosted = false;
  if (gPaused) {
    gPosted = true;  // asked for again on resume
    return;
  }
  double vsync = frameTimeNanos / 1e6, period = vsyncMs();
  // The thread was busy for a period or more: the frame belongs to the last vsync that has been, as
  // Java's Choreographer has it. (The id would name one that is over.)
  double late = monoMs() - vsync;
  if (period > 0 && late >= period) {
    vsync += late - std::fmod(late, period);
    vsyncId = 0;
  }
  double wait = gWait = scActive() ? lateWait(period) : 0;
  if (wait > 0) {
    if (gWants) loopRequest();  // now: this frame may still be at work at the next vsync
    sleepUntil(vsync + wait);
  }
  JNIEnv* e = env();
  if (e->PushLocalFrame(16) != 0) e->ExceptionClear();  // (out of memory: goes on in the outer frame)
  double t0 = monoMs();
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
  gNextLook = gLastVsync = 0;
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

// Any thread. False: no frame is to come, it has to be asked for (loopRequest, on the JS thread).
bool loopTouches() {
  gTouches = true;
  return gPosted;  // a frame that is due clears this before it looks at gTouches
}

double loopInterval() { return gInterval; }

// UI thread, after a move of the finger. A panel reports 120 to 240 times a second, and Android takes each report
// through all of its Java for windows and views (0.3 to 0.6 million cycles, together more than the game's scripts).
// The page hears of moves once per frame. So the thread sleeps until shortly before the next frame looks, and what
// came until then is one event with a history. Never longer than one interval, and not when frames do not come
// regularly; a finger that is lifted meanwhile is still heard before that frame.
// A cursor on a layer that is moved also needs the finger's place shortly before SurfaceFlinger picks up what to show.
static constexpr double kPickLead = 3;  // ms: the report's way through Java, the transaction's to SurfaceFlinger

// When SurfaceFlinger next picks up what to show, the first time after t (ms); -1: not known. A late frame's pick-up
// may be some periods after its vsync.
double loopPickUp(double t) {
  const double pick = latePickUp(), period = vsyncMs();
  if (pick < 0 || period <= 0) return -1;
  const double at = gVsyncSeen + pick;
  return at + (std::floor((t - at) / period) + 1) * period;
}

void loopNap() {
  const int follows = cursorFollows();
  if (follows == 1) return;  // each report moves it
  double look = gNextLook, interval = gInterval, now = monoMs(), lead = gDiag.napLead;
  if (lead < 0 || look <= 0 || interval <= 0 || now > look + interval) return;
  while (look - lead <= now) look += interval;
  double until = look - lead;
  if (follows) {
    const double pick = loopPickUp(now + kPickLead), at = pick >= 0 ? pick - kPickLead : until - interval / 2;
    if (at > now) until = std::min(until, at);
  }
  sleepUntil(until);
}

void loopReportWork(bool on) { gJavaHints = on; }

}  // namespace rt
