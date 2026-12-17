// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas 2D over GLES: the subset the game uses (docs/native-runtime.md). Each canvas draws into a 4x
// multisampled framebuffer; paths are filled with stencil-then-cover (non-zero winding), images and
// text are textured quads. Text is rasterized by the platform (Android Paint, Skia) and cached.
#include <android/bitmap.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <unordered_map>

#include "rt.h"

namespace rt {

using v8::FunctionCallbackInfo;
using v8::Local;
using v8::Value;

struct Color { float r = 0, g = 0, b = 0, a = 1; std::string css = "#000000"; };

struct State {
  float m[6] = {1, 0, 0, 1, 0, 0};
  float alpha = 1;
  std::string comp = "source-over";
  Color fill, stroke;
  float lineWidth = 1, miterLimit = 10;
  std::string lineCap = "butt", lineJoin = "miter";
  std::string font = "10px sans-serif";
  float fontPx = 10;
  bool bold = false;
  std::string letterSpacing = "0px";
  float letterPx = 0;
  std::string textAlign = "start", textBaseline = "alphabetic";
  bool smoothing = true;
};

struct Pt { float x, y; };
struct Sub { std::vector<Pt> pts; bool closed = false; };

struct Canvas2D {
  Canvas* canvas;
  std::vector<State> stack;
  State s;
  std::vector<Sub> path;
};

static v8::Global<v8::FunctionTemplate> gTpl;
static GLuint gSolidProg = 0, gSolidVao = 0, gSolidVbo = 0;
static GLint uColor = -1;
static GLuint gTextProg = 0;
static GLint uTextColor = -1, uTextClamp = -1;

void c2dResetGLState() { webglRestoreState(); }

static void textCacheClear();
void c2dReset() {   // the GL context is going away with all its objects
  gTpl.Reset();
  gSolidProg = gSolidVao = gSolidVbo = 0;
  gTextProg = 0;
  textCacheClear();
}

// ---------------------------------------------------------------- colours

static bool parseColor(const std::string& in, Color* c) {
  std::string s;
  for (char ch : in) if (ch != ' ') s += (char)tolower((unsigned char)ch);
  auto hex = [](char h) { return h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1; };
  float r, g, b, a = 1;
  if (!s.empty() && s[0] == '#') {
    if (s.size() == 4 || s.size() == 5) {
      for (size_t i = 1; i < s.size(); i++) if (hex(s[i]) < 0) return false;
      r = hex(s[1]) * 17 / 255.f; g = hex(s[2]) * 17 / 255.f; b = hex(s[3]) * 17 / 255.f;
      if (s.size() == 5) a = hex(s[4]) * 17 / 255.f;
    } else if (s.size() == 7 || s.size() == 9) {
      for (size_t i = 1; i < s.size(); i++) if (hex(s[i]) < 0) return false;
      r = (hex(s[1]) * 16 + hex(s[2])) / 255.f; g = (hex(s[3]) * 16 + hex(s[4])) / 255.f; b = (hex(s[5]) * 16 + hex(s[6])) / 255.f;
      if (s.size() == 9) a = (hex(s[7]) * 16 + hex(s[8])) / 255.f;
    } else return false;
  } else if (s.rfind("rgb", 0) == 0) {
    size_t o = s.find('('), e = s.find(')');
    if (o == std::string::npos || e == std::string::npos) return false;
    float v[4] = {0, 0, 0, 1};
    int n = 0;
    std::string body = s.substr(o + 1, e - o - 1);
    size_t p = 0;
    while (n < 4 && p <= body.size()) {
      size_t q = body.find(',', p);
      std::string t = body.substr(p, q == std::string::npos ? std::string::npos : q - p);
      bool pct = !t.empty() && t.back() == '%';
      v[n] = strtof(t.c_str(), nullptr) * (pct ? (n < 3 ? 2.55f : 0.01f) : 1);
      n++;
      if (q == std::string::npos) break;
      p = q + 1;
    }
    if (n < 3) return false;
    r = std::min(255.f, std::max(0.f, v[0])) / 255.f; g = std::min(255.f, std::max(0.f, v[1])) / 255.f; b = std::min(255.f, std::max(0.f, v[2])) / 255.f;
    a = std::min(1.f, std::max(0.f, v[3]));
  } else {
    static const std::unordered_map<std::string, uint32_t> named = {
        {"black", 0x000000}, {"white", 0xffffff}, {"red", 0xff0000}, {"green", 0x008000}, {"blue", 0x0000ff}, {"yellow", 0xffff00},
        {"gray", 0x808080}, {"grey", 0x808080}, {"orange", 0xffa500}, {"lime", 0x00ff00}, {"cyan", 0x00ffff}, {"magenta", 0xff00ff}};
    if (s == "transparent") { r = g = b = 0; a = 0; }
    else { auto it = named.find(s); if (it == named.end()) return false; r = ((it->second >> 16) & 255) / 255.f; g = ((it->second >> 8) & 255) / 255.f; b = (it->second & 255) / 255.f; }
  }
  c->r = r; c->g = g; c->b = b; c->a = a;
  // serialization like browsers: #rrggbb when opaque, rgba(...) otherwise
  char buf[64];
  int R = (int)lroundf(r * 255), G = (int)lroundf(g * 255), Bl = (int)lroundf(b * 255);
  if (a >= 1) snprintf(buf, sizeof buf, "#%02x%02x%02x", R, G, Bl);
  else {
    char as[16];
    snprintf(as, sizeof as, "%g", roundf(a * 1000) / 1000);
    snprintf(buf, sizeof buf, "rgba(%d, %d, %d, %s)", R, G, Bl, as);
  }
  c->css = buf;
  return true;
}

static void parseFont(State& s, const std::string& f) {
  // "[bold ]<n>px <family>"  (the only form the game uses); keep the rest of CSS font syntax out
  float px = -1;
  bool bold = false;
  size_t p = 0;
  while (p < f.size()) {
    size_t q = f.find(' ', p);
    std::string t = f.substr(p, q == std::string::npos ? std::string::npos : q - p);
    if (t == "bold" || t == "bolder" || t == "700" || t == "800" || t == "900") bold = true;
    else if (t.size() > 2 && t.compare(t.size() - 2, 2, "px") == 0) px = strtof(t.c_str(), nullptr);
    if (q == std::string::npos) break;
    p = q + 1;
  }
  if (px <= 0) return;   // invalid font strings are ignored, like browsers
  s.font = f;
  s.fontPx = px;
  s.bold = bold;
}

// ---------------------------------------------------------------- GL helpers

static void ensurePrograms() {
  if (gSolidProg) return;
  gSolidProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; void main(){ gl_Position = vec4(aPos, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; uniform vec4 uColor; out vec4 o; void main(){ o = uColor; }\n");
  uColor = glGetUniformLocation(gSolidProg, "uColor");
  gTextProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; layout(location=1) in vec2 aUV; out vec2 vUV;\n"
      "void main(){ vUV = aUV; gl_Position = vec4(aPos, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; in vec2 vUV; uniform sampler2D uTex; uniform vec4 uColor; uniform vec4 uClamp; out vec4 o;\n"
      "void main(){ float a = texture(uTex, clamp(vUV, uClamp.xy, uClamp.zw)).r; o = uColor * a; }\n");
  uTextColor = glGetUniformLocation(gTextProg, "uColor");
  uTextClamp = glGetUniformLocation(gTextProg, "uClamp");
  glGenVertexArrays(1, &gSolidVao);
  glGenBuffers(1, &gSolidVbo);
  glBindVertexArray(gSolidVao);
  glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  glBindVertexArray(0);
}

static void bindTarget(Canvas2D* c) {
  webglRestoreState();
  ensurePrograms();
  glActiveTexture(GL_TEXTURE0);
  Canvas* cv = c->canvas;
  glBindFramebuffer(GL_FRAMEBUFFER, cv->msFbo);
  glViewport(0, 0, cv->w, cv->h);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_DITHER);
  glDisable(GL_POLYGON_OFFSET_FILL);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  cv->msDirty = true;
  cv->changed = true;
  markDirty();
}

static void setBlend(const std::string& op) {
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  if (op == "lighter") glBlendFunc(GL_ONE, GL_ONE);
  else if (op == "copy") glBlendFunc(GL_ONE, GL_ZERO);
  else if (op == "destination-out") glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
  else if (op == "destination-in") glBlendFunc(GL_ZERO, GL_SRC_ALPHA);
  else if (op == "source-atop") glBlendFunc(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  else if (op == "destination-over") glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ONE);
  else if (op == "xor") glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // source-over (premultiplied)
}

static void toClip(const Canvas* cv, std::vector<float>& v) {
  for (size_t i = 0; i + 1 < v.size(); i += 2) {
    v[i] = v[i] / cv->w * 2.0f - 1.0f;
    v[i + 1] = 1.0f - v[i + 1] / cv->h * 2.0f;
  }
}

static void drawTris(Canvas2D* c, std::vector<float>& v, GLenum mode) {
  toClip(c->canvas, v);
  glUseProgram(gSolidProg);
  glBindVertexArray(gSolidVao);
  glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
  glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STREAM_DRAW);
  glDrawArrays(mode, 0, (GLsizei)(v.size() / 2));
}

