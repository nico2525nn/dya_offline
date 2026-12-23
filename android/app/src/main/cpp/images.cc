// SPDX-License-Identifier: GPL-3.0-or-later
// Decoded images (pictures.cc) on their way into textures: converted a few rows at a time, and not kept.
#include <algorithm>

#include "early.h"
#include "pixels.h"
#include "runtime.h"

namespace rt {

// Decodes again, on this thread, what was dropped or is premultiplied for good.
static bool decodeAgain(Image* img) {
  double t0 = monoMs();
  if (!pictureAgain(img)) {
    LOGE("an image cannot be decoded again");
    return false;
  }
  if (gDebugLog) LOGI("image %dx%d decoded again in %.1f ms", img->w, img->h, monoMs() - t0);
  return true;
}

bool imageUpload(
    Image* img, GLenum target, GLint level, bool define, GLint internalFormat, int x, int y, PixelLayout l) {
  const bool asDrawn = l.premultiply && l.format == GL_RGBA;  // what pictures made ahead for 2D canvases are
  if ((img->px.empty() || (img->premultiplied && !asDrawn)) && !decodeAgain(img)) return false;
  settleLater();
  if (img->premultiplied) l.premultiply = false;
  const int w = img->w, h = img->h, bpp = channelsOf(l.format);
  const uint8_t* px = img->px.data();
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  if (l.format == GL_RGBA && !l.premultiply && !l.flipY) {  // as it is
    if (define)
      glTexImage2D(target, level, internalFormat, w, h, 0, l.format, GL_UNSIGNED_BYTE, px);
    else
      glTexSubImage2D(target, level, x, y, w, h, l.format, GL_UNSIGNED_BYTE, px);
  } else {
    if (define) glTexImage2D(target, level, internalFormat, w, h, 0, l.format, GL_UNSIGNED_BYTE, nullptr);
    constexpr size_t kStrip = 1 << 20;  // bytes converted at a time
    const int rows = std::max(1, (int)std::min((size_t)h, kStrip / ((size_t)w * bpp + 1)));
    std::vector<uint8_t> strip((size_t)rows * w * bpp);
    for (int r = 0; r < h; r += rows) {
      const int n = std::min(rows, h - r);
      for (int i = 0; i < n; i++) {
        const int from = l.flipY ? h - 1 - (r + i) : r + i;
        convertRow(px + (size_t)from * w * 4, w, l.premultiply, l.format, &strip[(size_t)i * w * bpp]);
      }
      glTexSubImage2D(target, level, x, y + r, w, n, l.format, GL_UNSIGNED_BYTE, strip.data());
    }
  }
  img->px = std::vector<uint8_t>();
  return true;
}

GLuint imagePremulTexture(Image* img) {
  if (img->premulTex) return img->premulTex;
  webglRestoreState();
  glActiveTexture(GL_TEXTURE0);
  glGenTextures(1, &img->premulTex);
  glBindTexture(GL_TEXTURE_2D, img->premulTex);
  PixelLayout l;
  l.premultiply = true;
  imageUpload(img, GL_TEXTURE_2D, 0, true, GL_RGBA8, 0, 0, l);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return img->premulTex;
}

}  // namespace rt
