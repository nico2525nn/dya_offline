// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas2D drawing: steps are recorded (c2d_list.h) and reach GL when the canvas is shown or read, as far
// as the buffer they go to does not hold them already. A page that draws the same overlay again costs
// nothing; one that moves something costs the rectangles around it.
//
// Images, text and rectangles are textured/coloured quads, drawn with one call as long as the state
// stays the same. Text comes from an atlas of strings rasterized by the platform. Paths are filled with
// stencil-then-cover.
#include <algorithm>
#include <cstddef>
#include <cstring>

#include "c2d.h"
#include "measure.h"
#include "latestart.h"
#include "sc.h"

namespace rt::c2d {

static GLuint gSolidProg = 0, gSolidVao = 0, gSolidVbo = 0;
static GLint uSolidColor = -1, uSolidSize = -1;

struct Vtx {
  float x, y, u, v, r, g, b, a, c0, c1, c2, c3, mode, aux;
};

static GLuint gBound = 0;  // the framebuffer our GL state is set for
static GLuint gQuadProg = 0, gQuadVao = 0, gQuadVbo = 0;
static GLint uQuadSize = -1;
static GLuint gAtlas = 0;
static std::vector<Canvas2D*> gAll;                  // every 2D canvas
static uint64_t gIds = 1;                            // for Canvas2D::gen and base
static uint32_t gAtlasVersion = 1, gTextures = 1;    // Op::ver
constexpr size_t kMaxOps = 4000, kMaxTris = 200000;  // a canvas that is never cleared: drawn when it has that many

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

// Our GL state for drawing into fbo (only re-sent when someone else used GL in between).
static void bindTarget(GLuint fbo, int w, int h) {
  if (gGLOwner == GL_OWNER_C2D && gBound == fbo) return;
  ensurePrograms();
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(0, 0, w, h);
  if (gGLOwner != GL_OWNER_C2D) {
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DITHER);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, gAtlas);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
  }
  gGLOwner = GL_OWNER_C2D;
  gBound = fbo;
}

static void blendFor(uint8_t comp) {
  static const GLenum f[][2] = {
      {GL_ONE, GL_ONE_MINUS_SRC_ALPHA},                  // source-over (premultiplied)
      {GL_ONE, GL_ONE},                                  // lighter
      {GL_ONE, GL_ZERO},                                 // copy
      {GL_ZERO, GL_ONE_MINUS_SRC_ALPHA},                 // destination-out
      {GL_ZERO, GL_SRC_ALPHA},                           // destination-in
      {GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA},            // source-atop
      {GL_ONE_MINUS_DST_ALPHA, GL_ONE},                  // destination-over
      {GL_ONE_MINUS_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA},  // xor
  };
  glBlendFunc(f[comp][0], f[comp][1]);
}

// ---------------------------------------------------------------- drawing a list

// One draw call (OP_FILL: two), with its vertices in the arrays uploaded before.
struct Draw {
  const Op* op;      // the state: compositing, the path
  uint32_t tex = 0;  // image texture of the quads, 0: none
  bool smooth = true;
  GLint first = 0;
  GLsizei count = 0;
};

static std::vector<Vtx> gQuads;
static std::vector<float> gSolid;
static std::vector<Draw> gDraws;

static void addQuadVertices(const Op& o) {
  const float uv[4][2] = {{o.uv[0], o.uv[1]}, {o.uv[2], o.uv[1]}, {o.uv[0], o.uv[3]}, {o.uv[2], o.uv[3]}};
  for (int i : {0, 1, 2, 2, 1, 3})
    gQuads.push_back({o.p[2 * i], o.p[2 * i + 1], uv[i][0], uv[i][1], o.col[0], o.col[1], o.col[2], o.col[3],
        o.clamp[0], o.clamp[1], o.clamp[2], o.clamp[3], (float)o.kind, o.aux});
}

