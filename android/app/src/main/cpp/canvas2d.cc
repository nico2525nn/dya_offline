// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas 2D over GLES: the subset the game uses (docs/native-runtime.md). Each canvas draws into a 4x
// multisampled framebuffer; paths are filled with stencil-then-cover (non-zero winding), images and
// text are textured quads. Text is rasterized by the platform (Android Paint, Skia) and cached.
#include <android/bitmap.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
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
static GLint uTextColor = -1;   // the solid program's uSize

void c2dResetGLState() { webglRestoreState(); }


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
//
// Images, text and rectangles are textured/coloured quads collected into one vertex batch and drawn
// with a single call when the state changes (target, image texture, compositing, filtering) or
// when something reads the canvas. Text comes from an atlas of strings rasterized by the platform.
// Paths are filled with stencil-then-cover outside the batch.

struct Vtx { float x, y, u, v, r, g, b, a, c0, c1, c2, c3, mode, aux; };
static std::vector<Vtx> gBatch;
static Canvas* gBatchTarget = nullptr;
static GLuint gBatchTex = 0;
static std::string gBatchComp;
static bool gBatchSmooth = true;
static Canvas* gBound = nullptr;       // target whose framebuffer/viewport our GL state is set for
static GLuint gQuadProg = 0, gQuadVao = 0, gQuadVbo = 0;
static GLint uQuadSize = -1;
static GLuint gAtlas = 0;
static const int kAtlas = 2048;

static void ensurePrograms() {
  if (gSolidProg) return;
  gSolidProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; uniform vec2 uSize;\n"
      "void main(){ gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0, 1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; uniform vec4 uColor; out vec4 o; void main(){ o = uColor; }\n");
  uColor = glGetUniformLocation(gSolidProg, "uColor");
  uTextColor = glGetUniformLocation(gSolidProg, "uSize");   // reused slot: solid program's uSize
  glGenVertexArrays(1, &gSolidVao);
  glGenBuffers(1, &gSolidVbo);
  glBindVertexArray(gSolidVao);
  glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  gQuadProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; layout(location=1) in vec2 aUV; layout(location=2) in vec4 aColor;\n"
      "layout(location=3) in vec4 aClamp; layout(location=4) in float aMode; layout(location=5) in float aAux; uniform vec2 uSize;\n"
      "out vec2 vUV; out vec4 vColor; out vec4 vClamp; flat out int vMode; flat out float vAux;\n"
      "void main(){ vUV = aUV; vColor = aColor; vClamp = aClamp; vMode = int(aMode + 0.5); vAux = aAux;\n"
      "  gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0, 1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; in vec2 vUV; in vec4 vColor; in vec4 vClamp; flat in int vMode; flat in float vAux;\n"
      "uniform sampler2D uImg; uniform sampler2D uAtlas; out vec4 o;\n"
      // Skia's A8 text "preblend" for a paint luminance vAux, with the gamma Chrome uses on Android
      // (exponent 1.4, contrast 0; fitted against the WebView's canvas text)
      "float preblend(float raw, float src) {\n"
      "  float dst = 1.0 - src; float linSrc = pow(src, 1.4); float linDst = pow(dst, 1.4);\n"
      "  float a = raw;\n"
      "  if (abs(src - dst) < 1.0 / 256.0) return a;\n"
      "  float outv = pow(linSrc * a + (1.0 - a) * linDst, 1.0 / 1.4);\n"
      "  return clamp((outv - dst) / (src - dst), 0.0, 1.0); }\n"
      "void main(){ vec2 uv = clamp(vUV, vClamp.xy, vClamp.zw);\n"
      "  if (vMode == 0) o = texture(uImg, uv) * vColor;\n"
      "  else if (vMode == 1) o = vColor * (vAux < 0.0 ? texture(uAtlas, uv).r : preblend(texture(uAtlas, uv).r, vAux));\n"
      "  else o = vColor; }\n");
  glUseProgram(gQuadProg);
  glUniform1i(glGetUniformLocation(gQuadProg, "uImg"), 0);
  glUniform1i(glGetUniformLocation(gQuadProg, "uAtlas"), 1);
  uQuadSize = glGetUniformLocation(gQuadProg, "uSize");
  glGenVertexArrays(1, &gQuadVao);
  glGenBuffers(1, &gQuadVbo);
  glBindVertexArray(gQuadVao);
  glBindBuffer(GL_ARRAY_BUFFER, gQuadVbo);
  const GLsizei st = sizeof(Vtx);
  glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, x));
  glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, u));
  glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, r));
  glEnableVertexAttribArray(3); glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, c0));
  glEnableVertexAttribArray(4); glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, mode));
  glEnableVertexAttribArray(5); glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, aux));
  glBindVertexArray(0);
  // text atlas (8-bit coverage)
  glActiveTexture(GL_TEXTURE1);
  glGenTextures(1, &gAtlas);
  glBindTexture(GL_TEXTURE_2D, gAtlas);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kAtlas, kAtlas, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glActiveTexture(GL_TEXTURE0);
}

