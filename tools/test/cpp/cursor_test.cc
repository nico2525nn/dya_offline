// SPDX-License-Identifier: GPL-3.0-or-later
// The bat cursor's arithmetic (cursor_core.h): which way a device gets, where the cursor is for a finger, and that its
// buffer has after any way it went what it would have if it were drawn there at once.
#include "../../../android/app/src/main/cpp/cursor_core.h"

#include <cstdio>
#include <random>

using namespace rt;

static int gBad = 0;

static void check(bool ok, const char* what) {
  printf("%s   cursor: %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) gBad++;
}

static void ways() {
  CursorFacts f;
  f.layers = true;
  auto way = [&](int api, const char* soc) {
    f.api = api;
    f.soc = soc;
    return cursorWay(f);
  };
  using W = CursorWay;
  // MT6853: Redmi Note 9T, on which one buffer stood still and shook. The same display with an older Android is not known.
  check(way(33, "SM8350") == W::front && way(34, "MT6789V/CD") == W::front && way(31, "MT6853V/ZA") == W::turns &&
            way(31, "SM8350") == W::turns && way(35, "MT6853V/ZA") == W::turns && way(30, "") == W::turns,
      "one buffer only where it was seen to work");
  bool page = true;
  for (int asked = -1; asked < 3; asked++) {
    CursorFacts a{33, "SM8350", true, false, false, asked}, b = a, c = a;
    a.unwanted = b.cannot = true;
    c.layers = false;
    for (auto& x : {a, b, c}) page &= cursorWay(x) == W::page;
  }
  check(page, "not wanted, not possible, no layers: as the game has it, whatever is asked for");
  f.asked = 1;
  check(way(31, "MT6853V/ZA") == W::front, "a way can be tried");
}

static void places() {
  CursorPlace c;
  c.canvas = 1, c.x = 100, c.y = 200, c.size = 50, c.k = .5f, c.fx = 10, c.fy = 20, c.x0 = 60, c.x1 = 140, c.y0 = 150,
  c.y1 = 260, c.touch = 7, c.density = 2.75f;
  float x, y;
  c.middle(false, 500, 500, &x, &y);
  bool ok = x == 275 && y == 550;
  c.middle(true, 30, 0, &x, &y);
  ok &= x == 110 * 2.75f && y == 190 * 2.75f;
  c.middle(true, 1000, -1000, &x, &y);
  ok &= x == 140 * 2.75f && y == 150 * 2.75f;
  check(ok, "half as far as the finger, up to the limits");
  check(c.follows() == 7 && (c.k = 0, c.follows() == 0) && (c.k = 1, c.canvas = -1, c.follows() == 0), "which finger");

  std::mt19937 r(1);
  auto any = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(r); };
  bool in = true;
  for (int i = 0; i < 20000; i++) {
    CursorPlace p;
    p.canvas = 1, p.density = any(1, 4), p.size = any(20, 200), p.x0 = any(0, 200), p.x1 = p.x0 + any(0, 200);
    p.y0 = any(200, 500), p.y1 = p.y0 + any(0, 200), p.x = any(p.x0, p.x1), p.y = any(p.y0, p.y1), p.k = .5f;
    const Box b = cursorArea(p, 1e9f, 1080, 2400);
    p.middle(true, any(-2000, 2000), any(-2000, 2000), &x, &y);
    const float h = p.size / 2 * p.density;
    in &= b.holds(Box{(int)std::ceil(x - h), (int)std::ceil(y - h), (int)(x + h), (int)(y + h)}.in({0, 0, 1080, 2400}));
  }
  check(in, "the buffer has room for every place it can go to");
}

static void turns() {
  // each pixel of a square goes where the display will look for it
  const int W = 40, H = 30, side = 7;
  bool ok = true;
  for (int turn : {0, kTurn90, kTurn180, kTurn270}) {
    const bool quarter = turn == kTurn90 || turn == kTurn270;
    const int w = quarter ? H : W, h = quarter ? W : H;  // the buffer; it is shown as W x H
    for (int x = 0; x + side <= W; x++)
      for (int y = 0; y + side <= H; y++) {
        int u, v;
        turnedCorner(x, y, side, turn, w, h, &u, &v);
        Box shown = {W, H, 0, 0};
        for (int bv : {v, v + side - 1})
          for (int bu : {u, u + side - 1}) {
            // a buffer pixel, turned clockwise by so much, is at
            const int sx = turn == kTurn90 ? h - 1 - bv : turn == kTurn180 ? w - 1 - bu : turn == kTurn270 ? bv : bu;
            const int sy = turn == kTurn90 ? bu : turn == kTurn180 ? h - 1 - bv : turn == kTurn270 ? w - 1 - bu : bv;
            shown = {std::min(shown.l, sx), std::min(shown.t, sy), std::max(shown.r, sx + 1), std::max(shown.b, sy + 1)};
          }
        ok &= shown == Box{x, y, x + side, y + side};
      }
  }
  check(ok, "in a buffer the display turns");
}