// The steps from `first` on that touch `area`, appended to gDraws and the vertex arrays.
static void collect(const List& l, size_t first, const Rect& area) {
  const size_t before = gDraws.size();
  for (size_t i = first; i < l.ops.size(); i++) {
    const Op& o = l.ops[i];
    if (!o.box.touches(area)) continue;
    if (o.kind == OP_FILL) {
      gDraws.push_back({&o, 0, true, (GLint)(gSolid.size() / 2), (GLsizei)(o.count / 2)});
      gSolid.insert(gSolid.end(), l.tris.begin() + o.first, l.tris.begin() + o.first + o.count);
      const float x0 = o.box.x0, y0 = o.box.y0, x1 = o.box.x1, y1 = o.box.y1;
      gSolid.insert(gSolid.end(), {x0, y0, x1, y0, x0, y1, x1, y1});  // covers what the stencil got
      continue;
    }
    const uint32_t tex = o.kind == OP_IMAGE ? o.tex : 0;
    Draw* d = gDraws.size() > before ? &gDraws.back() : nullptr;
    if (!d || d->op->kind == OP_FILL || d->op->comp != o.comp ||
        (tex && d->tex && (d->tex != tex || d->smooth != (bool)o.smooth))) {
      gDraws.push_back({&o, 0, true, (GLint)gQuads.size(), 0});
      d = &gDraws.back();
    }
    if (tex) {
      d->tex = tex;
      d->smooth = o.smooth;
    }
    addQuadVertices(o);
    d->count += 6;
  }
}

static void drawQuads(const Draw& d) {
  blendFor(d.op->comp);
  glUseProgram(gQuadProg);
  glBindVertexArray(gQuadVao);
  if (d.tex) {
    glBindTexture(GL_TEXTURE_2D, d.tex);
    GLint f = d.smooth ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
  }
  glDrawArrays(GL_TRIANGLES, d.first, d.count);
  if (d.tex && !d.smooth) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  }
}

// Stencil-then-cover: fan triangles into the stencil (non-zero winding), then a covering quad.
static void drawPath(const Draw& d) {
  glUseProgram(gSolidProg);
  glBindVertexArray(gSolidVao);
  glEnable(GL_STENCIL_TEST);
  glStencilMask(0xff);
  // multisampled stencil may not survive a render pass break: start from a cleared one
  glClearStencil(0);
  glClear(GL_STENCIL_BUFFER_BIT);
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  glDisable(GL_BLEND);
  glStencilFunc(GL_ALWAYS, 0, 0xff);
  if (d.op->evenOdd)
    glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
  else {
    glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
    glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP);
  }
  glDrawArrays(GL_TRIANGLES, d.first, d.count);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glStencilFunc(GL_NOTEQUAL, 0, 0xff);
  glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);  // leaves the stencil clear for the next path
  glEnable(GL_BLEND);
  blendFor(d.op->comp);
  glUniform4fv(uSolidColor, 1, d.op->col);
  glDrawArrays(GL_TRIANGLE_STRIP, d.first + d.count, 4);
  glDisable(GL_STENCIL_TEST);
}

// Text waits here until something is drawn, and goes to the atlas in one piece per line of it: for every upload the
// driver asks the kernel for a buffer, which took longer than making the text.
struct NewText {
  int x, y, w, h;
  size_t from;  // in gNewTexels
};

static std::vector<NewText> gNewTexts;
static std::vector<uint8_t> gNewTexels;

static void uploadTexts() {
  if (gNewTexts.empty()) return;
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, gAtlas);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  std::vector<uint8_t> line;
  for (size_t i = 0, end; i < gNewTexts.size(); i = end) {
    const NewText& a = gNewTexts[i];
    int right = a.x + a.w, h = a.h;
    for (end = i + 1; end < gNewTexts.size() && gNewTexts[end].y == a.y && gNewTexts[end].x >= right; end++) {
      right = gNewTexts[end].x + gNewTexts[end].w;
      h = std::max(h, gNewTexts[end].h);
    }
    const size_t w = (size_t)(right - a.x);
    line.assign(w * h, 0);  // what is between and below them belongs to nobody
    for (size_t k = i; k < end; k++) {
      const NewText& t = gNewTexts[k];
      for (int r = 0; r < t.h; r++)
        memcpy(&line[r * w + (t.x - a.x)], &gNewTexels[t.from + (size_t)r * t.w], (size_t)t.w);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, a.x, a.y, (GLsizei)w, h, GL_RED, GL_UNSIGNED_BYTE, line.data());
  }
  glActiveTexture(GL_TEXTURE0);
  gNewTexts.clear();
  gNewTexels.clear();
}

