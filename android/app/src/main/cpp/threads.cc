// SPDX-License-Identifier: GPL-3.0-or-later
// Thread placement: CPU affinity of the JS thread, and a native ADPF session (APerformanceHint, API 33+).
#include <dlfcn.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "rt.h"
#include "measure.h"
#include "threads.h"

namespace rt {

static std::atomic<int> gTid{0};  // the JS thread

// The fastest cluster(s): every core whose top clock is above the slowest core's top clock. Empty
// (nothing is pinned) when that cannot be told: a core's clock unreadable, every core the same,
// or the fast cores would be all of them.
static const cpu_set_t& bigCores(int* n) {
  static cpu_set_t s;
  static int cnt = -1;
  if (cnt < 0) {
    CPU_ZERO(&s);
    cnt = 0;
    long cores = sysconf(_SC_NPROCESSORS_CONF);
    long mx[64] = {0};
    long lo = 0, hi = 0;
    bool ok = cores > 1 && cores <= 64;
    for (int i = 0; ok && i < cores; i++) {
      char p[96];
      snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
      FILE* f = fopen(p, "r");
      if (!f || fscanf(f, "%ld", &mx[i]) != 1 || mx[i] <= 0) ok = false;
      if (f) fclose(f);
      if (i == 0 || mx[i] < lo) lo = mx[i];
      if (mx[i] > hi) hi = mx[i];
    }
    if (ok && hi > lo) {
      for (int i = 0; i < cores; i++)
        if (mx[i] > lo) {
          CPU_SET(i, &s);
          cnt++;
        }
      if (cnt == cores) {
        CPU_ZERO(&s);
        cnt = 0;
      }
    }
    LOGI("fast cores: %d of %ld%s", cnt, cores, cnt ? "" : " (no pinning)");
  }
  *n = cnt;
  return s;
}

enum class Cores { any, fast, slow };

// Pins tid to the fast cores (the kernel keeps it within the app's cpuset; when those cores are not
// allowed the call fails and nothing changes). Hot-unplugged cores: the scheduler moves the thread
// elsewhere by itself (it does not stall); clocks lowered for heat simply apply.
static void pin(int tid, Cores where) {
  int n = 0;
  const cpu_set_t& big = bigCores(&n);
  if (n == 0) return;
  cpu_set_t s;
  CPU_ZERO(&s);
  const int all = where == Cores::slow ? sysconf(_SC_NPROCESSORS_CONF) : 64;
  for (int c = 0; c < all; c++)
    if (where == Cores::any || !!CPU_ISSET(c, &big) == (where == Cores::fast)) CPU_SET(c, &s);
  sched_setaffinity(tid, sizeof s, &s);  // a failure leaves the thread as it was
}

void thrAnyCore() { pin(gettid(), Cores::any); }

void thrApply() {
  if (gTid) pin(gTid, gDiag.slowCores ? Cores::slow : Cores::fast);
}

void thrSet(int tid) {
  gTid = tid;
  thrApply();
}

// Android resets a thread's CPU mask when the app's cpuset changes (background and back): where it can run on other
// cores again it is pinned again (called every couple of seconds).
void thrRefresh() {
  if (gDiag.slowCores || !gTid) return;
  int n = 0;
  const cpu_set_t& big = bigCores(&n);
  cpu_set_t cur;
  CPU_ZERO(&cur);
  if (n == 0 || sched_getaffinity(gTid, sizeof cur, &cur) != 0) return;
  for (int c = 0; c < 64; c++)
    if (CPU_ISSET(c, &cur) && !CPU_ISSET(c, &big)) return pin(gTid, Cores::fast);
}

std::string thrDescribe() {
  cpu_set_t c;
  CPU_ZERO(&c);
  sched_getaffinity(gTid, sizeof c, &c);
  char b[96];
  snprintf(b, sizeof b, "%d:nice%d:cpus%d", gTid.load(), getpriority(PRIO_PROCESS, gTid), CPU_COUNT(&c));
  return b;
}

// ---- ADPF (native session)
struct PHM;
struct PHS;
static PHM* (*pGetManager)() = nullptr;
static PHS* (*pCreate)(PHM*, const int32_t*, size_t, int64_t) = nullptr;
static int (*pUpdate)(PHS*, int64_t) = nullptr;
static int (*pReport)(PHS*, int64_t) = nullptr;
static void (*pClose)(PHS*) = nullptr;
static PHS* gSession = nullptr;
static int gSessionTid = 0;
static int64_t gTarget = 0;
static double gReports = 0;

static bool adpfFns() {
  static int ok = -1;
  if (ok < 0) {
    void* h = dlopen("libandroid.so", RTLD_NOW);
    if (h) {
      pGetManager = (PHM * (*)()) dlsym(h, "APerformanceHint_getManager");
      pCreate = (PHS * (*)(PHM*, const int32_t*, size_t, int64_t)) dlsym(h, "APerformanceHint_createSession");
      pUpdate = (int (*)(PHS*, int64_t))dlsym(h, "APerformanceHint_updateTargetWorkDuration");
      pReport = (int (*)(PHS*, int64_t))dlsym(h, "APerformanceHint_reportActualWorkDuration");
      pClose = (void (*)(PHS*))dlsym(h, "APerformanceHint_closeSession");
    }
    ok = pGetManager && pCreate && pUpdate && pReport && pClose ? 1 : 0;
    LOGI("native ADPF: %s", ok ? "available" : "unavailable");
  }
  return ok == 1;
}

void adpfClose() {
  if (gSession) pClose(gSession);
  gSession = nullptr;
  gSessionTid = 0;
}

// One vsync's work on the JS thread (ms) against the time between two. Where the native API is missing (API 31 and 32)
// Java holds the session: FrameHints.
void adpfFrame(double workMs, double vsyncMs) {
  static bool refused = false;
  if (refused || !adpfFns() || vsyncMs <= 0) return;
  const int32_t tid = gTid;
  const int64_t target = (int64_t)(vsyncMs * 1e6);
  if (!gSession || tid != gSessionTid) {
    adpfClose();
    PHM* m = pGetManager();
    if (!m) return;
    gSession = pCreate(m, &tid, 1, target);
    if (!gSession) {
      LOGW("APerformanceHint_createSession failed");
      refused = true;
      return;
    }
    gSessionTid = tid;
    gTarget = target;
  }
  if (std::abs(target - gTarget) > 200000) {
    pUpdate(gSession, target);
    gTarget = target;
  }
  pReport(gSession, (int64_t)(std::max(0.01, workMs) * 1e6));
  gReports++;
}

double adpfReports() { return gReports; }

}  // namespace rt
