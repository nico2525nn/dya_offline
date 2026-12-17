// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL 1 on GLES 3: the subset three.js r109 uses (see docs/native-runtime.md).
// WebGL objects are JS objects holding the GL name in an internal field. The default framebuffer
// is the canvas' drawing buffer (an FBO). GL state the runtime itself changes (Canvas2D drawing,
// compositing) is restored from a shadow copy before the next WebGL call.
#include <cmath>
#include <cstring>

#include "rt.h"

namespace rt {

using v8::FunctionCallbackInfo;
using v8::Local;
using v8::Value;

struct WebGL {
  Canvas* canvas = nullptr;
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
static WebGL* gGL = nullptr;          // one WebGL context (the game has one)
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
  delete gGL;
  gGL = nullptr;
  gGLOwner = GL_OWNER_NONE;
  gCtxTpl.Reset();
  gObjTpl.Reset();
}

int gWebglRestores = 0;
static void restore(WebGL* g) {
  gWebglRestores++;
  applyFramebuffer(g);
  glBindVertexArray(0);
  glUseProgram(g->program);
  glBindBuffer(GL_ARRAY_BUFFER, g->arrayBuffer);
  glBindRenderbuffer(GL_RENDERBUFFER, g->renderbuffer);
  for (int i = 0; i < 2; i++) {   // the runtime's own drawing only uses units 0 and 1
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
}

void webglBeginCanvasUse(Canvas* c) { gGLOwner = GL_OWNER_NONE; }

// ---------------------------------------------------------------- helpers

static inline WebGL* G(const FunctionCallbackInfo<Value>& a) {
  WebGL* g = gGL;
  if (gGLOwner != GL_OWNER_WEBGL && g) restore(g);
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
  return o->GetInternalField(0).As<v8::Uint32>()->Value();
}
static GLint unwrapLoc(Local<Value> v) {
  if (!v->IsObject()) return -1;
  auto o = v.As<v8::Object>();
  if (o->InternalFieldCount() < 2) return -1;
  return o->GetInternalField(0).As<v8::Int32>()->Value();
}
enum { K_BUFFER = 1, K_TEXTURE, K_PROGRAM, K_SHADER, K_FRAMEBUFFER, K_RENDERBUFFER, K_LOCATION };

// Raw bytes of an ArrayBufferView argument (and its length).
struct Bytes { std::vector<uint8_t> own; const void* p = nullptr; size_t n = 0; };
static bool viewBytes(Local<Value> v, Bytes* b) {
  if (v->IsArrayBufferView()) {
    auto view = v.As<v8::ArrayBufferView>();
    auto bs = view->Buffer()->GetBackingStore();
    b->p = (const uint8_t*)bs->Data() + view->ByteOffset();
    b->n = view->ByteLength();
    return true;
  }
  if (v->IsArrayBuffer()) {
    auto bs = v.As<v8::ArrayBuffer>()->GetBackingStore();
    b->p = bs->Data();
    b->n = bs->ByteLength();
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- functions

static void activeTexture(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->activeTexture = U(0); glActiveTexture(g->activeTexture); }
static void attachShader(const FunctionCallbackInfo<Value>& a) { G(a); glAttachShader(unwrap(a[0]), unwrap(a[1])); }
static void bindAttribLocation(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glBindAttribLocation(unwrap(a[0]), U(1), str(a.GetIsolate(), a[2]).c_str()); }
static void bindBuffer(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); GLenum t = U(0); GLuint b = unwrap(a[1]);
  if (t == GL_ARRAY_BUFFER) g->arrayBuffer = b;
  glBindBuffer(t, b);
}
static void bindFramebuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); g->framebuffer = unwrap(a[1]); applyFramebuffer(g); }
static void bindRenderbuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); g->renderbuffer = unwrap(a[1]); glBindRenderbuffer(GL_RENDERBUFFER, g->renderbuffer); }
static void bindTexture(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); GLenum t = U(0); GLuint tex = unwrap(a[1]);
  int unit = g->activeTexture - GL_TEXTURE0;
  if (unit >= 0 && unit < 32) { if (t == GL_TEXTURE_2D) g->tex2d[unit] = tex; else if (t == GL_TEXTURE_CUBE_MAP) g->texCube[unit] = tex; }
  glBindTexture(t, tex);
}
static void blendColor(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); for (int i = 0; i < 4; i++) g->blendColor[i] = F(i); glBlendColor(F(0), F(1), F(2), F(3)); }
static void blendEquation(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->blendEqRGB = g->blendEqA = U(0); glBlendEquation(U(0)); }
static void blendEquationSeparate(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->blendEqRGB = U(0); g->blendEqA = U(1); glBlendEquationSeparate(U(0), U(1)); }
static void blendFunc(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->bSrcRGB = g->bSrcA = U(0); g->bDstRGB = g->bDstA = U(1); glBlendFunc(U(0), U(1)); }
static void blendFuncSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); g->bSrcRGB = U(0); g->bDstRGB = U(1); g->bSrcA = U(2); g->bDstA = U(3);
  glBlendFuncSeparate(U(0), U(1), U(2), U(3));
}
static void bufferData(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); Bytes b;
  if (a[1]->IsNumber()) glBufferData(U(0), (GLsizeiptr)num(ctx, a[1]), nullptr, U(2));
  else if (viewBytes(a[1], &b)) glBufferData(U(0), b.n, b.p, U(2));
}
static void bufferSubData(const FunctionCallbackInfo<Value>& a) { CTX; G(a); Bytes b; if (viewBytes(a[2], &b)) glBufferSubData(U(0), I(1), b.n, b.p); }
static void checkFramebufferStatus(const FunctionCallbackInfo<Value>& a) { CTX; G(a); a.GetReturnValue().Set((uint32_t)glCheckFramebufferStatus(U(0))); }
// Drawing into the drawing buffer (not into a framebuffer object) changes what is shown.
static inline void drew(WebGL* g) {
  if (g && !g->framebuffer) { g->canvas->changed = true; g->canvas->presentDirty = true; if (g->canvas->inLayers) markDirty(); }
}
// The drawing buffer was presented and must read as cleared: clear it now, keeping the page's state.
static void lazyClear(WebGL* g) {
  if (!g || g->framebuffer || !g->canvas->needClear) return;
  g->canvas->needClear = false;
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
  CTX; auto g = G(a);
  GLbitfield m = U(0);
  if (g && !g->framebuffer && g->canvas->needClear) {
    // a clear of the whole buffer (all of colour, depth and stencil, nothing masked) replaces ours
    bool whole = (m & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) == (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) &&
                 !g->caps[4] && g->colorMask[0] && g->colorMask[1] && g->colorMask[2] && g->colorMask[3] && g->depthMask &&
                 (g->stWriteMask[0] & 0xff) == 0xff && (g->stWriteMask[1] & 0xff) == 0xff;
    if (whole) g->canvas->needClear = false; else lazyClear(g);
  }
  glClear(m);
  drew(g);
}
static void clearColor(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); for (int i = 0; i < 4; i++) g->clearColor[i] = F(i); glClearColor(F(0), F(1), F(2), F(3)); }
static void clearDepth(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->clearDepth = F(0); glClearDepthf(F(0)); }
static void clearStencil(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->clearStencil = I(0); glClearStencil(I(0)); }
static void colorMask(const FunctionCallbackInfo<Value>& a) { auto g = G(a); for (int i = 0; i < 4; i++) g->colorMask[i] = B(i); glColorMask(B(0), B(1), B(2), B(3)); }
static void compileShader(const FunctionCallbackInfo<Value>& a) { G(a); glCompileShader(unwrap(a[0])); }
static void createBuffer(const FunctionCallbackInfo<Value>& a) { G(a); GLuint n; glGenBuffers(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_BUFFER)); }
static void createFramebuffer(const FunctionCallbackInfo<Value>& a) { G(a); GLuint n; glGenFramebuffers(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_FRAMEBUFFER)); }
static void createProgram(const FunctionCallbackInfo<Value>& a) { G(a); a.GetReturnValue().Set(wrap(a.GetIsolate(), glCreateProgram(), K_PROGRAM)); }
static void createRenderbuffer(const FunctionCallbackInfo<Value>& a) { G(a); GLuint n; glGenRenderbuffers(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_RENDERBUFFER)); }
static void createShader(const FunctionCallbackInfo<Value>& a) { CTX; G(a); a.GetReturnValue().Set(wrap(a.GetIsolate(), glCreateShader(U(0)), K_SHADER)); }
static void createTexture(const FunctionCallbackInfo<Value>& a) { G(a); GLuint n; glGenTextures(1, &n); a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_TEXTURE)); }
static void cullFace(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->cullFace = U(0); glCullFace(U(0)); }
static void deleteBuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); GLuint n = unwrap(a[0]); if (g->arrayBuffer == n) g->arrayBuffer = 0; glDeleteBuffers(1, &n); }
static void deleteFramebuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); GLuint n = unwrap(a[0]); if (g->framebuffer == n) g->framebuffer = 0; glDeleteFramebuffers(1, &n); applyFramebuffer(g); }
static void deleteProgram(const FunctionCallbackInfo<Value>& a) { auto g = G(a); GLuint n = unwrap(a[0]); if (g->program == n) g->program = 0; glDeleteProgram(n); }
static void deleteRenderbuffer(const FunctionCallbackInfo<Value>& a) { auto g = G(a); GLuint n = unwrap(a[0]); if (g->renderbuffer == n) g->renderbuffer = 0; glDeleteRenderbuffers(1, &n); }
static void deleteShader(const FunctionCallbackInfo<Value>& a) { G(a); glDeleteShader(unwrap(a[0])); }
static void deleteTexture(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a); GLuint n = unwrap(a[0]);
  for (int i = 0; i < 32; i++) { if (g->tex2d[i] == n) g->tex2d[i] = 0; if (g->texCube[i] == n) g->texCube[i] = 0; }
  for (auto it = gTexSpecs.begin(); it != gTexSpecs.end();) { if ((it->first >> 24) == n) it = gTexSpecs.erase(it); else ++it; }
  glDeleteTextures(1, &n);
}
static void depthFunc(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->depthFunc = U(0); glDepthFunc(U(0)); }
static void depthMask(const FunctionCallbackInfo<Value>& a) { auto g = G(a); g->depthMask = B(0); glDepthMask(B(0)); }
static void depthRange(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->depthNear = F(0); g->depthFar = F(1); glDepthRangef(F(0), F(1)); }
static void detachShader(const FunctionCallbackInfo<Value>& a) { G(a); glDetachShader(unwrap(a[0]), unwrap(a[1])); }
static int capIndex(GLenum c) { for (int i = 0; i < 8; i++) if (kCaps[i] == c) return i; return -1; }
static void disable(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); int i = capIndex(U(0)); if (i >= 0) g->caps[i] = false; glDisable(U(0)); }
static void enable(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); int i = capIndex(U(0)); if (i >= 0) g->caps[i] = true; glEnable(U(0)); }
static void disableVertexAttribArray(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glDisableVertexAttribArray(U(0)); }
static void enableVertexAttribArray(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glEnableVertexAttribArray(U(0)); }
static void drawArrays(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); lazyClear(g); glDrawArrays(U(0), I(1), I(2)); drew(g); }
static void drawElements(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); lazyClear(g); glDrawElements(U(0), I(1), U(2), (const void*)(intptr_t)num(ctx, a[3])); drew(g); }
static void finish(const FunctionCallbackInfo<Value>& a) { G(a); glFinish(); }
static void flush(const FunctionCallbackInfo<Value>& a) { G(a); glFlush(); }
static void framebufferRenderbuffer(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glFramebufferRenderbuffer(U(0), U(1), U(2), unwrap(a[3])); }
static void framebufferTexture2D(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glFramebufferTexture2D(U(0), U(1), U(2), unwrap(a[3]), I(4)); }
static void frontFace(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->frontFace = U(0); glFrontFace(U(0)); }
static void generateMipmap(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glGenerateMipmap(U(0)); }

