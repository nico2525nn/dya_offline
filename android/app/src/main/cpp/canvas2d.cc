// SPDX-License-Identifier: GPL-3.0-or-later
// Canvas 2D over GLES: the subset the game uses (docs/native-runtime.md). Drawing is recorded; what changed
// is drawn when the canvas is shown or read, through a 4x multisampled framebuffer: paths are filled with
// stencil-then-cover (non-zero winding), images and text are textured quads. Text is rasterized by the
// platform (Android Paint, Skia) and cached.
// This file: the JavaScript bindings and the context object; see c2d.h for the layers below.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "c2d.h"

namespace rt {

using namespace c2d;
using v8::FunctionCallbackInfo;
using v8::Local;
using v8::Value;

static v8::Global<v8::FunctionTemplate> gTpl;

// ---------------------------------------------------------------- bindings

// Every method and accessor goes through gate(): the receiver must be a context object made by
// contextObject (the Signature checks that) whose canvas still exists; the context then is gCur
// for the call (saved and restored, so a nested call from a toString() does not change it).
static Canvas2D* gCur = nullptr;
static int gLastId = -1;  // the canvas of the last call, found without a lookup
static Canvas2D* gLast = nullptr;

static Canvas2D* C(const FunctionCallbackInfo<Value>&) { return gCur; }

// one instance per method (a direct call, and profiles name the method)
template <v8::FunctionCallback F>
static void gate(const FunctionCallbackInfo<Value>& a) {
  auto self = a.This();
  if (self->InternalFieldCount() < 1) return;
  auto v = self->GetInternalField(0).As<Value>();
  if (!v->IsInt32()) return;
  const int id = v.As<v8::Int32>()->Value();
  if (id != gLastId) {
    Canvas* cv = canvasById(id);
    if (!cv || cv->kind != CanvasKind::C2D || !cv->ctx) return;
    gLastId = id;
    gLast = (Canvas2D*)cv->ctx;
  }
  Canvas2D* prev = gCur;
  gCur = gLast;
  F(a);
  gCur = prev;
}

static void illegalConstructor(const FunctionCallbackInfo<Value>& a) {
  a.GetIsolate()->ThrowException(v8::Exception::TypeError(v8str(a.GetIsolate(), "Illegal constructor")));
}

#define CTXN auto ctx = a.GetIsolate()->GetCurrentContext()
#define N(i) (a[i]->IsNumber() ? (float)a[i].As<v8::Number>()->Value() : (float)num(ctx, a[i]))

static void save(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  c->stack.push_back(c->s);
}

static void restore(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  if (!c->stack.empty()) {
    c->s = c->stack.back();
    c->stack.pop_back();
  }
}

static void mul(State& s, float a, float b, float cc, float d, float e, float f) {
  float* m = s.m;
  float n[6] = {m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * cc + m[2] * d, m[1] * cc + m[3] * d,
      m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5]};
  memcpy(m, n, sizeof n);
}

static void translate(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  mul(C(a)->s, 1, 0, 0, 1, N(0), N(1));
}

static void scale(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  mul(C(a)->s, N(0), 0, 0, N(1), 0, 0);
}

static void rotate(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  float r = N(0), cs = cosf(r), sn = sinf(r);
  mul(C(a)->s, cs, sn, -sn, cs, 0, 0);
}

static void transform(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  mul(C(a)->s, N(0), N(1), N(2), N(3), N(4), N(5));
}

static void setTransform(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  float* m = C(a)->s.m;
  m[0] = N(0);
  m[1] = N(1);
  m[2] = N(2);
  m[3] = N(3);
  m[4] = N(4);
  m[5] = N(5);
}

static void resetTransform(const FunctionCallbackInfo<Value>& a) {
  float* m = C(a)->s.m;
  m[0] = m[3] = 1;
  m[1] = m[2] = m[4] = m[5] = 0;
}

static void beginPath(const FunctionCallbackInfo<Value>& a) { C(a)->path.clear(); }

static void closePath(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  if (c->path.empty() || c->path.back().pts.empty()) return;
  c->path.back().closed = true;
  Pt first = c->path.back().pts[0];
  c->path.push_back(Sub());
  c->path.back().pts.push_back(first);
}

static void moveTo(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  c->path.push_back(Sub());
  c->path.back().pts.push_back(xf(c->s, N(0), N(1)));
}

