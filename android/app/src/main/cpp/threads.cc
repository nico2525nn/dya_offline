// SPDX-License-Identifier: GPL-3.0-or-later
// Thread placement switches (gDiag): priority (nice) and CPU affinity of the runtime's own threads
// (the JS thread and the GL thread), and a native ADPF session (APerformanceHint, API 33+).
#include <dlfcn.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>

#include "rt.h"

namespace rt {

static std::mutex gMu;
static std::vector<int> gTids;  // JS thread first, then the GL thread (and the compositor)
static int gNiceApplied = kNiceKeep;
static int gAffApplied = 0;
static std::vector<int> gNiceBefore;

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

// Pins tid to the fast cores (the kernel keeps it within the app's cpuset; when those cores are not
// allowed the call fails and nothing changes). Hot-unplugged cores: the scheduler moves the thread
// elsewhere by itself (it does not stall); clocks lowered for heat simply apply.
static void pin(int tid, bool on, bool slow = false) {
  int n = 0;
  const cpu_set_t& big = bigCores(&n);
  if (n == 0) return;
  cpu_set_t s;
  if (on)
    s = big;
  else {
    CPU_ZERO(&s);
    for (int c = 0; c < 64; c++) CPU_SET(c, &s);
  }
  if (slow) {
    CPU_ZERO(&s);
    for (int c = 0; c < sysconf(_SC_NPROCESSORS_CONF); c++)
      if (!CPU_ISSET(c, &big)) CPU_SET(c, &s);
  }
  sched_setaffinity(tid, sizeof s, &s);  // a failure leaves the thread as it was
}

void thrAnyCore() { pin(gettid(), false); }

static void applyLocked() {
  for (size_t i = 0; i < gTids.size(); i++) {
    int tid = gTids[i];
    if (tid <= 0) continue;
    if (gDiag.jsNice != kNiceKeep)
      setpriority(PRIO_PROCESS, tid, gDiag.jsNice);
    else if (gNiceApplied != kNiceKeep && i < gNiceBefore.size())
      setpriority(PRIO_PROCESS, tid, gNiceBefore[i]);
    if (gDiag.affinity == 1)
      pin(tid, true);
    else if (gDiag.affinity == 2)
      pin(tid, true, true);
    else if (gAffApplied != 0)
      pin(tid, false);
  }
  gNiceApplied = gDiag.jsNice;
  gAffApplied = gDiag.affinity;
}

// Android resets a thread's CPU mask when the app's cpuset changes (background and back): pinned
// threads that can run on other cores again are pinned again (called every couple of seconds).
void thrRefresh() {
  if (gDiag.affinity != 1) return;
  std::lock_guard<std::mutex> lk(gMu);
  int n = 0;
  const cpu_set_t& big = bigCores(&n);
  if (n == 0) return;
  for (int tid : gTids) {
    if (tid <= 0) continue;
    cpu_set_t cur;
    CPU_ZERO(&cur);
    if (sched_getaffinity(tid, sizeof cur, &cur) != 0) continue;
    bool outside = false;
    for (int c = 0; c < 64; c++)
      if (CPU_ISSET(c, &cur) && !CPU_ISSET(c, &big)) {
        outside = true;
        break;
      }
    if (outside) pin(tid, true);
  }
}

void thrSet(int slot, int tid) {
  std::lock_guard<std::mutex> lk(gMu);
  if ((int)gTids.size() <= slot) {
    gTids.resize(slot + 1, 0);
    gNiceBefore.resize(slot + 1, 0);
  }
  gTids[slot] = tid;
  if (tid > 0) gNiceBefore[slot] = getpriority(PRIO_PROCESS, tid);
  applyLocked();
}

void thrApply() {
  std::lock_guard<std::mutex> lk(gMu);
  applyLocked();
}

std::vector<int> thrTids() {
  std::lock_guard<std::mutex> lk(gMu);
  std::vector<int> v;
  for (int t : gTids)
    if (t > 0) v.push_back(t);
  return v;
}

std::string thrDescribe() {
  std::lock_guard<std::mutex> lk(gMu);
  std::string s;
  for (int t : gTids) {
    if (t <= 0) continue;
    cpu_set_t c;
    CPU_ZERO(&c);
    sched_getaffinity(t, sizeof c, &c);
    char b[96];
    snprintf(b, sizeof b, "%s%d:nice%d:cpus%d", s.empty() ? "" : " ", t, getpriority(PRIO_PROCESS, t), CPU_COUNT(&c));
    s += b;
  }
  return s;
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
static std::vector<int> gSessionTids;
static int64_t gTarget = 0;
static double gPendingMs = 0;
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
  gSessionTids.clear();
  gPendingMs = 0;
}

// One Choreographer frame's work on the JS thread (ms). Modes (gDiag.adpf): 1 frames that drew are
// reported against one vsync (the deadline the frame has to meet); frames without drawing are idle
// time and their work goes with the next frame that draws. 2 the same against the page's own
// frame step (16.7 ms). 0: every vsync's work against one vsync (where the native API is missing, API 31
// and 32, Java holds the session: FrameHints). 3: none at all.
void adpfFrame(bool drew, double workMs, double vsyncMs) {
  int mode = gDiag.adpf;
  if (mode > 2) {
    if (gSession) adpfClose();
    return;
  }
  if (!adpfFns() || vsyncMs <= 0) return;
  std::vector<int> tids = thrTids();
  int64_t target = (int64_t)((mode < 2 ? vsyncMs : std::max(vsyncMs, 1000.0 / 60)) * 1e6);
  if (!gSession || tids != gSessionTids) {
    adpfClose();
    std::vector<int32_t> t32(tids.begin(), tids.end());
    PHM* m = pGetManager();
    if (!m) return;
    gSession = pCreate(m, t32.data(), t32.size(), target);
    if (!gSession) {
      LOGW("APerformanceHint_createSession failed");
      gDiag.adpf = 3;
      return;
    }
    gSessionTids = tids;
    gTarget = target;
  }
  if (std::abs(target - gTarget) > 200000) {
    pUpdate(gSession, target);
    gTarget = target;
  }
  gPendingMs += workMs;
  if (!drew && mode != 0) return;
  pReport(gSession, (int64_t)(std::max(0.01, gPendingMs) * 1e6));
  gReports++;
  gPendingMs = 0;
}

double adpfReports() { return gReports; }

}  // namespace rt
