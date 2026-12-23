// SPDX-License-Identifier: GPL-3.0-or-later
// The WebGL contexts' shadow state: created and dropped with their canvas, put back into GL after
// the runtime (Canvas2D drawing, compositing) used it for itself.
#include "gl_state.h"

namespace rt::webgl {

const GLenum kCaps[8] = {GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST,
    GL_POLYGON_OFFSET_FILL, GL_DITHER, GL_SAMPLE_ALPHA_TO_COVERAGE};
WebGL* gCurGL = nullptr;
int gLastGLId = -1;
WebGL* gLastGL = nullptr;
v8::Global<v8::FunctionTemplate> gCtxTpl;
v8::Global<v8::ObjectTemplate> gObjTpl;

void setErr(WebGL* g, GLenum e) {
  if (g->error == GL_NO_ERROR) g->error = e;
}

void applyFramebuffer(WebGL* g) { glBindFramebuffer(GL_FRAMEBUFFER, g->framebuffer ? g->framebuffer : g->canvas->fbo); }

Fixed::Fixed() {
  memset((void*)this, 0, sizeof *this);
  for (auto& c : colorMask) c = true;
  depthMask = true;
  blendEqRGB = blendEqA = GL_FUNC_ADD;
  bSrcRGB = bSrcA = GL_ONE;
  bDstRGB = bDstA = GL_ZERO;
  depthFunc = GL_LESS;
  depthFar = clearDepth = lineWidth = 1;
  for (int i = 0; i < 2; i++) {
    stFunc[i] = GL_ALWAYS;
    stValMask[i] = stWriteMask[i] = 0xffffffff;
    stFail[i] = stZFail[i] = stZPass[i] = GL_KEEP;
  }
  cullFace = GL_BACK;
  frontFace = GL_CCW;
}

template <class T, size_t N>
static bool same(const T (&a)[N], const T (&b)[N]) {
  return memcmp(a, b, sizeof a) == 0;
}

void applyFixed(const Fixed* c, const Fixed& w) {
  for (int i = 0; i < 8; i++) {
    if (c && c->caps[i] == w.caps[i]) continue;
    if (w.caps[i])
      glEnable(kCaps[i]);
    else
      glDisable(kCaps[i]);
  }
  if (!c || c->blendEqRGB != w.blendEqRGB || c->blendEqA != w.blendEqA)
    glBlendEquationSeparate(w.blendEqRGB, w.blendEqA);
  if (!c || c->bSrcRGB != w.bSrcRGB || c->bDstRGB != w.bDstRGB || c->bSrcA != w.bSrcA || c->bDstA != w.bDstA)
    glBlendFuncSeparate(w.bSrcRGB, w.bDstRGB, w.bSrcA, w.bDstA);
  if (!c || !same(c->blendColor, w.blendColor))
    glBlendColor(w.blendColor[0], w.blendColor[1], w.blendColor[2], w.blendColor[3]);
  if (!c || c->depthFunc != w.depthFunc) glDepthFunc(w.depthFunc);
  if (!c || c->depthMask != w.depthMask) glDepthMask(w.depthMask);
  if (!c || c->depthNear != w.depthNear || c->depthFar != w.depthFar) glDepthRangef(w.depthNear, w.depthFar);
  if (!c || !same(c->colorMask, w.colorMask))
    glColorMask(w.colorMask[0], w.colorMask[1], w.colorMask[2], w.colorMask[3]);
  for (int i = 0; i < 2; i++) {
    GLenum face = i ? GL_BACK : GL_FRONT;
    if (!c || c->stFunc[i] != w.stFunc[i] || c->stRef[i] != w.stRef[i] || c->stValMask[i] != w.stValMask[i])
      glStencilFuncSeparate(face, w.stFunc[i], w.stRef[i], w.stValMask[i]);
    if (!c || c->stFail[i] != w.stFail[i] || c->stZFail[i] != w.stZFail[i] || c->stZPass[i] != w.stZPass[i])
      glStencilOpSeparate(face, w.stFail[i], w.stZFail[i], w.stZPass[i]);
    if (!c || c->stWriteMask[i] != w.stWriteMask[i]) glStencilMaskSeparate(face, w.stWriteMask[i]);
  }
  if (!c || c->cullFace != w.cullFace) glCullFace(w.cullFace);
  if (!c || c->frontFace != w.frontFace) glFrontFace(w.frontFace);
  if (!c || c->lineWidth != w.lineWidth) glLineWidth(w.lineWidth);
  if (!c || c->polyFactor != w.polyFactor || c->polyUnits != w.polyUnits) glPolygonOffset(w.polyFactor, w.polyUnits);
  if (!c || !same(c->viewport, w.viewport)) glViewport(w.viewport[0], w.viewport[1], w.viewport[2], w.viewport[3]);
  if (!c || !same(c->scissor, w.scissor)) glScissor(w.scissor[0], w.scissor[1], w.scissor[2], w.scissor[3]);
  if (!c || !same(c->clearColor, w.clearColor))
    glClearColor(w.clearColor[0], w.clearColor[1], w.clearColor[2], w.clearColor[3]);
  if (!c || c->clearDepth != w.clearDepth) glClearDepthf(w.clearDepth);
  if (!c || c->clearStencil != w.clearStencil) glClearStencil(w.clearStencil);
}

void restore(WebGL* g) {
  gWebglRestores++;
  canvasMake(g->canvas);
  bool other = gCurGL != g;  // another WebGL context's state is in GL: everything it set goes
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
      if (at.enabled)
        glEnableVertexAttribArray(i);
      else
        glDisableVertexAttribArray(i);
      glVertexAttribDivisor(i, at.divisor);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->elementBuffer);
  }
  glBindBuffer(GL_ARRAY_BUFFER, g->arrayBuffer);
  glBindRenderbuffer(GL_RENDERBUFFER, g->renderbuffer);
  for (int i = 0; i < (other ? 32 : 2); i++) {  // the runtime's own drawing only uses units 0 and 1
    glActiveTexture(GL_TEXTURE0 + i);
    glBindTexture(GL_TEXTURE_2D, g->tex2d[i]);
    glBindTexture(GL_TEXTURE_CUBE_MAP, g->texCube[i]);
  }
  glActiveTexture(g->activeTexture);
  applyFixed(nullptr, *g);
  glPixelStorei(GL_UNPACK_ALIGNMENT, g->unpackAlignment);
  glPixelStorei(GL_PACK_ALIGNMENT, g->packAlignment);
  gGLOwner = GL_OWNER_WEBGL;
  gCurGL = g;
}