static Local<v8::Object> activeInfo(v8::Isolate* iso, GLint size, GLenum type, const char* name) {
  auto ctx = iso->GetCurrentContext();
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "size"), v8::Integer::New(iso, size)).Check();
  o->Set(ctx, v8str(iso, "type"), v8::Integer::NewFromUnsigned(iso, type)).Check();
  o->Set(ctx, v8str(iso, "name"), v8str(iso, name)).Check();
  return o;
}
static void getActiveAttrib(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); char name[256]; GLint size = 0; GLenum type = 0; GLsizei len = 0;
  glGetActiveAttrib(unwrap(a[0]), U(1), sizeof name, &len, &size, &type, name);
  if (len <= 0) { a.GetReturnValue().SetNull(); return; }
  a.GetReturnValue().Set(activeInfo(a.GetIsolate(), size, type, name));
}
static void getActiveUniform(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); char name[256]; GLint size = 0; GLenum type = 0; GLsizei len = 0;
  glGetActiveUniform(unwrap(a[0]), U(1), sizeof name, &len, &size, &type, name);
  if (len <= 0) { a.GetReturnValue().SetNull(); return; }
  a.GetReturnValue().Set(activeInfo(a.GetIsolate(), size, type, name));
}
static void getAttribLocation(const FunctionCallbackInfo<Value>& a) { G(a); a.GetReturnValue().Set(glGetAttribLocation(unwrap(a[0]), str(a.GetIsolate(), a[1]).c_str())); }
static void getError(const FunctionCallbackInfo<Value>& a) { G(a); a.GetReturnValue().Set((uint32_t)glGetError()); }