// Our GL state for drawing into cv (only re-sent when someone else used GL in between).
static void bindTarget(Canvas* cv) {
  if (gGLOwner == GL_OWNER_C2D && gBound == cv) return;
  if (gGLOwner == GL_OWNER_WEBGL) webglLeaving();
  ensurePrograms();
  glBindFramebuffer(GL_FRAMEBUFFER, cv->msFbo);
  glViewport(0, 0, cv->w, cv->h);
  if (gGLOwner != GL_OWNER_C2D) {
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DITHER);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, gAtlas);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
  }
  gGLOwner = GL_OWNER_C2D;
  gBound = cv;
}

static void markDrawn(Canvas* cv) {
  cv->msDirty = true;
  cv->changed = true;
  cv->presentDirty = true;
  if (cv->inLayers) markDirty();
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

// Vertex uploads: glBufferData per draw, or (gDiag.ring) sub-uploads into one buffer store that is
// replaced (orphaned) only when full. Returns the byte offset of the data.
struct Ring { GLsizeiptr cap = 0, pos = 0; };
static Ring gQuadRing, gSolidRing;
static GLsizeiptr upload(Ring& r, const void* p, GLsizeiptr n, GLsizeiptr align) {
  if (!gDiag.ring) { glBufferData(GL_ARRAY_BUFFER, n, p, GL_STREAM_DRAW); r.cap = 0; return 0; }
  GLsizeiptr off = (r.pos + align - 1) / align * align;
  if (r.cap < n || off + n > r.cap) {
    r.cap = std::max<GLsizeiptr>(n, (GLsizeiptr)1 << 20);
    glBufferData(GL_ARRAY_BUFFER, r.cap, nullptr, GL_STREAM_DRAW);   // draws in flight keep the old store
    off = 0;
  }
  glBufferSubData(GL_ARRAY_BUFFER, off, n, p);
  r.pos = off + n;
  return off;
}

void c2dFlush() {
  if (gBatch.empty()) return;
  Canvas* cv = gBatchTarget;
  bindTarget(cv);
  setBlend(gBatchComp);
  glUseProgram(gQuadProg);
  glUniform2f(uQuadSize, (float)cv->w, (float)cv->h);
  glBindVertexArray(gQuadVao);
  glBindBuffer(GL_ARRAY_BUFFER, gQuadVbo);
  GLsizeiptr off = upload(gQuadRing, gBatch.data(), (GLsizeiptr)(gBatch.size() * sizeof(Vtx)), sizeof(Vtx));
  if (gBatchTex) {
    glBindTexture(GL_TEXTURE_2D, gBatchTex);
    GLint f = gBatchSmooth ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
  }
  glDrawArrays(GL_TRIANGLES, (GLint)(off / sizeof(Vtx)), (GLsizei)gBatch.size());
  if (gBatchTex && !gBatchSmooth) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  }
  glBindVertexArray(0);
  gBatch.clear();
}

// Starts or continues a batch for this target/texture/compositing; tex 0 = no image texture.
static void batchFor(Canvas2D* c, GLuint tex) {
  Canvas* cv = c->canvas;
  bool same = !gBatch.empty() && gBatchTarget == cv && gBatchComp == c->s.comp &&
              (tex == 0 || gBatchTex == 0 || (gBatchTex == tex && gBatchSmooth == c->s.smoothing));
  if (!same) {
    c2dFlush();
    gBatchTarget = cv;
    gBatchComp = c->s.comp;
    gBatchTex = tex;
    gBatchSmooth = c->s.smoothing;
  } else if (tex) {
    gBatchTex = tex;
    gBatchSmooth = c->s.smoothing;
  }
  markDrawn(cv);
}

