// SPDX-License-Identifier: GPL-3.0-or-later
// A timeline of the start in logcat, off unless asked for (BootTrace.java writes the Java side of it):
//   adb shell setprop log.tag.DYATIME VERBOSE
#include <sched.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <cstring>

#include "rt.h"
#include "measure.h"

namespace rt {

static bool wanted() {
  char v[PROP_VALUE_MAX] = {0};
  return __system_property_get("log.tag.DYATIME", v) > 0 && (v[0] == 'V' || v[0] == 'D');
}

bool bootTraceOn() {
  static const bool on = wanted();
  return on;
}

void bootMark(const char* what, const char* arg) {
  if (!bootTraceOn()) return;
  timespec t, c;
  clock_gettime(CLOCK_MONOTONIC, &t);
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c);
  __android_log_print(ANDROID_LOG_VERBOSE, "DYATIME", "%.2f cpu=%.2f on=%d %s%s%s", t.tv_sec * 1e3 + t.tv_nsec / 1e6,
      c.tv_sec * 1e3 + c.tv_nsec / 1e6, sched_getcpu(), what, *arg ? " " : "", arg);
}

}  // namespace rt