// Draws the steps from `first` on into the bound target: inside the areas, or all of them.
// alone: nothing else of the target is wanted.
static void drawList(
    Canvas* cv, const List& l, size_t first, const std::vector<Rect>& areas, bool clear, bool alone = false) {
  uploadTexts();
  const Rect all = {0, 0, cv->w, cv->h};
  const bool whole = areas.size() == 1 && !memcmp(&areas[0], &all, sizeof all);
  gQuads.clear();
  gSolid.clear();
  gDraws.clear();
  size_t end[kMaxDamage];
  for (size_t i = 0; i < areas.size(); i++) {
    collect(l, first, areas[i]);
    end[i] = gDraws.size();
  }
  if (!gQuads.empty()) {
    glUseProgram(gQuadProg);
    glUniform2f(uQuadSize, (float)cv->w, (float)cv->h);
    glBindBuffer(GL_ARRAY_BUFFER, gQuadVbo);
    glBufferData(GL_ARRAY_BUFFER, gQuads.size() * sizeof(Vtx), gQuads.data(), GL_STREAM_DRAW);
  }
  if (!gSolid.empty()) {
    glUseProgram(gSolidProg);
    glUniform2f(uSolidSize, (float)cv->w, (float)cv->h);
    glBindBuffer(GL_ARRAY_BUFFER, gSolidVbo);
    glBufferData(GL_ARRAY_BUFFER, gSolid.size() * sizeof(float), gSolid.data(), GL_STREAM_DRAW);
  }
  if (alone) {  // all of it: a tiler then has nothing to read back
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    clear = false;
  }
  if (!whole) glEnable(GL_SCISSOR_TEST);
  size_t d = 0;
  for (size_t i = 0; i < areas.size(); i++) {
    const Rect& r = areas[i];
    if (!whole) glScissor(r.x0, cv->h - r.y1, r.x1 - r.x0, r.y1 - r.y0);
    if (clear) {
      glClearColor(0, 0, 0, 0);
      glClear(GL_COLOR_BUFFER_BIT);
    }
    for (; d < end[i]; d++) {
      if (gDraws[d].op->kind == OP_FILL)
        drawPath(gDraws[d]);
      else
        drawQuads(gDraws[d]);
    }
  }
  if (!whole) glDisable(GL_SCISSOR_TEST);
  glBindVertexArray(0);
  if (!gSolid.empty()) {
    const GLenum att = GL_STENCIL_ATTACHMENT;  // cleared before every path
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &att);
  }
}

static bool hasPaths(const List& l) {
  return std::any_of(l.ops.begin(), l.ops.end(), [](const Op& o) { return o.kind == OP_FILL; });
}

