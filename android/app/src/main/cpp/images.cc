// SPDX-License-Identifier: GPL-3.0-or-later
// Images: decoded by the platform (Host.java), uploaded a few rows at a time, and not kept decoded.
#include <android/bitmap.h>

#include <algorithm>
#include <cstring>

#include "pixels.h"
#include "runtime.h"

namespace rt {

static std::map<int, Image> gDecoding;  // under way: where the pixels come from

static void dropPixels(Image* img) {
  if (!img->bitmap) return;
  JNIEnv* e = env();
  static jmethodID recycle = e->GetMethodID(e->GetObjectClass(img->bitmap), "recycle", "()V");
  e->CallVoidMethod(img->bitmap, recycle);
  javaThrew(e, "recycle");
  e->DeleteGlobalRef(img->bitmap);
  img->bitmap = nullptr;
}

void imagesReset() {
  for (auto& kv : gRt->images) dropPixels(kv.second.get());
  gRt->images.clear();
  gDecoding.clear();
}

// The bytes to decode as a Java array (null: they cannot be read).
static jbyteArray source(JNIEnv* e, const Image& img) {
  std::string s;
  if (!img.file.empty() && !readGameFile(img.file, &s)) return nullptr;
  return img.file.empty() ? newBytes(e, img.encoded.data(), img.encoded.size()) : newBytes(e, s.data(), s.size());
}

void imageDecode(int id, std::string file, std::vector<uint8_t> encoded) {
  settleLater();
  Image& img = gDecoding[id];
  img.file = std::move(file);
  img.encoded = std::move(encoded);
  JNIEnv* e = env();
  jbyteArray b = source(e, img);
  callHost("decodeImage", "(I[B)V", (jint)id, b);
  if (b) e->DeleteLocalRef(b);
}

Image* imageDecoded(int id, jobject bitmap) {
  auto it = gDecoding.find(id);
  if (it == gDecoding.end()) return nullptr;
  auto img = std::make_unique<Image>(std::move(it->second));
  gDecoding.erase(it);
  AndroidBitmapInfo info;
  if (!bitmap || AndroidBitmap_getInfo(env(), bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888)
    return nullptr;
  img->w = (int)info.width;
  img->h = (int)info.height;
  img->bitmap = env()->NewGlobalRef(bitmap);
  Image* r = img.get();
  gRt->images[id] = std::move(img);
  return r;
}

void imageFree(int id) {
  Image* img = imageById(id);
  if (!img) return;
  dropPixels(img);
  if (img->premulTex) glDeleteTextures(1, &img->premulTex);
  gRt->images.erase(id);
}

// Decodes again, on this thread, what was dropped.
static bool decodeAgain(Image* img) {
  JNIEnv* e = env();
  double t0 = monoMs();
  jbyteArray b = source(e, *img);
  static jmethodID decode =
      e->GetMethodID(e->GetObjectClass(hostObject()), "decodeNow", "([B)Landroid/graphics/Bitmap;");
  jobject bmp = b ? e->CallObjectMethod(hostObject(), decode, b) : nullptr;
  if (b) e->DeleteLocalRef(b);
  if (javaThrew(e, "decodeNow") || !bmp) {
    LOGE("an image cannot be decoded again");
    return false;
  }
  img->bitmap = e->NewGlobalRef(bmp);
  e->DeleteLocalRef(bmp);
  if (gDebugLog) LOGI("image %dx%d decoded again in %.1f ms", img->w, img->h, monoMs() - t0);
  return true;
}

bool imageUpload(
    Image* img, GLenum target, GLint level, bool define, GLint internalFormat, int x, int y, PixelLayout l) {
  if (!img->bitmap && !decodeAgain(img)) return false;
  settleLater();
  JNIEnv* e = env();
  AndroidBitmapInfo info;
  void* px = nullptr;
  if (AndroidBitmap_getInfo(e, img->bitmap, &info) != 0 || (int)info.width != img->w || (int)info.height != img->h ||
      AndroidBitmap_lockPixels(e, img->bitmap, &px) != 0)
    return false;
  int w = img->w, h = img->h, bpp = channelsOf(l.format);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  if (define) glTexImage2D(target, level, internalFormat, w, h, 0, l.format, GL_UNSIGNED_BYTE, nullptr);
  constexpr size_t kStrip = 1 << 20;  // bytes converted at a time
  int rows = std::max(1, (int)std::min((size_t)h, kStrip / ((size_t)w * bpp + 1)));
  std::vector<uint8_t> strip((size_t)rows * w * bpp);
  for (int r = 0; r < h; r += rows) {
    int n = std::min(rows, h - r);
    for (int i = 0; i < n; i++) {
      int from = l.flipY ? h - 1 - (r + i) : r + i;
      convertRow(
          (const uint8_t*)px + (size_t)from * info.stride, w, l.premultiply, l.format, &strip[(size_t)i * w * bpp]);
    }
    glTexSubImage2D(target, level, x, y + r, w, n, l.format, GL_UNSIGNED_BYTE, strip.data());
  }
  AndroidBitmap_unlockPixels(e, img->bitmap);
  dropPixels(img);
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
