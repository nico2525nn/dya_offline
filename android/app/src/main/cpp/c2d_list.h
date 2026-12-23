// SPDX-License-Identifier: GPL-3.0-or-later
// What a 2D canvas shows, as the list of quads and paths drawn since it was last cleared, and which
// part of it differs from an earlier list. The page draws its whole overlay again for every frame and
// mostly the same one: only the difference has to reach the GPU. Plain arithmetic, no Android:
// tools/test/cpp/c2d_list_test.cc runs it on the build machine.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rt::c2d {

struct Rect {  // whole pixels, y down; x1, y1 are outside
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

  bool empty() const { return x1 <= x0 || y1 <= y0; }

  int64_t area() const { return empty() ? 0 : (int64_t)(x1 - x0) * (y1 - y0); }

  bool touches(const Rect& r) const { return x0 < r.x1 && r.x0 < x1 && y0 < r.y1 && r.y0 < y1; }

  Rect with(const Rect& r) const {
    return {std::min(x0, r.x0), std::min(y0, r.y0), std::max(x1, r.x1), std::max(y1, r.y1)};
  }
};

enum OpKind : uint8_t { OP_IMAGE = 0, OP_TEXT = 1, OP_COLOR = 2, OP_FILL = 3 };

// One drawing step. Compared as bytes, so it has no gaps and everything is set.
struct Op {
  float p[8] = {};                // corners TL, TR, BL, BR (x, y); OP_FILL: unused
  float uv[4] = {};               // u0, v0, u1, v1
  float col[4] = {};              // premultiplied; images: factors
  float clamp[4] = {};            // where the texture may be sampled
  float aux = 0;                  // OP_TEXT: luminance for the gamma table, < 0: raw coverage
  uint32_t tex = 0;               // OP_IMAGE: GL texture
  uint32_t ver = 0;               // which contents of the texture (or the text atlas) the coordinates are for
  uint32_t first = 0, count = 0;  // OP_FILL: its triangles in List::tris (x, y pairs of floats)
  uint8_t kind = OP_COLOR, comp = 0, smooth = 1, evenOdd = 0;
  Rect box;  // the pixels it can change
};

static_assert(sizeof(Op) == (8 + 4 + 4 + 4 + 1 + 4 + 1 + 4) * 4, "no gaps");

struct List {
  std::vector<Op> ops;
  std::vector<float> tris;

  void clear() {
    ops.clear();
    tris.clear();
  }

  bool operator==(const List& o) const {
    return ops.size() == o.ops.size() && tris.size() == o.tris.size() &&
           (ops.empty() || !memcmp(ops.data(), o.ops.data(), ops.size() * sizeof(Op))) &&
           (tris.empty() || !memcmp(tris.data(), o.tris.data(), tris.size() * sizeof(float)));
  }
};

inline Rect pixelsOf(const float* xy, size_t points, int w, int h) {
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  for (size_t i = 0; i < points; i++) {
    x0 = std::min(x0, xy[2 * i]);
    x1 = std::max(x1, xy[2 * i]);
    y0 = std::min(y0, xy[2 * i + 1]);
    y1 = std::max(y1, xy[2 * i + 1]);
  }
  if (!(x0 <= x1 && y0 <= y1)) return {0, 0, w, h};  // NaN: no idea
  // a pixel more than the exact edges: the GPU rounds positions
  auto px = [](float v, int most) { return (int)std::clamp(v, 0.f, (float)most); };
  return {px(std::floor(x0) - 1, w), px(std::floor(y0) - 1, h), px(std::ceil(x1) + 1, w), px(std::ceil(y1) + 1, h)};
}

// The parts of a w x h canvas showing `from` that must be drawn again to show `to`: at most kMaxDamage
// rectangles that do not overlap; none: nothing changed. Outside of them the same steps are drawn in
// the same order in both lists, so the pixels are the same.
constexpr size_t kMaxDamage = 4;

class Damage {
 public:
  std::vector<Rect> rects;

