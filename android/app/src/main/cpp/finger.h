// SPDX-License-Identifier: GPL-3.0-or-later
// Where a finger will be a few milliseconds from now, from where it has been. Plain arithmetic, no
// Android: tools/test/cpp/finger_test.cc runs it on the build machine.
#pragma once

#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>

namespace rt {

class FingerPath {
 public:
  struct Sample {
    double t, x, y;
  };

  void clear() { path_.clear(); }

  bool empty() const { return path_.empty(); }

  const Sample& last() const { return path_.back(); }

  // A position the touch panel reported, at t (ms). Panels report nothing while a finger rests, which
  // would look like a fast start afterwards: the time in between is filled with the resting position.
  void add(double t, double x, double y) {
    if (!path_.empty()) {
      const Sample prev = path_.back();
      const double gap = t - prev.t;
      if (gap <= 0) {
        path_.back() = {prev.t, x, y};
        return;
      }
      if (gap > kSkipped * interval_) rest(prev, t - interval_);
      if (gap < kLongestInterval) interval_ += (gap - interval_) * (gap < interval_ ? 0.1 : 0.03);
      interval_ = std::max(interval_, kShortestInterval);
    }
    path_.push_back({t, x, y});
    while (path_.front().t < t - kKept) path_.pop_front();
  }

  // The position expected at `then`, asked at `now`: a parabola through the last kWindow ms. Steps of up
  // to a pixel or two are mostly noise of the panel; they fade out, so a resting finger does not tremble.
  Sample at(double now, double then) const {
    const Sample end = path_.back();
    if (now - end.t > 2 * kWindow) return {then, end.x, end.y};
    std::vector<Sample> s;
    for (const auto& p : path_)
      if (p.t > end.t - kWindow) s.push_back(p);
    // nothing new although a sample was due: the finger rests at its last position
    for (double t = end.t + interval_; t <= now - 0.5 * interval_ - kDelivery; t += interval_)
      s.push_back({t, end.x, end.y});
    const double from = s.back().t;
    const double ahead = std::min(then - from, kFarthest) / kUnit;
    if (s.size() < 4 || ahead <= 0) return {then, end.x, end.y};
    double m[5] = {}, bx[3] = {}, by[3] = {}, reach = 0;
    for (const auto& p : s) {
      if (p.t <= from - kWindow) continue;
      reach = std::max({reach, std::fabs(p.x - end.x), std::fabs(p.y - end.y)});
      const double u = (p.t - from) / kUnit;
      double q = 1;
      for (int i = 0; i < 5; i++, q *= u) {
        m[i] += q;
        if (i < 3) {
          bx[i] += q * (p.x - end.x);
          by[i] += q * (p.y - end.y);
        }
      }
    }
    double dx, dy;
    if (reach < kStill || !step(m, bx, ahead, &dx) || !step(m, by, ahead, &dy)) return {then, end.x, end.y};
    // A finger that just stopped dead has no parabola: not much farther than its latest speed takes it.
    const Sample* back = &s.front();
    for (const auto& p : s)
      if (p.t <= from - kLatest) back = &p;
    const double speed = std::hypot(end.x - back->x, end.y - back->y) / std::max(from - back->t, 1.0) * kUnit;
    const double most = kFaster * speed * ahead + kNoise, d = std::hypot(dx, dy);
    if (d > most) {
      dx *= most / d;
      dy *= most / d;
    }
    const double d2 = dx * dx + dy * dy, keep = d2 / (d2 + kNoise * kNoise);
    return {then, end.x + dx * keep, end.y + dy * keep};
  }

 private:
  static constexpr double kWindow = 52;  // ms looked back
  static constexpr double kKept = 120;
  static constexpr double kFarthest = 48;               // ms looked ahead at most
  static constexpr double kNoise = 2;                   // CSS px
  static constexpr double kLatest = 14, kFaster = 1.6;  // ms its latest speed is taken from; times that speed at most
  static constexpr double kStill = 0.75;                // CSS px: one step of the panel to and fro is no movement
  static constexpr double kLongestInterval = 21;        // ms between two samples of a moving finger
  static constexpr double kShortestInterval = 1;
  static constexpr double kSkipped = 2.2;  // intervals without a sample: the finger rested
  static constexpr double kDelivery = 4;   // ms from the panel to here
  static constexpr double kUnit = 10;      // ms; keeps the sums below in one order of magnitude

  void rest(const Sample& at, double until) {
    for (double t = std::max(at.t + interval_, until - kWindow); t <= until; t += interval_)
      path_.push_back({t, at.x, at.y});
  }

  // Least squares c0 + c1 u + c2 u^2; how far c1 u + c2 u^2 goes from 0 to `ahead`.
  static bool step(const double m[5], const double b[3], double ahead, double* out) {
    const double c00 = m[2] * m[4] - m[3] * m[3], c01 = m[2] * m[3] - m[1] * m[4], c02 = m[1] * m[3] - m[2] * m[2];
    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    if (std::fabs(det) < 1e-6) return false;
    const double c11 = m[0] * m[4] - m[2] * m[2], c12 = m[1] * m[2] - m[0] * m[3], c22 = m[0] * m[2] - m[1] * m[1];
    const double c1 = (c01 * b[0] + c11 * b[1] + c12 * b[2]) / det, c2 = (c02 * b[0] + c12 * b[1] + c22 * b[2]) / det;
    *out = c1 * ahead + c2 * ahead * ahead;
    return true;
  }

  std::deque<Sample> path_;
  double interval_ = 8;  // ms between samples of a moving finger: nearer the short gaps than the long ones
};

}  // namespace rt