static void lineTo(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  if (c->path.empty()) c->path.push_back(Sub());
  c->path.back().pts.push_back(xf(c->s, N(0), N(1)));
}

static void arc(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  addArc(C(a)->path, C(a)->s, N(0), N(1), N(2), N(3), N(4), a.Length() > 5 && a[5]->BooleanValue(a.GetIsolate()));
}

static void rect(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  float x = N(0), y = N(1), w = N(2), h = N(3);
  Sub s;
  s.pts = {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x + w, y + h), xf(c->s, x, y + h)};
  s.closed = true;
  c->path.push_back(s);
  c->path.push_back(Sub());
  c->path.back().pts.push_back(xf(c->s, x, y));
}

static void quadraticCurveTo(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  if (c->path.empty() || c->path.back().pts.empty()) {
    c->path.push_back(Sub());
    c->path.back().pts.push_back(xf(c->s, N(0), N(1)));
  }
  Pt p0 = c->path.back().pts.back(), p1 = xf(c->s, N(0), N(1)), p2 = xf(c->s, N(2), N(3));
  for (int i = 1; i <= 16; i++) {
    float t = i / 16.f, u = 1 - t;
    c->path.back().pts.push_back(
        {u * u * p0.x + 2 * u * t * p1.x + t * t * p2.x, u * u * p0.y + 2 * u * t * p1.y + t * t * p2.y});
  }
}

static void bezierCurveTo(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  if (c->path.empty() || c->path.back().pts.empty()) {
    c->path.push_back(Sub());
    c->path.back().pts.push_back(xf(c->s, N(0), N(1)));
  }
  Pt p0 = c->path.back().pts.back(), p1 = xf(c->s, N(0), N(1)), p2 = xf(c->s, N(2), N(3)), p3 = xf(c->s, N(4), N(5));
  for (int i = 1; i <= 24; i++) {
    float t = i / 24.f, u = 1 - t;
    c->path.back().pts.push_back({u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x,
        u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y});
  }
}

static void fill(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  const size_t first = c->list.tris.size();
  for (auto& s : c->path) addFan(c->list.tris, s.pts.data(), s.pts.size());
  bool evenOdd = a.Length() > 0 && a[0]->IsString() && str(a.GetIsolate(), a[0]) == "evenodd";
  addTriangles(c, first, c->s.fill, evenOdd);
}

static void stroke(const FunctionCallbackInfo<Value>& a) {
  auto c = C(a);
  const size_t first = c->list.tris.size();
  addStroke(c->list.tris, c->path, c->s);
  addTriangles(c, first, c->s.stroke);
}

static bool gRawText = false;  // tests: text coverage without the gamma step

static void setRawText(const FunctionCallbackInfo<Value>& a) { gRawText = a[0]->BooleanValue(a.GetIsolate()); }

static void fillRect(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  float x = N(0), y = N(1), w = N(2), h = N(3);
  if (!(w != 0 && h != 0) || !std::isfinite(x + y + w + h)) return;
  Op o;
  o.kind = OP_COLOR;
  memcpy(o.clamp, kNoClamp, sizeof o.clamp);
  premulColor(c->s.fill, c->s.alpha, o.col);
  addQuad(c, o, {xf(c->s, x, y), xf(c->s, x + w, y), xf(c->s, x, y + h), xf(c->s, x + w, y + h)});
}

static void strokeRect(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  auto c = C(a);
  float x = N(0), y = N(1), w = N(2), h = N(3);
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
  CTXN;
  addClear(C(a), N(0), N(1), N(2), N(3));
}

static v8::Eternal<v8::String> kImgId, kCanvasId;