static void getExtension(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::string n = str(iso, a[0]);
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
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    if (!ext || !strstr(ext, "GL_EXT_texture_filter_anisotropic")) { a.GetReturnValue().SetNull(); return; }
    setc("TEXTURE_MAX_ANISOTROPY_EXT", 0x84FE);
    setc("MAX_TEXTURE_MAX_ANISOTROPY_EXT", 0x84FF);
  } else if (n == "ANGLE_instanced_arrays") {
    setc("VERTEX_ATTRIB_ARRAY_DIVISOR_ANGLE", 0x88FE);
    setFn(iso, o, "drawArraysInstancedANGLE", [](const FunctionCallbackInfo<Value>& a) { CTX; G(a); glDrawArraysInstanced(U(0), I(1), I(2), I(3)); });
    setFn(iso, o, "drawElementsInstancedANGLE", [](const FunctionCallbackInfo<Value>& a) {
      CTX; G(a); glDrawElementsInstanced(U(0), I(1), U(2), (const void*)(intptr_t)num(ctx, a[3]), I(4)); });
    setFn(iso, o, "vertexAttribDivisorANGLE", [](const FunctionCallbackInfo<Value>& a) { CTX; G(a); glVertexAttribDivisor(U(0), U(1)); });
  } else {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(o);
}

