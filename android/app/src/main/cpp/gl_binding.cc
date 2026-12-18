// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL 1 on GLES 3: the subset three.js r109 uses (see docs/native-runtime.md).
// WebGL objects are JS objects holding the GL name in an internal field. The default framebuffer
// is the canvas' drawing buffer (an FBO). GL state the runtime itself changes (Canvas2D drawing,
// compositing) is restored from a shadow copy before the next WebGL call.
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "rt.h"

namespace rt {

using v8::FunctionCallbackInfo;
using v8::Local;
using v8::Value;

// What WebGL validation needs to know about a buffer: its size, the target it was first bound to
// (WebGL 1 does not allow both), and for index buffers a copy of the data, so that draws can be
// checked against the vertex data (as Chrome does) instead of letting GL read out of range.
struct BufInfo {
  GLsizeiptr size = 0;
  GLenum target = 0;
  std::vector<uint8_t> data;                        // ELEMENT_ARRAY_BUFFER only
  std::unordered_map<uint64_t, uint32_t> maxIndex;  // (type, offset, count) -> largest index
};
struct Attrib {
  bool enabled = false;
  GLuint buffer = 0;
  GLint size = 4;
  GLenum type = GL_FLOAT;
  GLsizei stride = 0;
  GLintptr offset = 0;
  GLuint divisor = 0;
  bool normalized = false;
};
static const int kMaxAttribs = 16;   // WebGL reports at most this many (getParameter)

struct WebGL {
  Canvas* canvas = nullptr;
  GLenum error = GL_NO_ERROR;   // first error found by the binding's own checks (getError reports it first)
  GLuint elementBuffer = 0;
  std::unordered_map<GLuint, BufInfo> bufs;
  Attrib attribs[kMaxAttribs];
  bool flipY = false, premultiply = false;
  int unpackAlignment = 4, packAlignment = 4;
  // shadow of the state WebGL code set
  GLuint program = 0, arrayBuffer = 0, framebuffer = 0, renderbuffer = 0;
  GLenum activeTexture = GL_TEXTURE0;
  GLuint tex2d[32] = {0}, texCube[32] = {0};
  bool caps[8] = {false};
  GLenum blendEqRGB = GL_FUNC_ADD, blendEqA = GL_FUNC_ADD;
  GLenum bSrcRGB = GL_ONE, bDstRGB = GL_ZERO, bSrcA = GL_ONE, bDstA = GL_ZERO;
  float blendColor[4] = {0, 0, 0, 0};
  GLenum depthFunc = GL_LESS;
  bool depthMask = true;
  float depthNear = 0, depthFar = 1;
  bool colorMask[4] = {true, true, true, true};
  GLenum stFunc[2] = {GL_ALWAYS, GL_ALWAYS};
  GLint stRef[2] = {0, 0};
  GLuint stValMask[2] = {0xffffffff, 0xffffffff}, stWriteMask[2] = {0xffffffff, 0xffffffff};
  GLenum stFail[2] = {GL_KEEP, GL_KEEP}, stZFail[2] = {GL_KEEP, GL_KEEP}, stZPass[2] = {GL_KEEP, GL_KEEP};
  GLenum cullFace = GL_BACK, frontFace = GL_CCW;
  float lineWidth = 1, polyFactor = 0, polyUnits = 0;
  GLint viewport[4] = {0, 0, 0, 0}, scissor[4] = {0, 0, 0, 0};
  float clearColor[4] = {0, 0, 0, 0};
  float clearDepth = 1;
  GLint clearStencil = 0;
  bool alpha = false;
};

static const GLenum kCaps[8] = {GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST, GL_POLYGON_OFFSET_FILL,
                                GL_DITHER, GL_SAMPLE_ALPHA_TO_COVERAGE};
// Each WebGL canvas has its own context state (bindings, capabilities, ...); gCurGL is the one
// whose state is in GL now (all of them share the one GL context and its object names).
static WebGL* gCurGL = nullptr;
// one-entry cache of the canvas id -> context lookup in glOf (cleared when a context goes)
static int gLastGLId = -1;
static WebGL* gLastGL = nullptr;
static v8::Global<v8::FunctionTemplate> gCtxTpl;
static v8::Global<v8::ObjectTemplate> gObjTpl;   // WebGLBuffer, WebGLTexture, ... (1 internal field)

// Texture images already specified (texture, target, level) -> format and size. Re-specifying
// the same format and size with data is done as a sub-image upload: the same result without the
// driver reallocating storage (three.js re-uploads bone matrices every frame this way).
struct TexSpec { GLint ifmt; GLsizei w, h; GLenum format, type; };
static std::map<uint64_t, TexSpec> gTexSpecs;
static uint64_t specKey(WebGL* g, GLenum target, GLint level) {
  int unit = (int)(g->activeTexture - GL_TEXTURE0);
  if (unit < 0 || unit >= 32) return 0;
  GLuint tex = target == GL_TEXTURE_2D ? g->tex2d[unit] : g->texCube[unit];
  if (!tex) return 0;
  return ((uint64_t)tex << 24) | ((uint64_t)(target & 0xffff) << 8) | (uint64_t)(level & 0xff);
}

static void applyFramebuffer(WebGL* g) {
  glBindFramebuffer(GL_FRAMEBUFFER, g->framebuffer ? g->framebuffer : g->canvas->fbo);
}

void webglRestoreState() { gGLOwner = GL_OWNER_NONE; }

void webglReset() {
  gTexSpecs.clear();
  gLastGLId = -1;
  gLastGL = nullptr;
  gCurGL = nullptr;
  gGLOwner = GL_OWNER_NONE;
  gCtxTpl.Reset();
  gObjTpl.Reset();
}

int gWebglRestores = 0;
static void restore(WebGL* g) {
  gWebglRestores++;
  bool other = gCurGL != g;   // another WebGL context's state is in GL: everything it set goes
  applyFramebuffer(g);
  glBindVertexArray(0);
  glUseProgram(g->program);
  if (other) {
    // vertex attributes and the index buffer are state of the default vertex array (shared)
    for (int i = 0; i < kMaxAttribs; i++) {
      const Attrib& at = g->attribs[i];
      if (at.buffer) {
        glBindBuffer(GL_ARRAY_BUFFER, at.buffer);
        glVertexAttribPointer(i, at.size, at.type, at.normalized, at.stride, (const void*)(intptr_t)at.offset);
      }
      if (at.enabled) glEnableVertexAttribArray(i); else glDisableVertexAttribArray(i);
      glVertexAttribDivisor(i, at.divisor);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->elementBuffer);
  }
  glBindBuffer(GL_ARRAY_BUFFER, g->arrayBuffer);
  glBindRenderbuffer(GL_RENDERBUFFER, g->renderbuffer);
  for (int i = 0; i < (other ? 32 : 2); i++) {   // the runtime's own drawing only uses units 0 and 1
    glActiveTexture(GL_TEXTURE0 + i);
    glBindTexture(GL_TEXTURE_2D, g->tex2d[i]);
    glBindTexture(GL_TEXTURE_CUBE_MAP, g->texCube[i]);
  }
  glActiveTexture(g->activeTexture);
  for (int i = 0; i < 8; i++) { if (g->caps[i]) glEnable(kCaps[i]); else glDisable(kCaps[i]); }
  glBlendEquationSeparate(g->blendEqRGB, g->blendEqA);
  glBlendFuncSeparate(g->bSrcRGB, g->bDstRGB, g->bSrcA, g->bDstA);
  glBlendColor(g->blendColor[0], g->blendColor[1], g->blendColor[2], g->blendColor[3]);
  glDepthFunc(g->depthFunc);
  glDepthMask(g->depthMask);
  glDepthRangef(g->depthNear, g->depthFar);
  glColorMask(g->colorMask[0], g->colorMask[1], g->colorMask[2], g->colorMask[3]);
  glStencilFuncSeparate(GL_FRONT, g->stFunc[0], g->stRef[0], g->stValMask[0]);
  glStencilFuncSeparate(GL_BACK, g->stFunc[1], g->stRef[1], g->stValMask[1]);
  glStencilOpSeparate(GL_FRONT, g->stFail[0], g->stZFail[0], g->stZPass[0]);
  glStencilOpSeparate(GL_BACK, g->stFail[1], g->stZFail[1], g->stZPass[1]);
  glStencilMaskSeparate(GL_FRONT, g->stWriteMask[0]);
  glStencilMaskSeparate(GL_BACK, g->stWriteMask[1]);
  glCullFace(g->cullFace);
  glFrontFace(g->frontFace);
  glLineWidth(g->lineWidth);
  glPolygonOffset(g->polyFactor, g->polyUnits);
  glViewport(g->viewport[0], g->viewport[1], g->viewport[2], g->viewport[3]);
  glScissor(g->scissor[0], g->scissor[1], g->scissor[2], g->scissor[3]);
  glClearColor(g->clearColor[0], g->clearColor[1], g->clearColor[2], g->clearColor[3]);
  glClearDepthf(g->clearDepth);
  glClearStencil(g->clearStencil);
  glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
  glPixelStorei(GL_PACK_ALIGNMENT, g->packAlignment);
  gGLOwner = GL_OWNER_WEBGL;
  gCurGL = g;
}

void webglBeginCanvasUse(Canvas* c) { gGLOwner = GL_OWNER_NONE; }

// ---------------------------------------------------------------- helpers

// The WebGL context of a call: from the receiver (a context object holds its canvas id) or, for
// extension functions, from the function's data; null when the canvas is gone.
static WebGL* glOf(const FunctionCallbackInfo<Value>& a) {
  Local<Value> idv = a.Data().As<Value>();
  if (idv.IsEmpty() || !idv->IsInt32()) {
    auto self = a.This();
    if (self->InternalFieldCount() < 1) return nullptr;
    idv = self->GetInternalField(0).As<Value>();
    if (!idv->IsInt32()) return nullptr;
  }
  int id = idv.As<v8::Int32>()->Value();
  if (id == gLastGLId) return gLastGL;   // the same context as the last call (no canvas lookup)
  Canvas* c = canvasById(id);
  if (!c || c->kind != CanvasKind::WebGL || !c->ctx) return nullptr;
  gLastGLId = id;
  gLastGL = (WebGL*)c->ctx;
  return gLastGL;
}
// The context for a WebGL call, with its GL state current; null (the call does nothing) when
// there is none.
static inline WebGL* G(const FunctionCallbackInfo<Value>& a) {
  WebGL* g = glOf(a);
  if (!g) return nullptr;
  if (gGLOwner != GL_OWNER_WEBGL || gCurGL != g) restore(g);
  return g;
}
#define CTX auto ctx = a.GetIsolate()->GetCurrentContext()
#define I(n) ((GLint)num(ctx, a[n]))
#define U(n) ((GLuint)(int64_t)num(ctx, a[n]))
#define F(n) ((GLfloat)num(ctx, a[n]))
#define B(n) (a[n]->BooleanValue(a.GetIsolate()))

static Local<v8::Object> wrap(v8::Isolate* iso, GLuint name, int kind) {
  auto tpl = Local<v8::ObjectTemplate>::New(iso, gObjTpl);
  auto o = tpl->NewInstance(iso->GetCurrentContext()).ToLocalChecked();
  o->SetInternalField(0, v8::Integer::NewFromUnsigned(iso, name));
  o->SetInternalField(1, v8::Integer::New(iso, kind));
  return o;
}
static GLuint unwrap(Local<Value> v) {
  if (!v->IsObject()) return 0;
  auto o = v.As<v8::Object>();
  if (o->InternalFieldCount() < 2) return 0;
  return o->GetInternalField(0).As<v8::Value>().As<v8::Uint32>()->Value();
}
static GLint unwrapLoc(Local<Value> v) {
  if (!v->IsObject()) return -1;
  auto o = v.As<v8::Object>();
  if (o->InternalFieldCount() < 2) return -1;
  return o->GetInternalField(0).As<v8::Value>().As<v8::Int32>()->Value();
}
enum { K_BUFFER = 1, K_TEXTURE, K_PROGRAM, K_SHADER, K_FRAMEBUFFER, K_RENDERBUFFER, K_LOCATION };

// Raw bytes of an ArrayBufferView argument (and its length).
struct Bytes { std::vector<uint8_t> own; const void* p = nullptr; size_t n = 0; };
static bool viewBytes(Local<Value> v, Bytes* b) {
  if (v->IsArrayBufferView()) {
    auto view = v.As<v8::ArrayBufferView>();
    b->p = viewData(view);
    b->n = view->ByteLength();
    return true;
  }
  if (v->IsArrayBuffer()) {
    auto ab = v.As<v8::ArrayBuffer>();
    b->p = abData(ab);
    b->n = ab->ByteLength();
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- validation (WebGL 1 rules)

// Records an error like GL would (the first one until getError reads it).
static void setErr(WebGL* g, GLenum e) { if (g->error == GL_NO_ERROR) g->error = e; }

static int typeSize(GLenum type) {
  switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_FLOAT: case GL_UNSIGNED_INT: case GL_INT: return 4;
    default: return 0;
  }
}

// How many vertices an attribute's buffer holds from its offset on (0 if not even one).
static int64_t attribVertices(WebGL* g, const Attrib& at) {
  auto it = g->bufs.find(at.buffer);
  if (it == g->bufs.end()) return 0;
  int64_t elem = (int64_t)typeSize(at.type) * at.size;
  int64_t stride = at.stride ? at.stride : elem;
  int64_t size = it->second.size;
  if (elem <= 0 || at.offset + elem > size) return 0;
  return (size - at.offset - elem) / stride + 1;
}

// Every enabled attribute must have a buffer holding vertex `vertexEnd - 1` (and, for instanced
// attributes, the data for `instances`). Otherwise GL would read past the buffer (or, with no
// buffer bound, from client memory).
static bool attribsCover(WebGL* g, int64_t vertexEnd, int64_t instances) {
  for (auto& at : g->attribs) {
    if (!at.enabled) continue;
    if (!at.buffer) { setErr(g, GL_INVALID_OPERATION); return false; }
    int64_t n = attribVertices(g, at);
    int64_t need = at.divisor ? (instances + at.divisor - 1) / at.divisor : vertexEnd;
    if (need > n) { setErr(g, GL_INVALID_OPERATION); return false; }
  }
  return true;
}

static bool checkDrawArrays(WebGL* g, GLint first, GLsizei count, GLsizei instances) {
  if (first < 0 || count < 0 || instances < 0) { setErr(g, GL_INVALID_VALUE); return false; }
  if (count == 0 || instances == 0) return false;   // nothing to draw (not an error)
  return attribsCover(g, (int64_t)first + count, instances);
}

static const int64_t kMaxOffset = 0x7fffffff;   // larger than any buffer; keeps the sums below from overflowing

// A byte offset from the page; NaN and values no buffer can hold become -1 (INVALID_VALUE).
static int64_t offsetOf(double d) { return d >= 0 && d <= (double)kMaxOffset ? (int64_t)d : -1; }

static bool checkDrawElements(WebGL* g, GLsizei count, GLenum type, int64_t offset, GLsizei instances) {
  int ts = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
  if (!ts) { setErr(g, GL_INVALID_ENUM); return false; }
  if (count < 0 || offset < 0 || offset > kMaxOffset || instances < 0) { setErr(g, GL_INVALID_VALUE); return false; }
  if (offset % ts) { setErr(g, GL_INVALID_OPERATION); return false; }
  if (!g->elementBuffer) { setErr(g, GL_INVALID_OPERATION); return false; }
  if (count == 0 || instances == 0) return false;
  auto& b = g->bufs[g->elementBuffer];
  if (offset + (int64_t)count * ts > (int64_t)b.data.size()) { setErr(g, GL_INVALID_OPERATION); return false; }
  uint64_t key = ((uint64_t)ts << 60) | ((uint64_t)offset << 30) | (uint64_t)count;
  auto it = b.maxIndex.find(key);
  uint32_t mx = 0;
  if (it != b.maxIndex.end()) mx = it->second;
  else {
    const uint8_t* p = b.data.data() + offset;
    for (GLsizei i = 0; i < count; i++) {
      uint32_t v = ts == 1 ? p[i] : ts == 2 ? ((const uint16_t*)p)[i] : ((const uint32_t*)p)[i];
      if (v > mx) mx = v;
    }
    if (b.maxIndex.size() > 4096) b.maxIndex.clear();
    b.maxIndex.emplace(key, mx);
  }
  return attribsCover(g, (int64_t)mx + 1, instances);
}

// Bytes WebGL needs in a pixel array of w x h with the given row alignment (0 if invalid).
static bool pixelBytes(GLenum format, GLenum type, GLsizei w, GLsizei h, int align, size_t* need) {
  int ch = format == GL_RGBA ? 4 : format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 :
           (format == GL_LUMINANCE || format == GL_ALPHA || format == 0x1902 /*DEPTH_COMPONENT*/) ? 1 :
           format == 0x84F9 /*DEPTH_STENCIL*/ ? 1 : 0;
  if (!ch) return false;
  int bpp;
  switch (type) {
    case GL_UNSIGNED_BYTE: bpp = ch; break;
    case GL_FLOAT: bpp = ch * 4; break;
    case 0x8D61: case GL_HALF_FLOAT: bpp = ch * 2; break;   // HALF_FLOAT_OES
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1: bpp = 2; break;
    case GL_UNSIGNED_SHORT: bpp = 2; break;
    case GL_UNSIGNED_INT: case 0x84FA /*UNSIGNED_INT_24_8*/: bpp = 4; break;
    default: return false;
  }
  if (w <= 0 || h <= 0) { *need = 0; return true; }
  if (align != 1 && align != 2 && align != 4 && align != 8) align = 4;
  size_t row = (size_t)w * bpp, stride = (row + align - 1) / align * align;
  *need = stride * (size_t)(h - 1) + row;
  return true;
}

// The typed array kind WebGL requires for pixel data of this type.
static bool viewMatchesType(Local<Value> v, GLenum type) {
  switch (type) {
    case GL_UNSIGNED_BYTE: return v->IsUint8Array() || v->IsUint8ClampedArray();
    case GL_FLOAT: return v->IsFloat32Array();
    case GL_UNSIGNED_SHORT: case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_5_5_5_1: case 0x8D61: return v->IsUint16Array();
    case GL_UNSIGNED_INT: case 0x84FA: return v->IsUint32Array();
    default: return false;
  }
}

static const size_t kMaxUpload = (size_t)256 << 20;   // a single texture/buffer upload larger than this is refused

// ---------------------------------------------------------------- functions

static void activeTexture(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->activeTexture = U(0); glActiveTexture(g->activeTexture); }
static void attachShader(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glAttachShader(unwrap(a[0]), unwrap(a[1])); }
static void bindAttribLocation(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glBindAttribLocation(unwrap(a[0]), U(1), str(a.GetIsolate(), a[2]).c_str()); }
static void bindBuffer(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; GLenum t = U(0); GLuint b = unwrap(a[1]);
  if (t != GL_ARRAY_BUFFER && t != GL_ELEMENT_ARRAY_BUFFER) { setErr(g, GL_INVALID_ENUM); return; }
  if (b) {
    auto& info = g->bufs[b];
    if (info.target && info.target != t) { setErr(g, GL_INVALID_OPERATION); return; }   // WebGL 1: one target per buffer
    info.target = t;
  }
  if (t == GL_ARRAY_BUFFER) g->arrayBuffer = b; else g->elementBuffer = b;
  glBindBuffer(t, b);
}
static void bindFramebuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; g->framebuffer = unwrap(a[1]); applyFramebuffer(g); }
static void bindRenderbuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; g->renderbuffer = unwrap(a[1]); glBindRenderbuffer(GL_RENDERBUFFER, g->renderbuffer); }
static void bindTexture(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; GLenum t = U(0); GLuint tex = unwrap(a[1]);
  int unit = g->activeTexture - GL_TEXTURE0;
  if (unit >= 0 && unit < 32) { if (t == GL_TEXTURE_2D) g->tex2d[unit] = tex; else if (t == GL_TEXTURE_CUBE_MAP) g->texCube[unit] = tex; }
  glBindTexture(t, tex);
}
static void blendColor(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; for (int i = 0; i < 4; i++) g->blendColor[i] = F(i); glBlendColor(F(0), F(1), F(2), F(3)); }
static void blendEquation(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->blendEqRGB = g->blendEqA = U(0); glBlendEquation(U(0)); }
static void blendEquationSeparate(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->blendEqRGB = U(0); g->blendEqA = U(1); glBlendEquationSeparate(U(0), U(1)); }
static void blendFunc(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->bSrcRGB = g->bSrcA = U(0); g->bDstRGB = g->bDstA = U(1); glBlendFunc(U(0), U(1)); }
static void blendFuncSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; g->bSrcRGB = U(0); g->bDstRGB = U(1); g->bSrcA = U(2); g->bDstA = U(3);
  glBlendFuncSeparate(U(0), U(1), U(2), U(3));
}
static BufInfo* boundBuffer(WebGL* g, GLenum t) {
  GLuint b = t == GL_ARRAY_BUFFER ? g->arrayBuffer : t == GL_ELEMENT_ARRAY_BUFFER ? g->elementBuffer : 0;
  if (t != GL_ARRAY_BUFFER && t != GL_ELEMENT_ARRAY_BUFFER) { setErr(g, GL_INVALID_ENUM); return nullptr; }
  if (!b) { setErr(g, GL_INVALID_OPERATION); return nullptr; }
  return &g->bufs[b];
}
static void bufferData(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; Bytes b;
  GLenum t = U(0);
  BufInfo* info = boundBuffer(g, t);
  if (!info) return;
  const void* p = nullptr;
  size_t n = 0;
  std::vector<uint8_t> zeros;
  if (a[1]->IsNumber()) {
    double d = num(ctx, a[1]);
    if (!(d >= 0)) { setErr(g, GL_INVALID_VALUE); return; }
    if (d > kMaxUpload) { setErr(g, GL_OUT_OF_MEMORY); return; }
    n = (size_t)d;
    zeros.assign(n, 0);   // WebGL buffers start zeroed
    p = zeros.data();
  } else if (viewBytes(a[1], &b)) {
    p = b.p; n = b.n;
  } else {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  glBufferData(t, (GLsizeiptr)n, p, U(2));
  info->size = (GLsizeiptr)n;
  info->maxIndex.clear();
  if (t == GL_ELEMENT_ARRAY_BUFFER) info->data.assign((const uint8_t*)p, (const uint8_t*)p + n);
}
static void bufferSubData(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; Bytes b;
  GLenum t = U(0);
  BufInfo* info = boundBuffer(g, t);
  if (!info) return;
  double off = num(ctx, a[1]);
  if (!viewBytes(a[2], &b)) { setErr(g, GL_INVALID_VALUE); return; }
  if (!(off >= 0) || off + (double)b.n > (double)info->size) { setErr(g, GL_INVALID_VALUE); return; }
  glBufferSubData(t, (GLintptr)off, (GLsizeiptr)b.n, b.p);
  info->maxIndex.clear();
  if (t == GL_ELEMENT_ARRAY_BUFFER && info->data.size() >= (size_t)off + b.n) memcpy(info->data.data() + (size_t)off, b.p, b.n);
}
static void checkFramebufferStatus(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; a.GetReturnValue().Set((uint32_t)glCheckFramebufferStatus(U(0))); }
// gDiag.invalidate: when another user of GL takes over while the drawing buffer is bound, its
// depth/stencil are discarded (the frame's 3D drawing is done); a later draw that would read them
// before they are cleared again is counted (gDiagStats.unsafe): measurements only.
void webglLeaving() {
  WebGL* g = gCurGL;
  if (!gDiag.invalidate || !g || g->framebuffer || g->canvas->dsInvalid || !g->canvas->changed) return;
  GLenum att = GL_DEPTH_STENCIL_ATTACHMENT;
  glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &att);
  g->canvas->dsInvalid = true;
  gDiagStats.invalidated++;
}
static inline void checkDs(WebGL* g) {
  if (g->canvas->dsInvalid && !g->framebuffer && (g->caps[2] || g->caps[3])) gDiagStats.unsafe++;
}
// Drawing into the drawing buffer (not into a framebuffer object) changes what is shown.
static inline void drew(WebGL* g) {
  if (g && !g->framebuffer) { g->canvas->changed = true; g->canvas->presentDirty = true; if (g->canvas->inLayers) markDirty(); }
}
// The drawing buffer was presented and must read as cleared: clear it now, keeping the page's state.
static void lazyClear(WebGL* g) {
  if (!g || g->framebuffer || !g->canvas->needClear) return;
  g->canvas->needClear = false;
  g->canvas->dsInvalid = false;
  if (g->caps[4]) glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  glClearColor(0, 0, 0, 0);
  glClearDepthf(1);
  glClearStencil(0);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  if (g->caps[4]) glEnable(GL_SCISSOR_TEST);
  glColorMask(g->colorMask[0], g->colorMask[1], g->colorMask[2], g->colorMask[3]);
  glDepthMask(g->depthMask);
  glStencilMaskSeparate(GL_FRONT, g->stWriteMask[0]);
  glStencilMaskSeparate(GL_BACK, g->stWriteMask[1]);
  glClearColor(g->clearColor[0], g->clearColor[1], g->clearColor[2], g->clearColor[3]);
  glClearDepthf(g->clearDepth);
  glClearStencil(g->clearStencil);
}
static void clear(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return;
  GLbitfield m = U(0);
  if (g && !g->framebuffer && g->canvas->needClear) {
    // a clear of the whole buffer (all of colour, depth and stencil, nothing masked) replaces ours
    bool whole = (m & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) == (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) &&
                 !g->caps[4] && g->colorMask[0] && g->colorMask[1] && g->colorMask[2] && g->colorMask[3] && g->depthMask &&
                 (g->stWriteMask[0] & 0xff) == 0xff && (g->stWriteMask[1] & 0xff) == 0xff;
    if (whole) g->canvas->needClear = false; else lazyClear(g);
  }
  if (!g->framebuffer && (m & GL_DEPTH_BUFFER_BIT) && !g->caps[4] && g->depthMask) g->canvas->dsInvalid = false;
  glClear(m);
  drew(g);
}
static void clearColor(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; for (int i = 0; i < 4; i++) g->clearColor[i] = F(i); glClearColor(F(0), F(1), F(2), F(3)); }
static void clearDepth(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->clearDepth = F(0); glClearDepthf(F(0)); }
static void clearStencil(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->clearStencil = I(0); glClearStencil(I(0)); }
static void colorMask(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; for (int i = 0; i < 4; i++) g->colorMask[i] = B(i); glColorMask(B(0), B(1), B(2), B(3)); }
static void compileShader(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glCompileShader(unwrap(a[0])); }
static void createBuffer(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; GLuint n; glGenBuffers(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_BUFFER)); }
static void createFramebuffer(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; GLuint n; glGenFramebuffers(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_FRAMEBUFFER)); }
static void createProgram(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; a.GetReturnValue().Set(wrap(a.GetIsolate(), glCreateProgram(), K_PROGRAM)); }
static void createRenderbuffer(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; GLuint n; glGenRenderbuffers(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_RENDERBUFFER)); }
static void createShader(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; a.GetReturnValue().Set(wrap(a.GetIsolate(), glCreateShader(U(0)), K_SHADER)); }
static void createTexture(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; GLuint n; glGenTextures(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_TEXTURE)); }
static void cullFace(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->cullFace = U(0); glCullFace(U(0)); }
static void deleteBuffer(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a); if (!g) return; GLuint n = unwrap(a[0]);
  if (!n) return;
  // GL unbinds a deleted buffer from the bindings and from the (default) vertex array's attributes
  if (g->arrayBuffer == n) g->arrayBuffer = 0;
  if (g->elementBuffer == n) g->elementBuffer = 0;
  for (auto& at : g->attribs) if (at.buffer == n) at.buffer = 0;
  g->bufs.erase(n);
  glDeleteBuffers(1, &n);
}
static void deleteFramebuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; GLuint n = unwrap(a[0]); if (g->framebuffer == n) g->framebuffer = 0; glDeleteFramebuffers(1, &n); applyFramebuffer(g); }
static void deleteProgram(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; GLuint n = unwrap(a[0]); if (g->program == n) g->program = 0; glDeleteProgram(n); }
static void deleteRenderbuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; GLuint n = unwrap(a[0]); if (g->renderbuffer == n) g->renderbuffer = 0; glDeleteRenderbuffers(1, &n); }
static void deleteShader(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glDeleteShader(unwrap(a[0])); }
static void deleteTexture(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a); if (!g) return; GLuint n = unwrap(a[0]);
  for (int i = 0; i < 32; i++) { if (g->tex2d[i] == n) g->tex2d[i] = 0; if (g->texCube[i] == n) g->texCube[i] = 0; }
  for (auto it = gTexSpecs.begin(); it != gTexSpecs.end();) { if ((it->first >> 24) == n) it = gTexSpecs.erase(it); else ++it; }
  glDeleteTextures(1, &n);
}
static void depthFunc(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->depthFunc = U(0); glDepthFunc(U(0)); }
static void depthMask(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; g->depthMask = B(0); glDepthMask(B(0)); }
static void depthRange(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->depthNear = F(0); g->depthFar = F(1); glDepthRangef(F(0), F(1)); }
static void detachShader(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glDetachShader(unwrap(a[0]), unwrap(a[1])); }
static int capIndex(GLenum c) { for (int i = 0; i < 8; i++) if (kCaps[i] == c) return i; return -1; }
static void disable(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; int i = capIndex(U(0)); if (i >= 0) g->caps[i] = false; glDisable(U(0)); }
static void enable(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; int i = capIndex(U(0)); if (i >= 0) g->caps[i] = true; glEnable(U(0)); }
static void setAttribEnabled(const FunctionCallbackInfo<Value>& a, bool on) {
  CTX; auto g = G(a); if (!g) return;
  GLuint i = U(0);
  if (i >= (GLuint)kMaxAttribs) { setErr(g, GL_INVALID_VALUE); return; }
  g->attribs[i].enabled = on;
  if (on) glEnableVertexAttribArray(i); else glDisableVertexAttribArray(i);
}
static void disableVertexAttribArray(const FunctionCallbackInfo<Value>& a) { setAttribEnabled(a, false); }
static void enableVertexAttribArray(const FunctionCallbackInfo<Value>& a) { setAttribEnabled(a, true); }
static void drawArrays(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return;
  if (!checkDrawArrays(g, I(1), I(2), 1)) return;
  lazyClear(g); checkDs(g); glDrawArrays(U(0), I(1), I(2)); drew(g);
}
static void drawElements(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return;
  int64_t off = offsetOf(num(ctx, a[3]));
  if (!checkDrawElements(g, I(1), U(2), off, 1)) return;
  lazyClear(g); checkDs(g); glDrawElements(U(0), I(1), U(2), (const void*)(intptr_t)off); drew(g);
}
static void finish(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glFinish(); }
static void flush(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glFlush(); }
static void framebufferRenderbuffer(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glFramebufferRenderbuffer(U(0), U(1), U(2), unwrap(a[3])); }
static void framebufferTexture2D(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glFramebufferTexture2D(U(0), U(1), U(2), unwrap(a[3]), I(4)); }
static void frontFace(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->frontFace = U(0); glFrontFace(U(0)); }
static void generateMipmap(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glGenerateMipmap(U(0)); }

