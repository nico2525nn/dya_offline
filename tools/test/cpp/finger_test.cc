// SPDX-License-Identifier: GPL-3.0-or-later
// FingerPath (cpp/finger.h) on movements of known shape.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>

#include "../../../android/app/src/main/cpp/finger.h"

static int failed = 0;
static void check(bool ok, const char* what, double got) {
  printf("%s %s (%.2f)\n", ok ? "ok  " : "FAIL", what, got);
  if (!ok) failed++;
}

struct Error { double rms, most; };
// y(t) in px sampled like a panel does (whole device pixels, uneven times), looked at 60 times a second.
// `silent`: the panel says nothing while the position stays the same.
static Error follow(const std::function<double(double)>& y, double from, double to, double ahead, double noise, bool silent, double* plain) {
  std::mt19937 rnd(7);
  std::normal_distribution<double> n;
  rt::FingerPath path;
  double next = from, sum = 0, most = 0, sumPlain = 0, before = 1e9, reported = 0;
  int count = 0;
  for (double now = from + 200; now < to; now += 1000 / 60.) {
    for (; next <= now - 2; next += 1000 / 120.) {
      const double t = next + 0.3 * n(rnd), v = std::round((y(t) + noise * n(rnd)) * 3) / 3;
      if (silent && v == before) continue;
      path.add(t, 100, v);
      before = reported = v;
    }
    const double e = path.at(now, now + ahead).y - y(now + ahead), p = reported - y(now + ahead);
    sum += e * e;
    sumPlain += p * p;
    most = std::max(most, std::fabs(e));
    count++;
  }
  if (plain) *plain = std::sqrt(sumPlain / count);
  return {std::sqrt(sum / count), most};
}

static double ease(double u) { u = std::clamp(u, 0., 1.); return u * u * u * (10 - 15 * u + 6 * u * u); }

int main() {
  double plain;
  auto swing = [](double hz) { return [hz](double t) { return 300 + 60 * std::sin(2 * M_PI * hz * t / 1000); }; };
  for (bool silent : {false, true}) {
    Error e = follow(swing(1), 0, 4000, 24, .1, silent, &plain);
    check(e.rms < plain / 6, "one swing a second, px off", e.rms);
    e = follow(swing(2), 0, 4000, 24, .1, silent, &plain);
    check(e.rms < plain / 5, "two swings a second, px off", e.rms);
    // 90 px in 0.25 s, then still
    auto stroke = [](double t) { return 300 + 90 * ease((t - 500) / 250); };
    e = follow(stroke, 0, 1500, 24, .1, silent, &plain);
    check(e.rms < plain / 3, "one stroke, px off", e.rms);
    e = follow(stroke, 700, 1500, 24, .1, silent, &plain);
    check(e.rms < 1, "after the stroke, px off", e.rms);
    e = follow([](double) { return 300.2; }, 0, 3000, 30, .1, silent, &plain);
    check(e.most < 1.2, "a resting finger, most px off", e.most);
  }
  {   // stopped dead and nothing reported since: back to the last position, soon
    rt::FingerPath p;
    for (int i = 0; i <= 20; i++) p.add(i * 8, 0, i * 5);
    check(p.at(162, 180).y > 108, "moving on", p.at(162, 180).y);
    check(std::fabs(p.at(210, 230).y - 100) < 6, "50 ms later", p.at(210, 230).y);
    check(p.at(240, 260).y == 100, "80 ms later", p.at(240, 260).y);
    p.add(400, 0, 101);   // the next sample after a rest is no jump
    check(std::fabs(p.at(401, 425).y - 101) < 3, "after a rest", p.at(401, 425).y);
    p.clear();
    p.add(500, 7, 9);
    p.add(508, 9, 9);
    check(p.at(510, 530).x == 9, "two samples are no movement yet", p.at(510, 530).x);
  }
  {   // samples closer together than any panel's: no endless work, a finite answer
    rt::FingerPath p;
    for (int i = 0; i < 3000; i++) p.add(i * 1e-6, i, i);
    const auto begin = std::chrono::steady_clock::now();
    const double y = p.at(50, 70).y;
    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    check(std::isfinite(y) && took < 100, "samples almost at once, ms of work", took);
  }
  return failed != 0;
}
