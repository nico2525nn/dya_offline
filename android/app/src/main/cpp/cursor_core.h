// SPDX-License-Identifier: GPL-3.0-or-later
// The bat cursor (cursor.cc) as far as it is only arithmetic: which way it is shown on a device, where it is for a
// finger, and what is written into its buffer. Without Android, tools/test/cpp/cursor_test.cc goes through it.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rt {

// page: drawn with the frame. front: in one buffer that is written while the display shows it. turns: in two, shown in
// turn.
enum class CursorWay { page, front, turns };

struct CursorFacts {
  int api = 0;            // Android's
  const char* soc = "";   // ro.soc.model
  bool layers = false;    // there are SurfaceControl layers for the window
  bool unwanted = false;  // the player wants it as the game has it
  bool cannot = false;    // something failed before
  int asked = -1;         // a CursorWay to try (gDiag.cursorWay); -1: none
};

// Whether the display of this device shows what is written into a buffer it already has. Android knows a usage for that
// (FRONT_BUFFER, 13), but says no to it even where it works, and nothing here can see the panel. With one buffer the
// cursor stood still and shook on a Redmi Note 9T (Android 12). So that only where it has been looked at: Snapdragon
// 888 (Xperia 5 III) and Helio G99, both with Android 13.
inline bool looksAgain(int api, const char* soc) {
  return api >= 33 && (!strncmp(soc, "SM8350", 6) || !strncmp(soc, "MT6789", 6));
}

inline CursorWay cursorWay(const CursorFacts& f) {
  if (f.unwanted || f.cannot || !f.layers) return CursorWay::page;
  if (f.asked >= 0) return (CursorWay)std::min(f.asked, 2);
  return looksAgain(f.api, f.soc) ? CursorWay::front : CursorWay::turns;
}

struct CursorPlace {
  int canvas = -1;
  float x = 0, y = 0, size = 0;          // its middle and side, CSS px
  float k = 0, fx = 0, fy = 0;           // k: how far it goes with the finger, from (fx, fy) on; 0: not at all
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // limits of the middle
  int64_t touch = 0;                     // which finger: see touchKey
  float density = 1;                     // window px per CSS px

  int64_t follows() const { return canvas >= 0 && k > 0 ? touch : 0; }  // 0: no finger

  // The middle for a finger that is at (atX, atY), CSS px; else where the page has it. Window px.
  void middle(bool finger, float atX, float atY, float* outX, float* outY) const {
    *outX = x;
    *outY = y;
    if (finger) {
      *outX = std::max(x0, std::min(x1, x + (atX - fx) * k));
      *outY = std::max(y0, std::min(y1, y + (atY - fy) * k));
    }
    *outX *= density;
    *outY *= density;
  }
};

struct Box {
  int l = 0, t = 0, r = 0, b = 0;

  bool empty() const { return l >= r || t >= b; }

  bool operator==(const Box& o) const { return l == o.l && t == o.t && r == o.r && b == o.b; }

  Box in(const Box& o) const { return {std::max(l, o.l), std::max(t, o.t), std::min(r, o.r), std::min(b, o.b)}; }

  bool holds(const Box& o) const { return l <= o.l && t <= o.t && r >= o.r && b >= o.b; }

  // Both of them, and what lies between.
  Box with(const Box& o) const {
    if (empty() || o.empty()) return empty() ? o : *this;
    return {std::min(l, o.l), std::min(t, o.t), std::max(r, o.r), std::max(b, o.b)};
  }
};

// The part of the window all of it can be in. Without limits it goes anywhere: `room` px around it then.
inline Box cursorArea(const CursorPlace& c, float room, int windowW, int windowH) {
  const float d = c.density, half = c.size / 2 * d;
  auto range = [&](float at, float lo, float hi, int end, int* from, int* to) {
    lo = std::max(lo * d, at * d - room) - half;
    hi = std::min(hi * d, at * d + room) + half;
    *from = std::max(0, (int)std::floor(lo));
    *to = std::min(end, (int)std::ceil(hi));
  };
  Box b;
  range(c.x, c.x0, c.x1, windowW, &b.l, &b.r);
  range(c.y, c.y0, c.y1, windowH, &b.t, &b.b);
  return b;
}

// How a buffer is turned when it is shown (ANATIVEWINDOW_TRANSFORM_ROTATE_*).
constexpr int kTurn180 = 3, kTurn90 = 4, kTurn270 = 7;

// Where a square with its corner at (x, y) of the shown picture lies in the w x h buffer.
inline void turnedCorner(int x, int y, int side, int transform, int w, int h, int* u, int* v) {
  *u = x;
  *v = y;
  if (transform == kTurn90)
    *u = y, *v = h - x - side;
  else if (transform == kTurn270)
    *u = w - y - side, *v = x;
  else if (transform == kTurn180)
    *u = w - x - side, *v = h - y - side;
}

// A square drawing, of which only the part that has something in it is kept.
struct CursorPicture {
  std::vector<uint32_t> px;
  int side = 0;
  Box at;