static Local<v8::Object> activeInfo(v8::Isolate* iso, GLint size, GLenum type, const char* name) {
  auto ctx = iso->GetCurrentContext();
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "size"), v8::Integer::New(iso, size)).Check();
  o->Set(ctx, v8str(iso, "type"), v8::Integer::NewFromUnsigned(iso, type)).Check();
  o->Set(ctx, v8str(iso, "name"), v8str(iso, name)).Check();
  return o;
}
static void getActiveAttrib(const FunctionCallbackInfo<Value>& a) {
  CTX; if (!G(a)) return; char name[256]; GLint size = 0; GLenum type = 0; GLsizei len = 0;
  glGetActiveAttrib(unwrap(a[0]), U(1), sizeof name, &len, &size, &type, name);
  if (len <= 0) { a.GetReturnValue().SetNull(); return; }
  a.GetReturnValue().Set(activeInfo(a.GetIsolate(), size, type, name));
}
static void getActiveUniform(const FunctionCallbackInfo<Value>& a) {
  CTX; if (!G(a)) return; char name[256]; GLint size = 0; GLenum type = 0; GLsizei len = 0;
  glGetActiveUniform(unwrap(a[0]), U(1), sizeof name, &len, &size, &type, name);
  if (len <= 0) { a.GetReturnValue().SetNull(); return; }
  a.GetReturnValue().Set(activeInfo(a.GetIsolate(), size, type, name));
}
static void getAttribLocation(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; a.GetReturnValue().Set(glGetAttribLocation(unwrap(a[0]), str(a.GetIsolate(), a[1]).c_str())); }
static void getError(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a); if (!g) return;
  GLenum e = g->error;
  g->error = GL_NO_ERROR;
  if (e == GL_NO_ERROR) e = glGetError();
  a.GetReturnValue().Set((uint32_t)e);
}

