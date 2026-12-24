// SPDX-License-Identifier: GPL-3.0-or-later
// Starting a frame as late as it can afford (gDiag.lateStart, SurfaceControl presentation). SurfaceFlinger
// picks buffers up once per vsync period, at a fixed point of it. A frame that is ready just after that
// point lies around until the next one, on a slow phone for most of a period; that time is better spent
// before the frame, which is then drawn from newer touches. Both sides are measured: at which point
// frames are picked up, and how long they take, GPU included. The slowest frame of the last seconds
// counts: a slower one shortens the wait at once, and it grows back slowly. (The deadline Android's
// frame timeline names is no use here: at 60 Hz frames after it were still picked up.)
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>

#include "rt.h"

namespace rt {

double fenceSignalMs(int fd, int timeoutMs) {
  pollfd p{fd, POLLIN, 0};
  sync_fence_info fences[8] = {};
  sync_file_info info = {};
  info.num_fences = 8;
  info.sync_fence_info = (uint64_t)(uintptr_t)fences;
  if (poll(&p, 1, timeoutMs) <= 0 || ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0) return 0;
  double ms = 0;
  for (uint32_t i = 0; i < info.num_fences && i < 8; i++) ms = std::max(ms, fences[i].timestamp_ns / 1e6);
  return ms;
}

static constexpr int kFrames = 150;  // that many drawn frames are looked back
static constexpr int kEnough = 60;
static constexpr double kMinPeriod = 13;  // with less there is little to win, and frames came out less even (120 Hz)
static constexpr double kBusy = 15;       // the page draws every 16.9 ms: a thread that needs more is behind anyway
static constexpr double kMargin = 2.5;    // ms kept free before the pick-up
static constexpr double kBack = 2;        // ms the frames must be clear of an earlier pick-up to go back to it
static constexpr double kRamp = 0.1;      // ms more per frame

struct Working {
  int fd;
  double planned;
  int logId;
};

static std::mutex gMu;  // the JS thread, the GL thread and SurfaceFlinger's callbacks
static std::deque<Working> gWorking;
static std::deque<double> gReady;                    // ms from the planned start to the end of the GPU's work
static std::deque<double> gBusy;                     // ms the JS thread worked
static std::deque<double> gLatch;                    // ms from the vsync to the pick-up
static double gPlanned = -1, gStart = 0, gWait = 0;  // gPlanned < 0: not in a frame
static int gOddVsyncs = 0;
static int gAim = 0;  // the pick-up aimed for: periods after the first
static bool gHurry = true;
static constexpr double kOneGo = 4, kTwoGos = 1.5;  // ms between the GPU's end and the pick-up, see hurryLocked

static void push(std::deque<double>& d, double v) {
  d.push_back(v);
  if (d.size() > kFrames) d.pop_front();
}

static double quantile(std::deque<double> d, double q) {
  size_t i = std::min(d.size() - 1, (size_t)(d.size() * q));
  std::nth_element(d.begin(), d.begin() + i, d.end());
  return d[i];
}

static void resetLocked() {
  for (auto& w : gWorking) close(w.fd);
  gWorking.clear();
  gReady.clear();
  gBusy.clear();
  gLatch.clear();
  gWait = 0;
  gAim = 0;
  gHurry = true;
}

void lateReset() {
  std::lock_guard<std::mutex> lk(gMu);
  resetLocked();
}

// The interval between two frames' vsyncs, and the period it is taken for. After the display went to a
// lower rate the assumed period is too short for a while: no waiting on wrong numbers.
void lateVsync(double interval, double period) {
  std::lock_guard<std::mutex> lk(gMu);
  double n = period > 0 ? interval / period : 0;
  if (n < 0.5 || std::fabs(n - std::round(n)) < 0.05) {
    gOddVsyncs = 0;
    return;
  }
  if (++gOddVsyncs >= 3) resetLocked();
}

void lateBegin(double vsync, double start) {
  std::lock_guard<std::mutex> lk(gMu);
  gPlanned = vsync + gWait;
  gStart = start;
}

void lateEnd(double end, bool drew) {
  std::lock_guard<std::mutex> lk(gMu);
  if (drew) push(gBusy, end - gStart);
  gPlanned = -1;
}

double latePlanned() {
  std::lock_guard<std::mutex> lk(gMu);
  return gPlanned;
}

void lateSubmitted(int fd, double planned, int logId) {
  if (planned < 0) {
    close(fd);
    return;
  }  // shown outside a frame (a new window)
  std::lock_guard<std::mutex> lk(gMu);
  if (gWorking.size() >= 8) {
    close(gWorking.front().fd);
    gWorking.pop_front();
  }
  gWorking.push_back({fd, planned, logId});
}

void lateLatched(double vsync, double latch) {
  std::lock_guard<std::mutex> lk(gMu);
  push(gLatch, latch - vsync);
}

// A frame that also draws 2D canvases gives the GPU its work in two goes, so that the 3D scene is drawn meanwhile
// (scEarlyFlush). The second one costs a tenth of all CPU work. Where frames are ready long before they are
// picked up, one has to do. (Never while a late start uses that time up.)
static void hurryLocked() {
  if (gReady.size() < kEnough || gLatch.size() < kEnough) return;
  double free = *std::min_element(gLatch.begin(), gLatch.end()) - gWait - quantile(gReady, .97);
  gHurry = free < (gHurry ? kOneGo : kTwoGos);
}

bool lateHurry() {
  std::lock_guard<std::mutex> lk(gMu);
  return gHurry;
}

double lateWait(double period) {
  std::lock_guard<std::mutex> lk(gMu);
  while (!gWorking.empty()) {
    Working w = gWorking.front();
    double t = fenceSignalMs(w.fd, 0);
    if (t <= 0) break;
    push(gReady, t - w.planned);
    flogReady(w.logId, t);
    close(w.fd);
    gWorking.pop_front();
  }
  hurryLocked();
  if (!gDiag.lateStart || period < kMinPeriod || gReady.size() < kEnough || gLatch.size() < kEnough) return gWait = 0;
  if (quantile(gBusy, .5) > kBusy) return gWait = 0;
  // The pick-ups are a period apart; the one to aim for is the first that most frames make anyway. Frames
  // that end right at one do not change the aim back and forth: every change costs seconds of growing.
  double point = std::fmod(*std::min_element(gLatch.begin(), gLatch.end()), period);
  double most = quantile(gReady, .8);
  int first = std::max(0, (int)std::ceil((most - point) / period));
  if (first > gAim)
    gAim = first;
  else
    gAim = std::min(gAim, std::max(0, (int)std::ceil((most + kBack - point) / period)));
  point += gAim * period;
  double spare = point - *std::max_element(gReady.begin(), gReady.end()) - kMargin;
  return gWait = std::clamp(spare, 0.0, gWait + kRamp);
}

double latePickUp() {
  std::lock_guard<std::mutex> lk(gMu);
  return gLatch.size() < 20 ? -1 : *std::min_element(gLatch.begin(), gLatch.end());
}

std::string lateState() {
  std::lock_guard<std::mutex> lk(gMu);
  auto range = [](std::deque<double> d) {
    if (d.empty()) return std::string("-");
    std::sort(d.begin(), d.end());
    char b[64];
    snprintf(b, sizeof b, "%.1f/%.1f/%.1f", d.front(), d[d.size() / 2], d.back());
    return std::string(b);
  };
  char w[32];
  snprintf(w, sizeof w, "%.1f", gWait);
  return "wait " + std::string(w) + " ready " + range(gReady) + " busy " + range(gBusy) + " latch " + range(gLatch) +
         (gHurry ? " two goes" : " one go");
}

}  // namespace rt