static void getParameter(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  CTX; auto g = G(a);
  GLenum p = U(0);
  switch (p) {
    case GL_VERSION: a.GetReturnValue().Set(v8str(iso, "WebGL 1.0 (OpenGL ES 2.0 Chromium)")); return;
    case GL_SHADING_LANGUAGE_VERSION: a.GetReturnValue().Set(v8str(iso, "WebGL GLSL ES 1.0 (OpenGL ES GLSL ES 1.0 Chromium)")); return;
    case GL_VENDOR: a.GetReturnValue().Set(v8str(iso, "WebKit")); return;
    case GL_RENDERER: a.GetReturnValue().Set(v8str(iso, "WebKit WebGL")); return;
    case 0x9240: a.GetReturnValue().Set(g->flipY); return;          // UNPACK_FLIP_Y_WEBGL
    case 0x9241: a.GetReturnValue().Set(g->premultiply); return;    // UNPACK_PREMULTIPLY_ALPHA_WEBGL
    case 0x9243: a.GetReturnValue().Set(0x9244); return;            // UNPACK_COLORSPACE_CONVERSION_WEBGL
    case GL_VIEWPORT: case GL_SCISSOR_BOX: case GL_MAX_VIEWPORT_DIMS: {
      GLint v[4] = {0}; glGetIntegerv(p, v); int n = p == GL_MAX_VIEWPORT_DIMS ? 2 : 4;
      auto ab = v8::ArrayBuffer::New(iso, n * 4); memcpy(ab->GetBackingStore()->Data(), v, n * 4);
      a.GetReturnValue().Set(v8::Int32Array::New(ab, 0, n)); return;
    }
    case GL_ALIASED_LINE_WIDTH_RANGE: case GL_ALIASED_POINT_SIZE_RANGE: case GL_DEPTH_RANGE: case GL_COLOR_CLEAR_VALUE: case GL_BLEND_COLOR: {
      GLfloat v[4] = {0}; glGetFloatv(p, v); int n = (p == GL_COLOR_CLEAR_VALUE || p == GL_BLEND_COLOR) ? 4 : 2;
      auto ab = v8::ArrayBuffer::New(iso, n * 4); memcpy(ab->GetBackingStore()->Data(), v, n * 4);
      a.GetReturnValue().Set(v8::Float32Array::New(ab, 0, n)); return;
    }
    case 0x84FF: case GL_LINE_WIDTH: case GL_DEPTH_CLEAR_VALUE: case GL_POLYGON_OFFSET_FACTOR: case GL_POLYGON_OFFSET_UNITS: {
      GLfloat f = 0; glGetFloatv(p, &f); a.GetReturnValue().Set(f); return;
    }
    case GL_BLEND: case GL_CULL_FACE: case GL_DEPTH_TEST: case GL_STENCIL_TEST: case GL_SCISSOR_TEST: case GL_DITHER:
    case GL_POLYGON_OFFSET_FILL: case GL_DEPTH_WRITEMASK: {
      GLboolean b = 0; glGetBooleanv(p, &b); a.GetReturnValue().Set((bool)b); return;
    }
    default: {
      GLint v = 0; glGetIntegerv(p, &v); a.GetReturnValue().Set(v); return;
    }
  }
}
static void getProgramInfoLog(const FunctionCallbackInfo<Value>& a) {
  G(a); char log[4096] = {0}; glGetProgramInfoLog(unwrap(a[0]), sizeof log, nullptr, log); a.GetReturnValue().Set(v8str(a.GetIsolate(), log));
}
static void getProgramParameter(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); GLint v = 0; GLenum p = U(1); glGetProgramiv(unwrap(a[0]), p, &v);
  if (p == GL_LINK_STATUS || p == GL_DELETE_STATUS || p == GL_VALIDATE_STATUS) a.GetReturnValue().Set((bool)v); else a.GetReturnValue().Set(v);
}
static void getShaderInfoLog(const FunctionCallbackInfo<Value>& a) {
  G(a); char log[4096] = {0}; glGetShaderInfoLog(unwrap(a[0]), sizeof log, nullptr, log); a.GetReturnValue().Set(v8str(a.GetIsolate(), log));
}
static void getShaderParameter(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); GLint v = 0; GLenum p = U(1); glGetShaderiv(unwrap(a[0]), p, &v);
  if (p == GL_COMPILE_STATUS || p == GL_DELETE_STATUS) a.GetReturnValue().Set((bool)v); else a.GetReturnValue().Set(v);
}
static void getShaderPrecisionFormat(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate(); CTX; G(a);
  GLint range[2] = {0, 0}, prec = 0;
  glGetShaderPrecisionFormat(U(0), U(1), range, &prec);
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "rangeMin"), v8::Integer::New(iso, range[0])).Check();
  o->Set(ctx, v8str(iso, "rangeMax"), v8::Integer::New(iso, range[1])).Check();
  o->Set(ctx, v8str(iso, "precision"), v8::Integer::New(iso, prec)).Check();
  a.GetReturnValue().Set(o);
}
static void getShaderSource(const FunctionCallbackInfo<Value>& a) {
  G(a); std::vector<char> s(65536); glGetShaderSource(unwrap(a[0]), (GLsizei)s.size(), nullptr, s.data()); a.GetReturnValue().Set(v8str(a.GetIsolate(), s.data()));
}
static void getUniformLocation(const FunctionCallbackInfo<Value>& a) {
  G(a); GLint l = glGetUniformLocation(unwrap(a[0]), str(a.GetIsolate(), a[1]).c_str());
  if (l < 0) { a.GetReturnValue().SetNull(); return; }
  auto o = wrap(a.GetIsolate(), 0, K_LOCATION);
  o->SetInternalField(0, v8::Integer::New(a.GetIsolate(), l));
  a.GetReturnValue().Set(o);
}
static void hint(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glHint(U(0), U(1)); }
static void isContextLost(const FunctionCallbackInfo<Value>& a) { a.GetReturnValue().Set(false); }
static void lineWidth(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->lineWidth = F(0); glLineWidth(F(0)); }
static void linkProgram(const FunctionCallbackInfo<Value>& a) { G(a); glLinkProgram(unwrap(a[0])); }
static void pixelStorei(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); GLenum p = U(0);
  if (p == 0x9240) g->flipY = num(ctx, a[1]) != 0;
  else if (p == 0x9241) g->premultiply = num(ctx, a[1]) != 0;
  else if (p == 0x9243) {}
  else { if (p == GL_UNPACK_ALIGNMENT) g->unpackAlignment = I(1); if (p == GL_PACK_ALIGNMENT) g->packAlignment = I(1); glPixelStorei(p, I(1)); }
}
static void polygonOffset(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->polyFactor = F(0); g->polyUnits = F(1); glPolygonOffset(F(0), F(1)); }
static void readPixels(const FunctionCallbackInfo<Value>& a) {
  CTX; lazyClear(G(a)); Bytes b;
  if (!a[6]->IsArrayBufferView()) return;
  auto view = a[6].As<v8::ArrayBufferView>();
  auto bs = view->Buffer()->GetBackingStore();
  glReadPixels(I(0), I(1), I(2), I(3), U(4), U(5), (uint8_t*)bs->Data() + view->ByteOffset());
}
static void renderbufferStorage(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); GLenum f = U(1);
  if (f == 0x84F9) f = GL_DEPTH24_STENCIL8;           // DEPTH_STENCIL
  else if (f == GL_DEPTH_COMPONENT16) f = GL_DEPTH_COMPONENT16;
  glRenderbufferStorage(U(0), f, I(2), I(3));
}
static void scissor(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); for (int i = 0; i < 4; i++) g->scissor[i] = I(i); glScissor(I(0), I(1), I(2), I(3)); }
static void shaderSource(const FunctionCallbackInfo<Value>& a) { G(a); std::string s = str(a.GetIsolate(), a[1]); const char* p = s.c_str(); glShaderSource(unwrap(a[0]), 1, &p, nullptr); }
static void stencilFunc(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); for (int i = 0; i < 2; i++) { g->stFunc[i] = U(0); g->stRef[i] = I(1); g->stValMask[i] = U(2); }
  glStencilFunc(U(0), I(1), U(2));
}
static void stencilFuncSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); GLenum f = U(0);
  for (int i = 0; i < 2; i++) { if (f == GL_FRONT_AND_BACK || (i == 0 && f == GL_FRONT) || (i == 1 && f == GL_BACK)) { g->stFunc[i] = U(1); g->stRef[i] = I(2); g->stValMask[i] = U(3); } }
  glStencilFuncSeparate(f, U(1), I(2), U(3));
}
static void stencilMask(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); g->stWriteMask[0] = g->stWriteMask[1] = U(0); glStencilMask(U(0)); }
static void stencilMaskSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); GLenum f = U(0);
  if (f != GL_BACK) g->stWriteMask[0] = U(1);
  if (f != GL_FRONT) g->stWriteMask[1] = U(1);
  glStencilMaskSeparate(f, U(1));
}
static void stencilOp(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); for (int i = 0; i < 2; i++) { g->stFail[i] = U(0); g->stZFail[i] = U(1); g->stZPass[i] = U(2); }
  glStencilOp(U(0), U(1), U(2));
}
static void stencilOpSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX; auto g = G(a); GLenum f = U(0);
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
  CTX; auto g = G(a);
  GLenum target = U(0); GLint level = I(1); GLenum ifmt = U(2);
  if (a.Length() >= 9) {
    GLsizei w = I(3), h = I(4); GLenum format = U(6), type = U(7);
    Bytes b;
    const void* p = nullptr;
    std::vector<uint8_t> tmp;
    if (viewBytes(a[8], &b)) {
      p = b.p;
      int bpp = bytesPerPixel(format, type);
      size_t rowRaw = (size_t)w * bpp, row = (rowRaw + g->unpackAlignment - 1) / g->unpackAlignment * g->unpackAlignment;
      if ((g->flipY || (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)) && h > 0 && b.n >= row * (h - 1) + rowRaw) {
        tmp.assign((const uint8_t*)b.p, (const uint8_t*)b.p + row * (h - 1) + rowRaw);
        if (g->premultiply && type == GL_UNSIGNED_BYTE && format == GL_RGBA)
          for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { uint8_t* q = &tmp[y * row + x * 4]; for (int k = 0; k < 3; k++) q[k] = (uint8_t)((q[k] * q[3] + 127) / 255); }
        if (g->flipY) {
          std::vector<uint8_t> r(rowRaw);
          for (int y = 0; y < h / 2; y++) { memcpy(r.data(), &tmp[y * row], rowRaw); memcpy(&tmp[y * row], &tmp[(h - 1 - y) * row], rowRaw); memcpy(&tmp[(h - 1 - y) * row], r.data(), rowRaw); }
        }
        p = tmp.data();
      }
    }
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
  CTX; auto g = G(a);
  if (a.Length() >= 9) {
    Bytes b;
    if (viewBytes(a[8], &b)) glTexSubImage2D(U(0), I(1), I(2), I(3), I(4), I(5), formatFor(U(6)), typeFor(U(7)), b.p);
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
static void texParameterf(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glTexParameterf(U(0), U(1), F(2)); }
static void texParameteri(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glTexParameteri(U(0), U(1), I(2)); }

// --- uniforms

#define LOC (unwrapLoc(a[0]))
static void uniform1f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform1f(LOC, F(1)); }
static void uniform2f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform2f(LOC, F(1), F(2)); }
static void uniform3f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform3f(LOC, F(1), F(2), F(3)); }
static void uniform4f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform4f(LOC, F(1), F(2), F(3), F(4)); }
static void uniform1i(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform1i(LOC, I(1)); }
static void uniform2i(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform2i(LOC, I(1), I(2)); }
static void uniform3i(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform3i(LOC, I(1), I(2), I(3)); }
static void uniform4i(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glUniform4i(LOC, I(1), I(2), I(3), I(4)); }