static void drawImage(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN;
  auto c = C(a);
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
    tw = im->w;
    th = im->h;
  } else if (src->Get(ctx, kCanvasId.Get(iso)).ToLocal(&v) && v->IsNumber()) {
    Canvas* sc = canvasById((int)num(ctx, v));
    if (!sc || sc->kind == CanvasKind::None || sc == c->canvas) return;
    canvasMake(sc);
    if (sc->kind == CanvasKind::C2D)
      canvasResolve(sc);
    else
      canvasEnsureCleared(sc);
    tex = sc->tex;
    tw = sc->w;
    th = sc->h;
    flip = true;
  } else {
    return;
  }
  if (!tw || !th) return;
  float sx = 0, sy = 0, sw = (float)tw, sh = (float)th, dx, dy, dw, dh;
  if (a.Length() >= 9) {
    sx = N(1);
    sy = N(2);
    sw = N(3);
    sh = N(4);
    dx = N(5);
    dy = N(6);
    dw = N(7);
    dh = N(8);
  } else if (a.Length() >= 5) {
    dx = N(1);
    dy = N(2);
    dw = N(3);
    dh = N(4);
  } else {
    dx = N(1);
    dy = N(2);
    dw = (float)tw;
    dh = (float)th;
  }
  if (sw < 0) {
    sx += sw;
    sw = -sw;
  }
  if (sh < 0) {
    sy += sh;
    sh = -sh;
  }
  if (dw < 0) {
    dx += dw;
    dw = -dw;
  }
  if (dh < 0) {
    dy += dh;
    dh = -dh;
  }
  // the source rectangle is clipped to the image, the destination shrinks with it
  if (sx < 0) {
    dx -= sx * dw / sw;
    dw += sx * dw / sw;
    sw += sx;
    sx = 0;
  }
  if (sy < 0) {
    dy -= sy * dh / sh;
    dh += sy * dh / sh;
    sh += sy;
    sy = 0;
  }
  if (sx + sw > tw) {
    dw -= (sx + sw - tw) * dw / sw;
    sw = tw - sx;
  }
  if (sy + sh > th) {
    dh -= (sy + sh - th) * dh / sh;
    sh = th - sy;
  }
  if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
  float u0 = sx / tw, u1 = (sx + sw) / tw, v0 = sy / th, v1 = (sy + sh) / th;
  if (flip) {
    v0 = 1.0f - v0;
    v1 = 1.0f - v1;
  }
  // keep samples inside the source rectangle (no bleeding from neighbouring sprites)
  float hu = 0.5f / tw, hv = 0.5f / th;
  float cl[4] = {std::min(u0, u1) + hu, std::min(v0, v1) + hv, std::max(u0, u1) - hu, std::max(v0, v1) - hv};
  if (cl[0] > cl[2]) cl[0] = cl[2] = (u0 + u1) * 0.5f;
  if (cl[1] > cl[3]) cl[1] = cl[3] = (v0 + v1) * 0.5f;
  Op o;
  o.tex = tex;
  o.uv[0] = u0, o.uv[1] = v0, o.uv[2] = u1, o.uv[3] = v1;
  std::fill_n(o.col, 4, c->s.alpha);
  memcpy(o.clamp, cl, sizeof cl);
  addImage(c, o, {xf(c->s, dx, dy), xf(c->s, dx + dw, dy), xf(c->s, dx, dy + dh), xf(c->s, dx + dw, dy + dh)}, flip);
}

