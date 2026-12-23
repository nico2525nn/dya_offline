// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for android/app/src/main/cpp/c2d_list.h: after redrawing only what
// Damage names, a canvas must look exactly as if everything had been drawn
// again.
#include "../../../android/app/src/main/cpp/c2d_list.h"

#include <cstdio>
#include <cstdlib>
#include <random>

using namespace rt::c2d;

static int failures = 0;

#define CHECK(c)                                  \
  do {                                            \
    if (!(c)) {                                   \
      printf("FAIL line %d: %s\n", __LINE__, #c); \
      failures++;                                 \
    }                                             \
  } while (0)

constexpr int W = 64, H = 48;

static Op quad(int x, int y, int w, int h, float shade, uint32_t tex = 0) {
  Op o;
  const float p[8] = {
      (float)x, (float)y, (float)(x + w), (float)y, (float)x, (float)(y + h), (float)(x + w), (float)(y + h)};
  memcpy(o.p, p, sizeof p);
  o.col[0] = shade;
  o.tex = tex;
  o.box = pixelsOf(p, 4, W, H);
  return o;
}

static void path(List& l, int x, int y, int w, int h, float shade) {
  Op o;
  const float t[6] = {(float)x, (float)y, (float)(x + w), (float)y, (float)x, (float)(y + h)};
  o.kind = OP_FILL;
  o.col[0] = shade;
  o.first = l.tris.size();
  o.count = 6;
  o.box = pixelsOf(t, 3, W, H);
  l.tris.insert(l.tris.end(), t, t + 6);
  l.ops.push_back(o);
}

// Drawing is order dependent (like blending): every step mixes the pixel with
// what was there.
struct Picture {
  std::vector<uint32_t> px = std::vector<uint32_t>(W * H, 0);

  void draw(const List& l, const Rect& in) {
    for (int y = in.y0; y < in.y1; y++)
      for (int x = in.x0; x < in.x1; x++) px[y * W + x] = 0;
    for (const Op& o : l.ops) {
      const float* p = o.kind == OP_FILL ? &l.tris[o.first] : o.p;
      const int right = 2, bottom = 5;
      uint32_t id;
      memcpy(&id, &o.col[0], 4);
      id = id * 31 + o.tex;
      for (int y = std::max(in.y0, (int)p[1]); y < std::min(in.y1, (int)p[bottom]); y++)
        for (int x = std::max(in.x0, (int)p[0]); x < std::min(in.x1, (int)p[right]); x++)
          px[y * W + x] = (px[y * W + x] ^ id) * 16777619u + 1;
    }
  }
};

static void check(const List& from, const List& to) {
  Damage d(from, to, W, H);
  CHECK(d.rects.size() <= kMaxDamage);
  for (size_t i = 0; i < d.rects.size(); i++) {
    const Rect& r = d.rects[i];
    CHECK(!r.empty() && r.x0 >= 0 && r.y0 >= 0 && r.x1 <= W && r.y1 <= H);
    for (size_t j = i + 1; j < d.rects.size(); j++) CHECK(!r.touches(d.rects[j]));
  }
  Picture kept, fresh;
  kept.draw(from, {0, 0, W, H});
  for (auto& r : d.rects) kept.draw(to, r);
  fresh.draw(to, {0, 0, W, H});
  CHECK(kept.px == fresh.px);
}

// A canvas stretched and turned like compDrawTurned does it: changing a part of
// it may only change turnedArea.
static void checkTurned(std::mt19937& rnd, int turn) {
  auto n = [&](int most) { return (int)(rnd() % most); };
  const int cw = 8 + n(40), ch = 8 + n(40), w = 8 + n(70), h = 8 + n(70);
  std::vector<float> src(cw * ch);
  for (auto& v : src) v = n(1000);
  auto draw = [&] {
    std::vector<float> out(w * h);
    for (int j = 0; j < h; j++)
      for (int i = 0; i < w; i++) {
        const float x = (i + .5f) / w, y = (j + .5f) / h;
        const float u = turn == 4 ? 1 - y : turn == 7 ? y : 1 - x, t = turn == 4 ? x : turn == 7 ? 1 - x : 1 - y;
        const float sx = u * cw - .5f, sy = t * ch - .5f, fx = sx - floorf(sx), fy = sy - floorf(sy);
        auto at = [&](int a, int b) { return src[std::clamp(b, 0, ch - 1) * cw + std::clamp(a, 0, cw - 1)]; };
        const int a = (int)floorf(sx), b = (int)floorf(sy);
        out[j * w + i] = (at(a, b) * (1 - fx) + at(a + 1, b) * fx) * (1 - fy) +
                         (at(a, b + 1) * (1 - fx) + at(a + 1, b + 1) * fx) * fy;
      }
    return out;
  };
  const auto before = draw();
  Rect r = {n(cw), n(ch), 0, 0};
  r.x1 = r.x0 + 1 + n(cw - r.x0), r.y1 = r.y0 + 1 + n(ch - r.y0);
  for (int y = r.y0; y < r.y1; y++)
    for (int x = r.x0; x < r.x1; x++) src[y * cw + x] += 5000;
  const auto after = draw();
  const Rect a = turnedArea(r, cw, ch, turn, w, h);
  CHECK(a.x0 >= 0 && a.y0 >= 0 && a.x1 <= w && a.y1 <= h);
  int outside = 0;
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++)
      if (before[j * w + i] != after[j * w + i] && !(i >= a.x0 && i < a.x1 && j >= a.y0 && j < a.y1)) outside++;
  CHECK(outside == 0);
  // and it is not much more than that
  const float sx = (float)(turn == 3 ? w : h) / cw, sy = (float)(turn == 3 ? h : w) / ch;
  CHECK(a.area() <= ((r.x1 - r.x0 + 2) * sx + 4) * ((r.y1 - r.y0 + 2) * sy + 4));
}