  Damage(const List& from, const List& to, int w, int h) {
    size_t a0 = 0, b0 = 0, a1 = from.ops.size(), b1 = to.ops.size();
    while (a0 < a1 && b0 < b1 && same(from, a0, to, b0)) a0++, b0++;
    while (a0 < a1 && b0 < b1 && same(from, a1 - 1, to, b1 - 1)) a1--, b1--;
    const size_t n = a1 - a0, m = b1 - b0;
    if (n * m > 90000) {  // another picture altogether
      rects.push_back({0, 0, w, h});
      return;
    }
    // the longest common subsequence of what is left: its steps stay, all others count
    std::vector<uint32_t> ha(n), hb(m);
    for (size_t i = 0; i < n; i++) ha[i] = hash(from, a0 + i);
    for (size_t j = 0; j < m; j++) hb[j] = hash(to, b0 + j);
    std::vector<uint16_t> len((n + 1) * (m + 1), 0);
    auto at = [&](size_t i, size_t j) -> uint16_t& { return len[i * (m + 1) + j]; };
    auto equal = [&](size_t i, size_t j) { return ha[i] == hb[j] && same(from, a0 + i, to, b0 + j); };
    for (size_t i = n; i-- > 0;)
      for (size_t j = m; j-- > 0;) at(i, j) = equal(i, j) ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
    size_t i = 0, j = 0;
    while (i < n || j < m) {
      if (i < n && j < m && equal(i, j))
        i++, j++;
      else if (j == m || (i < n && at(i + 1, j) >= at(i, j + 1)))
        add(from.ops[a0 + i++].box);
      else
        add(to.ops[b0 + j++].box);
    }
    int64_t sum = 0;
    for (auto& r : rects) sum += r.area();
    if (sum * 10 > (int64_t)w * h * 7) rects.assign(1, {0, 0, w, h});  // starting from a cleared canvas is cheaper
  }

 private:
  // `first` differs when an earlier path has other points
  static bool same(const List& a, size_t i, const List& b, size_t j) {
    Op x = a.ops[i], y = b.ops[j];
    if (x.kind == OP_FILL && y.kind == OP_FILL && x.count == y.count) {
      if (x.count && memcmp(&a.tris[x.first], &b.tris[y.first], x.count * sizeof(float))) return false;
      x.first = y.first = 0;
    }
    return !memcmp(&x, &y, sizeof(Op));
  }

  static uint32_t hash(const List& l, size_t i) {
    Op o = l.ops[i];
    o.first = 0;
    uint32_t w[sizeof(Op) / 4], h = 2166136261u;
    memcpy(w, &o, sizeof w);
    for (uint32_t v : w) h = (h ^ v) * 16777619u;
    return h;
  }

  void add(Rect r) {
    if (r.empty()) return;
    merge(r);
    while (rects.size() > kMaxDamage) {  // the two that waste the least together
      size_t bi = 0, bj = 1;
      int64_t best = INT64_MAX;
      for (size_t i = 0; i < rects.size(); i++)
        for (size_t j = i + 1; j < rects.size(); j++) {
          int64_t waste = rects[i].with(rects[j]).area() - rects[i].area() - rects[j].area();
          if (waste < best) best = waste, bi = i, bj = j;
        }
      Rect u = rects[bi].with(rects[bj]);
      rects.erase(rects.begin() + bj);
      rects.erase(rects.begin() + bi);
      merge(u);
    }
  }

  // Overlapping ones become one: a step drawn twice in the same place would blend twice.
  void merge(Rect r) {
    for (size_t i = 0; i < rects.size();) {
      if (rects[i].touches(r)) {
        r = r.with(rects[i]);
        rects.erase(rects.begin() + i);
        i = 0;
      } else
        i++;
    }
    rects.push_back(r);
  }
};

// Where a part of a cw x ch canvas is in a w x h buffer that has the canvas stretched and turned the way
// compDrawTurned (compositor.cc) does it; with the pixels around it that its edge is blended into.
// turn: ANATIVEWINDOW_TRANSFORM_ROTATE_90 (4), _180 (3), _270 (7). x0, y0 of the buffer: its first pixel in memory.
inline Rect turnedArea(const Rect& r, int cw, int ch, int turn, int w, int h) {
  const int pw = turn == 3 ? w : h, ph = turn == 3 ? h : w;  // the picture upright
  auto px = [](int v, int from, int to, int more) {
    double x = (double)v * to / from;
    return std::clamp(more < 0 ? (int)std::floor(x) + more : (int)std::ceil(x) + more, 0, to);
  };
  const int x0 = px(r.x0 - 1, cw, pw, -1), x1 = px(r.x1 + 1, cw, pw, 1);
  const int y0 = px(r.y0 - 1, ch, ph, -1), y1 = px(r.y1 + 1, ch, ph, 1);
  if (turn == 4) return {y0, pw - x1, y1, pw - x0};
  if (turn == 7) return {ph - y1, x0, ph - y0, x1};
  return {pw - x1, ph - y1, pw - x0, ph - y0};
}

}  // namespace rt::c2d