// A quad with corners p[0..3] (TL, TR, BL, BR) and texture coordinates.
static void pushQuad(const float p[4][2], float u0, float v0, float u1, float v1, const float col[4], const float clampR[4], float mode, float aux = 0) {
  float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
  static const int idx[6] = {0, 1, 2, 2, 1, 3};
  for (int k = 0; k < 6; k++) {
    int i = idx[k];
    gBatch.push_back({p[i][0], p[i][1], uv[i][0], uv[i][1], col[0], col[1], col[2], col[3], clampR[0], clampR[1], clampR[2], clampR[3], mode, aux});
  }
}

static void premulColor(const Color& col, float alpha, float out[4]) {
  float a = col.a * alpha;
  out[0] = col.r * a; out[1] = col.g * a; out[2] = col.b * a; out[3] = a;
}

static void drawSolid(Canvas2D* c, std::vector<float>& v, GLenum mode, const float color[4]) {
  glUseProgram(gSolidProg);
  glUniform2f(uTextColor, (float)c->canvas->w, (float)c->canvas->h);
  glUniform4fv(uColor, 1, color);
  glBindVertexArray(gSolidVao);
  glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
  GLsizeiptr off = upload(gSolidRing, v.data(), (GLsizeiptr)(v.size() * sizeof(float)), 2 * sizeof(float));
  glDrawArrays(mode, (GLint)(off / (2 * sizeof(float))), (GLsizei)(v.size() / 2));
  glBindVertexArray(0);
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
  c2dFlush();
  bindTarget(c->canvas);
  markDrawn(c->canvas);
  glEnable(GL_STENCIL_TEST);
  glStencilMask(0xff);
  // multisampled stencil may not survive a render pass break: start from a cleared one
  glClearStencil(0);
  glClear(GL_STENCIL_BUFFER_BIT);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glDisable(GL_BLEND);
  glStencilFunc(GL_ALWAYS, 0, 0xff);
  if (evenOdd) glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
  else { glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP); glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP); }
  float zero[4] = {0, 0, 0, 0};
  drawSolid(c, v, GL_TRIANGLES, zero);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glStencilFunc(GL_NOTEQUAL, 0, 0xff);
  glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);   // leaves the stencil clear for the next path
  setBlend(c->s.comp);
  float pc[4];
  premulColor(col, c->s.alpha, pc);
  minx -= 1; miny -= 1; maxx += 1; maxy += 1;
  std::vector<float> q = {minx, miny, maxx, miny, minx, maxy, maxx, maxy};
  drawSolid(c, q, GL_TRIANGLE_STRIP, pc);
  glDisable(GL_STENCIL_TEST);
  if (gDiag.invalidate) {   // the stencil is cleared before every path: its contents are not needed
    GLenum att = GL_DEPTH_STENCIL_ATTACHMENT;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &att);
  }
}

static Pt xf(const State& s, float x, float y) { return {s.m[0] * x + s.m[2] * y + s.m[4], s.m[1] * x + s.m[3] * y + s.m[5]}; }

// ---------------------------------------------------------------- text (platform rasterizer, atlas)

struct TextEntry { int x = 0, y = 0, w = 0, h = 0; float ox = 0, oy = 0; bool ok = false; };
static std::unordered_map<std::string, TextEntry> gText;
static int gShelfX = 0, gShelfY = 0, gShelfH = 0;
static std::unordered_map<std::string, float> gMeasure;
static jmethodID gMeasureId = nullptr, gRasterId = nullptr;

static void textCacheClear() { gText.clear(); gMeasure.clear(); gShelfX = gShelfY = gShelfH = 0; gMeasureId = gRasterId = nullptr; }

static void appendF(std::string& k, float f) { k.append((const char*)&f, sizeof f); }

static float measure(const std::string& text, float px, bool bold, float letter) {
  std::string k = text;
  k.push_back('\0');
  appendF(k, px); appendF(k, letter); k.push_back(bold ? 'b' : 'n');
  auto it = gMeasure.find(k);
  if (it != gMeasure.end()) return it->second;
  JNIEnv* e = env();
  if (!gMeasureId) gMeasureId = e->GetStaticMethodID(hostClass(), "measureText", "(Ljava/lang/String;FZF)F");
  jstring s = jstr(e, text);
  float w = e->CallStaticFloatMethod(hostClass(), gMeasureId, s, px, (jboolean)bold, letter);
  e->DeleteLocalRef(s);
  if (gMeasure.size() > 8192) gMeasure.clear();
  gMeasure.emplace(std::move(k), w);
  return w;
}

