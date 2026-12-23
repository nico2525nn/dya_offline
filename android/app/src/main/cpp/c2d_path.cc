// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas2D path geometry (no GL).
#include <algorithm>
#include <cmath>

#include "c2d.h"

namespace rt::c2d {

void addArc(std::vector<Sub>& path, const State& s, float x, float y, float r, float a0, float a1, bool ccw) {
  if (r < 0) return;
  const float TAU = 6.28318530718f;
  float sweep = a1 - a0;
  if (!ccw) {
    if (sweep >= TAU)
      sweep = TAU;
    else if (sweep < 0) {
      sweep = fmodf(sweep, TAU);
      if (sweep < 0) sweep += TAU;
    }
  } else {
    if (-sweep >= TAU)
      sweep = -TAU;
    else if (sweep > 0) {
      sweep = fmodf(sweep, TAU);
      if (sweep > 0) sweep -= TAU;
    }
  }
  float sc = sqrtf(fabsf(s.m[0] * s.m[3] - s.m[1] * s.m[2]));
  float rd = r * sc;
  float step = rd > 0.5f ? 2.0f * acosf(std::max(-1.f, 1.0f - 0.15f / rd)) : 1.0f;
  int n = std::max(1, std::min(512, (int)ceilf(fabsf(sweep) / step)));
  if (path.empty()) path.push_back(Sub());
  for (int i = 0; i <= n; i++) {
    float t = a0 + sweep * i / n;
    path.back().pts.push_back(xf(s, x + r * cosf(t), y + r * sinf(t)));
  }
}

void addFan(std::vector<float>& triangles, const Pt* p, size_t n) {
  for (size_t i = 1; i + 1 < n; i++)
    triangles.insert(triangles.end(), {p[0].x, p[0].y, p[i].x, p[i].y, p[i + 1].x, p[i + 1].y});
}

// ... with a consistent winding, so that non-zero fill unions overlapping parts (n <= 4)
static void addWound(std::vector<float>& triangles, Pt* p, size_t n) {
  float area = 0;
  for (size_t i = 0; i < n; i++) {
    const Pt &u = p[i], &w = p[(i + 1) % n];
    area += u.x * w.y - w.x * u.y;
  }
  if (area < 0) std::reverse(p, p + n);
  addFan(triangles, p, n);
}

void addStroke(std::vector<float>& triangles, const std::vector<Sub>& path, const State& s) {
  float sc = sqrtf(fabsf(s.m[0] * s.m[3] - s.m[1] * s.m[2]));
  float hw = s.lineWidth * sc * 0.5f;
  if (hw <= 0) return;
  auto addQuad = [&](Pt p, Pt q) {
    float dx = q.x - p.x, dy = q.y - p.y, l = sqrtf(dx * dx + dy * dy);
    if (l < 1e-6f) return;
    float nx = -dy / l * hw, ny = dx / l * hw;
    Pt quad[] = {{p.x + nx, p.y + ny}, {q.x + nx, q.y + ny}, {q.x - nx, q.y - ny}, {p.x - nx, p.y - ny}};
    addWound(triangles, quad, 4);
  };
  auto addDisc = [&](Pt p) {
    int n = std::max(8, (int)(hw * 2));
    auto corner = [&](int i) {
      float t = 6.2831853f * i / n;
      return Pt{p.x + hw * cosf(t), p.y + hw * sinf(t)};
    };
    Pt tri[3] = {corner(0), {}, corner(1)};
    for (int i = 2; i < n; i++) {
      tri[1] = tri[2];
      tri[2] = corner(i);
      addFan(triangles, tri, 3);
    }
  };
  for (auto& sub : path) {
    auto& p = sub.pts;
    if (p.size() < 2) continue;
    size_t n = p.size();
    for (size_t i = 0; i + 1 < n; i++) addQuad(p[i], p[i + 1]);
    bool closed = sub.closed;
    // joins
    for (size_t i = 1; i + (closed ? 0 : 1) < n + (closed ? 1 : 0); i++) {
      Pt prev = p[(i - 1) % n], cur = p[i % n], next = p[(i + 1) % n];
      if (s.lineJoin == JOIN_ROUND) {
        addDisc(cur);
        continue;
      }
      float d1x = cur.x - prev.x, d1y = cur.y - prev.y, d2x = next.x - cur.x, d2y = next.y - cur.y;
      float l1 = sqrtf(d1x * d1x + d1y * d1y), l2 = sqrtf(d2x * d2x + d2y * d2y);
      if (l1 < 1e-6f || l2 < 1e-6f) continue;
      d1x /= l1;
      d1y /= l1;
      d2x /= l2;
      d2y /= l2;
      float cross = d1x * d2y - d1y * d2x;
      if (fabsf(cross) < 1e-6f) continue;
      float side = cross > 0 ? -1.f : 1.f;  // outer side of the turn
      Pt a1 = {cur.x - d1y * hw * side, cur.y + d1x * hw * side},
         a2 = {cur.x - d2y * hw * side, cur.y + d2x * hw * side};
      Pt join[4] = {cur, a1, a2};
      size_t corners = 3;
      if (s.lineJoin == JOIN_MITER) {
        float cosT = d1x * d2x + d1y * d2y;
        float miterLen = 1.0f / sqrtf(std::max(1e-6f, (1 - cosT) / 2));  // 1/sin(theta/2)
        if (miterLen <= s.miterLimit) {
          float mx = (-d1y - d2y) * side, my = (d1x + d2x) * side;
          float ml = sqrtf(mx * mx + my * my);
          if (ml > 1e-6f) {
            mx /= ml;
            my /= ml;
            join[2] = {cur.x + mx * hw * miterLen, cur.y + my * hw * miterLen};
            join[3] = a2;
            corners = 4;
          }
        }
      }
      addWound(triangles, join, corners);
    }
    if (!closed && s.lineCap != CAP_BUTT) {
      Pt ends[2][2] = {{p[0], p[1]}, {p[n - 1], p[n - 2]}};
      for (auto& e : ends) {
        if (s.lineCap == CAP_ROUND) {
          addDisc(e[0]);
          continue;
        }
        float dx = e[0].x - e[1].x, dy = e[0].y - e[1].y, l = sqrtf(dx * dx + dy * dy);
        if (l < 1e-6f) continue;
        dx = dx / l * hw;
        dy = dy / l * hw;
        Pt q = {e[0].x + dx, e[0].y + dy};
        addQuad(e[0], q);
      }
    }
  }
}

}  // namespace rt::c2d