// gDiag.c2dVerify: the pixels of a buffer of which parts were drawn again, against those of all of it drawn again.
static void verify(Canvas2D* c, int buf, const std::vector<Rect>& areas) {
  Canvas* cv = c->canvas;
  const Rect all = {0, 0, cv->w, cv->h};
  auto read = [&] {
    std::vector<uint32_t> px((size_t)cv->w * cv->h);
    glStateLost();
    glBindFramebuffer(GL_FRAMEBUFFER, buf < 0 ? cv->fbo : cv->show[buf].fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, cv->w, cv->h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    return px;
  };
  const auto parts = read();
  bindTarget(canvasC2dTarget(cv, buf, hasPaths(c->list)), cv->w, cv->h);
  drawList(cv, c->list, 0, {all}, true);
  canvasC2dDrawn(cv, buf);
  const auto whole = read();
  size_t wrong = 0, first = 0;
  for (size_t i = 0; i < whole.size(); i++)
    if (parts[i] != whole[i] && !wrong++) first = i;
  gDiagStats.c2dWrong += wrong;
  if (wrong)
    LOGW("2D: %zu pixels differ, first at %zu,%zu: %08x, %08x; %zu areas", wrong, first % cv->w,
        cv->h - 1 - first / cv->w, parts[first], whole[first], areas.size());
}

// Brings a buffer from what it holds to what the canvas shows. True if its pixels changed.
static bool bringUpToDate(Canvas2D* c, Contents& have, unsigned serial, int buf) {
  Canvas* cv = c->canvas;
  const bool known = have.serial == serial;
  if (known && have.gen == c->gen && have.base == c->base && have.list.ops.size() == c->list.ops.size()) return false;
  std::vector<Rect> areas = {{0, 0, cv->w, cv->h}};
  size_t first = 0;
  bool clear = true, patched = false;
  if (known && have.gen == c->gen && have.base == c->base) {
    first = have.list.ops.size();  // the same picture, drawn on
    clear = false;
  } else if (known && !have.base && !c->base && canvasInParts()) {
    areas = Damage(have.list, c->list, cv->w, cv->h).rects;
  }
  if (!areas.empty()) {
    diagQueryBegin(1);
    int64_t sum = 0;
    for (auto& r : areas) sum += r.area();
    if (known && !first && sum * 4 < (int64_t)cv->w * cv->h) {
      if (const GLuint fbo = patchTarget(cv, hasPaths(c->list))) {
        bindTarget(fbo, cv->w, cv->h);
        drawList(cv, c->list, 0, areas, true, true);
        patchCopy(cv, buf, (const int (*)[4])areas.data(), areas.size());
        patched = true;
      }
    }
    if (!patched) {
      bindTarget(canvasC2dTarget(cv, buf, hasPaths(c->list)), cv->w, cv->h);
      drawList(cv, c->list, first, areas, clear);
      canvasC2dDrawn(cv, buf);
    }
    diagQueryEnd();
    if (gDiag.c2dVerify && !c->base && clear) verify(c, buf, areas);
    gDiagStats.c2dDraws++;
    for (auto& r : areas) gDiagStats.c2dPixels += (double)r.area();
  }
  const bool all = areas.size() == 1 && areas[0].area() == (int64_t)cv->w * cv->h;
  have.inGoes = first || (known && have.inGoes && !all);
  have.serial = serial;
  have.gen = c->gen;
  have.base = c->base;
  have.list = c->list;
  return !areas.empty();
}

// The recorded steps cannot be drawn again later (something they use goes away, or there are too many): the
// canvas' texture gets them now, and the list goes on from its pixels.
static void settle(Canvas2D* c) {
  if (c->list.ops.empty()) return;
  canvasResolve(c->canvas);
  c->list.clear();
  c->base = gIds++;
  c->tex.base = c->base;
  c->tex.list.clear();
}

// ---------------------------------------------------------------- recording

static void drew(Canvas2D* c) {
  Canvas* cv = c->canvas;
  // The 3D scene is done: without this the driver keeps it until the frame's end, and on a slow CPU the
  // GPU idles for the milliseconds in between, which can cost the frame its vsync. (Not when the canvases
  // are composed here: no gain was measured, and it costs about 0.5 ms of CPU.) A canvas that is not shown
  // may be drawn for a texture in the middle of the scene.
  if (gWebglDrew && cv->inLayers) {
    if (scActive() && lateHurry()) {
      webglLeaving();
      scEarlyFlush();
    }
    gWebglDrew = false;
  }
  cv->changed = true;
  cv->copied = false;
  if (cv->inLayers) markDirty();
}

static void restart(Canvas2D* c) {
  c->list.clear();
  c->gen = gIds++;
  c->base = 0;
}

static void add(Canvas2D* c, Op& o) {
  if (!o.box.empty()) c->list.ops.push_back(o);
  drew(c);
  if (c->list.ops.size() >= kMaxOps || c->list.tris.size() >= kMaxTris) settle(c);
}

static bool upright(const Pt (&p)[4]) {
  return p[0].x == p[2].x && p[1].x == p[3].x && p[0].y == p[1].y && p[2].y == p[3].y;
}

static bool covers(const Canvas* cv, const Pt (&p)[4]) {
  return upright(p) && std::min(p[0].x, p[1].x) <= 0 && std::max(p[0].x, p[1].x) >= cv->w &&
         std::min(p[0].y, p[2].y) <= 0 && std::max(p[0].y, p[2].y) >= cv->h;
}

void addQuad(Canvas2D* c, Op& o, const Pt (&p)[4]) {
  float sum = 0;
  for (int i = 0; i < 4; i++) {
    o.p[2 * i] = p[i].x;
    o.p[2 * i + 1] = p[i].y;
    sum += p[i].x + p[i].y;
  }
  if (!std::isfinite(sum)) return;  // like a browser
  o.comp = c->s.comp;
  o.box = pixelsOf(o.p, 4, c->canvas->w, c->canvas->h);
  if (o.kind == OP_TEXT) o.ver = gAtlasVersion;
  // what an opaque rectangle covers needs no drawing: the menus never clear the canvas
  if (o.kind == OP_COLOR && o.comp == COMP_SOURCE_OVER && o.col[3] == 1 && covers(c->canvas, p)) restart(c);
  add(c, o);
}

void addImage(Canvas2D* c, Op& o, const Pt (&p)[4], bool ofCanvas) {
  o.kind = OP_IMAGE;
  o.ver = gTextures;
  o.smooth = c->s.smoothing;
  addQuad(c, o, p);
  if (ofCanvas) settle(c);  // the other canvas may change at any time
}

void premulColor(const Color& col, float alpha, float out[4]) {
  float a = col.a * alpha;
  out[0] = col.r * a;
  out[1] = col.g * a;
  out[2] = col.b * a;
  out[3] = a;
}

void addTriangles(Canvas2D* c, size_t first, const Color& col, bool evenOdd) {
  const std::vector<float>& t = c->list.tris;
  if (t.size() == first) return;
  Op o;
  o.kind = OP_FILL;
  o.comp = c->s.comp;
  o.evenOdd = evenOdd;
  o.first = (uint32_t)first;
  o.count = (uint32_t)(t.size() - first);
  premulColor(col, c->s.alpha, o.col);
  o.box = pixelsOf(&t[first], o.count / 2, c->canvas->w, c->canvas->h);
  add(c, o);
}

void addClear(Canvas2D* c, float x, float y, float w, float h) {
  const Pt p[4] = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x, y + h), xf(c->s, x + w, y + h)};
  if (covers(c->canvas, p)) {
    restart(c);
    drew(c);
    return;
  }
  Op o;  // transparent black instead of what is there
  const Comp comp = c->s.comp;
  c->s.comp = COMP_COPY;
  addQuad(c, o, p);
  c->s.comp = comp;
}

