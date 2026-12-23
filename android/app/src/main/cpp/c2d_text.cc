// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas2D text: measured and rasterized by the platform (Host.measureText / rasterText), cached in
// the text atlas (shelf packing).
#include <android/bitmap.h>

#include <algorithm>
#include <unordered_map>

#include "c2d.h"

namespace rt::c2d {

static std::unordered_map<std::string, TextEntry> gText;
static int gShelfX = 0, gShelfY = 0, gShelfH = 0;
static std::unordered_map<std::string, float> gMeasure;
static jmethodID gMeasureId = nullptr, gRasterId = nullptr;

void textReset() {
  gText.clear();
  gMeasure.clear();
  gShelfX = gShelfY = gShelfH = 0;
  gMeasureId = gRasterId = nullptr;
}

static void appendF(std::string& k, float f) { k.append((const char*)&f, sizeof f); }

float measure(const std::string& text, float px, bool bold, float letter) {
  std::string k = text;
  k.push_back('\0');
  appendF(k, px);
  appendF(k, letter);
  k.push_back(bold ? 'b' : 'n');
  auto it = gMeasure.find(k);
  if (it != gMeasure.end()) return it->second;
  JNIEnv* e = env();
  if (!gMeasureId)
    gMeasureId = e->GetMethodID(e->GetObjectClass(hostObject()), "measureText", "(Ljava/lang/String;FZF)F");
  jstring s = jstr(e, text);
  float w = e->CallFloatMethod(hostObject(), gMeasureId, s, px, (jboolean)bold, letter);
  e->DeleteLocalRef(s);
  if (javaThrew(e, "measureText")) return 0;  // not cached: it may work next time
  if (gMeasure.size() > 8192) gMeasure.clear();
  gMeasure.emplace(std::move(k), w);
  return w;
}

// The text's bitmap in the atlas, rasterized at size px with a quarter-pixel pen offset (fx, fy).
TextEntry textEntry(const std::string& text, float px, bool bold, float letter, float fx, float fy) {
  std::string k = text;
  k.push_back('\0');
  appendF(k, px);
  appendF(k, letter);
  appendF(k, fx);
  appendF(k, fy);
  k.push_back(bold ? 'b' : 'n');
  auto it = gText.find(k);
  if (it != gText.end()) return it->second;
  JNIEnv* e = env();
  if (!gRasterId)
    gRasterId = e->GetMethodID(
        e->GetObjectClass(hostObject()), "rasterText", "(Ljava/lang/String;FZFFF[F)Landroid/graphics/Bitmap;");
  jstring s = jstr(e, text);
  jfloatArray meta = e->NewFloatArray(2);
  jobject bmp = e->CallObjectMethod(hostObject(), gRasterId, s, px, (jboolean)bold, letter, fx, fy, meta);
  e->DeleteLocalRef(s);
  TextEntry t;
  if (javaThrew(e, "rasterText")) {
    e->DeleteLocalRef(meta);
    return t;
  }  // this text is not drawn this time
  if (bmp) {
    float mo[2];
    e->GetFloatArrayRegion(meta, 0, 2, mo);
    t.ox = mo[0];
    t.oy = mo[1];
    AndroidBitmapInfo info;
    void* p = nullptr;
    if (AndroidBitmap_getInfo(e, bmp, &info) == 0 && (int)info.width + 2 <= kAtlas && (int)info.height + 2 <= kAtlas &&
        AndroidBitmap_lockPixels(e, bmp, &p) == 0) {
      t.w = info.width;
      t.h = info.height;
      // shelf packing with a 1-texel gap; when full, start over (pending text is drawn first)
      if (gShelfX + t.w + 1 > kAtlas) {
        gShelfX = 0;
        gShelfY += gShelfH + 1;
        gShelfH = 0;
      }
      if (gShelfY + t.h + 1 > kAtlas) {
        c2dFlush();
        gText.clear();
        gShelfX = gShelfY = gShelfH = 0;
      }
      t.x = gShelfX;
      t.y = gShelfY;
      gShelfX += t.w + 1;
      gShelfH = std::max(gShelfH, t.h);
      atlasUpload(t.x, t.y, t.w, t.h, (int)info.stride, p);
      AndroidBitmap_unlockPixels(e, bmp);
      t.ok = true;
    }
    e->DeleteLocalRef(bmp);
  }
  e->DeleteLocalRef(meta);
  gText.emplace(std::move(k), t);
  return t;
}

}  // namespace rt::c2d