static void premulColor(const Color& col, float alpha, float out[4]) {
  float a = col.a * alpha;
  out[0] = col.r * a; out[1] = col.g * a; out[2] = col.b * a; out[3] = a;
}

// Stencil-then-cover: fan triangles into the stencil (non-zero winding), then a covering quad.
static void fillPolygons(Canvas2D* c, const std::vector<std::vector<Pt>>& polys, const Color& col, bool evenOdd = false) {
  float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
  std::vector<float> v;
  for (auto& p : polys) {
    if (p.size() < 3) continue;
    for (size_t i = 1; i + 1 < p.size(); i++) {
      v.insert(v.end(), {p[0].x, p[0].y, p[i].x, p[i].y, p[i + 1].x, p[i + 1].y});
    }
    for (auto& q : p) { minx = std::min(minx, q.x); miny = std::min(miny, q.y); maxx = std::max(maxx, q.x); maxy = std::max(maxy, q.y); }
  }
  if (v.empty()) return;
  bindTarget(c);
  glEnable(GL_STENCIL_TEST);
  glStencilMask(0xff);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glDisable(GL_BLEND);
  glStencilFunc(GL_ALWAYS, 0, 0xff);
  if (evenOdd) glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
  else { glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP); glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP); }
  drawTris(c, v, GL_TRIANGLES);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glStencilFunc(GL_NOTEQUAL, 0, 0xff);
  glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);   // leaves the stencil clear for the next path
  setBlend(c->s.comp);
  float pc[4];
  premulColor(col, c->s.alpha, pc);
  glUseProgram(gSolidProg);
  glUniform4fv(uColor, 1, pc);
  minx -= 1; miny -= 1; maxx += 1; maxy += 1;
  std::vector<float> q = {minx, miny, maxx, miny, minx, maxy, maxx, maxy};
  drawTris(c, q, GL_TRIANGLE_STRIP);
  glDisable(GL_STENCIL_TEST);
}