// float vectors: Float32Array or plain arrays
static bool floats(v8::Local<v8::Context> ctx, Local<Value> v, std::vector<float>* tmp, const float** p, size_t* n) {
  if (v->IsFloat32Array()) {
    auto ta = v.As<v8::Float32Array>();
    auto bs = ta->Buffer()->GetBackingStore();
    *p = (const float*)((const uint8_t*)bs->Data() + ta->ByteOffset());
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
    CTX; G(a); std::vector<float> t; const float* p; size_t n;                                               \
    if (floats(ctx, a[1], &t, &p, &n)) glfn(LOC, (GLsizei)(n / comps), p);                                   \
  }
UNIF_FV(uniform1fv, glUniform1fv, 1)
UNIF_FV(uniform2fv, glUniform2fv, 2)
UNIF_FV(uniform3fv, glUniform3fv, 3)
UNIF_FV(uniform4fv, glUniform4fv, 4)
#define UNIF_IV(name, glfn, comps)                                                                          \
  static void name(const FunctionCallbackInfo<Value>& a) {                                                   \
    CTX; G(a); std::vector<int> t;                                                                           \
    if (ints(ctx, a[1], &t)) glfn(LOC, (GLsizei)(t.size() / comps), t.data());                               \
  }
UNIF_IV(uniform1iv, glUniform1iv, 1)
UNIF_IV(uniform2iv, glUniform2iv, 2)
UNIF_IV(uniform3iv, glUniform3iv, 3)
UNIF_IV(uniform4iv, glUniform4iv, 4)
#define UNIF_MAT(name, glfn, comps)                                                                         \
  static void name(const FunctionCallbackInfo<Value>& a) {                                                   \
    CTX; G(a); std::vector<float> t; const float* p; size_t n;                                               \
    if (floats(ctx, a[2], &t, &p, &n)) glfn(LOC, (GLsizei)(n / comps), B(1), p);                             \
  }
UNIF_MAT(uniformMatrix2fv, glUniformMatrix2fv, 4)
UNIF_MAT(uniformMatrix3fv, glUniformMatrix3fv, 9)
UNIF_MAT(uniformMatrix4fv, glUniformMatrix4fv, 16)

static void useProgram(const FunctionCallbackInfo<Value>& a) { auto g = G(a); g->program = unwrap(a[0]); glUseProgram(g->program); }
static void validateProgram(const FunctionCallbackInfo<Value>& a) { G(a); glValidateProgram(unwrap(a[0])); }
static void vertexAttrib1f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glVertexAttrib1f(U(0), F(1)); }
static void vertexAttrib2f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glVertexAttrib2f(U(0), F(1), F(2)); }
static void vertexAttrib3f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glVertexAttrib3f(U(0), F(1), F(2), F(3)); }
static void vertexAttrib4f(const FunctionCallbackInfo<Value>& a) { CTX; G(a); glVertexAttrib4f(U(0), F(1), F(2), F(3), F(4)); }
static void vertexAttribPointer(const FunctionCallbackInfo<Value>& a) {
  CTX; G(a); glVertexAttribPointer(U(0), I(1), U(2), B(3), I(4), (const void*)(intptr_t)num(ctx, a[5]));
}
static void viewport(const FunctionCallbackInfo<Value>& a) { CTX; auto g = G(a); for (int i = 0; i < 4; i++) g->viewport[i] = I(i); glViewport(I(0), I(1), I(2), I(3)); }
static void isEnabled(const FunctionCallbackInfo<Value>& a) { CTX; G(a); a.GetReturnValue().Set((bool)glIsEnabled(U(0))); }
static void getSupportedExtensions(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate(); CTX;
  const char* names[] = {"ANGLE_instanced_arrays", "EXT_texture_filter_anisotropic", "OES_element_index_uint", "OES_standard_derivatives",
                         "OES_texture_float", "OES_texture_float_linear", "OES_texture_half_float", "OES_texture_half_float_linear", "WEBGL_depth_texture"};
  auto arr = v8::Array::New(iso, 9);
  for (int i = 0; i < 9; i++) arr->Set(ctx, i, v8str(iso, names[i])).Check();
  a.GetReturnValue().Set(arr);
}