// The text's bitmap in the atlas, rasterized at size px with a quarter-pixel pen offset (fx, fy).
static const TextEntry* textEntry(const std::string& text, float px, bool bold, float letter, float fx, float fy) {
  std::string k = text;
  k.push_back('\0');
  appendF(k, px); appendF(k, letter); appendF(k, fx); appendF(k, fy); k.push_back(bold ? 'b' : 'n');
  auto it = gText.find(k);
  if (it != gText.end()) return &it->second;
  JNIEnv* e = env();
  if (!gRasterId) gRasterId = e->GetStaticMethodID(hostClass(), "rasterText", "(Ljava/lang/String;FZFFF[F)Landroid/graphics/Bitmap;");
  jstring s = jstr(e, text);
  jfloatArray meta = e->NewFloatArray(2);
  jobject bmp = e->CallStaticObjectMethod(hostClass(), gRasterId, s, px, (jboolean)bold, letter, fx, fy, meta);
  e->DeleteLocalRef(s);
  TextEntry t;
  if (bmp) {
    float mo[2];
    e->GetFloatArrayRegion(meta, 0, 2, mo);
    t.ox = mo[0]; t.oy = mo[1];
    AndroidBitmapInfo info;
    void* p = nullptr;
    if (AndroidBitmap_getInfo(e, bmp, &info) == 0 && (int)info.width + 2 <= kAtlas && (int)info.height + 2 <= kAtlas &&
        AndroidBitmap_lockPixels(e, bmp, &p) == 0) {
      t.w = info.width; t.h = info.height;
      // shelf packing with a 1-texel gap; when full, start over (pending text is drawn first)
      if (gShelfX + t.w + 1 > kAtlas) { gShelfX = 0; gShelfY += gShelfH + 1; gShelfH = 0; }
      if (gShelfY + t.h + 1 > kAtlas) {
        c2dFlush();
        gText.clear();
        gShelfX = gShelfY = gShelfH = 0;
      }
      t.x = gShelfX; t.y = gShelfY;
      gShelfX += t.w + 1;
      gShelfH = std::max(gShelfH, t.h);
      ensurePrograms();
      if (gGLOwner == GL_OWNER_WEBGL) webglRestoreState();
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, gAtlas);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)info.stride);
      glTexSubImage2D(GL_TEXTURE_2D, 0, t.x, t.y, t.w, t.h, GL_RED, GL_UNSIGNED_BYTE, p);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glActiveTexture(GL_TEXTURE0);
      AndroidBitmap_unlockPixels(e, bmp);
      t.ok = true;
    }
    e->DeleteLocalRef(bmp);
  }
  e->DeleteLocalRef(meta);
  return &gText.emplace(std::move(k), t).first->second;
}

static void clearStrCaches();
void c2dReset() {   // the GL context is going away with all its objects
  gTpl.Reset();
  clearStrCaches();
  gSolidProg = gSolidVao = gSolidVbo = 0;
  gQuadRing = Ring(); gSolidRing = Ring();
  gQuadProg = gQuadVao = gQuadVbo = 0;
  gAtlas = 0;
  gBatch.clear();
  gBatchTarget = gBound = nullptr;
  textCacheClear();
}

// ---------------------------------------------------------------- bindings

