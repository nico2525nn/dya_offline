// SPDX-License-Identifier: GPL-3.0-or-later
// The bat cursor is drawn where the finger will be when the display shows the frame. What the game
// calculates with stays the position the finger really had (js/72-finger.js shifts it only while the
// cursor is drawn). Every sample of the panel comes here straight from the UI thread, so the cursor also
// has the moves that came after the frame began.
#include <deque>
#include <mutex>

#include "finger.h"
#include "runtime.h"

namespace rt {

static std::mutex gMu;  // the UI thread, the JS thread and whoever learns when a frame was shown
static FingerPath gPath;
static int gPointer = -1;
static double gFrameVsync = 0;
static std::deque<double> gShown;  // ms from a frame's vsync to the display, of the last frames
static constexpr size_t kShownFrames = 15;

bool fingerDown() {
  std::lock_guard<std::mutex> lk(gMu);
  return gPointer >= 0;
}

void fingerFrame(double vsync) {
  std::lock_guard<std::mutex> lk(gMu);
  gFrameVsync = vsync;
}

void fingerShown(double afterVsync) {
  if (afterVsync <= 0 || afterVsync > 100) return;
  std::lock_guard<std::mutex> lk(gMu);
  gShown.push_back(afterVsync);
  if (gShown.size() > kShownFrames) gShown.pop_front();
}

void fingerReset() {
  std::lock_guard<std::mutex> lk(gMu);
  gShown.clear();
}

// fingerAhead(x, y) -> [dx, dy]: from (x, y), where the page last heard the finger was, to where it will
// be when this frame is shown (CSS px). Undefined without a finger.
void H_fingerAhead(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  FingerPath::Sample p;
  {
    std::lock_guard<std::mutex> lk(gMu);
    if (gPath.empty() || !gDiag.finger) return;
    double after = 2 * displayInfo().vsyncMs;  // until the first frames were seen on the display
    if (gShown.size() >= 3) {
      std::deque<double> s = gShown;
      std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
      after = s[s.size() / 2];
    }
    p = gPath.at(monoMs(), gFrameVsync + after + gDiag.fingerLead);
  }
  v8::Local<v8::Value> d[] = {v8::Number::New(iso, p.x - num(ctx, a[0])), v8::Number::New(iso, p.y - num(ctx, a[1]))};
  a.GetReturnValue().Set(v8::Array::New(iso, d, 2));
}

// UI thread. The first pointer's samples since the last call: t (CLOCK_MONOTONIC ms), x, y (CSS px),
// ...; null when it is up.
extern "C" JNIEXPORT void JNICALL Java_jp_dya_offline_rt_NativeRuntime_nFinger(
    JNIEnv* e, jclass, jint pointer, jdoubleArray samples) {
  std::vector<jdouble> v;
  if (samples) {
    v.resize((size_t)e->GetArrayLength(samples));
    e->GetDoubleArrayRegion(samples, 0, (jsize)v.size(), v.data());
  }
  std::lock_guard<std::mutex> lk(gMu);
  if (!samples || pointer != gPointer) gPath.clear();
  gPointer = samples ? pointer : -1;
  for (size_t i = 0; i + 2 < v.size(); i += 3) gPath.add(v[i], v[i + 1], v[i + 2]);
}

}  // namespace rt