void atlasUpload(int x, int y, int w, int h, int strideBytes, const void* coverage) {
  const size_t from = gNewTexels.size();
  gNewTexels.resize(from + (size_t)w * h);
  for (int r = 0; r < h; r++)
    memcpy(&gNewTexels[from + (size_t)r * w], (const uint8_t*)coverage + (size_t)r * strideBytes, (size_t)w);
  gNewTexts.push_back({x, y, w, h, from});
}

void atlasRestarts() {
  for (Canvas2D* c : gAll)
    if (std::any_of(c->list.ops.begin(), c->list.ops.end(), [](const Op& o) { return o.kind == OP_TEXT; })) settle(c);
  gAtlasVersion++;
}

void drawAdd(Canvas2D* c) { gAll.push_back(c); }

void drawForget(Canvas2D* c) { gAll.erase(std::remove(gAll.begin(), gAll.end(), c), gAll.end()); }

void drawReset() {
  gSolidProg = gSolidVao = gSolidVbo = 0;
  gQuadProg = gQuadVao = gQuadVbo = 0;
  gAtlas = 0;
  gNewTexts.clear();
  gNewTexels.clear();
  gBound = 0;
}

}  // namespace rt::c2d

namespace rt {

using namespace c2d;

bool c2dDraw(Canvas* cv, int buf) {
  auto c = (Canvas2D*)cv->ctx;
  if (!c) return false;
  if (buf >= 0) return bringUpToDate(c, c->show[buf], cv->show[buf].serial, buf);
  return bringUpToDate(c, c->tex, cv->texSerial, -1);
}

bool c2dRedrawable(Canvas* cv) {
  auto c = (Canvas2D*)cv->ctx;
  return c && !c->base;
}

bool c2dRepeatable(Canvas* cv) {
  auto c = (Canvas2D*)cv->ctx;
  return c && !c->base && !(c->tex.gen == c->gen && c->tex.inGoes);
}

void c2dTextureBack(Canvas* cv) {
  if (cv->ctx) ((Canvas2D*)cv->ctx)->tex.serial = cv->texSerial;
}

void c2dCleared(Canvas* cv) {
  if (cv->ctx) restart((Canvas2D*)cv->ctx);
}

void c2dTextureGoes(GLuint tex) {
  for (Canvas2D* c : gAll)
    if (std::any_of(
            c->list.ops.begin(), c->list.ops.end(), [&](const Op& o) { return o.kind == OP_IMAGE && o.tex == tex; }))
      settle(c);
  gTextures++;  // the name may come back for something else
}

bool c2dDiffers(Canvas* cv, int buf) {
  auto c = (Canvas2D*)cv->ctx;
  const Contents& have = c->show[buf];
  if (have.serial != cv->show[buf].serial || have.base || c->base) return true;
  return !(have.gen == c->gen && have.list.ops.size() == c->list.ops.size()) && !(have.list == c->list);
}

int c2dTurned(Canvas* cv, int buf, const Turn& turn, int (*areas)[4]) {
  auto c = (Canvas2D*)cv->ctx;
  Contents& have = c->show[buf];
  const ShowBuf& b = cv->show[buf];
  int n = -1;
  if (have.serial == b.serial && !have.base && !c->base) {
    n = 0;
    for (const Rect& r : Damage(have.list, c->list, cv->w, cv->h).rects) {
      const Rect t = turnedArea(r, cv->w, cv->h, turn.transform, b.w, b.h);
      if (t.empty()) continue;
      const int a[4] = {t.x0, t.y0, t.x1, t.y1};
      memcpy(areas[n++], a, sizeof a);
    }
  }
  have = c->tex;
  have.serial = b.serial;
  return n;
}

void c2dOverwritten(Canvas* cv, int buf) { ((Canvas2D*)cv->ctx)->show[buf].serial = 0; }

}  // namespace rt