// Every method and accessor goes through gate(): the receiver must be a context object made by
// contextObject (the Signature checks that) whose canvas still exists; the context then is gCur
// for the call (saved and restored, so a nested call from a toString() does not change it).
static Canvas2D* gCur = nullptr;
static Canvas2D* C(const FunctionCallbackInfo<Value>&) { return gCur; }
// one instance per method (a direct call, and profiles name the method)
template <v8::FunctionCallback F>
static void gate(const FunctionCallbackInfo<Value>& a) {
  auto self = a.This();
  if (self->InternalFieldCount() < 1) return;
  auto v = self->GetInternalField(0).As<Value>();
  if (!v->IsInt32()) return;
  Canvas* cv = canvasById(v.As<v8::Int32>()->Value());
  if (!cv || cv->kind != CanvasKind::C2D || !cv->ctx) return;
  Canvas2D* prev = gCur;
  gCur = (Canvas2D*)cv->ctx;
  F(a);
  gCur = prev;
}
static void illegalConstructor(const FunctionCallbackInfo<Value>& a) {
  a.GetIsolate()->ThrowException(v8::Exception::TypeError(v8str(a.GetIsolate(), "Illegal constructor")));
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

static const float kNoClamp[4] = {-1e9f, -1e9f, 1e9f, 1e9f};
static bool gRawText = false;   // tests: text coverage without the gamma step
static void setRawText(const FunctionCallbackInfo<Value>& a) { gRawText = a[0]->BooleanValue(a.GetIsolate()); }

static void fillRect(const FunctionCallbackInfo<Value>& a) {
  CTXN; auto c = C(a); float x = N(0), y = N(1), w = N(2), h = N(3);
  if (!(w != 0 && h != 0) || !std::isfinite(x + y + w + h)) return;
  batchFor(c, 0);
  Pt p0 = xf(c->s, x, y), p1 = xf(c->s, x + w, y), p2 = xf(c->s, x, y + h), p3 = xf(c->s, x + w, y + h);
  float q[4][2] = {{p0.x, p0.y}, {p1.x, p1.y}, {p2.x, p2.y}, {p3.x, p3.y}};
  float col[4];
  premulColor(c->s.fill, c->s.alpha, col);
  pushQuad(q, 0, 0, 0, 0, col, kNoClamp, 2);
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
  c2dFlush();
  bindTarget(cv);
  markDrawn(cv);
  const float* m = c->s.m;
  if (m[1] == 0 && m[2] == 0) {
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
  std::vector<float> v;
  Pt p[4] = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x, y + h), xf(c->s, x + w, y + h)};
  for (auto& q : p) { v.push_back(q.x); v.push_back(q.y); }
  float zero[4] = {0, 0, 0, 0};
  drawSolid(c, v, GL_TRIANGLE_STRIP, zero);
}

static v8::Eternal<v8::String> kImgId, kCanvasId;

