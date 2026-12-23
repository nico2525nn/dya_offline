// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL 1 on GLES 3: the subset three.js r109 uses (see docs/native-runtime.md).
// WebGL objects are JS objects holding the GL name in an internal field. The default framebuffer
// is the canvas' drawing buffer (an FBO). GL state the runtime itself changes (Canvas2D drawing,
// compositing) is restored from a shadow copy before the next WebGL call.
// This file: buffers, drawing, objects and fixed-function state, and the context's prototype. The
// rest is in gl_state (shadow state), gl_validate, gl_texture, gl_uniform and gl_query.
#include "gl_state.h"

namespace rt::webgl {

static void activeTexture(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->activeTexture = U(0);
  glActiveTexture(g->activeTexture);
}

static void attachShader(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glAttachShader(unwrap(a[0]), unwrap(a[1]));
}

static void bindAttribLocation(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glBindAttribLocation(unwrap(a[0]), U(1), str(a.GetIsolate(), a[2]).c_str());
}

static void bindBuffer(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum t = U(0);
  GLuint b = unwrap(a[1]);
  if (t != GL_ARRAY_BUFFER && t != GL_ELEMENT_ARRAY_BUFFER) {
    setErr(g, GL_INVALID_ENUM);
    return;
  }
  if (b) {
    auto& info = g->bufs[b];
    if (info.target && info.target != t) {
      setErr(g, GL_INVALID_OPERATION);
      return;
    }  // WebGL 1: one target per buffer
    info.target = t;
  }
  if (t == GL_ARRAY_BUFFER)
    g->arrayBuffer = b;
  else
    g->elementBuffer = b;
  glBindBuffer(t, b);
}

static void bindFramebuffer(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  g->framebuffer = unwrap(a[1]);
  applyFramebuffer(g);
}

static void bindRenderbuffer(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  g->renderbuffer = unwrap(a[1]);
  glBindRenderbuffer(GL_RENDERBUFFER, g->renderbuffer);
}

static void bindTexture(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum t = U(0);
  GLuint tex = unwrap(a[1]);
  int unit = g->activeTexture - GL_TEXTURE0;
  if (unit >= 0 && unit < 32) {
    if (t == GL_TEXTURE_2D)
      g->tex2d[unit] = tex;
    else if (t == GL_TEXTURE_CUBE_MAP)
      g->texCube[unit] = tex;
  }
  glBindTexture(t, tex);
}

static void blendColor(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 4; i++) g->blendColor[i] = F(i);
  glBlendColor(F(0), F(1), F(2), F(3));
}

static void blendEquation(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->blendEqRGB = g->blendEqA = U(0);
  glBlendEquation(U(0));
}

static void blendEquationSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->blendEqRGB = U(0);
  g->blendEqA = U(1);
  glBlendEquationSeparate(U(0), U(1));
}

static void blendFunc(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->bSrcRGB = g->bSrcA = U(0);
  g->bDstRGB = g->bDstA = U(1);
  glBlendFunc(U(0), U(1));
}

static void blendFuncSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->bSrcRGB = U(0);
  g->bDstRGB = U(1);
  g->bSrcA = U(2);
  g->bDstA = U(3);
  glBlendFuncSeparate(U(0), U(1), U(2), U(3));
}

static BufInfo* boundBuffer(WebGL* g, GLenum t) {
  GLuint b = t == GL_ARRAY_BUFFER ? g->arrayBuffer : t == GL_ELEMENT_ARRAY_BUFFER ? g->elementBuffer : 0;
  if (t != GL_ARRAY_BUFFER && t != GL_ELEMENT_ARRAY_BUFFER) {
    setErr(g, GL_INVALID_ENUM);
    return nullptr;
  }
  if (!b) {
    setErr(g, GL_INVALID_OPERATION);
    return nullptr;
  }
  return &g->bufs[b];
}

