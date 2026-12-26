// SPDX-License-Identifier: GPL-3.0-or-later
// Presentation through SurfaceControl (gDiag.sc, API 29+): every layer is a child surface of the
// window showing the canvas' own buffer (an AHardwareBuffer), so the runtime neither draws the
// canvases into the window nor swaps; SurfaceFlinger / the display controller blends and scales
// them. Buffers come back through the transaction's completion callback with a release fence.
#include <android/api-level.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <android/rect.h>
#include <dlfcn.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

#include "rt.h"
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>

namespace rt {

struct SC;      // ASurfaceControl
struct STx;     // ASurfaceTransaction
struct SStats;  // ASurfaceTransactionStats
typedef void (*OnComplete)(void* ctx, SStats* stats);

static struct {
  SC* (*createFromWindow)(ANativeWindow*, const char*);
  SC* (*create)(SC*, const char*);
  void (*release)(SC*);
  STx* (*txCreate)();
  void (*txDelete)(STx*);
  void (*txApply)(STx*);
  void (*setOnComplete)(STx*, void*, OnComplete);
  void (*reparent)(STx*, SC*, SC*);
  void (*setVisibility)(STx*, SC*, int8_t);
  void (*setZOrder)(STx*, SC*, int32_t);
  void (*setBuffer)(STx*, SC*, AHardwareBuffer*, int);
  void (*setGeometry)(STx*, SC*, const ARect&, const ARect&, int32_t);
  void (*setBufferTransparency)(STx*, SC*, int8_t);
  void (*getControls)(SStats*, SC***, size_t*);
  void (*releaseControls)(SC**);
  int (*prevReleaseFence)(SStats*, SC*);
  int (*presentFence)(SStats*);
  int64_t (*latchTime)(SStats*);
  void (*setFrameTimeline)(STx*, int64_t);    // API 33
  void (*setScale)(STx*, SC*, float, float);  // API 31
} F;

static int64_t gVsyncId = 0;
static double gVsyncTime = 0;

void scSetVsync(int64_t id, double time) {
  gVsyncId = id;
  gVsyncTime = time;
}

static PFNEGLCREATESYNCKHRPROC pCreateSync = nullptr;
static PFNEGLDESTROYSYNCKHRPROC pDestroySync = nullptr;
static PFNEGLDUPNATIVEFENCEFDANDROIDPROC pDupFence = nullptr;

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
  pCreateSync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
  pDestroySync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
  pDupFence = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
  const char* ext = eglQueryString(gfxDisplay(), EGL_EXTENSIONS);
  if (!ext || !strstr(ext, "EGL_ANDROID_native_fence_sync")) pDupFence = nullptr;
  if (!pCreateSync || !pDupFence) LOGW("SurfaceControl: no native fences (acquire waits on the CPU)");
  ok = all ? 1 : 0;
  LOGI("SurfaceControl presentation: %s", ok ? "available" : "unavailable");
  return ok == 1;
}

// A child surface per layer, bottom to top.
struct Kid {
  SC* sc = nullptr;
  CompRef cur = {0, -1, 0};
  bool has = false;
  ARect dst = {0, 0, 0, 0};
  int bw = 0, bh = 0, transform = -1;
  int8_t opaque = -1;
};

static SC* gParent = nullptr;
static std::vector<Kid> gKids;

// The cursor's surface (cursor.cc) above all of them: made and dropped on the JS thread. Its buffers are cursor.cc's.
static SC* gFront = nullptr;