static void fillText(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN;
  auto c = C(a);
  Local<v8::String> text;
  if (!a[0]->ToString(ctx).ToLocal(&text) || !text->Length()) return;
  const uint32_t id = textId(iso, text);
  State& s = c->s;
  float x = N(1), y = N(2);
  float scale = sqrtf(fabsf(s.m[0] * s.m[3] - s.m[1] * s.m[2]));
  if (scale <= 0) return;
  if (s.textAlign == ALIGN_CENTER || s.textAlign == ALIGN_RIGHT || s.textAlign == ALIGN_END) {
    const Measured* m = measure(iso, text, id, s);
    float width = m ? m->width : 0;
    x -= s.textAlign == ALIGN_CENTER ? width / 2 : width;
  }
  if (s.textBaseline == BASE_TOP)
    y += s.font->px * 0.88f;
  else if (s.textBaseline == BASE_MIDDLE)
    y += s.font->px * 0.35f;
  else if (s.textBaseline == BASE_BOTTOM)
    y -= s.font->px * 0.12f;
  bool axis = s.m[1] == 0 && s.m[2] == 0 && s.m[0] > 0 && s.m[3] > 0;
  Pt o = xf(s, x, y);
  // like Skia's axis-aligned text: x in quarter pixels (the fraction goes to the rasterizer),
  // the baseline on a whole pixel
  float bx = floorf(o.x), by = axis ? floorf(o.y + 0.5f) : floorf(o.y);
  float fx = axis ? roundf((o.x - bx) * 4) / 4 : 0;
  if (fx >= 1) {
    bx += 1;
    fx = 0;
  }
  const TextEntry t = textEntry(iso, text, id, s, scale, fx);
  if (!t.ok) return;
  float dm[6];
  if (axis) {
    dm[0] = 1;
    dm[1] = 0;
    dm[2] = 0;
    dm[3] = 1;
    dm[4] = bx - t.ox;
    dm[5] = by - t.oy;
  } else {
    dm[0] = s.m[0] / scale;
    dm[1] = s.m[1] / scale;
    dm[2] = s.m[2] / scale;
    dm[3] = s.m[3] / scale;
    dm[4] = o.x - (dm[0] * t.ox + dm[2] * t.oy);
    dm[5] = o.y - (dm[1] * t.ox + dm[3] * t.oy);
  }
  auto at = [&](float px, float py) -> Pt {
    return {dm[0] * px + dm[2] * py + dm[4], dm[1] * px + dm[3] * py + dm[5]};
  };
  const float w = (float)t.w, h = (float)t.h;
  const float A = (float)kAtlas;
  float u0 = t.x / A, v0 = t.y / A, u1 = (t.x + t.w) / A, v1 = (t.y + t.h) / A;
  Op op;
  op.kind = OP_TEXT;
  op.uv[0] = u0, op.uv[1] = v0, op.uv[2] = u1, op.uv[3] = v1;
  op.clamp[0] = u0 + 0.5f / A, op.clamp[1] = v0 + 0.5f / A, op.clamp[2] = u1 - 0.5f / A, op.clamp[3] = v1 - 0.5f / A;
  premulColor(s.fill, s.alpha, op.col);
  // Skia picks the text gamma table from the paint luminance, quantized to 3 bits
  int R = (int)lroundf(s.fill.r * 255), Gc = (int)lroundf(s.fill.g * 255), Bc = (int)lroundf(s.fill.b * 255);
  int lum = (R * 54 + Gc * 183 + Bc * 19) >> 8;
  int idx = lum >> 5;
  int srcI = (idx << 5) | (idx << 2) | (idx >> 1);
  op.aux = gRawText ? -1.0f : srcI / 255.0f;
  addQuad(c, op, {at(0, 0), at(w, 0), at(0, h), at(w, h)});
}

static void strokeText(const FunctionCallbackInfo<Value>& a) {}  // not used by the game

// getImageData(x, y, w, h) -> {width, height, data: Uint8ClampedArray} (unpremultiplied, like the browser)
static void getImageData(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN;
  auto c = C(a);
  double xd = num(ctx, a[0]), yd = num(ctx, a[1]), wd = num(ctx, a[2]), hd = num(ctx, a[3]);
  Canvas* cv = c->canvas;
  if (!(wd >= 1 && hd >= 1) || !std::isfinite(xd) || !std::isfinite(yd)) {
    iso->ThrowException(
        v8::Exception::RangeError(v8str(iso, "getImageData: the source width or height is 0 or invalid")));
    return;
  }
  if (wd * hd > (double)kMaxCanvasPixels) {
    iso->ThrowException(v8::Exception::RangeError(v8str(iso, "getImageData: the area is too large")));
    return;
  }
  int w = (int)wd, h = (int)hd;
  // only the part inside the canvas is read; the rest stays transparent black
  double x0 = std::max(xd, 0.0), y0 = std::max(yd, 0.0), x1 = std::min(xd + w, (double)cv->w),
         y1 = std::min(yd + h, (double)cv->h);
  std::vector<uint8_t> px((size_t)w * h * 4, 0);
  if (x1 > x0 && y1 > y0) {
    int rx = (int)x0, ry = (int)y0, rw = (int)x1 - rx, rh = (int)y1 - ry;
    int ox = rx - (int)xd, oy = ry - (int)yd;  // where the read part goes in the result (top row first)
    canvasResolve(cv);
    webglRestoreState();
    std::vector<uint8_t> part((size_t)rw * rh * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, cv->fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(rx, cv->h - ry - rh, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, part.data());  // bottom row first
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
      for (int k = 0; k < 3; k++)
        dst[i * 4 + k] = al ? (uint8_t)std::min(255u, (src[i * 4 + k] * 255 + al / 2) / al) : 0;
      dst[i * 4 + 3] = (uint8_t)al;
    }
  }
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "width"), v8::Integer::New(iso, w)).Check();
  o->Set(ctx, v8str(iso, "height"), v8::Integer::New(iso, h)).Check();
  o->Set(ctx, v8str(iso, "data"), v8::Uint8ClampedArray::New(ab, 0, px.size())).Check();
  a.GetReturnValue().Set(o);
}