static CursorPicture drawing(int side, std::mt19937& r) {
  std::vector<uint32_t> px((size_t)side * side);
  const int l = r() % side, t = r() % side, w = 1 + r() % (side - l), h = 1 + r() % (side - t);
  for (int y = t; y < t + h; y++)
    for (int x = l; x < l + w; x++)
      if (r() % 3) {
        const uint32_t a = r() % 256;  // premultiplied
        px[(size_t)y * side + x] = a << 24 | (a ? r() % (a + 1) : 0) << 16 | (a ? r() % (a + 1) : 0) << 8 | a / 2;
      }
  CursorPicture p;
  takeContents(side, [&](int y) { return px.data() + (size_t)y * side; }, &p);
  bool ok = p.side == side;
  for (int y = 0; y < side; y++)
    for (int x = 0; x < side; x++) {
      const bool in = x >= p.at.l && x < p.at.r && y >= p.at.t && y < p.at.b;
      const uint32_t v = in ? p.px[(size_t)(y - p.at.t) * (p.at.r - p.at.l) + x - p.at.l] : 0;
      ok &= v == px[(size_t)y * side + x];
    }
  if (!ok) check(false, "what a drawing has in it");
  return p;
}

static void moves() {
  std::mt19937 r(2);
  const int W = 64, H = 48, stride = 70;
  bool ok = true;
  for (int run = 0; run < 200; run++) {
    std::vector<uint32_t> buf(stride * H), fresh;
    for (int y = 0; y < H; y++)
      for (int x = W; x < stride; x++) buf[y * stride + x] = 0xABCD;  // not ours
    Box old;
    CursorPicture p = drawing(3 + r() % 30, r);
    for (int step = 0; step < 30; step++) {
      if (r() % 5 == 0) p = drawing(3 + r() % 30, r);
      const int u = (int)(r() % 100) - 20, v = (int)(r() % 90) - 20;
      Box now = Box{u, v, u + p.at.r - p.at.l, v + p.at.b - p.at.t}.in({0, 0, W, H});
      if (now.empty() || r() % 10 == 0) now = {};  // also gone
      movePicture(buf.data(), stride, old, now, p, u, v);
      old = now;
      fresh.assign(stride * H, 0);
      for (int y = 0; y < H; y++)
        for (int x = 0; x < stride; x++)
          if (x >= W)
            fresh[y * stride + x] = 0xABCD;
          else if (x >= now.l && x < now.r && y >= now.t && y < now.b)
            fresh[y * stride + x] = p.px[(size_t)(y - v) * (p.at.r - p.at.l) + x - u];
      ok &= buf == fresh;
    }
  }
  check(ok, "moved, changed and gone: nothing of the old one stays, nothing else is touched");
}

static void sizes() {
  std::mt19937 r(3);
  int most = 0;
  bool same = true;
  for (int run = 0; run < 300; run++) {
    const CursorPicture p = drawing(5 + r() % 40, r);
    const int n = p.side, m = n + r() % 60;
    CursorPicture q;
    enlarge(p, m, &q);
    if (m == n) same &= q == p;
    auto from = [&](int x, int y, int c) {
      if (x < p.at.l || x >= p.at.r || y < p.at.t || y >= p.at.b) return 0.;
      return double(p.px[(size_t)(y - p.at.t) * (p.at.r - p.at.l) + x - p.at.l] >> c * 8 & 255);
    };
    for (int y = 0; y < m; y++)
      for (int x = 0; x < m; x++)
        for (int c = 0; c < 4; c++) {
          auto at = [&](int i) { return std::max(0., std::min(n - 1., (i + .5) * n / m - .5)); };
          const double fx = at(x), fy = at(y);
          const int a = (int)fx, b = (int)fy, a1 = std::min(a + 1, n - 1), b1 = std::min(b + 1, n - 1);
          const double want = (from(a, b, c) * (1 - fx + a) + from(a1, b, c) * (fx - a)) * (1 - fy + b) +
                              (from(a, b1, c) * (1 - fx + a) + from(a1, b1, c) * (fx - a)) * (fy - b);
          const bool in = x >= q.at.l && x < q.at.r && y >= q.at.t && y < q.at.b;
          const double got = in ? q.px[(size_t)(y - q.at.t) * (q.at.r - q.at.l) + x - q.at.l] >> c * 8 & 255 : 0;
          most = std::max(most, (int)std::ceil(std::abs(got - want)));
        }
  }
  check(same && most <= 2, "enlarged as a display would do it");
}

int main() {
  ways();
  places();
  turns();
  moves();
  sizes();
  return gBad ? 1 : 0;
}