// Whether the GL driver lists an extension (WebGL shaders go to it as GLSL ES 1.00, so shader
// extensions must be the driver's own).
static bool hasGLExtension(const char* name) {
  static std::vector<std::string> exts;
  static bool loaded = false;
  if (!loaded) {
    GLint n = 0; glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) { const char* e = (const char*)glGetStringi(GL_EXTENSIONS, i); if (e) exts.push_back(e); }
    loaded = true;
  }
  for (auto& e : exts) if (e == name) return true;
  return false;
}
// WebGL extensions offered: core in GLES 3 (instancing, uint indices, float/half-float textures,
// depth textures) or present in the driver.
static bool webglExtensionSupported(const std::string& n) {
  if (n == "ANGLE_instanced_arrays" || n == "OES_element_index_uint" || n == "OES_texture_float" ||
      n == "OES_texture_half_float" || n == "OES_texture_half_float_linear" || n == "WEBGL_depth_texture") return true;
  if (n == "OES_texture_float_linear") return hasGLExtension("GL_OES_texture_float_linear");
  if (n == "OES_standard_derivatives") return hasGLExtension("GL_OES_standard_derivatives");
  if (n == "EXT_frag_depth") return hasGLExtension("GL_EXT_frag_depth");
  if (n == "EXT_shader_texture_lod") return hasGLExtension("GL_EXT_shader_texture_lod");
  if (n == "EXT_texture_filter_anisotropic" || n == "WEBKIT_EXT_texture_filter_anisotropic" || n == "MOZ_EXT_texture_filter_anisotropic")
    return hasGLExtension("GL_EXT_texture_filter_anisotropic");
  return false;
}

