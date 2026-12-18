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
static std::vector<int> gTids;   // JS thread first, then the GL thread (and the compositor)
static int gNiceApplied = kNiceKeep;
static int gAffApplied = 0;
static std::vector<int> gNiceBefore;

static cpu_set_t bigCores(int* n) {
  // the fastest cluster(s): every core whose top clock is above the slowest core's top clock
  cpu_set_t s;
  CPU_ZERO(&s);
  int cnt = 0;
  long mx[64] = {0};
  long lo = 0;
  int cores = 0;
  for (int i = 0; i < 64; i++) {
    char p[96];
    snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
    FILE* f = fopen(p, "r");
    if (!f) break;
    if (fscanf(f, "%ld", &mx[i]) != 1) mx[i] = 0;
    fclose(f);
    if (cores == 0 || mx[i] < lo) lo = mx[i];
    cores = i + 1;
  }
  for (int i = 0; i < cores; i++) if (mx[i] > lo) { CPU_SET(i, &s); cnt++; }
  if (!cnt) for (int i = 0; i < cores; i++) { CPU_SET(i, &s); cnt++; }
  *n = cnt;
  return s;
}

static void applyLocked() {
  for (size_t i = 0; i < gTids.size(); i++) {
    int tid = gTids[i];
    if (tid <= 0) continue;
    if (gDiag.jsNice != kNiceKeep) setpriority(PRIO_PROCESS, tid, gDiag.jsNice);
    else if (gNiceApplied != kNiceKeep && i < gNiceBefore.size()) setpriority(PRIO_PROCESS, tid, gNiceBefore[i]);
    if (gDiag.affinity == 1) {
      int n = 0;
      cpu_set_t s = bigCores(&n);
      sched_setaffinity(tid, sizeof s, &s);
    } else if (gAffApplied == 1) {
      cpu_set_t s;
      CPU_ZERO(&s);
      for (int c = 0; c < 64; c++) CPU_SET(c, &s);
      sched_setaffinity(tid, sizeof s, &s);
    }
  }
  gNiceApplied = gDiag.jsNice;
  gAffApplied = gDiag.affinity;
}

void thrSet(int slot, int tid) {
  std::lock_guard<std::mutex> lk(gMu);
  if ((int)gTids.size() <= slot) { gTids.resize(slot + 1, 0); gNiceBefore.resize(slot + 1, 0); }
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
  for (int t : gTids) if (t > 0) v.push_back(t);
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
// frame step (16.7 ms). 0 / 3: no native session (0: the Java session as before, 3: none at all).
void adpfFrame(bool drew, double workMs, double vsyncMs) {
  int mode = gDiag.adpf;
  if (mode != 1 && mode != 2) { if (gSession) adpfClose(); return; }
  if (!adpfFns() || vsyncMs <= 0) return;
  std::vector<int> tids = thrTids();
  int64_t target = (int64_t)((mode == 1 ? vsyncMs : std::max(vsyncMs, 1000.0 / 60)) * 1e6);
  if (!gSession || tids != gSessionTids) {
    adpfClose();
    std::vector<int32_t> t32(tids.begin(), tids.end());
    PHM* m = pGetManager();
    if (!m) return;
    gSession = pCreate(m, t32.data(), t32.size(), target);
    if (!gSession) { LOGW("APerformanceHint_createSession failed"); gDiag.adpf = 0; return; }
    gSessionTids = tids;
    gTarget = target;
  }
  if (std::abs(target - gTarget) > 200000) { pUpdate(gSession, target); gTarget = target; }
  gPendingMs += workMs;
  if (!drew) return;
  pReport(gSession, (int64_t)(std::max(0.01, gPendingMs) * 1e6));
  gReports++;
  gPendingMs = 0;
}
double adpfReports() { return gReports; }

}  // namespace rt