static v8::Eternal<v8::String> kWidth;

// The same text gives the same object, frozen: a TextMetrics' attributes are read-only in browsers too.
static void measureText(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTXN;
  Local<v8::String> text;
  if (!a[0]->ToString(ctx).ToLocal(&text)) return;
  Measured* m = measure(iso, text, textId(iso, text), C(a)->s);
  if (m && !m->metrics.IsEmpty()) {
    a.GetReturnValue().Set(m->metrics);
    return;
  }
  auto o = v8::Object::New(iso);
  o->Set(ctx, kWidth.Get(iso), v8::Number::New(iso, m ? m->width : 0)).Check();
  if (m) {
    o->SetIntegrityLevel(ctx, v8::IntegrityLevel::kFrozen).Check();
    m->metrics.Reset(iso, o);
  }
  a.GetReturnValue().Set(o);
}

// ---- properties

// One of a few words; others are ignored.
template <typename T, size_t K>
static void setWord(const FunctionCallbackInfo<Value>& a, const char* const (&words)[K], T* dst) {
  std::string v = str(a.GetIsolate(), a[0]);
  for (size_t i = 0; i < K; i++)
    if (v == words[i]) *dst = (T)i;
}

#define PROP_WORD(name, field, words)                                    \
  static void get_##name(const FunctionCallbackInfo<Value>& a) {         \
    a.GetReturnValue().Set(v8str(a.GetIsolate(), words[C(a)->s.field])); \
  }                                                                      \
  static void set_##name(const FunctionCallbackInfo<Value>& a) { setWord(a, words, &C(a)->s.field); }
PROP_WORD(globalCompositeOperation, comp, kComps)
PROP_WORD(lineCap, lineCap, kLineCaps)
PROP_WORD(lineJoin, lineJoin, kLineJoins)
PROP_WORD(textAlign, textAlign, kTextAligns)
PROP_WORD(textBaseline, textBaseline, kTextBaselines)

static void get_font(const FunctionCallbackInfo<Value>& a) {
  a.GetReturnValue().Set(v8str(a.GetIsolate(), C(a)->s.font->css.c_str()));
}

static void get_letterSpacing(const FunctionCallbackInfo<Value>& a) {
  a.GetReturnValue().Set(v8str(a.GetIsolate(), C(a)->s.spacing->css.c_str()));
}

static void get_fillStyle(const FunctionCallbackInfo<Value>& a) {
  a.GetReturnValue().Set(v8str(a.GetIsolate(), cssOf(C(a)->s.fill).c_str()));
}

static void get_strokeStyle(const FunctionCallbackInfo<Value>& a) {
  a.GetReturnValue().Set(v8str(a.GetIsolate(), cssOf(C(a)->s.stroke).c_str()));
}

static void get_globalAlpha(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.alpha); }

static void get_lineWidth(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.lineWidth); }

static void get_miterLimit(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(C(a)->s.miterLimit); }

static void get_imageSmoothingEnabled(const FunctionCallbackInfo<Value>& a) {
  a.GetReturnValue().Set(C(a)->s.smoothing);
}

// The game sets the same few colours and fonts thousands of times a second: what a string means is kept by
// its hash (V8 computes that once per string). false: a browser would ignore the string.
template <typename T>
struct StrCache {
  struct E {
    v8::Global<v8::String> k;
    T v;
    bool ok = false;
  };

  E e[64];

  template <typename Parse>
  bool get(v8::Isolate* iso, Local<v8::String> s, T* out, Parse parse) {
    E& x = e[(uint32_t)s->GetIdentityHash() % 64];
    if (x.k.IsEmpty() || !x.k.Get(iso)->StringEquals(s)) {
      x.ok = parse(str(iso, s), &x.v);
      x.k.Reset(iso, s);
    }
    if (x.ok) *out = x.v;
    return x.ok;
  }

  void clear() {
    for (auto& x : e) x.k.Reset();
  }
};

static StrCache<Color> gColorCache;
static StrCache<const Font*> gFontCache;

static void setColor(const FunctionCallbackInfo<Value>& a, Color* dst) {
  if (a[0]->IsString()) gColorCache.get(a.GetIsolate(), a[0].As<v8::String>(), dst, parseColor);
}

static void set_fillStyle(const FunctionCallbackInfo<Value>& a) { setColor(a, &C(a)->s.fill); }