static void getExtension(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::string n = str(iso, a[0]);
  WebGL* g0 = G(a);
  if (!g0 || !webglExtensionSupported(n)) { a.GetReturnValue().SetNull(); return; }
  auto data = v8::Integer::New(iso, g0->canvas->id);   // extension functions act on this context
  auto o = v8::Object::New(iso);
  auto setc = [&](const char* k, uint32_t v) { o->Set(ctx, v8str(iso, k), v8::Integer::NewFromUnsigned(iso, v)).Check(); };
  if (n == "OES_texture_float" || n == "OES_texture_float_linear" || n == "OES_texture_half_float_linear" ||
      n == "OES_element_index_uint" || n == "EXT_frag_depth" || n == "EXT_shader_texture_lod") {
  } else if (n == "OES_texture_half_float") {
    setc("HALF_FLOAT_OES", 0x8D61);
  } else if (n == "WEBGL_depth_texture") {
    setc("UNSIGNED_INT_24_8_WEBGL", 0x84FA);
  } else if (n == "OES_standard_derivatives") {
    setc("FRAGMENT_SHADER_DERIVATIVE_HINT_OES", 0x8B8B);
  } else if (n == "EXT_texture_filter_anisotropic" || n == "WEBKIT_EXT_texture_filter_anisotropic" || n == "MOZ_EXT_texture_filter_anisotropic") {
    setc("TEXTURE_MAX_ANISOTROPY_EXT", 0x84FE);
    setc("MAX_TEXTURE_MAX_ANISOTROPY_EXT", 0x84FF);
  } else if (n == "ANGLE_instanced_arrays") {
    setc("VERTEX_ATTRIB_ARRAY_DIVISOR_ANGLE", 0x88FE);
    setFn(iso, o, "drawArraysInstancedANGLE", [](const FunctionCallbackInfo<Value>& a) {
      CTX; auto g = G(a); if (!g) return;
      if (!checkDrawArrays(g, I(1), I(2), I(3))) return;
      lazyClear(g); glDrawArraysInstanced(U(0), I(1), I(2), I(3)); drew(g); }, data);
    setFn(iso, o, "drawElementsInstancedANGLE", [](const FunctionCallbackInfo<Value>& a) {
      CTX; auto g = G(a); if (!g) return;
      int64_t off = offsetOf(num(ctx, a[3]));
      if (!checkDrawElements(g, I(1), U(2), off, I(4))) return;
      lazyClear(g); glDrawElementsInstanced(U(0), I(1), U(2), (const void*)(intptr_t)off, I(4)); drew(g); }, data);
    setFn(iso, o, "vertexAttribDivisorANGLE", [](const FunctionCallbackInfo<Value>& a) {
      CTX; auto g = G(a); if (!g) return;
      GLuint i = U(0);
      if (i >= (GLuint)kMaxAttribs) { setErr(g, GL_INVALID_VALUE); return; }
      g->attribs[i].divisor = U(1);
      glVertexAttribDivisor(i, U(1)); }, data);
  } else {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(o);
}

static Local<Value> intArray(v8::Isolate* iso, const GLint* v, int n) {
  auto ab = v8::ArrayBuffer::New(iso, n * 4); memcpy(abData(ab), v, n * 4);
  return v8::Int32Array::New(ab, 0, n);
}
static Local<Value> floatArray(v8::Isolate* iso, const GLfloat* v, int n) {
  auto ab = v8::ArrayBuffer::New(iso, n * 4); memcpy(abData(ab), v, n * 4);
  return v8::Float32Array::New(ab, 0, n);
}

// The values WebGL 1 defines for getParameter, each with its WebGL result type; anything else is
// INVALID_ENUM and null (GL is never asked for a name whose result size is not known here).
static void getParameter(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX; auto g = G(a); if (!g) return;
  GLenum p = U(0);
  auto ret = a.GetReturnValue();
  switch (p) {
    case GL_VERSION: ret.Set(v8str(iso, "WebGL 1.0 (OpenGL ES 2.0 Chromium)")); return;
    case GL_SHADING_LANGUAGE_VERSION: ret.Set(v8str(iso, "WebGL GLSL ES 1.0 (OpenGL ES GLSL ES 1.0 Chromium)")); return;
    case GL_VENDOR: ret.Set(v8str(iso, "WebKit")); return;
    case GL_RENDERER: ret.Set(v8str(iso, "WebKit WebGL")); return;
    case 0x9240: ret.Set(g->flipY); return;          // UNPACK_FLIP_Y_WEBGL
    case 0x9241: ret.Set(g->premultiply); return;    // UNPACK_PREMULTIPLY_ALPHA_WEBGL
    case 0x9243: ret.Set(0x9244); return;            // UNPACK_COLORSPACE_CONVERSION_WEBGL: BROWSER_DEFAULT_WEBGL
    case GL_VIEWPORT: case GL_SCISSOR_BOX: case GL_MAX_VIEWPORT_DIMS: {
      GLint v[4] = {0}; glGetIntegerv(p, v);
      ret.Set(intArray(iso, v, p == GL_MAX_VIEWPORT_DIMS ? 2 : 4)); return;
    }
    case GL_ALIASED_LINE_WIDTH_RANGE: case GL_ALIASED_POINT_SIZE_RANGE: case GL_DEPTH_RANGE: case GL_COLOR_CLEAR_VALUE: case GL_BLEND_COLOR: {
      GLfloat v[4] = {0}; glGetFloatv(p, v);
      ret.Set(floatArray(iso, v, (p == GL_COLOR_CLEAR_VALUE || p == GL_BLEND_COLOR) ? 4 : 2)); return;
    }
    case GL_COLOR_WRITEMASK: {
      auto arr = v8::Array::New(iso, 4);
      for (int i = 0; i < 4; i++) arr->Set(ctx, i, v8::Boolean::New(iso, g->colorMask[i])).Check();
      ret.Set(arr); return;
    }
    case GL_COMPRESSED_TEXTURE_FORMATS: {   // no compressed formats are offered
      ret.Set(v8::Uint32Array::New(v8::ArrayBuffer::New(iso, 0), 0, 0)); return;
    }
    case 0x84FF: {   // MAX_TEXTURE_MAX_ANISOTROPY_EXT
      if (!hasGLExtension("GL_EXT_texture_filter_anisotropic")) break;
      GLfloat f = 0; glGetFloatv(p, &f); ret.Set(f); return;
    }
    case GL_LINE_WIDTH: case GL_DEPTH_CLEAR_VALUE: case GL_POLYGON_OFFSET_FACTOR: case GL_POLYGON_OFFSET_UNITS: case GL_SAMPLE_COVERAGE_VALUE: {
      GLfloat f = 0; glGetFloatv(p, &f); ret.Set(f); return;
    }
    case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_STENCIL_TEST: case GL_SCISSOR_TEST: case GL_DITHER:
    case GL_POLYGON_OFFSET_FILL: case GL_SAMPLE_ALPHA_TO_COVERAGE: case GL_SAMPLE_COVERAGE: case GL_SAMPLE_COVERAGE_INVERT:
    case GL_DEPTH_WRITEMASK: {
      GLboolean b = 0; glGetBooleanv(p, &b); ret.Set((bool)b); return;
    }
    case GL_STENCIL_VALUE_MASK: case GL_STENCIL_WRITEMASK: case GL_STENCIL_BACK_VALUE_MASK: case GL_STENCIL_BACK_WRITEMASK: {
      GLint v = 0; glGetIntegerv(p, &v); ret.Set((uint32_t)v); return;
    }
    case GL_MAX_VERTEX_ATTRIBS: {
      GLint v = 0; glGetIntegerv(p, &v); ret.Set(v < kMaxAttribs ? v : kMaxAttribs); return;
    }
    case GL_ACTIVE_TEXTURE: case GL_ALPHA_BITS: case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_DEPTH_BITS:
    case GL_STENCIL_BITS: case GL_BLEND_DST_ALPHA: case GL_BLEND_DST_RGB: case GL_BLEND_EQUATION_ALPHA: case GL_BLEND_EQUATION_RGB:
    case GL_BLEND_SRC_ALPHA: case GL_BLEND_SRC_RGB: case GL_CULL_FACE_MODE: case GL_DEPTH_FUNC: case GL_FRONT_FACE:
    case GL_GENERATE_MIPMAP_HINT: case GL_IMPLEMENTATION_COLOR_READ_FORMAT: case GL_IMPLEMENTATION_COLOR_READ_TYPE:
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: case GL_MAX_CUBE_MAP_TEXTURE_SIZE: case GL_MAX_FRAGMENT_UNIFORM_VECTORS:
    case GL_MAX_RENDERBUFFER_SIZE: case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_TEXTURE_SIZE: case GL_MAX_VARYING_VECTORS:
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: case GL_MAX_VERTEX_UNIFORM_VECTORS: case GL_PACK_ALIGNMENT: case GL_UNPACK_ALIGNMENT:
    case GL_SAMPLE_BUFFERS: case GL_SAMPLES: case GL_STENCIL_BACK_FAIL: case GL_STENCIL_BACK_FUNC: case GL_STENCIL_BACK_PASS_DEPTH_FAIL:
    case GL_STENCIL_BACK_PASS_DEPTH_PASS: case GL_STENCIL_BACK_REF: case GL_STENCIL_CLEAR_VALUE: case GL_STENCIL_FAIL:
    case GL_STENCIL_FUNC: case GL_STENCIL_PASS_DEPTH_FAIL: case GL_STENCIL_PASS_DEPTH_PASS: case GL_STENCIL_REF:
    case GL_SUBPIXEL_BITS: case 0x8B8B /*FRAGMENT_SHADER_DERIVATIVE_HINT_OES*/: {
      GLint v = 0; glGetIntegerv(p, &v); ret.Set(v); return;
    }
    // bindings are objects in WebGL; the page keeps its own (three.js does not ask)
    case GL_ARRAY_BUFFER_BINDING: case GL_ELEMENT_ARRAY_BUFFER_BINDING: case GL_CURRENT_PROGRAM: case GL_FRAMEBUFFER_BINDING:
    case GL_RENDERBUFFER_BINDING: case GL_TEXTURE_BINDING_2D: case GL_TEXTURE_BINDING_CUBE_MAP:
      ret.SetNull(); return;
    default: break;
  }
  setErr(g, GL_INVALID_ENUM);
  ret.SetNull();
}
static void getProgramInfoLog(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return; char log[4096] = {0}; glGetProgramInfoLog(unwrap(a[0]), sizeof log, nullptr, log); a.GetReturnValue().Set(v8str(a.GetIsolate(), log));
}
static void getProgramParameter(const FunctionCallbackInfo<Value>& a) {
  CTX; if (!G(a)) return; GLint v = 0; GLenum p = U(1); glGetProgramiv(unwrap(a[0]), p, &v);
  if (p == GL_LINK_STATUS || p == GL_DELETE_STATUS || p == GL_VALIDATE_STATUS) a.GetReturnValue().Set((bool)v); else a.GetReturnValue().Set(v);
}
static void getShaderInfoLog(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return; char log[4096] = {0}; glGetShaderInfoLog(unwrap(a[0]), sizeof log, nullptr, log); a.GetReturnValue().Set(v8str(a.GetIsolate(), log));
}
static void getShaderParameter(const FunctionCallbackInfo<Value>& a) {
  CTX; if (!G(a)) return; GLint v = 0; GLenum p = U(1); glGetShaderiv(unwrap(a[0]), p, &v);
  if (p == GL_COMPILE_STATUS || p == GL_DELETE_STATUS) a.GetReturnValue().Set((bool)v); else a.GetReturnValue().Set(v);
}
static void getShaderPrecisionFormat(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate(); CTX; if (!G(a)) return;
  GLint range[2] = {0, 0}, prec = 0;
  glGetShaderPrecisionFormat(U(0), U(1), range, &prec);
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "rangeMin"), v8::Integer::New(iso, range[0])).Check();
  o->Set(ctx, v8str(iso, "rangeMax"), v8::Integer::New(iso, range[1])).Check();
  o->Set(ctx, v8str(iso, "precision"), v8::Integer::New(iso, prec)).Check();
  a.GetReturnValue().Set(o);
}
static void getShaderSource(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return; std::vector<char> s(65536); glGetShaderSource(unwrap(a[0]), (GLsizei)s.size(), nullptr, s.data()); a.GetReturnValue().Set(v8str(a.GetIsolate(), s.data()));
}
static void getUniformLocation(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return; GLint l = glGetUniformLocation(unwrap(a[0]), str(a.GetIsolate(), a[1]).c_str());
  if (l < 0) { a.GetReturnValue().SetNull(); return; }
  auto o = wrap(a.GetIsolate(), 0, K_LOCATION);
  o->SetInternalField(0, v8::Integer::New(a.GetIsolate(), l));
  a.GetReturnValue().Set(o);
}
static void hint(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glHint(U(0), U(1)); }
static void isContextLost(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(false); }
static void lineWidth(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->lineWidth = F(0); glLineWidth(F(0)); }
static void linkProgram(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glLinkProgram(unwrap(a[0])); }
static void pixelStorei(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; GLenum p = U(0);
  if (p == 0x9240) g->flipY = num(ctx, a[1]) != 0;
  else if (p == 0x9241) g->premultiply = num(ctx, a[1]) != 0;
  else if (p == 0x9243) {}
  else if (p == GL_UNPACK_ALIGNMENT || p == GL_PACK_ALIGNMENT) {
    GLint v = I(1);
    if (v != 1 && v != 2 && v != 4 && v != 8) { setErr(g, GL_INVALID_VALUE); return; }   // row sizes are computed with it
    (p == GL_UNPACK_ALIGNMENT ? g->unpackAlignment : g->packAlignment) = v;
    glPixelStorei(p, v);
  } else setErr(g, GL_INVALID_ENUM);
}
static void polygonOffset(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->polyFactor = F(0); g->polyUnits = F(1); glPolygonOffset(F(0), F(1)); }
static void readPixels(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return;
  GLsizei w = I(2), h = I(3); GLenum format = U(4), type = U(5);
  if (w < 0 || h < 0) { setErr(g, GL_INVALID_VALUE); return; }
  // WebGL 1: RGBA/UNSIGNED_BYTE always; RGBA/FLOAT for float framebuffers
  if (format != GL_RGBA || (type != GL_UNSIGNED_BYTE && type != GL_FLOAT)) { setErr(g, GL_INVALID_OPERATION); return; }
  if (!a[6]->IsArrayBufferView()) { setErr(g, GL_INVALID_VALUE); return; }
  if (!viewMatchesType(a[6], type)) { setErr(g, GL_INVALID_OPERATION); return; }
  size_t need = 0;
  if (!pixelBytes(format, type, w, h, g->packAlignment, &need)) { setErr(g, GL_INVALID_ENUM); return; }
  auto view = a[6].As<v8::ArrayBufferView>();
  if (view->ByteLength() < need) { setErr(g, GL_INVALID_OPERATION); return; }
  if (!need) return;
  lazyClear(g);
  glReadPixels(I(0), I(1), w, h, format, type, viewData(view));
}
static void renderbufferStorage(const FunctionCallbackInfo<Value>& a) {
  CTX; if (!G(a)) return; GLenum f = U(1);
  if (f == 0x84F9) f = GL_DEPTH24_STENCIL8;           // DEPTH_STENCIL
  else if (f == GL_DEPTH_COMPONENT16) f = GL_DEPTH_COMPONENT16;
  glRenderbufferStorage(U(0), f, I(2), I(3));
}
static void scissor(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; for (int i = 0; i < 4; i++) g->scissor[i] = I(i); glScissor(I(0), I(1), I(2), I(3)); }
static void shaderSource(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; std::string s = str(a.GetIsolate(), a[1]); const char* p = s.c_str(); glShaderSource(unwrap(a[0]), 1, &p, nullptr); }
static void stencilFunc(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; for (int i = 0; i < 2; i++) { g->stFunc[i] = U(0); g->stRef[i] = I(1); g->stValMask[i] = U(2); }
  glStencilFunc(U(0), I(1), U(2));
}
static void stencilFuncSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; GLenum f = U(0);
  for (int i = 0; i < 2; i++) { if (f == GL_FRONT_AND_BACK || (i == 0 && f == GL_FRONT) || (i == 1 && f == GL_BACK)) { g->stFunc[i] = U(1); g->stRef[i] = I(2); g->stValMask[i] = U(3); } }
  glStencilFuncSeparate(f, U(1), I(2), U(3));
}
static void stencilMask(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; g->stWriteMask[0] = g->stWriteMask[1] = U(0); glStencilMask(U(0)); }
static void stencilMaskSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; GLenum f = U(0);
  if (f != GL_BACK) g->stWriteMask[0] = U(1);
  if (f != GL_FRONT) g->stWriteMask[1] = U(1);
  glStencilMaskSeparate(f, U(1));
}
static void stencilOp(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; for (int i = 0; i < 2; i++) { g->stFail[i] = U(0); g->stZFail[i] = U(1); g->stZPass[i] = U(2); }
  glStencilOp(U(0), U(1), U(2));
}
static void stencilOpSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return; GLenum f = U(0);
  for (int i = 0; i < 2; i++) { if (f == GL_FRONT_AND_BACK || (i == 0 && f == GL_FRONT) || (i == 1 && f == GL_BACK)) { g->stFail[i] = U(1); g->stZFail[i] = U(2); g->stZPass[i] = U(3); } }
  glStencilOpSeparate(f, U(1), U(2), U(3));
}