static Pt xf(const State& s, float x, float y) { return {s.m[0] * x + s.m[2] * y + s.m[4], s.m[1] * x + s.m[3] * y + s.m[5]}; }

// ---------------------------------------------------------------- text (platform rasterizer)

struct TextTex { GLuint tex = 0; int w = 0, h = 0; float ox = 0, oy = 0; };
static std::list<std::pair<std::string, TextTex>> gTextLru;
static std::unordered_map<std::string, std::list<std::pair<std::string, TextTex>>::iterator> gTextMap;

static void textCacheClear() { gTextLru.clear(); gTextMap.clear(); }

static float measure(const std::string& text, float px, bool bold, float letter) {
  JNIEnv* e = env();
  jmethodID m = e->GetStaticMethodID(hostClass(), "measureText", "(Ljava/lang/String;FZF)F");
  jstring s = e->NewStringUTF(text.c_str());
  float w = e->CallStaticFloatMethod(hostClass(), m, s, px, (jboolean)bold, letter);
  e->DeleteLocalRef(s);
  return w;
}

// Bitmap (ALPHA_8) of the text with its pen origin at (ox, oy) inside the bitmap, rasterized at
// size px with the given sub-pixel offset, so the bitmap can be placed on whole device pixels.
static TextTex* textTexture(const std::string& text, float px, bool bold, float letter, float fx, float fy) {
  char key[64];
  snprintf(key, sizeof key, "|%.3f|%d|%.3f|%.2f|%.2f", px, bold, letter, fx, fy);
  std::string k = text + key;
  auto it = gTextMap.find(k);
  if (it != gTextMap.end()) { gTextLru.splice(gTextLru.begin(), gTextLru, it->second); return &it->second->second; }
  JNIEnv* e = env();
  jmethodID m = e->GetStaticMethodID(hostClass(), "rasterText", "(Ljava/lang/String;FZFFF[F)Landroid/graphics/Bitmap;");
  jstring s = e->NewStringUTF(text.c_str());
  jfloatArray meta = e->NewFloatArray(2);
  jobject bmp = e->CallStaticObjectMethod(hostClass(), m, s, px, (jboolean)bold, letter, fx, fy, meta);
  e->DeleteLocalRef(s);
  TextTex t;
  if (bmp) {
    float mo[2];
    e->GetFloatArrayRegion(meta, 0, 2, mo);
    t.ox = mo[0]; t.oy = mo[1];
    AndroidBitmapInfo info;
    void* p = nullptr;
    if (AndroidBitmap_getInfo(e, bmp, &info) == 0 && AndroidBitmap_lockPixels(e, bmp, &p) == 0) {
      t.w = info.width; t.h = info.height;
      std::vector<uint8_t> a8((size_t)t.w * t.h);
      for (int y = 0; y < t.h; y++) memcpy(&a8[(size_t)y * t.w], (uint8_t*)p + (size_t)y * info.stride, t.w);
      AndroidBitmap_unlockPixels(e, bmp);
      webglRestoreState();
      glActiveTexture(GL_TEXTURE0);
      glGenTextures(1, &t.tex);
      glBindTexture(GL_TEXTURE_2D, t.tex);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, t.w, t.h, 0, GL_RED, GL_UNSIGNED_BYTE, a8.data());
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    e->DeleteLocalRef(bmp);
  }
  e->DeleteLocalRef(meta);
  gTextLru.emplace_front(k, t);
  gTextMap[k] = gTextLru.begin();
  while (gTextLru.size() > 400) {
    auto& last = gTextLru.back();
    if (last.second.tex) glDeleteTextures(1, &last.second.tex);
    gTextMap.erase(last.first);
    gTextLru.pop_back();
  }
  return &gTextLru.front().second;
}