static void drawImage(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN; auto c = C(a);
  if (!a[0]->IsObject()) return;
  auto src = a[0].As<v8::Object>();
  Local<Value> v;
  GLuint tex = 0;
  int tw = 0, th = 0;
  bool flip = false;
  if (src->Get(ctx, kImgId.Get(iso)).ToLocal(&v) && v->IsNumber()) {
    Image* im = imageById((int)num(ctx, v));
    if (!im) return;
    tex = imagePremulTexture(im);
    tw = im->w; th = im->h;
  } else if (src->Get(ctx, kCanvasId.Get(iso)).ToLocal(&v) && v->IsNumber()) {
    Canvas* sc = canvasById((int)num(ctx, v));
    if (!sc || !sc->tex || sc == c->canvas) return;
    if (sc->kind == CanvasKind::C2D) canvasResolve(sc);
    else canvasEnsureCleared(sc);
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
  if (dw < 0) { dx += dw; dw = -dw; }
  if (dh < 0) { dy += dh; dh = -dh; }
  // the source rectangle is clipped to the image, the destination shrinks with it
  if (sx < 0) { dx -= sx * dw / sw; dw += sx * dw / sw; sw += sx; sx = 0; }
  if (sy < 0) { dy -= sy * dh / sh; dh += sy * dh / sh; sh += sy; sy = 0; }
  if (sx + sw > tw) { dw -= (sx + sw - tw) * dw / sw; sw = tw - sx; }
  if (sy + sh > th) { dh -= (sy + sh - th) * dh / sh; sh = th - sy; }
  if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
  batchFor(c, tex);
  Pt p0 = xf(c->s, dx, dy), p1 = xf(c->s, dx + dw, dy), p2 = xf(c->s, dx, dy + dh), p3 = xf(c->s, dx + dw, dy + dh);
  float q[4][2] = {{p0.x, p0.y}, {p1.x, p1.y}, {p2.x, p2.y}, {p3.x, p3.y}};
  float u0 = sx / tw, u1 = (sx + sw) / tw, v0 = sy / th, v1 = (sy + sh) / th;
  if (flip) { v0 = 1.0f - v0; v1 = 1.0f - v1; }
  // keep samples inside the source rectangle (no bleeding from neighbouring sprites)
  float hu = 0.5f / tw, hv = 0.5f / th;
  float cl[4] = {std::min(u0, u1) + hu, std::min(v0, v1) + hv, std::max(u0, u1) - hu, std::max(v0, v1) - hv};
  if (cl[0] > cl[2]) cl[0] = cl[2] = (u0 + u1) * 0.5f;
  if (cl[1] > cl[3]) cl[1] = cl[3] = (v0 + v1) * 0.5f;
  float al = c->s.alpha;
  float col[4] = {al, al, al, al};
  pushQuad(q, u0, v0, u1, v1, col, cl, 0);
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
  if (s.textAlign == "center" || s.textAlign == "right" || s.textAlign == "end") {
    float width = measure(text, s.fontPx, s.bold, s.letterPx);
    x -= s.textAlign == "center" ? width / 2 : width;
  }
  if (s.textBaseline == "top") y += s.fontPx * 0.88f;
  else if (s.textBaseline == "middle") y += s.fontPx * 0.35f;
  else if (s.textBaseline == "bottom") y -= s.fontPx * 0.12f;
  bool axis = s.m[1] == 0 && s.m[2] == 0 && s.m[0] > 0 && s.m[3] > 0;
  Pt o = xf(s, x, y);
  // like Skia's axis-aligned text: x in quarter pixels (the fraction goes to the rasterizer),
  // the baseline on a whole pixel
  float bx = floorf(o.x), by = axis ? floorf(o.y + 0.5f) : floorf(o.y);
  float fx = axis ? roundf((o.x - bx) * 4) / 4 : 0, fy = 0;
  if (fx >= 1) { bx += 1; fx = 0; }
  const TextEntry* t = textEntry(text, s.fontPx * scale, s.bold, s.letterPx * scale, fx, fy);
  if (!t->ok) return;
  batchFor(c, 0);
  float dm[6];
  if (axis) { dm[0] = 1; dm[1] = 0; dm[2] = 0; dm[3] = 1; dm[4] = bx - t->ox; dm[5] = by - t->oy; }
  else {
    dm[0] = s.m[0] / scale; dm[1] = s.m[1] / scale; dm[2] = s.m[2] / scale; dm[3] = s.m[3] / scale;
    dm[4] = o.x - (dm[0] * t->ox + dm[2] * t->oy); dm[5] = o.y - (dm[1] * t->ox + dm[3] * t->oy);
  }
  float pts[4][2] = {{0, 0}, {(float)t->w, 0}, {0, (float)t->h}, {(float)t->w, (float)t->h}};
  float q[4][2];
  for (int i = 0; i < 4; i++) {
    q[i][0] = dm[0] * pts[i][0] + dm[2] * pts[i][1] + dm[4];
    q[i][1] = dm[1] * pts[i][0] + dm[3] * pts[i][1] + dm[5];
  }
  const float A = (float)kAtlas;
  float u0 = t->x / A, v0 = t->y / A, u1 = (t->x + t->w) / A, v1 = (t->y + t->h) / A;
  float cl[4] = {u0 + 0.5f / A, v0 + 0.5f / A, u1 - 0.5f / A, v1 - 0.5f / A};
  float col[4];
  premulColor(s.fill, s.alpha, col);
  // Skia picks the text gamma table from the paint luminance, quantized to 3 bits
  int R = (int)lroundf(s.fill.r * 255), Gc = (int)lroundf(s.fill.g * 255), Bc = (int)lroundf(s.fill.b * 255);
  int lum = (R * 54 + Gc * 183 + Bc * 19) >> 8;
  int idx = lum >> 5;
  int srcI = (idx << 5) | (idx << 2) | (idx >> 1);
  pushQuad(q, u0, v0, u1, v1, col, cl, 1, gRawText ? -1.0f : srcI / 255.0f);
}
static void strokeText(const FunctionCallbackInfo<Value>& a) {}   // not used by the game

// getImageData(x, y, w, h) -> {width, height, data: Uint8ClampedArray} (unpremultiplied, like the browser)
static void getImageData(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN; auto c = C(a);
  double xd = num(ctx, a[0]), yd = num(ctx, a[1]), wd = num(ctx, a[2]), hd = num(ctx, a[3]);
  Canvas* cv = c->canvas;
  if (!(wd >= 1 && hd >= 1) || !std::isfinite(xd) || !std::isfinite(yd)) {
    iso->ThrowException(v8::Exception::RangeError(v8str(iso, "getImageData: the source width or height is 0 or invalid")));
    return;
  }
  if (wd * hd > (double)kMaxCanvasPixels) {
    iso->ThrowException(v8::Exception::RangeError(v8str(iso, "getImageData: the area is too large")));
    return;
  }
  int w = (int)wd, h = (int)hd;
  // only the part inside the canvas is read; the rest stays transparent black
  double x0 = std::max(xd, 0.0), y0 = std::max(yd, 0.0), x1 = std::min(xd + w, (double)cv->w), y1 = std::min(yd + h, (double)cv->h);
  std::vector<uint8_t> px((size_t)w * h * 4, 0);
  if (x1 > x0 && y1 > y0) {
    int rx = (int)x0, ry = (int)y0, rw = (int)x1 - rx, rh = (int)y1 - ry;
    int ox = rx - (int)xd, oy = ry - (int)yd;   // where the read part goes in the result (top row first)
    canvasResolve(cv);
    webglRestoreState();
    std::vector<uint8_t> part((size_t)rw * rh * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, cv->fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(rx, cv->h - ry - rh, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, part.data());   // bottom row first
    // into px bottom row first as well (flipped below)
    for (int r = 0; r < rh; r++)
      memcpy(&px[((size_t)(h - 1 - (oy + rh - 1 - r)) * w + ox) * 4], &part[(size_t)r * rw * 4], (size_t)rw * 4);
  }
  auto ab = v8::ArrayBuffer::New(iso, px.size());
  uint8_t* out = abData(ab);
  for (int r = 0; r < h; r++) {
    const uint8_t* src = &px[(size_t)(h - 1 - r) * w * 4];
    uint8_t* dst = out + (size_t)r * w * 4;
    for (int i = 0; i < w; i++) {
      unsigned al = src[i * 4 + 3];
      for (int k = 0; k < 3; k++) dst[i * 4 + k] = al ? (uint8_t)std::min(255u, (src[i * 4 + k] * 255 + al / 2) / al) : 0;
      dst[i * 4 + 3] = (uint8_t)al;
    }
  }
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "width"), v8::Integer::New(iso, w)).Check();
  o->Set(ctx, v8str(iso, "height"), v8::Integer::New(iso, h)).Check();
  o->Set(ctx, v8str(iso, "data"), v8::Uint8ClampedArray::New(ab, 0, px.size())).Check();
  a.GetReturnValue().Set(o);
}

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