// --- texture uploads

static GLenum internalFormatFor(GLenum ifmt, GLenum format, GLenum type) {
  if (type == GL_FLOAT) { if (format == GL_RGBA) return GL_RGBA32F; if (format == GL_RGB) return GL_RGB32F; if (format == GL_LUMINANCE || format == GL_ALPHA) return format; }
  if (type == 0x8D61) {   // HALF_FLOAT_OES
    if (format == GL_RGBA) return GL_RGBA16F; if (format == GL_RGB) return GL_RGB16F;
  }
  if (format == 0x1902 /*DEPTH_COMPONENT*/) return type == GL_UNSIGNED_SHORT ? GL_DEPTH_COMPONENT16 : GL_DEPTH_COMPONENT24;
  if (format == 0x84F9 /*DEPTH_STENCIL*/) return GL_DEPTH24_STENCIL8;
  return ifmt;
}
static GLenum typeFor(GLenum type) { return type == 0x8D61 ? GL_HALF_FLOAT : type == 0x84FA ? GL_UNSIGNED_INT_24_8 : type; }
static GLenum formatFor(GLenum format) { return format == 0x84F9 ? GL_DEPTH_STENCIL : format; }

static int bytesPerPixel(GLenum format, GLenum type) {
  int ch = format == GL_RGBA ? 4 : format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 : 1;
  if (type == GL_FLOAT) return ch * 4;
  if (type == 0x8D61 || type == GL_HALF_FLOAT) return ch * 2;
  if (type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1) return 2;
  if (type == GL_UNSIGNED_SHORT) return ch * 2;
  if (type == GL_UNSIGNED_INT || type == 0x84FA) return 4;
  return ch;
}