// ---------------------------------------------------------------- bindings

static Canvas2D* C(const FunctionCallbackInfo<Value>& a) {
  return (Canvas2D*)a.This()->GetAlignedPointerFromInternalField(0);
}
#define CTXN auto ctx = a.GetIsolate()->GetCurrentContext()
#define N(i) ((float)num(ctx, a[i]))

static void save(const FunctionCallbackInfo<Value>& a) { auto c = C(a); c->stack.push_back(c->s); }
static void restore(const FunctionCallbackInfo<Value>& a) { auto c = C(a); if (!c->stack.empty()) { c->s = c->stack.back(); c->stack.pop_back(); } }
static void mul(State& s, float a, float b, float cc, float d, float e, float f) {
  float* m = s.m;
  float n[6] = {m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * cc + m[2] * d, m[1] * cc + m[3] * d, m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5]};
  memcpy(m, n, sizeof n);
}
static void translate(const FunctionCallbackInfo<Value>& a) { CTXN; mul(C(a)->s, 1, 0, 0, 1, N(0), N(1)); }
static void scale(const FunctionCallbackInfo<Value>& a) { CTXN; mul(C(a)->s, N(0), 0, 0, N(1), 0, 0); }
static void rotate(const FunctionCallbackInfo<Value>& a) { CTXN; float r = N(0), cs = cosf(r), sn = sinf(r); mul(C(a)->s, cs, sn, -sn, cs, 0, 0); }
static void transform(const FunctionCallbackInfo<Value>& a) { CTXN; mul(C(a)->s, N(0), N(1), N(2), N(3), N(4), N(5)); }
static void setTransform(const FunctionCallbackInfo<Value>& a) { CTXN; float* m = C(a)->s.m; m[0] = N(0); m[1] = N(1); m[2] = N(2); m[3] = N(3); m[4] = N(4); m[5] = N(5); }
static void resetTransform(const FunctionCallbackInfo<Value>& a) { float* m = C(a)->s.m; m[0] = m[3] = 1; m[1] = m[2] = m[4] = m[5] = 0; }

static void beginPath(const FunctionCallbackInfo<Value>& a) { C(a)->path.clear(); }
static void closePath(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  if (c->path.empty() || c->path.back().pts.empty()) return;
  c->path.back().closed = true;
  Pt first = c->path.back().pts[0];
  c->path.push_back(Sub());
  c->path.back().pts.push_back(first);
}
static void moveTo(const FunctionCallbackInfo<Value>& a) { CTXN; auto c = C(a); c->path.push_back(Sub()); c->path.back().pts.push_back(xf(c->s, N(0), N(1))); }
static void lineTo(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a);
  if (c->path.empty()) c->path.push_back(Sub());
  c->path.back().pts.push_back(xf(c->s, N(0), N(1)));
}
static void arcImpl(Canvas2D* c, float x, float y, float r, float a0, float a1, bool ccw) {
  if (r < 0) return;
  const float TAU = 6.28318530718f;
  float sweep = a1 - a0;
  if (!ccw) { if (sweep >= TAU) sweep = TAU; else if (sweep < 0) { sweep = fmodf(sweep, TAU); if (sweep < 0) sweep += TAU; } }
  else { if (-sweep >= TAU) sweep = -TAU; else if (sweep > 0) { sweep = fmodf(sweep, TAU); if (sweep > 0) sweep -= TAU; } }
  float sc = sqrtf(fabsf(c->s.m[0] * c->s.m[3] - c->s.m[1] * c->s.m[2]));
  float rd = r * sc;
  float step = rd > 0.5f ? 2.0f * acosf(std::max(-1.f, 1.0f - 0.15f / rd)) : 1.0f;
  int n = std::max(1, std::min(512, (int)ceilf(fabsf(sweep) / step)));
  if (c->path.empty()) c->path.push_back(Sub());
  for (int i = 0; i <= n; i++) {
    float t = a0 + sweep * i / n;
    c->path.back().pts.push_back(xf(c->s, x + r * cosf(t), y + r * sinf(t)));
  }
}
static void arc(const FunctionCallbackInfo<Value>& a) { CTXN; arcImpl(C(a), N(0), N(1), N(2), N(3), N(4), a.Length() > 5 && a[5]->BooleanValue(a.GetIsolate())); }
static void rect(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a); float x = N(0), y = N(1), w = N(2), h = N(3);
  Sub s;
  s.pts = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x + w, y + h), xf(c->s, x, y + h)};
  s.closed = true;
  c->path.push_back(s);
  c->path.push_back(Sub());
  c->path.back().pts.push_back(xf(c->s, x, y));
}
static void quadraticCurveTo(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a);
  if (c->path.empty() || c->path.back().pts.empty()) { c->path.push_back(Sub()); c->path.back().pts.push_back(xf(c->s, N(0), N(1))); }
  Pt p0 = c->path.back().pts.back(), p1 = xf(c->s, N(0), N(1)), p2 = xf(c->s, N(2), N(3));
  for (int i = 1; i <= 16; i++) { float t = i / 16.f, u = 1 - t; c->path.back().pts.push_back({u * u * p0.x + 2 * u * t * p1.x + t * t * p2.x, u * u * p0.y + 2 * u * t * p1.y + t * t * p2.y}); }
}
static void bezierCurveTo(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a);
  if (c->path.empty() || c->path.back().pts.empty()) { c->path.push_back(Sub()); c->path.back().pts.push_back(xf(c->s, N(0), N(1))); }
  Pt p0 = c->path.back().pts.back(), p1 = xf(c->s, N(0), N(1)), p2 = xf(c->s, N(2), N(3)), p3 = xf(c->s, N(4), N(5));
  for (int i = 1; i <= 24; i++) {
    float t = i / 24.f, u = 1 - t;
    c->path.back().pts.push_back({u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x,
                                  u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y});
  }
}