void* webglCreate(Canvas* c) {
  if (gGL) { gGL->canvas = c; return gGL; }   // the game creates one WebGL canvas
  gGL = new WebGL();
  gGL->canvas = c;
  gGL->viewport[2] = gGL->scissor[2] = c->w;
  gGL->viewport[3] = gGL->scissor[3] = c->h;
  gGL->caps[6] = true;   // DITHER is on by default
  gGLOwner = GL_OWNER_NONE;
  return gGL;
}

static void contextObject(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto tpl = Local<v8::FunctionTemplate>::New(iso, gCtxTpl);
  a.GetReturnValue().Set(tpl->GetFunction(iso->GetCurrentContext()).ToLocalChecked()->NewInstance(iso->GetCurrentContext()).ToLocalChecked());
}

void installWebGL(v8::Isolate* iso, Local<v8::Object> host) {
  auto ctx = iso->GetCurrentContext();
  auto objTpl = v8::ObjectTemplate::New(iso);
  objTpl->SetInternalFieldCount(2);
  gObjTpl.Reset(iso, objTpl);
  auto ft = v8::FunctionTemplate::New(iso);
  ft->SetClassName(v8str(iso, "WebGLRenderingContext"));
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
  for (auto& e : fns) proto->Set(iso, e.n, v8::FunctionTemplate::New(iso, e.f));
  gCtxTpl.Reset(iso, ft);
  host->Set(ctx, v8str(iso, "WebGLRenderingContext"), ft->GetFunction(ctx).ToLocalChecked()).Check();
  setFn(iso, host, "webglContext", contextObject);
}

}  // namespace rt
