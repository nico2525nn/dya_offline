// SPDX-License-Identifier: GPL-3.0-or-later
// Pixel rows between the layouts images have and textures want. No GL calls: tested on the host.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rt {

// The GL enums' values (this header is also compiled without GL headers).
enum : unsigned {
  PX_ALPHA = 0x1906,
  PX_RGB = 0x1907,
  PX_RGBA = 0x1908,
  PX_LUMINANCE = 0x1909,
  PX_LUMINANCE_ALPHA = 0x190A
};

inline int channelsOf(unsigned format) {
  return format == PX_RGBA ? 4 : format == PX_RGB ? 3 : format == PX_LUMINANCE_ALPHA ? 2 : 1;
}

// The same rounding as Skia's premultiply.
inline uint8_t premul(unsigned c, unsigned a) { return (uint8_t)((c * a + 127) / 255); }

// w unpremultiplied RGBA pixels -> the bytes GL gets for them in format.
inline void convertRow(const uint8_t* s, int w, bool premultiply, unsigned format, uint8_t* d) {
  if (format == PX_RGBA && !premultiply) {
    memcpy(d, s, (size_t)w * 4);
    return;
  }
  for (int i = 0; i < w; i++, s += 4) {
    unsigned a = s[3];
    uint8_t c[3] = {s[0], s[1], s[2]};
    if (premultiply)
      for (auto& v : c) v = premul(v, a);
    switch (format) {
      case PX_RGBA: *d++ = c[0], *d++ = c[1], *d++ = c[2], *d++ = (uint8_t)a; break;
      case PX_RGB: *d++ = c[0], *d++ = c[1], *d++ = c[2]; break;
      case PX_LUMINANCE_ALPHA: *d++ = c[0], *d++ = (uint8_t)a; break;
      case PX_LUMINANCE: *d++ = c[0]; break;
      default:  // GL_ALPHA
        *d++ = (uint8_t)a;
    }
  }
}

}  // namespace rt
