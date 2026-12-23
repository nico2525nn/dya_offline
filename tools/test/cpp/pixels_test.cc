// SPDX-License-Identifier: GPL-3.0-or-later
// Image rows as GL gets them (pixels.h): every value of colour and alpha, every format.
#include "../../../android/app/src/main/cpp/pixels.h"

#include <cstdio>
#include <vector>

using namespace rt;

static int gBad = 0;

static void check(bool ok, const char* what) {
  printf("%s   %s\n", ok ? "ok" : "FAILED", what);
  if (!ok) gBad++;
}

static std::vector<uint8_t> row(const std::vector<uint8_t>& px, bool premultiply, unsigned format) {
  int w = (int)px.size() / 4;
  std::vector<uint8_t> out((size_t)w * channelsOf(format) + 1, 0xEE);  // one more: nothing is written behind the row
  convertRow(px.data(), w, premultiply, format, out.data());
  if (out.back() != 0xEE) check(false, "written behind the row");
  out.pop_back();
  return out;
}

int main() {
  bool rounded = true, opaque = true;
  for (unsigned c = 0; c < 256; c++) {
    for (unsigned a = 0; a < 256; a++) {
      int off = (int)premul(c, a) * 255 - (int)(c * a);  // the nearest value
      if (off > 127 || off < -127) rounded = false;
    }
    if (premul(c, 255) != c || premul(c, 0) != 0) opaque = false;
  }
  check(rounded, "premultiply rounds to the nearest");
  check(opaque, "opaque stays, transparent is black");
  std::vector<uint8_t> px = {10, 20, 30, 255, 200, 100, 50, 128, 255, 255, 255, 0};
  using V = std::vector<uint8_t>;
  check(row(px, false, PX_RGBA) == px, "RGBA as it is");
  check(row(px, true, PX_RGBA) == V{10, 20, 30, 255, 100, 50, 25, 128, 0, 0, 0, 0}, "RGBA premultiplied");
  check(row(px, false, PX_RGB) == V{10, 20, 30, 200, 100, 50, 255, 255, 255}, "RGB");
  check(row(px, true, PX_RGB) == V{10, 20, 30, 100, 50, 25, 0, 0, 0}, "RGB premultiplied");
  check(row(px, false, PX_LUMINANCE_ALPHA) == V{10, 255, 200, 128, 255, 0}, "luminance and alpha");
  check(row(px, false, PX_LUMINANCE) == V{10, 200, 255}, "luminance is red");
  check(row(px, true, PX_ALPHA) == V{255, 128, 0}, "alpha");
  return gBad ? 1 : 0;
}