static void bufferData(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  Bytes b;
  GLenum t = U(0);
  BufInfo* info = boundBuffer(g, t);
  if (!info) return;
  const void* p = nullptr;
  size_t n = 0;
  std::vector<uint8_t> zeros;
  if (a[1]->IsNumber()) {
    double d = num(ctx, a[1]);
    if (!(d >= 0)) {
      setErr(g, GL_INVALID_VALUE);
      return;
    }
    if (d > kMaxUpload) {
      setErr(g, GL_OUT_OF_MEMORY);
      return;
    }
    n = (size_t)d;
    zeros.assign(n, 0);  // WebGL buffers start zeroed
    p = zeros.data();
  } else if (viewBytes(a[1], &b)) {
    p = b.p;
    n = b.n;
  } else {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  glBufferData(t, (GLsizeiptr)n, p, U(2));
  gBufferEpoch++;
  info->size = (GLsizeiptr)n;
  info->maxIndex.clear();
  if (t == GL_ELEMENT_ARRAY_BUFFER) info->data.assign((const uint8_t*)p, (const uint8_t*)p + n);
}

static void bufferSubData(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  Bytes b;
  GLenum t = U(0);
  BufInfo* info = boundBuffer(g, t);
  if (!info) return;
  double off = num(ctx, a[1]);
  if (!viewBytes(a[2], &b)) {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  if (!(off >= 0) || off + (double)b.n > (double)info->size) {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  glBufferSubData(t, (GLintptr)off, (GLsizeiptr)b.n, b.p);
  gBufferEpoch++;
  info->maxIndex.clear();
  if (t == GL_ELEMENT_ARRAY_BUFFER && info->data.size() >= (size_t)off + b.n)
    memcpy(info->data.data() + (size_t)off, b.p, b.n);
}

static void checkFramebufferStatus(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  a.GetReturnValue().Set((uint32_t)glCheckFramebufferStatus(U(0)));
}

static inline void checkDs(WebGL* g) {
  if (g->canvas->dsInvalid && !g->framebuffer && (g->caps[CAP_DEPTH] || g->caps[CAP_STENCIL])) {
    if (!gDiagStats.unsafe++) LOGW("depth used after it was discarded: kept from now on");
    gDiag.invalidate = false;
    g->canvas->dsInvalid = false;
  }
}

static void clear(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLbitfield m = U(0);
  if (g && !g->framebuffer && g->canvas->needClear) {
    // a clear of the whole buffer (all of colour, depth and stencil, nothing masked) replaces ours
    bool whole = (m & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) ==
                     (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) &&
                 !g->caps[CAP_SCISSOR] && g->colorMask[0] && g->colorMask[1] && g->colorMask[2] && g->colorMask[3] &&
                 g->depthMask && (g->stWriteMask[0] & 0xff) == 0xff && (g->stWriteMask[1] & 0xff) == 0xff;
    if (whole)
      g->canvas->needClear = false;
    else
      lazyClear(g);
  }
  if (!g->framebuffer && (m & GL_DEPTH_BUFFER_BIT) && !g->caps[CAP_SCISSOR] && g->depthMask)
    g->canvas->dsInvalid = false;
  if (gCapture) captureClear(g, m);
  glClear(m);
  drew(g);
}

static void clearColor(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 4; i++) g->clearColor[i] = F(i);
  glClearColor(F(0), F(1), F(2), F(3));
}

static void clearDepth(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->clearDepth = F(0);
  glClearDepthf(F(0));
}

static void clearStencil(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->clearStencil = I(0);
  glClearStencil(I(0));
}

static void colorMask(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 4; i++) g->colorMask[i] = B(i);
  glColorMask(B(0), B(1), B(2), B(3));
}

static void compileShader(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glCompileShader(unwrap(a[0]));
}

static void createBuffer(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  GLuint n;
  glGenBuffers(1, &n);
  a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_BUFFER));
}

static void createFramebuffer(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  GLuint n;
  glGenFramebuffers(1, &n);
  a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_FRAMEBUFFER));
}

static void createProgram(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  a.GetReturnValue().Set(wrap(a.GetIsolate(), glCreateProgram(), K_PROGRAM));
}

static void createRenderbuffer(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  GLuint n;
  glGenRenderbuffers(1, &n);
  a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_RENDERBUFFER));
}

static void createShader(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  a.GetReturnValue().Set(wrap(a.GetIsolate(), glCreateShader(U(0)), K_SHADER));
}

static void createTexture(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  GLuint n;
  glGenTextures(1, &n);
  a.GetReturnValue().Set(wrap(a.GetIsolate(), n, K_TEXTURE));
}

static void cullFace(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->cullFace = U(0);
  glCullFace(U(0));
}