bool scFrontPlace(void* ahb, const ARect& at, int bw, int bh, int transform) {
  if (!gParent) return false;
  if (!gFront) gFront = F.create(gParent, "dya-cursor");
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

// SurfaceFlinger takes a process' transactions in their order and keeps one back while the GPU still draws its buffers
// (before Android 13 always). What the cursor sends after it would wait too. So while the cursor moves, a frame is
// handed over when the GPU is done with it, on a thread of its own; it would not have been shown before that anyway.
struct Handover {
  STx* t;
  int fence;
};

static std::mutex gHandMu;
static std::condition_variable gHandCv;
static std::atomic<bool> gHandNow{false};  // without waiting for the GPU: the window goes
static std::deque<Handover> gHand;         // the first one stays in until it is applied

static void handThread() {
  pthread_setname_np(pthread_self(), "dya-handover");
  setpriority(PRIO_PROCESS, 0, -8);  // DISPLAY is -4
  std::unique_lock<std::mutex> lk(gHandMu);
  for (;;) {
    gHandCv.wait(lk, [] { return !gHand.empty(); });
    Handover h = gHand.front();
    lk.unlock();
    if (h.fence >= 0) {
      pollfd p{h.fence, POLLIN, 0};
      // 200 ms at most: SurfaceFlinger has the fence too, and waits
      for (int i = 0; i < 20 && !gHandNow && poll(&p, 1, 10) == 0; i++) {}
      close(h.fence);
    }
    F.txApply(h.t);
    F.txDelete(h.t);
    lk.lock();
    gHand.pop_front();
    gHandCv.notify_all();
  }
}

// t is taken over, fence is not. Always from the thread that has the frame's GL.
static void handOver(STx* t, int fence) {
  {
    std::lock_guard<std::mutex> lk(gHandMu);
    if (!gHand.empty() || (gFrontMoves && fence >= 0)) {
      static std::once_flag once;
      std::call_once(once, [] { std::thread(handThread).detach(); });
      gHand.push_back({t, fence >= 0 ? dup(fence) : -1});
      gHandCv.notify_all();
      return;
    }
  }
  F.txApply(t);
  F.txDelete(t);
}

static void handedOver() {
  std::unique_lock<std::mutex> lk(gHandMu);
  gHandNow = true;
  gHandCv.wait(lk, [] { return gHand.empty(); });
  gHandNow = false;
}

// In-flight transactions: buffers they replaced come back when SurfaceFlinger has presented them.
struct Entry {
  SC* sc;
  CompRef ref;
};

struct Pending {
  std::vector<Entry> entries;
  bool forced = false;
  int logId = 0;
  double vsync = 0, planned = -1;
};

static std::mutex gMu;
static std::vector<Pending*> gInFlight;
static ScStats gStats;

static void onComplete(void* ctx, SStats* stats) {
  Pending* p = (Pending*)ctx;
  SC** list = nullptr;
  size_t n = 0;
  F.getControls(stats, &list, &n);
  {
    std::lock_guard<std::mutex> lk(gMu);
    for (auto it = gInFlight.begin(); it != gInFlight.end(); ++it)
      if (*it == p) {
        gInFlight.erase(it);
        break;
      }
    if (!p->forced) {
      for (auto& e : p->entries) {
        int fd = -1;
        for (size_t i = 0; e.sc && i < n; i++)
          if (list[i] == e.sc) {
            fd = F.prevReleaseFence(stats, list[i]);
            break;
          }
        CompDone d;
        d.refs.push_back(e.ref);
        d.fenceFd = fd;
        compPushDone(std::move(d));
      }
    }
  }
  if (list) F.releaseControls(list);
  int64_t latch = F.latchTime(stats);
  if (latch > 0 && p->vsync > 0) lateLatched(p->vsync, latch / 1e6);
  if (p->logId) flogPresentFence(p->logId, F.presentFence(stats));
  delete p;
}

bool scActive() { return gParent != nullptr; }

// Everything the surfaces hold is given back now (window gone or presentation switched off).
static void dropAll() {
  std::lock_guard<std::mutex> lk(gMu);
  for (Pending* p : gInFlight) {
    if (p->forced) continue;
    p->forced = true;
    for (auto& e : p->entries) {
      CompDone d;
      d.refs.push_back(e.ref);
      compPushDone(std::move(d));
    }
  }
}

bool scCanScale() { return scSupported() && F.setScale; }

bool scSetWindow(ANativeWindow* win, int stretched) {
  cursorSurfaceGone();
  glq::finish(false);  // transactions still recorded for the GL thread go first
  handedOver();
  gFrontMoves = false;
  if (gParent) {
    STx* t = F.txCreate();
    for (auto& k : gKids) F.reparent(t, k.sc, nullptr);
    if (gFront) F.reparent(t, gFront, nullptr);
    F.reparent(t, gParent, nullptr);
    F.txApply(t);
    F.txDelete(t);
    for (auto& k : gKids) {
      if (k.has) {
        CompDone d;
        d.refs.push_back(k.cur);
        compPushDone(std::move(d));
      }
      F.release(k.sc);
    }
    gKids.clear();
    if (gFront) F.release(gFront);
    gFront = nullptr;
    F.release(gParent);
    gParent = nullptr;
    dropAll();
  }
  if (!win || !scSupported() || gDiag.scFail) return false;
  gParent = F.createFromWindow(win, "dya-canvases");
  if (!gParent) {
    LOGE("ASurfaceControl_createFromWindow failed");
    return false;
  }
  if (stretched > 1) {
    STx* t = F.txCreate();
    F.setScale(t, gParent, 1.f / stretched, 1.f / stretched);
    F.txApply(t);
    F.txDelete(t);
  }
  return true;
}

// Acquire fence for the GL work so far (-1: the CPU waited instead).
static int frameFence() {
  if (pCreateSync && pDupFence) {
    EGLDisplay dpy = gfxDisplay();
    EGLSyncKHR s = pCreateSync(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
    if (s != EGL_NO_SYNC_KHR) {
      glFlush();
      int fd = pDupFence(dpy, s);
      pDestroySync(dpy, s);
      sync_fence_info f[8] = {};
      if (!gGpu[0] && fenceDrivers(fd, f)) strncpy(gGpu, f[0].driver_name, sizeof gGpu - 1);
      if (fd >= 0) return fd;
    }
  }
  glFinish();
  return -1;
}

// The fence of the 3D scene, made when the GPU got it: often nothing is drawn after it, and the frame then
// takes one submission instead of two.
static int gEarlyFence = -1;

void scOutdateFence() {
  if (gEarlyFence >= 0) close(gEarlyFence);
  gEarlyFence = -1;
}

void scEarlyFlush() {
  scOutdateFence();
  if (glq::direct() && pCreateSync && pDupFence)
    gEarlyFence = frameFence();
  else
    glFlush();
}

static double nowMs() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

std::vector<CompRef> scPresent(const std::vector<ScLayer>& layers, std::function<void(int)> then) {
  std::vector<CompRef> now;
  if (!gParent) {
    for (auto& l : layers) now.push_back(l.ref);
    return now;
  }
  double t0 = nowMs();
  STx* t = nullptr;
  Pending* p = new Pending();

  struct NewBuf {
    SC* sc;
    AHardwareBuffer* ahb;
  };

  std::vector<NewBuf> bufs;  // set with the frame's acquire fence when the transaction is applied
  auto tx = [&]() {
    if (!t) t = F.txCreate();
    return t;
  };
  for (size_t i = 0; i < layers.size(); i++) {
    const ScLayer& l = layers[i];
    if (i >= gKids.size()) {
      Kid k;
      k.sc = F.create(gParent, "dya-canvas");
      if (!k.sc) {
        now.push_back(l.ref);
        continue;
      }
      gKids.push_back(k);
    }
    Kid& k = gKids[i];
    bool same = k.has && k.cur.canvas == l.ref.canvas && k.cur.buf == l.ref.buf && k.cur.serial == l.ref.serial;
    if (same)
      now.push_back(l.ref);  // still on screen: the surface keeps its reference
    else {
      tx();
      AHardwareBuffer_acquire((AHardwareBuffer*)l.ahb);  // until the transaction holds it
      bufs.push_back({k.sc, (AHardwareBuffer*)l.ahb});
      if (k.has) p->entries.push_back({k.sc, k.cur});
      k.cur = l.ref;
      k.has = true;
      gStats.buffers++;
    }
    // the display frame in whole pixels (the canvas buffer is scaled to it)
    ARect dst = {
        (int32_t)lroundf(l.x), (int32_t)lroundf(l.y), (int32_t)lroundf(l.x + l.w), (int32_t)lroundf(l.y + l.h)};
    int8_t opaque = l.opaque ? 2 /* OPAQUE */ : 1 /* TRANSLUCENT */;
    if (dst.left != k.dst.left || dst.top != k.dst.top || dst.right != k.dst.right || dst.bottom != k.dst.bottom ||
        k.bw != l.bw || k.bh != l.bh || k.opaque != opaque || k.transform != l.transform) {
      ARect src = {0, 0, l.bw, l.bh};
      F.setGeometry(tx(), k.sc, src, dst, l.transform);
      F.setBufferTransparency(tx(), k.sc, opaque);
      F.setZOrder(tx(), k.sc, (int32_t)i);
      F.setVisibility(tx(), k.sc, 1);
      k.dst = dst;
      k.bw = l.bw;
      k.bh = l.bh;
      k.opaque = opaque;
      k.transform = l.transform;
    }
  }
  // surfaces no longer used go away (their buffers come back with the completion)
  while (gKids.size() > layers.size()) {
    Kid& k = gKids.back();
    F.reparent(tx(), k.sc, nullptr);
    if (k.has) p->entries.push_back({nullptr, k.cur});
    F.release(k.sc);  // the transaction keeps its own reference
    gKids.pop_back();
  }
  if (t || then) {
    tx();
    p->logId = flogSubmit();
    p->planned = latePlanned();
    p->vsync = p->planned < 0 ? 0 : gVsyncTime;
    {
      std::lock_guard<std::mutex> lk(gMu);
      gInFlight.push_back(p);
    }
    // after the frame's GL work: on the GL thread when GL runs there
    int64_t vsync = gVsyncId;
    auto apply = [t, p, vsync, early = std::exchange(gEarlyFence, -1), bufs = std::move(bufs), then = std::move(then)] {
      int fence = early >= 0 ? early : bufs.empty() && !then ? -1 : frameFence();
      for (auto& b : bufs) {
        F.setBuffer(t, b.sc, b.ahb, fence >= 0 ? dup(fence) : -1);
        AHardwareBuffer_release(b.ahb);
      }
      if (then) then(fence >= 0 ? dup(fence) : -1);
      if (vsync > 0 && F.setFrameTimeline) F.setFrameTimeline(t, vsync);
      F.setOnComplete(t, p, onComplete);
      const double planned = p->planned;  // p is onComplete's from here on
      const int logId = p->logId;
      handOver(t, fence);
      if (fence >= 0) lateSubmitted(fence, planned, logId);
    };
    if (glq::direct())
      apply();
    else
      glq::push(std::move(apply));
    gStats.txns++;
  } else
    delete p;
  gStats.ms += nowMs() - t0;
  return now;
}

// Called when the JS thread found no free buffer for a while: the oldest transaction's buffers are
// taken as released (a completion that does not come, e.g. the window is hidden).
void scForceOldest() {
  std::lock_guard<std::mutex> lk(gMu);
  for (Pending* p : gInFlight) {
    if (p->forced) continue;
    p->forced = true;
    for (auto& e : p->entries) {
      CompDone d;
      d.refs.push_back(e.ref);
      compPushDone(std::move(d));
    }
    gStats.releaseWaits++;
    return;
  }
}

ScStats scStats(bool reset) {
  ScStats s = gStats;
  if (reset) gStats = ScStats();
  return s;
}

}  // namespace rt