  bool operator==(const CursorPicture& o) const { return side == o.side && at == o.at && px == o.px; }
};

// line(y): row y of the drawing
template <class Line>
void takeContents(int side, Line line, CursorPicture* to) {
  Box at = {side, side, 0, 0};
  for (int y = 0; y < side; y++) {
    const uint32_t* p = line(y);
    int l = 0, r = side;
    while (l < side && !p[l]) l++;
    if (l == side) continue;
    while (!p[r - 1]) r--;
    at = {std::min(at.l, l), std::min(at.t, y), std::max(at.r, r), y + 1};
  }
  if (at.empty()) at = {};
  to->side = side;
  to->at = at;
  to->px.resize((size_t)(at.r - at.l) * (at.b - at.t));
  for (int y = at.t; y < at.b; y++)
    memcpy(to->px.data() + (size_t)(y - at.t) * (at.r - at.l), line(y) + at.l, (at.r - at.l) * 4);
}

// The picture goes from `old` to `now` in a buffer that somebody may be reading: each pixel from the old one to the new
// one in one write, never through nothing. (u, v): where the corner of the picture's contents is, or would be, `now` is
// what of them is in the buffer.
inline void movePicture(
    uint32_t* mem, int stride, const Box& old, const Box& now, const CursorPicture& p, int u, int v) {
  const Box all = old.with(now);
  const int pw = p.at.r - p.at.l;
  for (int row = all.t; row < all.b; row++) {
    uint32_t* line = mem + (size_t)row * stride;
    if (row < now.t || row >= now.b) {
      if (row >= old.t && row < old.b) memset(line + old.l, 0, (old.r - old.l) * 4);
      continue;
    }
    if (all.l < now.l) memset(line + all.l, 0, (now.l - all.l) * 4);
    memcpy(line + now.l, p.px.data() + (size_t)(row - v) * pw + (now.l - u), (now.r - now.l) * 4);
    if (now.r < all.r) memset(line + now.r, 0, (all.r - now.r) * 4);
  }
}

// The picture as large as it is on the window (m x m): between the middles of pixels, as the display or the GPU would
// do it.
inline void enlarge(const CursorPicture& of, int m, CursorPicture* out) {
  const std::vector<uint32_t>& from = of.px;
  const Box& at = of.at;
  const int n = of.side;
  if (m == n || at.empty()) {
    *out = of;
    out->side = m;
    return;
  }
  const float step = (float)n / m;
  auto reach = [&](int lo, int hi, int* a, int* b) {  // a pixel more than has something in it at each end
    *a = std::max(0, (int)std::floor((lo - 1) / step));
    *b = std::min(m, (int)std::ceil((hi + 1) / step));
  };
  Box o;
  reach(at.l, at.r, &o.l, &o.r);
  reach(at.t, at.b, &o.t, &o.b);
  const int w = at.r - at.l;

  struct Place {
    int a, b;    // the two pixels
    uint32_t k;  // of the second, 0..256
  };

  auto place = [&](int i) {
    const float p = std::max(0.f, std::min(n - 1.f, (i + .5f) * step - .5f));
    const int a = (int)p;
    return Place{a, std::min(a + 1, n - 1), (uint32_t)lroundf((p - a) * 256)};
  };
  std::vector<Place> xs;
  for (int x = o.l; x < o.r; x++) {
    Place h = place(x);
    h.a = std::clamp(h.a - at.l + 1, 0, w + 1);  // in `mixed`
    h.b = std::clamp(h.b - at.l + 1, 0, w + 1);
    xs.push_back(h);
  }
  out->px.resize((size_t)(o.r - o.l) * (o.b - o.t));
  uint32_t* to = out->px.data();

  using Four = uint16_t __attribute__((vector_size(8)));  // a pixel
  using Wide = uint32_t __attribute__((vector_size(16)));
  // two lines made one, 256 times too large, with a pixel of nothing at each end
  static std::vector<Four> mixed;
  mixed.assign(w + 2, Four{});
  const std::vector<uint32_t> nothing(w);
  auto line = [&](int y) {
    return (const uint8_t*)(y < at.t || y >= at.b ? nothing.data() : from.data() + (size_t)(y - at.t) * w);
  };
  for (int y = o.t; y < o.b; y++) {
    const Place v = place(y);
    const uint8_t *p = line(v.a), *q = line(v.b);
    uint16_t* m = (uint16_t*)(mixed.data() + 1);
    const uint16_t kq = v.k, kp = 256 - v.k;
    for (int i = 0; i < w * 4; i++) m[i] = p[i] * kp + q[i] * kq;
    for (const Place& h : xs) {
      const Wide sum = __builtin_convertvector(mixed[h.a], Wide) * (256 - h.k) +
                       __builtin_convertvector(mixed[h.b], Wide) * h.k + (1u << 15);
      const auto c = __builtin_convertvector(sum >> 16, uint8_t __attribute__((vector_size(4))));
      memcpy(to++, &c, 4);
    }
  }
  out->side = m;
  out->at = o;
}

}  // namespace rt