static void fill(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  std::vector<std::vector<Pt>> polys;
  for (auto& s : c->path) if (s.pts.size() >= 3) polys.push_back(s.pts);
  bool evenOdd = a.Length() > 0 && a[0]->IsString() && str(a.GetIsolate(), a[0]) == "evenodd";
  fillPolygons(c, polys, c->s.fill, evenOdd);
}

// Stroke outline as polygons (each segment a quad, joins and caps as extra polygons); filled with
// non-zero winding so overlaps are covered once.
static void stroke(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  State& s = c->s;
  float sc = sqrtf(fabsf(s.m[0] * s.m[3] - s.m[1] * s.m[2]));
  float hw = s.lineWidth * sc * 0.5f;
  if (hw <= 0) return;
  std::vector<std::vector<Pt>> polys;
  auto addQuad = [&](Pt p, Pt q) {
    float dx = q.x - p.x, dy = q.y - p.y, l = sqrtf(dx * dx + dy * dy);
    if (l < 1e-6f) return;
    float nx = -dy / l * hw, ny = dx / l * hw;
    std::vector<Pt> poly = {{p.x + nx, p.y + ny}, {q.x + nx, q.y + ny}, {q.x - nx, q.y - ny}, {p.x - nx, p.y - ny}};
    // keep a consistent winding so non-zero fill unions overlapping parts
    float area = 0;
    for (size_t i = 0; i < 4; i++) { auto& u = poly[i]; auto& w = poly[(i + 1) % 4]; area += u.x * w.y - w.x * u.y; }
    if (area < 0) std::reverse(poly.begin(), poly.end());
    polys.push_back(poly);
  };
  auto addDisc = [&](Pt p) {
    std::vector<Pt> poly;
    int n = std::max(8, (int)(hw * 2));
    for (int i = 0; i < n; i++) { float t = 6.2831853f * i / n; poly.push_back({p.x + hw * cosf(t), p.y + hw * sinf(t)}); }
    polys.push_back(poly);
  };
  for (auto& sub : c->path) {
    auto& p = sub.pts;
    if (p.size() < 2) continue;
    size_t n = p.size();
    for (size_t i = 0; i + 1 < n; i++) addQuad(p[i], p[i + 1]);
    bool closed = sub.closed;
    // joins
    for (size_t i = 1; i + (closed ? 0 : 1) < n + (closed ? 1 : 0); i++) {
      Pt prev = p[(i - 1) % n], cur = p[i % n], next = p[(i + 1) % n];
      if (s.lineJoin == "round") { addDisc(cur); continue; }
      float d1x = cur.x - prev.x, d1y = cur.y - prev.y, d2x = next.x - cur.x, d2y = next.y - cur.y;
      float l1 = sqrtf(d1x * d1x + d1y * d1y), l2 = sqrtf(d2x * d2x + d2y * d2y);
      if (l1 < 1e-6f || l2 < 1e-6f) continue;
      d1x /= l1; d1y /= l1; d2x /= l2; d2y /= l2;
      float cross = d1x * d2y - d1y * d2x;
      if (fabsf(cross) < 1e-6f) continue;
      float side = cross > 0 ? -1.f : 1.f;   // outer side of the turn
      Pt a1 = {cur.x - d1y * hw * side, cur.y + d1x * hw * side}, a2 = {cur.x - d2y * hw * side, cur.y + d2x * hw * side};
      std::vector<Pt> join = {cur, a1, a2};
      if (s.lineJoin == "miter") {
        float cosT = d1x * d2x + d1y * d2y;
        float miterLen = 1.0f / sqrtf(std::max(1e-6f, (1 - cosT) / 2));   // 1/sin(theta/2)
        if (miterLen <= s.miterLimit) {
          float mx = (-d1y - d2y) * side, my = (d1x + d2x) * side;
          float ml = sqrtf(mx * mx + my * my);
          if (ml > 1e-6f) { mx /= ml; my /= ml; join = {cur, a1, {cur.x + mx * hw * miterLen, cur.y + my * hw * miterLen}, a2}; }
        }
      }
      float area = 0;
      for (size_t k = 0; k < join.size(); k++) { auto& u = join[k]; auto& w = join[(k + 1) % join.size()]; area += u.x * w.y - w.x * u.y; }
      if (area < 0) std::reverse(join.begin(), join.end());
      polys.push_back(join);
    }
    if (!closed && s.lineCap != "butt") {
      Pt ends[2][2] = {{p[0], p[1]}, {p[n - 1], p[n - 2]}};
      for (auto& e : ends) {
        if (s.lineCap == "round") { addDisc(e[0]); continue; }
        float dx = e[0].x - e[1].x, dy = e[0].y - e[1].y, l = sqrtf(dx * dx + dy * dy);
        if (l < 1e-6f) continue;
        dx = dx / l * hw; dy = dy / l * hw;
        Pt q = {e[0].x + dx, e[0].y + dy};
        addQuad(e[0], q);
      }
    }
  }
  fillPolygons(c, polys, s.stroke);
}

