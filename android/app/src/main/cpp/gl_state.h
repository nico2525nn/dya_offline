// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the WebGL binding's source files (gl_*.cc): the per-canvas context state, the argument
// helpers of the V8 callbacks, and what each file adds to the context's prototype.
#pragma once
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "rt.h"
#include "measure.h"

namespace rt::webgl {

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

static const int kMaxAttribs = 16;  // WebGL reports at most this many (getParameter)

// The fixed-function state WebGL code set. Plain data without padding surprises (memset at construction),
// so that two of them can be compared as bytes.
struct Fixed {
  bool caps[8];  // kCaps
  bool colorMask[4];
  bool depthMask;
  GLenum blendEqRGB, blendEqA, bSrcRGB, bDstRGB, bSrcA, bDstA;
  float blendColor[4];
  GLenum depthFunc;
  float depthNear, depthFar;
  GLenum stFunc[2];
  GLint stRef[2];
  GLuint stValMask[2], stWriteMask[2];
  GLenum stFail[2], stZFail[2], stZPass[2];
  GLenum cullFace, frontFace;
  float lineWidth, polyFactor, polyUnits;
  GLint viewport[4], scissor[4];
  float clearColor[4];
  float clearDepth;
  GLint clearStencil;
  Fixed();  // GL's initial state
};

struct WebGL : Fixed {
  Canvas* canvas = nullptr;
  GLenum error = GL_NO_ERROR;  // first error found by the binding's own checks (getError reports it first)
  GLuint elementBuffer = 0;
  std::unordered_map<GLuint, BufInfo> bufs;
  Attrib attribs[kMaxAttribs];
  bool flipY = false, premultiply = false;
  int unpackAlignment = 4, packAlignment = 4;
  // shadow of the bindings WebGL code made
  GLuint program = 0, arrayBuffer = 0, framebuffer = 0, renderbuffer = 0;
  GLenum activeTexture = GL_TEXTURE0;
  GLuint tex2d[32] = {0}, texCube[32] = {0};
  bool alpha = false;
  bool drawn = false;  // into the drawing buffer, since webglLeaving last discarded its depth
};

extern const GLenum kCaps[8];  // the capabilities WebGL::caps shadows, in its order

enum { CAP_BLEND = 0, CAP_CULL = 1, CAP_DEPTH = 2, CAP_STENCIL = 3, CAP_SCISSOR = 4, CAP_DITHER = 6 };

// ---- gl_state.cc
// Each WebGL canvas has its own context state (bindings, capabilities, ...); gCurGL is the one
// whose state is in GL now (all of them share the one GL context and its object names).
extern WebGL* gCurGL;
// one-entry cache of the canvas id -> context lookup in glOf (cleared when a context goes)
extern int gLastGLId;
extern WebGL* gLastGL;
extern v8::Global<v8::FunctionTemplate> gCtxTpl;
extern v8::Global<v8::ObjectTemplate> gObjTpl;  // WebGLBuffer, WebGLTexture, ... (see wrap)
void applyFramebuffer(WebGL* g);
void restore(WebGL* g);                                // puts the context's shadow state into GL
void applyFixed(const Fixed* cur, const Fixed& want);  // what differs from cur (null: everything)
void lazyClear(WebGL* g);                              // the drawing buffer was presented and must read as cleared
void setErr(WebGL* g, GLenum e);  // records an error like GL would (the first one until getError reads it)
Local<v8::Object> wrap(v8::Isolate* iso, GLuint name, int kind);  // a WebGL object holding a GL name

enum { K_BUFFER = 1, K_TEXTURE, K_PROGRAM, K_SHADER, K_FRAMEBUFFER, K_RENDERBUFFER, K_LOCATION };

// The WebGL context of a call: from the receiver (a context object holds its canvas id) or, for
// extension functions, from the function's data; null when the canvas is gone.
inline WebGL* glOf(const FunctionCallbackInfo<Value>& a) {
  Local<Value> idv = a.Data().As<Value>();
  if (idv.IsEmpty() || !idv->IsInt32()) {
    auto self = a.This();
    if (self->InternalFieldCount() < 1) return nullptr;
    idv = self->GetInternalField(0).As<Value>();
    if (!idv->IsInt32()) return nullptr;
  }
  int id = idv.As<v8::Int32>()->Value();
  if (id == gLastGLId) return gLastGL;  // the same context as the last call (no canvas lookup)
  Canvas* c = canvasById(id);
  if (!c || c->kind != CanvasKind::WebGL || !c->ctx) return nullptr;
  gLastGLId = id;
  gLastGL = (WebGL*)c->ctx;
  return gLastGL;
}

// The context for a WebGL call, with its GL state current; null (the call does nothing) when
// there is none.
inline WebGL* G(const FunctionCallbackInfo<Value>& a) {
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

inline GLuint unwrap(Local<Value> v) {
  if (!v->IsObject()) return 0;
  auto o = v.As<v8::Object>();
  if (o->InternalFieldCount() < 2) return 0;
  return o->GetInternalField(0).As<v8::Value>().As<v8::Uint32>()->Value();
}

inline GLint unwrapLoc(Local<Value> v) {
  if (!v->IsObject()) return -1;
  auto o = v.As<v8::Object>();
  if (o->InternalFieldCount() < 2) return -1;
  return o->GetInternalField(0).As<v8::Value>().As<v8::Int32>()->Value();
}

// The bytes an ArrayBuffer(View) argument covers (valid during the call).
struct Bytes {
  const void* p = nullptr;
  size_t n = 0;
};

bool viewBytes(Local<Value> v, Bytes* b);

// Drawing into the drawing buffer (not into a framebuffer object) changes what is shown.
inline void drew(WebGL* g) {
  gWebglDrew = true;
  if (g->framebuffer) return;
  g->drawn = true;
  g->canvas->changed = true;
  g->canvas->presentDirty = true;
  if (g->canvas->inLayers) markDirty();
}

// Before anything is drawn: see webglLeaving.
inline void checkDs(WebGL* g, const Fixed& state) {
  if (g->canvas->dsInvalid && !g->framebuffer && (state.caps[CAP_DEPTH] || state.caps[CAP_STENCIL])) {
    if (!gDiagStats.unsafe++) LOGW("depth used after it was discarded: kept from now on");
    gDiscardDepth = false;
    g->canvas->dsInvalid = false;
  }
}

// ---- gl_validate.cc: WebGL 1 rules (each records the GL error itself where it returns bool)
bool checkDrawArrays(WebGL* g, GLint first, GLsizei count, GLsizei instances);
bool checkDrawElements(WebGL* g, GLsizei count, GLenum type, int64_t offset, GLsizei instances);
int typeSize(GLenum type);
int64_t offsetOf(double d);  // a byte offset from the page; NaN and values no buffer can hold become -1
bool pixelBytes(GLenum format, GLenum type, GLsizei w, GLsizei h, int align, size_t* need);
bool viewMatchesType(Local<Value> v, GLenum type);
constexpr size_t kMaxUpload = (size_t)256 << 20;  // a single texture/buffer upload larger than this is refused

// ---- gl_uniform.cc: the values of every uniform of a program, as WebGL code set them last. A call that
// sets what is there already never reaches the driver, and a draw can be repeated later (gl_replay.cc).
struct Uniform {
  std::string name;
  GLenum type;
  GLint loc;         // of the first element
  int comps, count;  // 32-bit values per element, elements
  int off;           // in ProgramValues::now

  enum { FLOAT, INT } kind;  // what its values are; bools are kept as ints 0/1

  std::vector<GLint> elemLoc;  // arrays: of every element
};

struct ProgramValues {
  std::vector<Uniform> uniforms;
  std::vector<std::pair<int, int>> byLoc;  // location -> uniform, element (-1: none)
  std::vector<uint32_t> now;               // what GL holds
  // After a replay GL holds the values of what was repeated. The page does not know: three.js leaves out what it
  // believes to be there. So its own values are kept, and go back before it uses the program again.
  std::vector<uint32_t> page;  // what the page has set, while `replayed`
  bool replayed = false;
};

ProgramValues* programValues(GLuint program);  // null: not linked
// programs.cc: shaders and programs as the page makes them, compiled and linked when they have to be
void shaderMade(GLuint shader, GLenum type);
void shaderSource(GLuint shader, std::string source);
const std::string* shaderSourceOf(GLuint shader);
void shaderCompile(GLuint shader);
bool shaderCompiled(GLuint shader);  // compiles it now if it is to be; false: no need to, it was fine before
void shaderDeleted(GLuint shader);
void programAttach(GLuint program, GLuint shader);
void programDetach(GLuint program, GLuint shader);
void programAttrib(GLuint program, GLuint index, const std::string& name);
void programLink(GLuint program);
void programDeleted(GLuint program);

void programForget(GLuint program);                       // linked again or deleted
void uploadUniform(const Uniform& u, const uint32_t* v);  // to the program in use
void pageUniforms(ProgramValues* p);                      // of the program in use: the page's values go back

// A draw call of the page: draw() makes it, everything it needs comes before.
template <class Draw>
inline void pageDraw(WebGL* g, Draw draw) {
  pageUniforms(programValues(g->program));
  lazyClear(g);
  checkDs(g, *g);
  draw();
  drew(g);
}

void uniformReset();

// ---- gl_replay.cc: draws recorded from the page's own calls and repeated with other matrices
extern bool gCapture;
extern unsigned gBufferEpoch;  // rises when a buffer gets other data
void captureDraw(WebGL* g, GLenum mode, GLint first, GLsizei count, GLenum type, GLintptr offset);  // type 0: arrays
void captureClear(WebGL* g, GLbitfield mask);
void replayForgetBuffer(GLuint buffer);
void replayForgetTexture(GLuint texture);
void replayForgetProgram(GLuint program);
void replayReset();
void installReplay(v8::Isolate* iso, Local<v8::Object> host);
WebGL* contextArg(Local<Value> v);  // the context object a host function got

// ---- the methods each file implements, collected by installWebGL
struct FnEntry {
  const char* name;
  v8::FunctionCallback fn;
};

using FnList = std::vector<FnEntry>;
FnList textureFns();                 // gl_texture.cc
FnList uniformFns();                 // gl_uniform.cc
FnList queryFns();                   // gl_query.cc
void textureReset();                 // the GL context is going away
void textureForget(GLuint texture);  // a texture was deleted

}  // namespace rt::webgl