static void deleteBuffer(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  GLuint n = unwrap(a[0]);
  if (!n) return;
  // GL unbinds a deleted buffer from the bindings and from the (default) vertex array's attributes
  if (g->arrayBuffer == n) g->arrayBuffer = 0;
  if (g->elementBuffer == n) g->elementBuffer = 0;
  for (auto& at : g->attribs)
    if (at.buffer == n) at.buffer = 0;
  g->bufs.erase(n);
  replayForgetBuffer(n);
  glDeleteBuffers(1, &n);
}

static void deleteFramebuffer(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  GLuint n = unwrap(a[0]);
  if (g->framebuffer == n) g->framebuffer = 0;
  glDeleteFramebuffers(1, &n);
  applyFramebuffer(g);
}

static void deleteProgram(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  GLuint n = unwrap(a[0]);
  if (g->program == n) g->program = 0;
  replayForgetProgram(n);
  programForget(n);
  glDeleteProgram(n);
}

static void deleteRenderbuffer(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  GLuint n = unwrap(a[0]);
  if (g->renderbuffer == n) g->renderbuffer = 0;
  glDeleteRenderbuffers(1, &n);
}

static void deleteShader(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glDeleteShader(unwrap(a[0]));
}

static void deleteTexture(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  GLuint n = unwrap(a[0]);
  for (int i = 0; i < 32; i++) {
    if (g->tex2d[i] == n) g->tex2d[i] = 0;
    if (g->texCube[i] == n) g->texCube[i] = 0;
  }
  textureForget(n);
  replayForgetTexture(n);
  glDeleteTextures(1, &n);
}

static void depthFunc(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->depthFunc = U(0);
  glDepthFunc(U(0));
}

static void depthMask(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  g->depthMask = B(0);
  glDepthMask(B(0));
}

static void depthRange(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->depthNear = F(0);
  g->depthFar = F(1);
  glDepthRangef(F(0), F(1));
}

static void detachShader(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glDetachShader(unwrap(a[0]), unwrap(a[1]));
}

static int capIndex(GLenum c) {
  for (int i = 0; i < 8; i++)
    if (kCaps[i] == c) return i;
  return -1;
}

static void disable(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  int i = capIndex(U(0));
  if (i >= 0) g->caps[i] = false;
  glDisable(U(0));
}

static void enable(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  int i = capIndex(U(0));
  if (i >= 0) g->caps[i] = true;
  glEnable(U(0));
}

static void setAttribEnabled(const FunctionCallbackInfo<Value>& a, bool on) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLuint i = U(0);
  if (i >= (GLuint)kMaxAttribs) {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  g->attribs[i].enabled = on;
  if (on)
    glEnableVertexAttribArray(i);
  else
    glDisableVertexAttribArray(i);
}

static void disableVertexAttribArray(const FunctionCallbackInfo<Value>& a) { setAttribEnabled(a, false); }

static void enableVertexAttribArray(const FunctionCallbackInfo<Value>& a) { setAttribEnabled(a, true); }

static void drawArrays(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  if (!checkDrawArrays(g, I(1), I(2), 1)) return;
  lazyClear(g);
  checkDs(g);
  if (gCapture) captureDraw(g, U(0), I(1), I(2), 0, 0);
  glDrawArrays(U(0), I(1), I(2));
  drew(g);
}

static void drawElements(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  int64_t off = offsetOf(num(ctx, a[3]));
  if (!checkDrawElements(g, I(1), U(2), off, 1)) return;
  lazyClear(g);
  checkDs(g);
  if (gCapture) captureDraw(g, U(0), 0, I(1), U(2), (GLintptr)off);
  glDrawElements(U(0), I(1), U(2), (const void*)(intptr_t)off);
  drew(g);
}

static void finish(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glFinish();
}

static void flush(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glFlush();
}

static void framebufferRenderbuffer(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glFramebufferRenderbuffer(U(0), U(1), U(2), unwrap(a[3]));
}

static void framebufferTexture2D(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glFramebufferTexture2D(U(0), U(1), U(2), unwrap(a[3]), I(4));
}

static void frontFace(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->frontFace = U(0);
  glFrontFace(U(0));
}

static void generateMipmap(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glGenerateMipmap(U(0));
}

static void hint(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glHint(U(0), U(1));
}

static void lineWidth(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->lineWidth = F(0);
  glLineWidth(F(0));
}

static void linkProgram(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  GLuint n = unwrap(a[0]);
  replayForgetProgram(n);
  programForget(n);
  glLinkProgram(n);
}