// The drawing buffer was presented and must read as cleared: clear it now, keeping the page's state.
void lazyClear(WebGL* g) {
  if (!g || g->framebuffer || !g->canvas->needClear) return;
  g->canvas->needClear = false;
  g->canvas->dsInvalid = false;
  if (g->caps[CAP_SCISSOR]) glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  glClearColor(0, 0, 0, 0);
  glClearDepthf(1);
  glClearStencil(0);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  if (g->caps[CAP_SCISSOR]) glEnable(GL_SCISSOR_TEST);
  glColorMask(g->colorMask[0], g->colorMask[1], g->colorMask[2], g->colorMask[3]);
  glDepthMask(g->depthMask);
  glStencilMaskSeparate(GL_FRONT, g->stWriteMask[0]);
  glStencilMaskSeparate(GL_BACK, g->stWriteMask[1]);
  glClearColor(g->clearColor[0], g->clearColor[1], g->clearColor[2], g->clearColor[3]);
  glClearDepthf(g->clearDepth);
  glClearStencil(g->clearStencil);
}

Local<v8::Object> wrap(v8::Isolate* iso, GLuint name, int kind) {
  auto tpl = Local<v8::ObjectTemplate>::New(iso, gObjTpl);
  auto o = tpl->NewInstance(iso->GetCurrentContext()).ToLocalChecked();
  o->SetInternalField(0, v8::Integer::NewFromUnsigned(iso, name));
  o->SetInternalField(1, v8::Integer::New(iso, kind));
  return o;
}

WebGL* contextArg(Local<Value> v) {
  if (!v->IsObject()) return nullptr;
  auto o = v.As<v8::Object>();
  if (o->InternalFieldCount() != 1) return nullptr;
  auto id = o->GetInternalField(0).As<Value>();
  Canvas* c = id->IsInt32() ? canvasById(id.As<v8::Int32>()->Value()) : nullptr;
  return c && c->kind == CanvasKind::WebGL ? (WebGL*)c->ctx : nullptr;
}

bool viewBytes(Local<Value> v, Bytes* b) {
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

}  // namespace rt::webgl

// ---------------------------------------------------------------- used by the rest of the runtime

namespace rt {

using namespace webgl;

int gWebglRestores = 0;

void webglRestoreState() { gGLOwner = GL_OWNER_NONE; }

void webglBeginCanvasUse(Canvas* c) {
  if (gGLOwner == GL_OWNER_WEBGL && gCurGL && gCurGL->canvas == c) applyFramebuffer(gCurGL);
}

void webglReset() {
  textureReset();
  uniformReset();
  replayReset();
  gLastGLId = -1;
  gLastGL = nullptr;
  gCurGL = nullptr;
  gGLOwner = GL_OWNER_NONE;
  gCtxTpl.Reset();
  gObjTpl.Reset();
}

// The frame's 3D drawing is done (the overlay is drawn next, or it is shown): its depth/stencil are
// discarded, or every tile of them is written to memory for nobody. Not just any use of a 2D canvas: one
// may become a texture in the middle of the scene. A page that goes on drawing without clearing them first
// would see it: checkDs then ends this for good.
void webglLeaving() {
  WebGL* g = gCurGL;
  if (!gDiag.invalidate || !g || g->framebuffer || !g->drawn || g->canvas->unmade) return;
  g->drawn = false;
  if (gGLOwner != GL_OWNER_WEBGL) {  // glReplay leaves without the page's own state
    applyFramebuffer(g);
    gGLOwner = GL_OWNER_NONE;
  }
  GLenum att = GL_DEPTH_STENCIL_ATTACHMENT;
  glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &att);
  g->canvas->dsInvalid = true;
  gDiagStats.invalidated++;
}

void* webglCreate(Canvas* c) {
  WebGL* g = new WebGL();
  g->canvas = c;
  g->viewport[2] = g->scissor[2] = c->w;
  g->viewport[3] = g->scissor[3] = c->h;
  g->caps[CAP_DITHER] = true;  // DITHER is on by default
  gGLOwner = GL_OWNER_NONE;
  return g;
}

void webglDestroy(void* p) {
  WebGL* g = (WebGL*)p;
  if (!g) return;
  if (gCurGL == g) {
    gCurGL = nullptr;
    gGLOwner = GL_OWNER_NONE;
  }
  gLastGLId = -1;
  gLastGL = nullptr;
  delete g;
}

}  // namespace rt