// The game sets the same few colours and fonts thousands of times a second: parsed values are
// kept for the last strings seen (compared as V8 strings, without converting them).
template <typename T> struct StrCache {
  struct E { v8::Global<v8::String> k; T v; bool ok; };
  E e[16]; int next = 0;
  bool find(v8::Isolate* iso, Local<Value> s, T* out, bool* ok) {
    for (auto& x : e) if (!x.k.IsEmpty() && x.k.Get(iso)->StrictEquals(s)) { *out = x.v; *ok = x.ok; return true; }
    return false;
  }
  void put(v8::Isolate* iso, Local<Value> s, const T& v, bool ok) {
    E& x = e[next]; next = (next + 1) % 16;
    x.k.Reset(iso, s.As<v8::String>()); x.v = v; x.ok = ok;
  }
  void clear() { for (auto& x : e) x.k.Reset(); }
};
static StrCache<Color> gColorCache;
struct FontVal { std::string font; float px; bool bold; };
static StrCache<FontVal> gFontCache;
static void clearStrCaches() { gColorCache.clear(); gFontCache.clear(); }

static void setColor(const FunctionCallbackInfo<Value>& a, Color* dst) {
  if (!a[0]->IsString()) return;
  auto iso = a.GetIsolate();
  Color c; bool ok;
  if (gColorCache.find(iso, a[0], &c, &ok)) { if (ok) *dst = c; return; }
  c = *dst;
  ok = parseColor(str(iso, a[0]), &c);
  gColorCache.put(iso, a[0], c, ok);
  if (ok) *dst = c;
}
static void set_fillStyle(const FunctionCallbackInfo<Value>& a) { setColor(a, &C(a)->s.fill); }
static void set_strokeStyle(const FunctionCallbackInfo<Value>& a) { setColor(a, &C(a)->s.stroke); }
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
static void set_font(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  State& st = C(a)->s;
  if (!a[0]->IsString()) { parseFont(st, str(iso, a[0])); return; }
  FontVal f; bool ok;
  if (gFontCache.find(iso, a[0], &f, &ok)) { if (ok) { st.font = f.font; st.fontPx = f.px; st.bold = f.bold; } return; }
  State tmp = st;
  tmp.fontPx = -1;
  parseFont(tmp, str(iso, a[0]));
  ok = tmp.fontPx > 0;
  if (ok) { st.font = tmp.font; st.fontPx = tmp.fontPx; st.bold = tmp.bold; }
  gFontCache.put(iso, a[0], {tmp.font, tmp.fontPx, tmp.bold}, ok);
}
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