static void polygonOffset(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->polyFactor = F(0);
  g->polyUnits = F(1);
  glPolygonOffset(F(0), F(1));
}

static void renderbufferStorage(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  GLenum f = U(1);
  if (f == 0x84F9)
    f = GL_DEPTH24_STENCIL8;  // DEPTH_STENCIL
  else if (f == GL_DEPTH_COMPONENT16)
    f = GL_DEPTH_COMPONENT16;
  glRenderbufferStorage(U(0), f, I(2), I(3));
}

static void scissor(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 4; i++) g->scissor[i] = I(i);
  glScissor(I(0), I(1), I(2), I(3));
}

static void shaderSource(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  std::string s = str(a.GetIsolate(), a[1]);
  const char* p = s.c_str();
  glShaderSource(unwrap(a[0]), 1, &p, nullptr);
}

static void stencilFunc(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 2; i++) {
    g->stFunc[i] = U(0);
    g->stRef[i] = I(1);
    g->stValMask[i] = U(2);
  }
  glStencilFunc(U(0), I(1), U(2));
}

static void stencilFuncSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum f = U(0);
  for (int i = 0; i < 2; i++) {
    if (f == GL_FRONT_AND_BACK || (i == 0 && f == GL_FRONT) || (i == 1 && f == GL_BACK)) {
      g->stFunc[i] = U(1);
      g->stRef[i] = I(2);
      g->stValMask[i] = U(3);
    }
  }
  glStencilFuncSeparate(f, U(1), I(2), U(3));
}

static void stencilMask(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  g->stWriteMask[0] = g->stWriteMask[1] = U(0);
  glStencilMask(U(0));
}

static void stencilMaskSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum f = U(0);
  if (f != GL_BACK) g->stWriteMask[0] = U(1);
  if (f != GL_FRONT) g->stWriteMask[1] = U(1);
  glStencilMaskSeparate(f, U(1));
}

static void stencilOp(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 2; i++) {
    g->stFail[i] = U(0);
    g->stZFail[i] = U(1);
    g->stZPass[i] = U(2);
  }
  glStencilOp(U(0), U(1), U(2));
}

static void stencilOpSeparate(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLenum f = U(0);
  for (int i = 0; i < 2; i++) {
    if (f == GL_FRONT_AND_BACK || (i == 0 && f == GL_FRONT) || (i == 1 && f == GL_BACK)) {
      g->stFail[i] = U(1);
      g->stZFail[i] = U(2);
      g->stZPass[i] = U(3);
    }
  }
  glStencilOpSeparate(f, U(1), U(2), U(3));
}

static void useProgram(const FunctionCallbackInfo<Value>& a) {
  auto g = G(a);
  if (!g) return;
  g->program = unwrap(a[0]);
  glUseProgram(g->program);
}

static void validateProgram(const FunctionCallbackInfo<Value>& a) {
  if (!G(a)) return;
  glValidateProgram(unwrap(a[0]));
}

static void vertexAttrib1f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glVertexAttrib1f(U(0), F(1));
}

static void vertexAttrib2f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glVertexAttrib2f(U(0), F(1), F(2));
}

static void vertexAttrib3f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glVertexAttrib3f(U(0), F(1), F(2), F(3));
}

static void vertexAttrib4f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glVertexAttrib4f(U(0), F(1), F(2), F(3), F(4));
}

static void vertexAttribPointer(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  GLuint i = U(0);
  GLint size = I(1);
  GLenum type = U(2);
  GLsizei stride = I(4);
  int64_t off = offsetOf(num(ctx, a[5]));
  int ts =
      (type == GL_UNSIGNED_INT || type == GL_INT) ? 0 : typeSize(type);  // WebGL 1 has no 32-bit integer attributes
  if (!ts) {
    setErr(g, GL_INVALID_ENUM);
    return;
  }
  if (i >= (GLuint)kMaxAttribs || size < 1 || size > 4 || stride < 0 || stride > 255 || off < 0) {
    setErr(g, GL_INVALID_VALUE);
    return;
  }
  if (off % ts || stride % ts) {
    setErr(g, GL_INVALID_OPERATION);
    return;
  }
  // without a buffer, GL would take the offset as a client memory address
  if (!g->arrayBuffer) {
    setErr(g, GL_INVALID_OPERATION);
    return;
  }
  Attrib& at = g->attribs[i];
  at.buffer = g->arrayBuffer;
  at.size = size;
  at.type = type;
  at.stride = stride;
  at.offset = (GLintptr)off;
  at.normalized = B(3);
  glVertexAttribPointer(i, size, type, at.normalized, stride, (const void*)(intptr_t)off);
}