static void fillRect(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a); float x = N(0), y = N(1), w = N(2), h = N(3);
  std::vector<std::vector<Pt>> polys = {{xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x + w, y + h), xf(c->s, x, y + h)}};
  fillPolygons(c, polys, c->s.fill);
}
static void strokeRect(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a); float x = N(0), y = N(1), w = N(2), h = N(3);
  auto saved = c->path;
  c->path.clear();
  Sub s;
  s.pts = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x + w, y + h), xf(c->s, x, y + h)};
  s.closed = true;
  c->path.push_back(s);
  stroke(a);
  c->path = saved;
}
static void clearRect(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a); float x = N(0), y = N(1), w = N(2), h = N(3);
  Canvas* cv = c->canvas;
  bindTarget(c);
  const float* m = c->s.m;
  bool axis = m[1] == 0 && m[2] == 0;
  if (axis) {
    float x0 = m[0] * x + m[4], x1 = m[0] * (x + w) + m[4], y0 = m[3] * y + m[5], y1 = m[3] * (y + h) + m[5];
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    if (x0 <= 0 && y0 <= 0 && x1 >= cv->w && y1 >= cv->h) {
      glClearColor(0, 0, 0, 0);
      glClearStencil(0);
      glStencilMask(0xff);
      glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
      return;
    }
  }
  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);
  std::vector<float> v;
  Pt p[4] = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x, y + h), xf(c->s, x + w, y + h)};
  for (auto& q : p) { v.push_back(q.x); v.push_back(q.y); }
  glUseProgram(gSolidProg);
  float zero[4] = {0, 0, 0, 0};
  glUniform4fv(uColor, 1, zero);
  drawTris(c, v, GL_TRIANGLE_STRIP);
}

static void drawImage(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN; auto c = C(a);
  if (!a[0]->IsObject()) return;
  auto src = a[0].As<v8::Object>();
  Local<Value> v;
  GLuint tex = 0;
  int tw = 0, th = 0;
  bool flip = false;
  if (src->Get(ctx, v8str(iso, "__imgId")).ToLocal(&v) && v->IsNumber()) {
    Image* im = imageById((int)num(ctx, v));
    if (!im) return;
    tex = imagePremulTexture(im);
    tw = im->w; th = im->h;
  } else if (src->Get(ctx, v8str(iso, "__canvasId")).ToLocal(&v) && v->IsNumber()) {
    Canvas* sc = canvasById((int)num(ctx, v));
    if (!sc || !sc->tex || sc == c->canvas) return;
    if (sc->kind == CanvasKind::C2D) canvasResolve(sc);
    tex = sc->tex; tw = sc->w; th = sc->h;
    flip = true;
  } else {
    return;
  }
  if (!tw || !th) return;
  float sx = 0, sy = 0, sw = (float)tw, sh = (float)th, dx, dy, dw, dh;
  if (a.Length() >= 9) { sx = N(1); sy = N(2); sw = N(3); sh = N(4); dx = N(5); dy = N(6); dw = N(7); dh = N(8); }
  else if (a.Length() >= 5) { dx = N(1); dy = N(2); dw = N(3); dh = N(4); }
  else { dx = N(1); dy = N(2); dw = (float)tw; dh = (float)th; }
  if (sw < 0) { sx += sw; sw = -sw; }
  if (sh < 0) { sy += sh; sh = -sh; }
  if (!sw || !sh || !dw || !dh) return;
  bindTarget(c);
  glDisable(GL_STENCIL_TEST);
  setBlend(c->s.comp);
  glBindTexture(GL_TEXTURE_2D, tex);
  GLint f = c->s.smoothing ? GL_LINEAR : GL_NEAREST;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
  drawTextured(tex, tw, th, c->s.m, sx, sy, sw, sh, dx, dy, dw, dh, c->canvas->w, c->canvas->h, c->s.alpha, false, flip, true);
  if (!c->s.smoothing) { glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); }
}