int main() {
  // nothing changed, nothing to draw
  List a;
  for (int i = 0; i < 10; i++) a.ops.push_back(quad(i * 5, 3, 4, 4, i));
  path(a, 5, 20, 10, 10, 1);
  CHECK(a == a);
  CHECK(Damage(a, a, W, H).rects.empty());
  CHECK(Damage(List(), List(), W, H).rects.empty());

  // one moved step: where it was and where it is, not the rest
  List b = a;
  b.ops[2] = quad(12, 30, 4, 4, 2);
  CHECK(!(a == b));
  auto moved = Damage(a, b, W, H).rects;
  CHECK(moved.size() == 2);
  int64_t area = 0;
  for (auto& r : moved) area += r.area();
  CHECK(area == 2 * 6 * 6);
  check(a, b);

  // the same picture from another texture version is another picture
  List v = a;
  v.ops[4].ver = 7;
  CHECK(Damage(a, v, W, H).rects.size() == 1);

  // an earlier path with more points moves the later ones in the list, not on
  // the screen
  List c, e;
  path(c, 2, 2, 5, 5, 1);
  path(c, 30, 30, 8, 8, 2);
  e.tris.assign(4, 0.f);
  path(e, 2, 2, 5, 5, 1);
  path(e, 30, 30, 8, 8, 2);
  CHECK(Damage(c, e, W, H).rects.empty());

  // changed points with the same step around them
  List f = c;
  f.tris[6] += 1;
  CHECK(Damage(c, f, W, H).rects.size() == 1);

  // a cleared canvas, and one that is all new
  check(a, List());
  check(List(), a);

  // positions outside and not a number
  const float out[4] = {-100, -100, -50, -50}, nan[4] = {NAN, 0, NAN, 1};
  CHECK(pixelsOf(out, 2, W, H).empty());
  CHECK(pixelsOf(nan, 2, W, H).area() == W * H);

  // random edits: insert, remove, change, swap
  std::mt19937 rnd(1);
  auto n = [&](int most) { return (int)(rnd() % most); };
  auto step = [&](List& l) {
    if (n(5))
      l.ops.push_back(quad(n(W), n(H), 1 + n(12), 1 + n(12), n(4), n(2)));
    else
      path(l, n(W), n(H), 1 + n(12), 1 + n(12), n(4));
  };
  for (int round = 0; round < 4000; round++) {
    List from;
    for (int i = n(25); i > 0; i--) step(from);
    List to = from;
    for (int edits = n(5); edits > 0; edits--) {
      size_t at = to.ops.empty() ? 0 : n(to.ops.size());
      step(to);
      Op fresh = to.ops.back();
      to.ops.pop_back();
      switch (n(4)) {
        case 0: to.ops.insert(to.ops.begin() + at, fresh); break;
        case 1:
          if (!to.ops.empty()) to.ops.erase(to.ops.begin() + at);
          break;
        case 2:
          if (!to.ops.empty()) to.ops[at] = fresh;
          break;
        default:
          if (!to.ops.empty()) std::swap(to.ops[at], to.ops[n(to.ops.size())]);
      }
    }
    check(from, to);
  }
  for (int round = 0; round < 1500; round++) checkTurned(rnd, round % 3 == 0 ? 3 : round % 3 == 1 ? 4 : 7);
  if (failures) return 1;
  printf("c2d list: ok\n");
  return 0;
}