void c2dDestroy(void* p) {
  auto c = (Canvas2D*)p;
  if (!c) return;
  if (gBatchTarget == c->canvas) c2dFlush();
  if (gBound == c->canvas) { gBound = nullptr; gGLOwner = GL_OWNER_NONE; }
  if (gCur == c) gCur = nullptr;
  delete c;
}

static void contextObject(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* cv = canvasById((int)num(ctx, a[0]));
  if (!cv || cv->kind != CanvasKind::C2D || !cv->ctx) { a.GetReturnValue().SetNull(); return; }
  auto tpl = Local<v8::FunctionTemplate>::New(iso, gTpl);
  auto o = tpl->InstanceTemplate()->NewInstance(ctx).ToLocalChecked();
  o->SetInternalField(0, v8::Integer::New(iso, cv->id));   // the canvas id, looked up on each call
  a.GetReturnValue().Set(o);
}

void installCanvas2D(v8::Isolate* iso, Local<v8::Object> host) {
  auto ctx = iso->GetCurrentContext();
  auto ft = v8::FunctionTemplate::New(iso, illegalConstructor);
  ft->SetClassName(v8str(iso, "CanvasRenderingContext2D"));
  ft->InstanceTemplate()->SetInternalFieldCount(1);
  auto sig = v8::Signature::New(iso, ft);
  auto method = [&](v8::FunctionCallback gated) { return v8::FunctionTemplate::New(iso, gated, Local<Value>(), sig); };
  auto proto = ft->PrototypeTemplate();
  struct E { const char* n; v8::FunctionCallback f; };
  const E fns[] = {
#define X(n) {#n, gate<n>},
      X(save) X(restore) X(translate) X(scale) X(rotate) X(transform) X(setTransform) X(resetTransform) X(beginPath) X(closePath)
      X(moveTo) X(lineTo) X(arc) X(rect) X(quadraticCurveTo) X(bezierCurveTo) X(fill) X(stroke) X(fillRect) X(strokeRect) X(clearRect)
      X(drawImage) X(fillText) X(strokeText) X(measureText) X(getImageData)
#undef X
  };
  for (auto& e : fns) proto->Set(iso, e.n, method(e.f));
  struct P { const char* n; v8::FunctionCallback g, s; };
  const P props[] = {
#define Y(n) {#n, gate<get_##n>, gate<set_##n>},
      Y(fillStyle) Y(strokeStyle) Y(globalAlpha) Y(globalCompositeOperation) Y(lineWidth) Y(lineCap) Y(lineJoin) Y(miterLimit)
      Y(font) Y(textAlign) Y(textBaseline) Y(letterSpacing) Y(imageSmoothingEnabled)
#undef Y
  };
  for (auto& p : props) proto->SetAccessorProperty(v8str(iso, p.n), method(p.g), method(p.s));
  gTpl.Reset(iso, ft);
  kImgId.Set(iso, v8::String::NewFromUtf8Literal(iso, "__imgId", v8::NewStringType::kInternalized));
  kCanvasId.Set(iso, v8::String::NewFromUtf8Literal(iso, "__canvasId", v8::NewStringType::kInternalized));
  host->Set(ctx, v8str(iso, "CanvasRenderingContext2D"), ft->GetFunction(ctx).ToLocalChecked()).Check();
  setFn(iso, host, "context2d", contextObject);
  setFn(iso, host, "textRaw", setRawText);
}

}  // namespace rt
