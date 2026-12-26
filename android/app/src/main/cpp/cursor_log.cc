// SPDX-License-Identifier: GPL-3.0-or-later
// Where the cursor was put and when that was seen (gDiag.frameLog, debuggable builds): tools/lab/trace.py lays it over
// the finger's way.
#include <unistd.h>

#include <mutex>
#include <vector>

#include "runtime.h"
#include "measure.h"
#include "latestart.h"

namespace rt {

struct Drawn {
  double t, x, y, took;
};

struct Shown {
  int fence = -1;
  float x = 0, y = 0;
};

static constexpr size_t kMost = 300;  // fences: each is an open file

static std::mutex gMu;  // SurfaceFlinger's callbacks come on a thread of their own
static std::vector<Drawn> gDrawn;
static std::vector<Shown> gMoves;
static int gFirstMove = 0;  // the id of gMoves[0]
static std::vector<int> gRefreshes;

void cursorLogDrawn(double t, float x, float y, double took) {
  if (!gDiag.frameLog) return;
  std::lock_guard<std::mutex> lk(gMu);
  if (gDrawn.size() < 4000) gDrawn.push_back({t, x, y, took});
}

int cursorLogMove(float x, float y) {
  if (!gDiag.frameLog) return kCursorNoLog;
  std::lock_guard<std::mutex> lk(gMu);
  if (gMoves.size() >= kMost) return kCursorNoLog;
  gMoves.push_back({-1, x, y});
  return gFirstMove + (int)gMoves.size() - 1;
}

void cursorLogShown(int id, int fence) {
  std::lock_guard<std::mutex> lk(gMu);
  if (id == kCursorRefresh && gRefreshes.size() < kMost) {
    gRefreshes.push_back(fence);
    return;
  }
  id -= gFirstMove;
  if (id >= 0 && id < (int)gMoves.size() && gMoves[id].fence < 0)
    gMoves[id].fence = fence;
  else if (fence >= 0)
    close(fence);
}

// cursorLog() -> [[when it was drawn (CLOCK_MONOTONIC ms), x, y (window px, the middle), how long that took, ...],
// [refreshes it asked for, ...], [when a place it was moved to was shown, x, y, ...]]
void H_cursorLog(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::vector<Drawn> l;
  std::vector<int> fences;
  std::vector<Shown> moves;
  {
    std::lock_guard<std::mutex> lk(gMu);
    l.swap(gDrawn);
    fences.swap(gRefreshes);
    moves.swap(gMoves);
    gFirstMove += (int)moves.size();
  }
  auto out = v8::Array::New(iso);
  uint32_t i = 0;
  for (auto& r : l)
    for (double v : {r.t, r.x, r.y, r.took}) out->Set(ctx, i++, v8::Number::New(iso, v)).Check();
  auto shown = v8::Array::New(iso);
  i = 0;
  for (int fd : fences) {
    const double t = fd >= 0 ? fenceSignalMs(fd, 100) : 0;
    if (fd >= 0) close(fd);
    if (t > 0) shown->Set(ctx, i++, v8::Number::New(iso, t)).Check();
  }
  auto moved = v8::Array::New(iso);
  i = 0;
  for (auto& m : moves) {
    const double t = m.fence >= 0 ? fenceSignalMs(m.fence, 100) : 0;
    if (m.fence >= 0) close(m.fence);
    if (t > 0)
      for (double v : {t, (double)m.x, (double)m.y}) moved->Set(ctx, i++, v8::Number::New(iso, v)).Check();
  }
  v8::Local<v8::Value> all[] = {out, shown, moved};
  a.GetReturnValue().Set(v8::Array::New(iso, all, 3));
}

}  // namespace rt