// Pixels of an image/canvas source as WebGL would upload them: top row first, then flipY/premultiply.
static bool sourcePixels(v8::Isolate* iso, Local<Value> src, WebGL* g, int* w, int* h, std::vector<uint8_t>* out) {
  if (!src->IsObject()) return false;
  auto ctx = iso->GetCurrentContext();
  auto o = src.As<v8::Object>();
  Local<Value> v;
  if (o->Get(ctx, v8str(iso, "__imgId")).ToLocal(&v) && v->IsNumber()) {
    Image* im = imageById((int)num(ctx, v));
    if (!im) return false;
    *w = im->w; *h = im->h;
    *out = im->rgba;   // unpremultiplied
    if (g->premultiply) {
      for (size_t i = 0; i + 3 < out->size(); i += 4) {
        unsigned al = (*out)[i + 3];
        for (int k = 0; k < 3; k++) (*out)[i + k] = (uint8_t)(((*out)[i + k] * al + 127) / 255);
      }
    }
  } else if (o->Get(ctx, v8str(iso, "__canvasId")).ToLocal(&v) && v->IsNumber()) {
    Canvas* c = canvasById((int)num(ctx, v));
    if (!c || !c->tex) return false;
    if (c->kind == CanvasKind::C2D) canvasResolve(c);
    else canvasEnsureCleared(c);
    *w = c->w; *h = c->h;
    out->resize((size_t)c->w * c->h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, out->data());   // bottom row first, premultiplied
    gGLOwner = GL_OWNER_NONE;
    // to top row first
    size_t row = (size_t)c->w * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < c->h / 2; y++) {
      memcpy(tmp.data(), &(*out)[y * row], row);
      memcpy(&(*out)[y * row], &(*out)[(c->h - 1 - y) * row], row);
      memcpy(&(*out)[(c->h - 1 - y) * row], tmp.data(), row);
    }
    if (!g->premultiply && c->kind == CanvasKind::C2D) {
      for (size_t i = 0; i + 3 < out->size(); i += 4) {
        unsigned al = (*out)[i + 3];
        if (al == 0) { (*out)[i] = (*out)[i + 1] = (*out)[i + 2] = 0; continue; }
        if (al == 255) continue;
        for (int k = 0; k < 3; k++) { unsigned c2 = ((*out)[i + k] * 255 + al / 2) / al; (*out)[i + k] = (uint8_t)(c2 > 255 ? 255 : c2); }
      }
    }
  } else {
    return false;
  }
  if (g->flipY) {
    size_t row = (size_t)*w * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < *h / 2; y++) {
      memcpy(tmp.data(), &(*out)[y * row], row);
      memcpy(&(*out)[y * row], &(*out)[(*h - 1 - y) * row], row);
      memcpy(&(*out)[(*h - 1 - y) * row], tmp.data(), row);
    }
  }
  return true;
}