static void fillText(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN; auto c = C(a);
  std::string text = str(iso, a[0]);
  if (text.empty()) return;
  State& s = c->s;
  float x = N(1), y = N(2);
  float scale = sqrtf(fabsf(s.m[0] * s.m[3] - s.m[1] * s.m[2]));
  if (scale <= 0) return;
  float width = 0;
  if (s.textAlign == "center" || s.textAlign == "right" || s.textAlign == "end") {
    width = measure(text, s.fontPx, s.bold, s.letterPx);
    x -= s.textAlign == "center" ? width / 2 : width;
  }
  if (s.textBaseline == "top") y += s.fontPx * 0.88f;
  else if (s.textBaseline == "middle") y += s.fontPx * 0.35f;
  else if (s.textBaseline == "bottom") y -= s.fontPx * 0.12f;
  bool axis = s.m[1] == 0 && s.m[2] == 0 && s.m[0] > 0 && s.m[3] > 0;
  Pt o = xf(s, x, y);
  // whole-pixel placement; the fractional part goes to the rasterizer (quarter pixels)
  float bx = floorf(o.x), by = floorf(o.y);
  float fx = axis ? roundf((o.x - bx) * 4) / 4 : 0, fy = axis ? roundf((o.y - by) * 4) / 4 : 0;
  TextTex* t = textTexture(text, s.fontPx * scale, s.bold, s.letterPx * scale, fx, fy);
  if (!t->tex) return;
  bindTarget(c);
  glDisable(GL_STENCIL_TEST);
  setBlend(s.comp);
  float pc[4];
  premulColor(s.fill, s.alpha, pc);
  // quad in device space; for rotated text the bitmap is rotated with the transform
  float dm[6];
  if (axis) { dm[0] = 1; dm[1] = 0; dm[2] = 0; dm[3] = 1; dm[4] = bx - t->ox; dm[5] = by - t->oy; }
  else { dm[0] = s.m[0] / scale; dm[1] = s.m[1] / scale; dm[2] = s.m[2] / scale; dm[3] = s.m[3] / scale; dm[4] = o.x; dm[5] = o.y;
         dm[4] -= dm[0] * t->ox + dm[2] * t->oy; dm[5] -= dm[1] * t->ox + dm[3] * t->oy; }
  float pts[4][2] = {{0, 0}, {(float)t->w, 0}, {0, (float)t->h}, {(float)t->w, (float)t->h}};
  float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
  std::vector<float> v;
  for (int i = 0; i < 4; i++) {
    float X = dm[0] * pts[i][0] + dm[2] * pts[i][1] + dm[4], Y = dm[1] * pts[i][0] + dm[3] * pts[i][1] + dm[5];
    v.insert(v.end(), {X / c->canvas->w * 2 - 1, 1 - Y / c->canvas->h * 2, uv[i][0], uv[i][1]});
  }
  static GLuint vao = 0, vbo = 0;
  if (!vao) {
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
  }
  glUseProgram(gTextProg);
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, v.size() * 4, v.data(), GL_STREAM_DRAW);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, t->tex);
  glUniform4fv(uTextColor, 1, pc);
  glUniform4f(uTextClamp, 0, 0, 1, 1);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBindVertexArray(0);
}
static void strokeText(const FunctionCallbackInfo<Value>& a) {}   // not used by the game

static void measureText(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  auto c = C(a);
  float w = measure(str(iso, a[0]), c->s.fontPx, c->s.bold, c->s.letterPx);
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "width"), v8::Number::New(iso, w)).Check();
  a.GetReturnValue().Set(o);
}

// ---- properties

#define PROP_STR(name, field)                                                                                  \
  static void get_##name(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(v8str(a.GetIsolate(), C(a)->s.field.c_str())); }
PROP_STR(globalCompositeOperation, comp)
PROP_STR(lineCap, lineCap)
PROP_STR(lineJoin, lineJoin)
PROP_STR(font, font)
PROP_STR(textAlign, textAlign)
PROP_STR(textBaseline, textBaseline)
PROP_STR(letterSpacing, letterSpacing)
static void get_fillStyle(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(v8str(a.GetIsolate(), C(a)->s.fill.css.c_str())); }
static void get_strokeStyle(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(v8str(a.GetIsolate(), C(a)->s.stroke.css.c_str())); }
static void get_globalAlpha(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.alpha); }
static void get_lineWidth(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.lineWidth); }
static void get_miterLimit(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.miterLimit); }
static void get_imageSmoothingEnabled(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.smoothing); }

