// SPDX-License-Identifier: GPL-3.0-or-later
// The bat cursor's surface: placed, shown again with what was written into its buffers, and who it is that reads them.
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>

#include "sc_api.h"
#include "measure.h"
#include "cursor.h"

namespace rt {

// The cursor's surface (cursor.cc) above all of them: made and dropped on the JS thread. Its buffers are cursor.cc's.
static SC* gFront = nullptr;

bool scFrontPlace(void* ahb, const ARect& at, int bw, int bh, int transform) {
  if (!scParent()) return false;
  if (!gFront) gFront = F.create(scParent(), "dya-cursor");
  if (!gFront) {
    cursorCannot("no layer");
    return false;
  }
  STx* t = F.txCreate();
  F.setBuffer(t, gFront, (AHardwareBuffer*)ahb, -1);
  F.setGeometry(t, gFront, {0, 0, bw, bh}, at, transform);
  F.setBufferTransparency(t, gFront, 1 /* TRANSLUCENT */);
  F.setZOrder(t, gFront, 1000);
  F.setVisibility(t, gFront, 1);
  F.txApply(t);
  F.txDelete(t);
  return true;
}

// The cursor has transactions of its own under way: frames are handed over so that these need not wait (handOver).
static std::atomic<bool> gFrontMoves{false};

// Who gives the cursor's buffers back: the display controller that has read them itself, or only the GPU, with which
// SurfaceFlinger has put the layers together first. The latter shows what is written into a buffer only when it is sent
// again, some 30 ms later. The GPU's fences are known by the driver that made this process' own.
static char gGpu[32] = "";
static std::atomic<int> gByDisplay{0}, gLooks{0};

static int fenceDrivers(int fd, sync_fence_info (&f)[8]) {
  sync_file_info info = {};
  info.num_fences = 8;
  info.sync_fence_info = (uint64_t)(uintptr_t)f;
  return fd >= 0 && ioctl(fd, SYNC_IOC_FILE_INFO, &info) == 0 ? std::min(8, (int)info.num_fences) : 0;
}

static void lookWhoReads(int fd) {
  sync_fence_info f[8] = {};
  const int n = fenceDrivers(fd, f);
  if (fd >= 0) close(fd);
  if (!n || !gGpu[0]) return;
  if (std::any_of(f, f + n, [](const sync_fence_info& i) { return strncmp(i.driver_name, gGpu, sizeof gGpu); }))
    gByDisplay++;
  if (++gLooks >= 64) gLooks = gLooks / 2, gByDisplay = gByDisplay / 2;
}

int scFrontReader() {
  const int n = gLooks;
  return n < 8 ? 0 : gByDisplay * 4 > n ? 1 : 2;
}

static constexpr int kLookEvery = 8;

static void frontShown(void* id, SStats* stats) {
  SC** list = nullptr;
  size_t n = 0;
  F.getControls(stats, &list, &n);
  if (n) lookWhoReads(F.prevReleaseFence(stats, list[0]));
  if (list) F.releaseControls(list);
  if ((int)(intptr_t)id != kCursorNoLog) cursorLogShown((int)(intptr_t)id, F.presentFence(stats));
}

void scFrontShow(void* ahb, int logId) {
  if (!gFront) return;
  STx* t = F.txCreate();
  F.setBuffer(t, gFront, (AHardwareBuffer*)ahb, -1);
  static std::atomic<unsigned> count{0};
  const bool log = gDiag.frameLog && logId != kCursorNoLog;
  if (log || ++count % kLookEvery == 0) F.setOnComplete(t, (void*)(intptr_t)(log ? logId : kCursorNoLog), frontShown);
  if (logId != kCursorRefresh) gFrontMoves = true;
  F.txApply(t);
  F.txDelete(t);
}

void scFrontHide() {
  gFrontMoves = false;
  if (!gFront) return;
  STx* t = F.txCreate();
  F.setVisibility(t, gFront, 0);
  F.txApply(t);
  F.txDelete(t);
}

bool scFrontMoves() { return gFrontMoves; }

void scFrontGone(STx* t) {
  gFrontMoves = false;
  if (!gFront) return;
  F.reparent(t, gFront, nullptr);
  F.release(gFront);  // the transaction keeps its own reference
  gFront = nullptr;
}

void scFrontGpuFence(int fd) {
  sync_fence_info f[8] = {};
  if (!gGpu[0] && fenceDrivers(fd, f)) strncpy(gGpu, f[0].driver_name, sizeof gGpu - 1);
}

}  // namespace rt