static void convertRGBA(std::vector<uint8_t>* px, GLenum format, int w, int h) {
  if (format == GL_RGBA) return;
  int ch = format == GL_RGB ? 3 : format == GL_LUMINANCE_ALPHA ? 2 : 1;
  std::vector<uint8_t> o((size_t)w * h * ch);
  for (size_t i = 0, j = 0; i + 3 < px->size(); i += 4) {
    if (format == GL_RGB) { o[j++] = (*px)[i]; o[j++] = (*px)[i + 1]; o[j++] = (*px)[i + 2]; }
    else if (format == GL_ALPHA) o[j++] = (*px)[i + 3];
    else if (format == GL_LUMINANCE) o[j++] = (*px)[i];
    else { o[j++] = (*px)[i]; o[j++] = (*px)[i + 3]; }
  }
  px->swap(o);
}

static void texImage2D(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX; auto g = G(a); if (!g) return;
  GLenum target = U(0); GLint level = I(1); GLenum ifmt = U(2);
  if (a.Length() >= 9) {
    GLsizei w = I(3), h = I(4); GLenum format = U(6), type = U(7);
    if (w < 0 || h < 0 || I(5) != 0) { setErr(g, GL_INVALID_VALUE); return; }
    size_t need = 0;
    if (!pixelBytes(format, type, w, h, g->unpackAlignment, &need)) { setErr(g, GL_INVALID_ENUM); return; }
    if (need > kMaxUpload) { setErr(g, GL_OUT_OF_MEMORY); return; }
    Bytes b;
    const void* p = nullptr;
    std::vector<uint8_t> tmp;
    if (a[8]->IsNullOrUndefined()) {
      tmp.assign(need, 0);   // WebGL textures start zeroed
      p = tmp.data();
    } else if (viewBytes(a[8], &b)) {
      if (!viewMatchesType(a[8], type)) { setErr(g, GL_INVALID_OPERATION); return; }
      if (b.n < need) { setErr(g, GL_INVALID_OPERATION); return; }
      p = b.p;
      int bpp = bytesPerPixel(format, type);
      size_t rowRaw = (size_t)w * bpp, row = (rowRaw + g->unpackAlignment - 1) / g->unpackAlignment * g->unpackAlignment;
      if ((g->flipY || (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)) && h > 0) {
        tmp.assign((const uint8_t*)b.p, (const uint8_t*)b.p + need);
        if (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)
          for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { uint8_t* q = &tmp[y * row + x * 4]; for (int k = 0; k < 3; k++) q[k] = (uint8_t)((q[k] * q[3] + 127) / 255); }
        if (g->flipY) {
          std::vector<uint8_t> r(rowRaw);
          for (int y = 0; y < h / 2; y++) { memcpy(r.data(), &tmp[y * row], rowRaw); memcpy(&tmp[y * row], &tmp[(h - 1 - y) * row], rowRaw); memcpy(&tmp[(h - 1 - y) * row], r.data(), rowRaw); }
        }
        p = tmp.data();
      }
    }
    else { setErr(g, GL_INVALID_VALUE); return; }
    GLint ifm = internalFormatFor(ifmt, format, type);
    uint64_t key = specKey(g, target, level);
    if (key && p) {
      auto it = gTexSpecs.find(key);
      if (it != gTexSpecs.end() && it->second.ifmt == ifm && it->second.w == w && it->second.h == h &&
          it->second.format == format && it->second.type == type) {
        glTexSubImage2D(target, level, 0, 0, w, h, formatFor(format), typeFor(type), p);
        return;
      }
    }
    glTexImage2D(target, level, ifm, w, h, 0, formatFor(format), typeFor(type), p);
    if (key) gTexSpecs[key] = {ifm, w, h, format, type};
    return;
  }
  { uint64_t key = specKey(g, target, level); if (key) gTexSpecs.erase(key); }
  GLenum format = U(3), type = U(4);
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  if (!sourcePixels(iso, a[5], g, &w, &h, &px)) return;
  if (gGLOwner != GL_OWNER_WEBGL) restore(g);
  convertRGBA(&px, format, w, h);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(target, level, internalFormatFor(ifmt, format, type), w, h, 0, format, typeFor(type), px.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
}
static void texSubImage2D(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX; auto g = G(a); if (!g) return;
  if (a.Length() >= 9) {
    Bytes b;
    GLsizei w = I(4), h = I(5); GLenum format = U(6), type = U(7);
    if (w < 0 || h < 0 || !viewBytes(a[8], &b)) { setErr(g, GL_INVALID_VALUE); return; }
    size_t need = 0;
    if (!pixelBytes(format, type, w, h, g->unpackAlignment, &need)) { setErr(g, GL_INVALID_ENUM); return; }
    if (!viewMatchesType(a[8], type) || b.n < need) { setErr(g, GL_INVALID_OPERATION); return; }
    if (!need) return;
    const void* p = b.p;
    std::vector<uint8_t> tmp;
    if (g->flipY || (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)) {
      int bpp = bytesPerPixel(format, type);
      size_t rowRaw = (size_t)w * bpp, row = (rowRaw + g->unpackAlignment - 1) / g->unpackAlignment * g->unpackAlignment;
      tmp.assign((const uint8_t*)b.p, (const uint8_t*)b.p + need);
      if (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { uint8_t* q = &tmp[y * row + x * 4]; for (int k = 0; k < 3; k++) q[k] = (uint8_t)((q[k] * q[3] + 127) / 255); }
      if (g->flipY) {
        std::vector<uint8_t> r(rowRaw);
        for (int y = 0; y < h / 2; y++) { memcpy(r.data(), &tmp[y * row], rowRaw); memcpy(&tmp[y * row], &tmp[(h - 1 - y) * row], rowRaw); memcpy(&tmp[(h - 1 - y) * row], r.data(), rowRaw); }
      }
      p = tmp.data();
    }
    glTexSubImage2D(U(0), I(1), I(2), I(3), w, h, formatFor(format), typeFor(type), p);
    return;
  }
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  if (!sourcePixels(iso, a[6], g, &w, &h, &px)) return;
  if (gGLOwner != GL_OWNER_WEBGL) restore(g);
  convertRGBA(&px, U(4), w, h);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexSubImage2D(U(0), I(1), I(2), I(3), w, h, U(4), typeFor(U(5)), px.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
}
static void texParameterf(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glTexParameterf(U(0), U(1), F(2)); }
static void texParameteri(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glTexParameteri(U(0), U(1), I(2)); }

// --- uniforms

#define LOC (unwrapLoc(a[0]))
static void uniform1f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform1f(LOC, F(1)); }
static void uniform2f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform2f(LOC, F(1), F(2)); }
static void uniform3f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform3f(LOC, F(1), F(2), F(3)); }
static void uniform4f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform4f(LOC, F(1), F(2), F(3), F(4)); }
static void uniform1i(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform1i(LOC, I(1)); }
static void uniform2i(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform2i(LOC, I(1), I(2)); }
static void uniform3i(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform3i(LOC, I(1), I(2), I(3)); }
static void uniform4i(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glUniform4i(LOC, I(1), I(2), I(3), I(4)); }

// float vectors: Float32Array or plain arrays
static bool floats(v8::Local<v8::Context> ctx, Local<Value> v, std::vector<float>* tmp, const float** p, size_t* n) {
  if (v->IsFloat32Array()) {
    auto ta = v.As<v8::Float32Array>();
    *p = (const float*)viewData(ta);
    *n = ta->Length();
    return true;
  }
  if (v->IsArray()) {
    auto arr = v.As<v8::Array>();
    tmp->resize(arr->Length());
    for (uint32_t i = 0; i < arr->Length(); i++) (*tmp)[i] = (float)num(ctx, arr->Get(ctx, i).ToLocalChecked());
    *p = tmp->data();
    *n = tmp->size();
    return true;
  }
  return false;
}
static bool ints(v8::Local<v8::Context> ctx, Local<Value> v, std::vector<int>* tmp) {
  if (v->IsInt32Array()) {
    auto ta = v.As<v8::Int32Array>();
    tmp->resize(ta->Length());
    ta->CopyContents(tmp->data(), tmp->size() * 4);
    return true;
  }
  if (v->IsArray()) {
    auto arr = v.As<v8::Array>();
    tmp->resize(arr->Length());
    for (uint32_t i = 0; i < arr->Length(); i++) (*tmp)[i] = (int)num(ctx, arr->Get(ctx, i).ToLocalChecked());
    return true;
  }
  return false;
}
#define UNIF_FV(name, glfn, comps)                                                                          \
  static void name(const FunctionCallbackInfo<Value>& a) {                                                   \
    CTX; auto g = G(a); if (!g) return; std::vector<float> t; const float* p; size_t n;                              \
    if (!floats(ctx, a[1], &t, &p, &n) || n == 0 || n % comps) { setErr(g, GL_INVALID_VALUE); return; }      \
    glfn(LOC, (GLsizei)(n / comps), p);                                                                       \
  }
UNIF_FV(uniform1fv, glUniform1fv, 1)
UNIF_FV(uniform2fv, glUniform2fv, 2)
UNIF_FV(uniform3fv, glUniform3fv, 3)
UNIF_FV(uniform4fv, glUniform4fv, 4)
#define UNIF_IV(name, glfn, comps)                                                                          \
  static void name(const FunctionCallbackInfo<Value>& a) {                                                   \
    CTX; auto g = G(a); if (!g) return; std::vector<int> t;                                                          \
    if (!ints(ctx, a[1], &t) || t.empty() || t.size() % comps) { setErr(g, GL_INVALID_VALUE); return; }      \
    glfn(LOC, (GLsizei)(t.size() / comps), t.data());                                                         \
  }
