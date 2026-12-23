// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas2D text: measured and rasterized by the platform (Host.measureText / rasterText), cached in
// the text atlas (shelf packing).
#include <android/bitmap.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "c2d.h"

namespace rt::c2d {

// ---- the page's strings

struct Known {
  v8::Global<v8::String> s;
  uint32_t id;
};

static std::unordered_multimap<int, Known> gStrings;  // by V8's hash of the characters
static uint32_t gNextId = 1;

uint32_t textId(v8::Isolate* iso, v8::Local<v8::String> s) {
  const int h = s->GetIdentityHash();
  auto r = gStrings.equal_range(h);
  for (auto it = r.first; it != r.second; ++it)
    if (it->second.s.Get(iso)->StringEquals(s)) return it->second.id;
  if (gStrings.size() > 8192) gStrings.clear();  // the numbers go on: nothing is mistaken for something else
  const uint32_t id = gNextId++;
  gStrings.emplace(h, Known{v8::Global<v8::String>(iso, s), id});
  return id;
}

// ---- what is known about them

struct Key {
  uint32_t text;
  float px, letter, fx;
  bool bold;

  bool operator==(const Key& o) const {
    return text == o.text && px == o.px && letter == o.letter && fx == o.fx && bold == o.bold;
  }
};

struct KeyHash {
  size_t operator()(const Key& k) const {
    uint32_t f[3];
    memcpy(f, &k.px, sizeof f);
    uint64_t h = k.text;
    for (uint32_t v : f) h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return (size_t)(h ^ (h >> 29)) + k.bold;
  }
};

static std::unordered_map<Key, TextEntry, KeyHash> gText;
static std::unordered_map<Key, Measured, KeyHash> gMeasure;
static int gShelfX = 0, gShelfY = 0, gShelfH = 0;
static jmethodID gMeasureId = nullptr, gRasterId = nullptr;

void textReset() {
  gStrings.clear();
  gText.clear();
  gMeasure.clear();
  gShelfX = gShelfY = gShelfH = 0;
  gMeasureId = gRasterId = nullptr;
}

Measured* measure(v8::Isolate* iso, v8::Local<v8::String> s, uint32_t id, const State& st) {
  const Key k = {id, st.font->px, st.spacing->px, 0, st.font->bold};
  auto it = gMeasure.find(k);
  if (it != gMeasure.end()) return &it->second;
  JNIEnv* e = env();
  if (!gMeasureId)
    gMeasureId = e->GetMethodID(e->GetObjectClass(hostObject()), "measureText", "(Ljava/lang/String;FZF)F");
  jstring js = jstr(e, str(iso, s));
  float w = e->CallFloatMethod(hostObject(), gMeasureId, js, k.px, (jboolean)k.bold, k.letter);
  e->DeleteLocalRef(js);
  if (javaThrew(e, "measureText")) return nullptr;  // it may work next time
  if (gMeasure.size() > 8192) gMeasure.clear();
  Measured& m = gMeasure[k];
  m.width = w;
  return &m;
}

TextEntry textEntry(v8::Isolate* iso, v8::Local<v8::String> s, uint32_t id, const State& st, float scale, float fx) {
  const Key k = {id, st.font->px * scale, st.spacing->px * scale, fx, st.font->bold};
  auto it = gText.find(k);
  if (it != gText.end()) return it->second;
  JNIEnv* e = env();
  if (!gRasterId)
    gRasterId = e->GetMethodID(
        e->GetObjectClass(hostObject()), "rasterText", "(Ljava/lang/String;FZFFF[F)Landroid/graphics/Bitmap;");
  jstring js = jstr(e, str(iso, s));
  jfloatArray meta = e->NewFloatArray(2);
  jobject bmp = e->CallObjectMethod(hostObject(), gRasterId, js, k.px, (jboolean)k.bold, k.letter, fx, 0.f, meta);
  e->DeleteLocalRef(js);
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
      // shelf packing with a 1-texel gap; when full, start over
      if (gShelfX + t.w + 1 > kAtlas) {
        gShelfX = 0;
        gShelfY += gShelfH + 1;
        gShelfH = 0;
      }
      if (gShelfY + t.h + 1 > kAtlas) {
        atlasRestarts();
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
  gText.emplace(k, t);
  return t;
}

}  // namespace rt::c2d
