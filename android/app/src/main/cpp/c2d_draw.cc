// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas2D drawing with GLES: the quad batch, solid geometry and stencil-then-cover path filling.
//
// Images, text and rectangles are textured/coloured quads collected into one vertex batch and drawn
// with a single call when the state changes (target, image texture, compositing, filtering) or
// when something reads the canvas. Text comes from an atlas of strings rasterized by the platform.
// Paths are filled with stencil-then-cover outside the batch.
#include <algorithm>
#include <cstddef>

#include "c2d.h"

namespace rt::c2d {

static GLuint gSolidProg = 0, gSolidVao = 0, gSolidVbo = 0;
static GLint uSolidColor = -1, uSolidSize = -1;

struct Vtx {
  float x, y, u, v, r, g, b, a, c0, c1, c2, c3, mode, aux;
};

static std::vector<Vtx> gBatch;
static Canvas* gBatchTarget = nullptr;
static GLuint gBatchTex = 0;
static std::string gBatchComp;
static bool gBatchSmooth = true;
static Canvas* gBound = nullptr;  // target whose framebuffer/viewport our GL state is set for
static GLuint gQuadProg = 0, gQuadVao = 0, gQuadVbo = 0;
static GLint uQuadSize = -1;
static GLuint gAtlas = 0;

static void ensurePrograms() {
  if (gSolidProg) return;
  gSolidProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; uniform vec2 uSize;\n"
      "void main(){ gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0, 1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; uniform vec4 uColor; out vec4 o; void main(){ o = uColor; }\n");
  uSolidColor = glGetUniformLocation(gSolidProg, "uColor");
  uSolidSize = glGetUniformLocation(gSolidProg, "uSize");
  glGenVertexArrays(1, &gSolidVao);
  glGenBuffers(1, &gSolidVbo);
  glBindVertexArray(gSolidVao);
  glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  gQuadProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; layout(location=1) in vec2 aUV; layout(location=2) in vec4 "
      "aColor;\n"
      "layout(location=3) in vec4 aClamp; layout(location=4) in float aMode; layout(location=5) in float aAux; uniform "
      "vec2 uSize;\n"
      "out vec2 vUV; out vec4 vColor; out vec4 vClamp; flat out int vMode; flat out float vAux;\n"
      "void main(){ vUV = aUV; vColor = aColor; vClamp = aClamp; vMode = int(aMode + 0.5); vAux = aAux;\n"
      "  gl_Position = vec4(aPos.x / uSize.x * 2.0 - 1.0, 1.0 - aPos.y / uSize.y * 2.0, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; in vec2 vUV; in vec4 vColor; in vec4 vClamp; flat in int vMode; flat in "
      "float vAux;\n"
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
      "  else if (vMode == 1) o = vColor * (vAux < 0.0 ? texture(uAtlas, uv).r : preblend(texture(uAtlas, uv).r, "
      "vAux));\n"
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
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, x));
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, u));
  glEnableVertexAttribArray(2);
  glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, r));
  glEnableVertexAttribArray(3);
  glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, c0));
  glEnableVertexAttribArray(4);
  glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, mode));
  glEnableVertexAttribArray(5);
  glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(Vtx, aux));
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
// clearing: the whole canvas is cleared next.
void bindTarget(Canvas* cv, bool clearing) {
  canvasContinue(cv, clearing);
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

void markDrawn(Canvas* cv) {
  cv->msDirty = true;
  cv->changed = true;
  cv->presentDirty = true;
  if (cv->inLayers) markDirty();
}

static void setBlend(const std::string& op) {
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  if (op == "lighter")
    glBlendFunc(GL_ONE, GL_ONE);
  else if (op == "copy")
    glBlendFunc(GL_ONE, GL_ZERO);
  else if (op == "destination-out")
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
  else if (op == "destination-in")
    glBlendFunc(GL_ZERO, GL_SRC_ALPHA);
  else if (op == "source-atop")
    glBlendFunc(GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  else if (op == "destination-over")
    glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ONE);
  else if (op == "xor")
    glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  else
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // source-over (premultiplied)
}

// Vertex uploads: glBufferData per draw, or (gDiag.ring) sub-uploads into one buffer store that is
// replaced (orphaned) only when full. Returns the byte offset of the data.
struct Ring {
  GLsizeiptr cap = 0, pos = 0;
};

static Ring gQuadRing, gSolidRing;

static GLsizeiptr upload(Ring& r, const void* p, GLsizeiptr n, GLsizeiptr align) {
  if (!gDiag.ring) {
    glBufferData(GL_ARRAY_BUFFER, n, p, GL_STREAM_DRAW);
    r.cap = 0;
    return 0;
  }
  GLsizeiptr off = (r.pos + align - 1) / align * align;
  if (r.cap < n || off + n > r.cap) {
    r.cap = std::max<GLsizeiptr>(n, (GLsizeiptr)1 << 20);
    glBufferData(GL_ARRAY_BUFFER, r.cap, nullptr, GL_STREAM_DRAW);  // draws in flight keep the old store
    off = 0;
  }
  glBufferSubData(GL_ARRAY_BUFFER, off, n, p);
  r.pos = off + n;
  return off;
}

static void flushBatch() {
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
void batchFor(Canvas2D* c, GLuint tex) {
  // The 3D scene is done: without this the driver keeps it until the frame's end, and on a slow CPU the
  // GPU idles for the milliseconds in between, which can cost the frame its vsync. (Not when the canvases
  // are composed here: no gain was measured, and it costs about 0.5 ms of CPU.)
  if (gWebglDrew) {
    if (gDiag.earlyFlush && scActive()) glFlush();
    gWebglDrew = false;
  }
  Canvas* cv = c->canvas;
  bool same = !gBatch.empty() && gBatchTarget == cv && gBatchComp == c->s.comp &&
              (tex == 0 || gBatchTex == 0 || (gBatchTex == tex && gBatchSmooth == c->s.smoothing));
  if (!same) {
    flushBatch();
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
void pushQuad(const float p[4][2], float u0, float v0, float u1, float v1, const float col[4], const float clampR[4],
    QuadMode mode, float aux) {
  float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
  static const int idx[6] = {0, 1, 2, 2, 1, 3};
  for (int k = 0; k < 6; k++) {
    int i = idx[k];
    gBatch.push_back({p[i][0], p[i][1], uv[i][0], uv[i][1], col[0], col[1], col[2], col[3], clampR[0], clampR[1],
        clampR[2], clampR[3], (float)mode, aux});
  }
}

void premulColor(const Color& col, float alpha, float out[4]) {
  float a = col.a * alpha;
  out[0] = col.r * a;
  out[1] = col.g * a;
  out[2] = col.b * a;
  out[3] = a;
}

static void drawSolid(Canvas2D* c, std::vector<float>& v, GLenum mode, const float color[4]) {
  glUseProgram(gSolidProg);
  glUniform2f(uSolidSize, (float)c->canvas->w, (float)c->canvas->h);
  glUniform4fv(uSolidColor, 1, color);
  glBindVertexArray(gSolidVao);
  glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
  GLsizeiptr off = upload(gSolidRing, v.data(), (GLsizeiptr)(v.size() * sizeof(float)), 2 * sizeof(float));
  glDrawArrays(mode, (GLint)(off / (2 * sizeof(float))), (GLsizei)(v.size() / 2));
  glBindVertexArray(0);
}

// Stencil-then-cover: fan triangles into the stencil (non-zero winding), then a covering quad.
void fillPolygons(Canvas2D* c, const Polygons& polys, const Color& col, bool evenOdd) {
  float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
  std::vector<float> v;
  for (auto& p : polys) {
    if (p.size() < 3) continue;
    for (size_t i = 1; i + 1 < p.size(); i++) {
      v.insert(v.end(), {p[0].x, p[0].y, p[i].x, p[i].y, p[i + 1].x, p[i + 1].y});
    }
    for (auto& q : p) {
      minx = std::min(minx, q.x);
      miny = std::min(miny, q.y);
      maxx = std::max(maxx, q.x);
      maxy = std::max(maxy, q.y);
    }
  }
  if (v.empty()) return;
  flushBatch();
  bindTarget(c->canvas);
  if (!c->canvas->msStencil) canvasStencil(c->canvas);
  c->canvas->pathIdle = 0;
  markDrawn(c->canvas);
  glEnable(GL_STENCIL_TEST);
  glStencilMask(0xff);
  // multisampled stencil may not survive a render pass break: start from a cleared one
  glClearStencil(0);
  glClear(GL_STENCIL_BUFFER_BIT);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glDisable(GL_BLEND);
  glStencilFunc(GL_ALWAYS, 0, 0xff);
  if (evenOdd)
    glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
  else {
    glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
    glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP);
  }
  float zero[4] = {0, 0, 0, 0};
  drawSolid(c, v, GL_TRIANGLES, zero);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glStencilFunc(GL_NOTEQUAL, 0, 0xff);
  glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);  // leaves the stencil clear for the next path
  setBlend(c->s.comp);
  float pc[4];
  premulColor(col, c->s.alpha, pc);
  minx -= 1;
  miny -= 1;
  maxx += 1;
  maxy += 1;
  std::vector<float> q = {minx, miny, maxx, miny, minx, maxy, maxx, maxy};
  drawSolid(c, q, GL_TRIANGLE_STRIP, pc);
  glDisable(GL_STENCIL_TEST);
  if (gDiag.invalidate) {  // the stencil is cleared before every path: its contents are not needed
    GLenum att = GL_STENCIL_ATTACHMENT;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &att);
  }
}

void clearRectGL(Canvas2D* c, float x, float y, float w, float h) {
  Canvas* cv = c->canvas;
  flushBatch();
  const float* m = c->s.m;
  bool all = false;
  if (m[1] == 0 && m[2] == 0) {
    float x0 = m[0] * x + m[4], x1 = m[0] * (x + w) + m[4], y0 = m[3] * y + m[5], y1 = m[3] * (y + h) + m[5];
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    all = x0 <= 0 && y0 <= 0 && x1 >= cv->w && y1 >= cv->h;
  }
  bindTarget(cv, all);
  markDrawn(cv);
  if (all) {
    glClearColor(0, 0, 0, 0);
    glClearStencil(0);
    glStencilMask(0xff);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    return;
  }
  glDisable(GL_BLEND);
  std::vector<float> v;
  Pt p[4] = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x, y + h), xf(c->s, x + w, y + h)};
  for (auto& q : p) {
    v.push_back(q.x);
    v.push_back(q.y);
  }
  float zero[4] = {0, 0, 0, 0};
  drawSolid(c, v, GL_TRIANGLE_STRIP, zero);
}

void atlasUpload(int x, int y, int w, int h, int strideBytes, const void* coverage) {
  ensurePrograms();
  if (gGLOwner == GL_OWNER_WEBGL) webglRestoreState();
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, gAtlas);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, strideBytes);
  glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RED, GL_UNSIGNED_BYTE, coverage);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glActiveTexture(GL_TEXTURE0);
}

void drawForget(Canvas2D* c) {
  if (gBatchTarget == c->canvas) flushBatch();
  if (gBound == c->canvas) {
    gBound = nullptr;
    gGLOwner = GL_OWNER_NONE;
  }
}

void drawReset() {
  gSolidProg = gSolidVao = gSolidVbo = 0;
  gQuadRing = Ring();
  gSolidRing = Ring();
  gQuadProg = gQuadVao = gQuadVbo = 0;
  gAtlas = 0;
  gBatch.clear();
  gBatchTarget = gBound = nullptr;
}

}  // namespace rt::c2d

namespace rt {
void c2dFlush() { c2d::flushBatch(); }
}  // namespace rt