UNIF_IV(uniform1iv, glUniform1iv, 1)
UNIF_IV(uniform2iv, glUniform2iv, 2)
UNIF_IV(uniform3iv, glUniform3iv, 3)
UNIF_IV(uniform4iv, glUniform4iv, 4)
#define UNIF_MAT(name, glfn, comps)                                                                         \
  static void name(const FunctionCallbackInfo<Value>& a) {                                                   \
    CTX; auto g = G(a); if (!g) return; std::vector<float> t; const float* p; size_t n;                              \
    if (!floats(ctx, a[2], &t, &p, &n) || n == 0 || n % comps) { setErr(g, GL_INVALID_VALUE); return; }      \
    if (B(1)) { setErr(g, GL_INVALID_VALUE); return; }   /* WebGL 1: transpose must be false */              \
    glfn(LOC, (GLsizei)(n / comps), GL_FALSE, p);                                                             \
  }
UNIF_MAT(uniformMatrix2fv, glUniformMatrix2fv, 4)
UNIF_MAT(uniformMatrix3fv, glUniformMatrix3fv, 9)
UNIF_MAT(uniformMatrix4fv, glUniformMatrix4fv, 16)

static void useProgram(const FunctionCallbackInfo<Value>& a) { auto g = G(a); if (!g) return; g->program = unwrap(a[0]); glUseProgram(g->program); }
static void validateProgram(const FunctionCallbackInfo<Value>& a) { if (!G(a)) return; glValidateProgram(unwrap(a[0])); }
static void vertexAttrib1f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glVertexAttrib1f(U(0), F(1)); }
static void vertexAttrib2f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glVertexAttrib2f(U(0), F(1), F(2)); }
static void vertexAttrib3f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glVertexAttrib3f(U(0), F(1), F(2), F(3)); }
static void vertexAttrib4f(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; glVertexAttrib4f(U(0), F(1), F(2), F(3), F(4)); }
static void vertexAttribPointer(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); if (!g) return;
  GLuint i = U(0); GLint size = I(1); GLenum type = U(2); GLsizei stride = I(4);
  int64_t off = offsetOf(num(ctx, a[5]));
  int ts = (type == GL_UNSIGNED_INT || type == GL_INT) ? 0 : typeSize(type);   // WebGL 1 has no 32-bit integer attributes
  if (!ts) { setErr(g, GL_INVALID_ENUM); return; }
  if (i >= (GLuint)kMaxAttribs || size < 1 || size > 4 || stride < 0 || stride > 255 || off < 0) { setErr(g, GL_INVALID_VALUE); return; }
  if (off % ts || stride % ts) { setErr(g, GL_INVALID_OPERATION); return; }
  // without a buffer, GL would take the offset as a client memory address
  if (!g->arrayBuffer) { setErr(g, GL_INVALID_OPERATION); return; }
  Attrib& at = g->attribs[i];
  at.buffer = g->arrayBuffer; at.size = size; at.type = type; at.stride = stride; at.offset = (GLintptr)off; at.normalized = B(3);
  glVertexAttribPointer(i, size, type, at.normalized, stride, (const void*)(intptr_t)off);
}
static void viewport(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); if (!g) return; for (int i = 0; i < 4; i++) g->viewport[i] = I(i); glViewport(I(0), I(1), I(2), I(3)); }
static void isEnabled(const FunctionCallbackInfo<Value>& a) { CTX; if (!G(a)) return; a.GetReturnValue().Set((bool)glIsEnabled(U(0))); }
static void getSupportedExtensions(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate(); CTX;
  if (!G(a)) return;
  const char* names[] = {"ANGLE_instanced_arrays", "EXT_frag_depth", "EXT_shader_texture_lod", "EXT_texture_filter_anisotropic",
                         "OES_element_index_uint", "OES_standard_derivatives", "OES_texture_float", "OES_texture_float_linear",
                         "OES_texture_half_float", "OES_texture_half_float_linear", "WEBGL_depth_texture"};
  auto arr = v8::Array::New(iso);
  uint32_t k = 0;
  for (auto n : names) if (webglExtensionSupported(n)) arr->Set(ctx, k++, v8str(iso, n)).Check();
  a.GetReturnValue().Set(arr);
}

void* webglCreate(Canvas* c) {
  WebGL* g = new WebGL();
  g->canvas = c;
  g->viewport[2] = g->scissor[2] = c->w;
  g->viewport[3] = g->scissor[3] = c->h;
  g->caps[6] = true;   // DITHER is on by default
  gGLOwner = GL_OWNER_NONE;
  return g;
}

void webglDestroy(void* p) {
  WebGL* g = (WebGL*)p;
  if (!g) return;
  if (gCurGL == g) { gCurGL = nullptr; gGLOwner = GL_OWNER_NONE; }
  gLastGLId = -1;
  gLastGL = nullptr;
  delete g;
}

// webglContext(canvasId) -> the context object of a WebGL canvas
static void contextObject(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* c = canvasById((int)num(ctx, a[0]));
  if (!c || c->kind != CanvasKind::WebGL || !c->ctx) { a.GetReturnValue().SetNull(); return; }
  auto tpl = Local<v8::FunctionTemplate>::New(iso, gCtxTpl);
  auto o = tpl->InstanceTemplate()->NewInstance(ctx).ToLocalChecked();
  o->SetInternalField(0, v8::Integer::New(iso, c->id));
  a.GetReturnValue().Set(o);
}
static void illegalConstructor(const FunctionCallbackInfo<Value>& a) {
  a.GetIsolate()->ThrowException(v8::Exception::TypeError(v8str(a.GetIsolate(), "Illegal constructor")));
}

void installWebGL(v8::Isolate* iso, Local<v8::Object> host) {
  auto ctx = iso->GetCurrentContext();
  auto objTpl = v8::ObjectTemplate::New(iso);
  objTpl->SetInternalFieldCount(2);
  gObjTpl.Reset(iso, objTpl);
  auto ft = v8::FunctionTemplate::New(iso, illegalConstructor);
  ft->SetClassName(v8str(iso, "WebGLRenderingContext"));
  ft->InstanceTemplate()->SetInternalFieldCount(1);   // the canvas id
  auto sig = v8::Signature::New(iso, ft);   // methods only on context objects made by contextObject
  auto proto = ft->PrototypeTemplate();
  struct E { const char* n; v8::FunctionCallback f; };
  const E fns[] = {
#define X(n) {#n, n},
      X(activeTexture) X(attachShader) X(bindAttribLocation) X(bindBuffer) X(bindFramebuffer) X(bindRenderbuffer) X(bindTexture)
      X(blendColor) X(blendEquation) X(blendEquationSeparate) X(blendFunc) X(blendFuncSeparate) X(bufferData) X(bufferSubData)
      X(checkFramebufferStatus) X(clear) X(clearColor) X(clearDepth) X(clearStencil) X(colorMask) X(compileShader) X(createBuffer)
      X(createFramebuffer) X(createProgram) X(createRenderbuffer) X(createShader) X(createTexture) X(cullFace) X(deleteBuffer)
      X(deleteFramebuffer) X(deleteProgram) X(deleteRenderbuffer) X(deleteShader) X(deleteTexture) X(depthFunc) X(depthMask)
      X(depthRange) X(detachShader) X(disable) X(disableVertexAttribArray) X(drawArrays) X(drawElements) X(enable)
      X(enableVertexAttribArray) X(finish) X(flush) X(framebufferRenderbuffer) X(framebufferTexture2D) X(frontFace) X(generateMipmap)
      X(getActiveAttrib) X(getActiveUniform) X(getAttribLocation) X(getError) X(getExtension) X(getParameter) X(getProgramInfoLog)
      X(getProgramParameter) X(getShaderInfoLog) X(getShaderParameter) X(getShaderPrecisionFormat) X(getShaderSource)
      X(getUniformLocation) X(hint) X(isContextLost) X(isEnabled) X(lineWidth) X(linkProgram) X(pixelStorei) X(polygonOffset)
      X(readPixels) X(renderbufferStorage) X(scissor) X(shaderSource) X(stencilFunc) X(stencilFuncSeparate) X(stencilMask)
      X(stencilMaskSeparate) X(stencilOp) X(stencilOpSeparate) X(texImage2D) X(texParameterf) X(texParameteri) X(texSubImage2D)
      X(uniform1f) X(uniform1fv) X(uniform1i) X(uniform1iv) X(uniform2f) X(uniform2fv) X(uniform2i) X(uniform2iv) X(uniform3f)
      X(uniform3fv) X(uniform3i) X(uniform3iv) X(uniform4f) X(uniform4fv) X(uniform4i) X(uniform4iv) X(uniformMatrix2fv)
      X(uniformMatrix3fv) X(uniformMatrix4fv) X(useProgram) X(validateProgram) X(vertexAttrib1f) X(vertexAttrib2f) X(vertexAttrib3f)
      X(vertexAttrib4f) X(vertexAttribPointer) X(viewport) X(getSupportedExtensions)
#undef X
  };
  for (auto& e : fns) proto->Set(iso, e.n, v8::FunctionTemplate::New(iso, e.f, Local<Value>(), sig));
  gCtxTpl.Reset(iso, ft);
  host->Set(ctx, v8str(iso, "WebGLRenderingContext"), ft->GetFunction(ctx).ToLocalChecked()).Check();
  setFn(iso, host, "webglContext", contextObject);
}

}  // namespace rt