static void viewport(const FunctionCallbackInfo<Value>& a) {
  CTX;
  auto g = G(a);
  if (!g) return;
  for (int i = 0; i < 4; i++) g->viewport[i] = I(i);
  glViewport(I(0), I(1), I(2), I(3));
}

static FnList stateFns() {
  return {
#define X(n) {#n, n},
      X(activeTexture) X(attachShader) X(bindAttribLocation) X(bindBuffer) X(bindFramebuffer) X(bindRenderbuffer) X(
          bindTexture) X(blendColor) X(blendEquation) X(blendEquationSeparate) X(blendFunc) X(blendFuncSeparate)
          X(bufferData) X(bufferSubData) X(checkFramebufferStatus) X(clear) X(clearColor) X(clearDepth) X(clearStencil)
              X(colorMask) X(compileShader) X(createBuffer) X(createFramebuffer) X(createProgram) X(createRenderbuffer)
                  X(createShader) X(createTexture) X(cullFace) X(deleteBuffer) X(deleteFramebuffer) X(deleteProgram)
                      X(deleteRenderbuffer) X(deleteShader) X(deleteTexture) X(depthFunc) X(depthMask) X(depthRange)
                          X(detachShader) X(disable) X(disableVertexAttribArray) X(drawArrays) X(drawElements) X(enable)
                              X(enableVertexAttribArray) X(finish) X(flush) X(framebufferRenderbuffer)
                                  X(framebufferTexture2D) X(frontFace) X(generateMipmap) X(hint) X(lineWidth)
                                      X(linkProgram) X(polygonOffset) X(renderbufferStorage) X(scissor) X(shaderSource)
                                          X(stencilFunc) X(stencilFuncSeparate) X(stencilMask) X(stencilMaskSeparate)
                                              X(stencilOp) X(stencilOpSeparate) X(useProgram) X(validateProgram)
                                                  X(vertexAttrib1f) X(vertexAttrib2f) X(vertexAttrib3f)
                                                      X(vertexAttrib4f) X(vertexAttribPointer) X(viewport)
#undef X
  };
}

// webglContext(canvasId) -> the context object of a WebGL canvas
void contextObject(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* c = canvasById((int)num(ctx, a[0]));
  if (!c || c->kind != CanvasKind::WebGL || !c->ctx) {
    a.GetReturnValue().SetNull();
    return;
  }
  auto tpl = Local<v8::FunctionTemplate>::New(iso, gCtxTpl);
  auto o = tpl->InstanceTemplate()->NewInstance(ctx).ToLocalChecked();
  o->SetInternalField(0, v8::Integer::New(iso, c->id));
  a.GetReturnValue().Set(o);
}

void illegalConstructor(const FunctionCallbackInfo<Value>& a) {
  a.GetIsolate()->ThrowException(v8::Exception::TypeError(v8str(a.GetIsolate(), "Illegal constructor")));
}

}  // namespace rt::webgl

namespace rt {

using namespace webgl;

void installWebGL(v8::Isolate* iso, Local<v8::Object> host) {
  auto ctx = iso->GetCurrentContext();
  auto objTpl = v8::ObjectTemplate::New(iso);
  objTpl->SetInternalFieldCount(2);
  gObjTpl.Reset(iso, objTpl);
  auto ft = v8::FunctionTemplate::New(iso, illegalConstructor);
  ft->SetClassName(v8str(iso, "WebGLRenderingContext"));
  ft->InstanceTemplate()->SetInternalFieldCount(1);  // the canvas id
  auto sig = v8::Signature::New(iso, ft);            // methods only on context objects made by contextObject
  auto proto = ft->PrototypeTemplate();
  for (auto& list : {stateFns(), textureFns(), uniformFns(), queryFns()})
    for (auto& e : list) proto->Set(iso, e.name, v8::FunctionTemplate::New(iso, e.fn, Local<Value>(), sig));
  gCtxTpl.Reset(iso, ft);
  host->Set(ctx, v8str(iso, "WebGLRenderingContext"), ft->GetFunction(ctx).ToLocalChecked()).Check();
  setFn(iso, host, "webglContext", contextObject);
  installReplay(iso, host);
}

}  // namespace rt