static void set_strokeStyle(const FunctionCallbackInfo<Value>& a) { setColor(a, &C(a)->s.stroke); }

static void set_globalAlpha(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  float v = N(0);
  if (v >= 0 && v <= 1) C(a)->s.alpha = v;
}

static void set_lineWidth(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  float v = N(0);
  if (v > 0 && std::isfinite(v)) C(a)->s.lineWidth = v;
}

static void set_miterLimit(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  float v = N(0);
  if (v > 0) C(a)->s.miterLimit = v;
}

static void set_font(const FunctionCallbackInfo<Value>& a) {
  CTXN;
  Local<v8::String> v;
  if (!a[0]->ToString(ctx).ToLocal(&v)) return;
  gFontCache.get(a.GetIsolate(), v, &C(a)->s.font, [](const std::string& css, const Font** f) {
    *f = fontOf(css);
    return *f != nullptr;
  });
}

static void set_letterSpacing(const FunctionCallbackInfo<Value>& a) {
  if (auto v = spacingOf(str(a.GetIsolate(), a[0]))) C(a)->s.spacing = v;
}

static void set_imageSmoothingEnabled(const FunctionCallbackInfo<Value>& a) {
  C(a)->s.smoothing = a[0]->BooleanValue(a.GetIsolate());
}

void c2dReset() {  // the GL context is going away with all its objects
  gTpl.Reset();
  gColorCache.clear();
  gFontCache.clear();
  gLastId = -1;
  drawReset();
  textReset();
}

void* c2dCreate(Canvas* cv) {
  auto c = new Canvas2D();
  c->canvas = cv;
  drawAdd(c);
  return c;
}

void c2dDestroy(void* p) {
  auto c = (Canvas2D*)p;
  if (!c) return;
  drawForget(c);
  if (gCur == c) gCur = nullptr;
  gLastId = -1;
  delete c;
}

static void contextObject(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* cv = canvasById((int)num(ctx, a[0]));
  if (!cv || cv->kind != CanvasKind::C2D || !cv->ctx) {
    a.GetReturnValue().SetNull();
    return;
  }
  auto tpl = Local<v8::FunctionTemplate>::New(iso, gTpl);
  auto o = tpl->InstanceTemplate()->NewInstance(ctx).ToLocalChecked();
  o->SetInternalField(0, v8::Integer::New(iso, cv->id));  // the canvas id, looked up on each call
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

  struct E {
    const char* n;
    v8::FunctionCallback f;
  };

  const E fns[] = {
#define X(n) {#n, gate<n>},
      X(save) X(restore) X(translate) X(scale) X(rotate) X(transform) X(setTransform) X(resetTransform) X(beginPath)
          X(closePath) X(moveTo) X(lineTo) X(arc) X(rect) X(quadraticCurveTo) X(bezierCurveTo) X(fill) X(stroke) X(
              fillRect) X(strokeRect) X(clearRect) X(drawImage) X(fillText) X(strokeText) X(measureText) X(getImageData)
#undef X
  };
  for (auto& e : fns) proto->Set(iso, e.n, method(e.f));

  struct P {
    const char* n;
    v8::FunctionCallback g, s;
  };

  const P props[] = {
#define Y(n) {#n, gate<get_##n>, gate<set_##n>},
      Y(fillStyle) Y(strokeStyle) Y(globalAlpha) Y(globalCompositeOperation) Y(lineWidth) Y(lineCap) Y(lineJoin)
          Y(miterLimit) Y(font) Y(textAlign) Y(textBaseline) Y(letterSpacing) Y(imageSmoothingEnabled)
#undef Y
  };
  for (auto& p : props) proto->SetAccessorProperty(v8str(iso, p.n), method(p.g), method(p.s));
  gTpl.Reset(iso, ft);
  kWidth.Set(iso, v8::String::NewFromUtf8Literal(iso, "width", v8::NewStringType::kInternalized));
  kImgId.Set(iso, v8::String::NewFromUtf8Literal(iso, "__imgId", v8::NewStringType::kInternalized));
  kCanvasId.Set(iso, v8::String::NewFromUtf8Literal(iso, "__canvasId", v8::NewStringType::kInternalized));
  host->Set(ctx, v8str(iso, "CanvasRenderingContext2D"), ft->GetFunction(ctx).ToLocalChecked()).Check();
  setFn(iso, host, "context2d", contextObject);
  setFn(iso, host, "textRaw", setRawText);
}

}  // namespace rt