static void set_fillStyle(const FunctionCallbackInfo<Value>& a) { if (a[0]->IsString()) parseColor(str(a.GetIsolate(), a[0]), &C(a)->s.fill); }
static void set_strokeStyle(const FunctionCallbackInfo<Value>& a) { if (a[0]->IsString()) parseColor(str(a.GetIsolate(), a[0]), &C(a)->s.stroke); }
static void set_globalAlpha(const FunctionCallbackInfo<Value>& a) { CTXN; float v = N(0); if (v >= 0 && v <= 1) C(a)->s.alpha = v; }
static void set_lineWidth(const FunctionCallbackInfo<Value>& a) { CTXN; float v = N(0); if (v > 0 && std::isfinite(v)) C(a)->s.lineWidth = v; }
static void set_miterLimit(const FunctionCallbackInfo<Value>& a) { CTXN; float v = N(0); if (v > 0) C(a)->s.miterLimit = v; }
static void set_globalCompositeOperation(const FunctionCallbackInfo<Value>& a) {
  std::string v = str(a.GetIsolate(), a[0]);
  static const char* ok[] = {"source-over", "lighter", "copy", "destination-out", "destination-in", "source-atop", "destination-over", "xor"};
  for (auto o : ok) if (v == o) { C(a)->s.comp = v; return; }
}
static void set_lineCap(const FunctionCallbackInfo<Value>& a) { std::string v = str(a.GetIsolate(), a[0]); if (v == "butt" || v == "round" || v == "square") C(a)->s.lineCap = v; }
static void set_lineJoin(const FunctionCallbackInfo<Value>& a) { std::string v = str(a.GetIsolate(), a[0]); if (v == "miter" || v == "round" || v == "bevel") C(a)->s.lineJoin = v; }
static void set_font(const FunctionCallbackInfo<Value>& a) { parseFont(C(a)->s, str(a.GetIsolate(), a[0])); }
static void set_textAlign(const FunctionCallbackInfo<Value>& a) { C(a)->s.textAlign = str(a.GetIsolate(), a[0]); }
static void set_textBaseline(const FunctionCallbackInfo<Value>& a) { C(a)->s.textBaseline = str(a.GetIsolate(), a[0]); }
static void set_letterSpacing(const FunctionCallbackInfo<Value>& a) {
  std::string v = str(a.GetIsolate(), a[0]);
  auto c = C(a);
  if (v.size() > 2 && v.compare(v.size() - 2, 2, "px") == 0) { c->s.letterSpacing = v; c->s.letterPx = strtof(v.c_str(), nullptr); }
  else if (v == "normal") { c->s.letterSpacing = "0px"; c->s.letterPx = 0; }
}
static void set_imageSmoothingEnabled(const FunctionCallbackInfo<Value>& a) { C(a)->s.smoothing = a[0]->BooleanValue(a.GetIsolate()); }

void* c2dCreate(Canvas* cv) {
  auto c = new Canvas2D();
  c->canvas = cv;
  return c;
}

static void contextObject(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* cv = canvasById((int)num(ctx, a[0]));
  if (!cv || cv->kind != CanvasKind::C2D || !cv->ctx) { a.GetReturnValue().SetNull(); return; }
  auto tpl = Local<v8::FunctionTemplate>::New(iso, gTpl);
  auto o = tpl->GetFunction(ctx).ToLocalChecked()->NewInstance(ctx).ToLocalChecked();
  o->SetAlignedPointerInInternalField(0, cv->ctx);
  a.GetReturnValue().Set(o);
}

void installCanvas2D(v8::Isolate* iso, Local<v8::Object> host) {
  auto ctx = iso->GetCurrentContext();
  auto ft = v8::FunctionTemplate::New(iso);
  ft->SetClassName(v8str(iso, "CanvasRenderingContext2D"));
  ft->InstanceTemplate()->SetInternalFieldCount(1);
  auto proto = ft->PrototypeTemplate();
  struct E { const char* n; v8::FunctionCallback f; };
  const E fns[] = {
#define X(n) {#n, n},
      X(save) X(restore) X(translate) X(scale) X(rotate) X(transform) X(setTransform) X(resetTransform) X(beginPath) X(closePath)
      X(moveTo) X(lineTo) X(arc) X(rect) X(quadraticCurveTo) X(bezierCurveTo) X(fill) X(stroke) X(fillRect) X(strokeRect) X(clearRect)
      X(drawImage) X(fillText) X(strokeText) X(measureText)
#undef X
  };
  for (auto& e : fns) proto->Set(iso, e.n, v8::FunctionTemplate::New(iso, e.f));
  struct P { const char* n; v8::FunctionCallback g, s; };
  const P props[] = {
#define Y(n) {#n, get_##n, set_##n},
      Y(fillStyle) Y(strokeStyle) Y(globalAlpha) Y(globalCompositeOperation) Y(lineWidth) Y(lineCap) Y(lineJoin) Y(miterLimit)
      Y(font) Y(textAlign) Y(textBaseline) Y(letterSpacing) Y(imageSmoothingEnabled)
#undef Y
  };
  for (auto& p : props) proto->SetAccessorProperty(v8str(iso, p.n), v8::FunctionTemplate::New(iso, p.g), v8::FunctionTemplate::New(iso, p.s));
  gTpl.Reset(iso, ft);
  host->Set(ctx, v8str(iso, "CanvasRenderingContext2D"), ft->GetFunction(ctx).ToLocalChecked()).Check();
  setFn(iso, host, "context2d", contextObject);
}

}  // namespace rt
