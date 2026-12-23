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

void restore(WebGL* g) {
  gWebglRestores++;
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
  for (int i = 0; i < 8; i++) {
    if (g->caps[i])
      glEnable(kCaps[i]);
    else
      glDisable(kCaps[i]);
  }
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
  gLastGLId = -1;
  gLastGL = nullptr;
  gCurGL = nullptr;
  gGLOwner = GL_OWNER_NONE;
  gCtxTpl.Reset();
  gObjTpl.Reset();
}

// The frame's 3D drawing is done (another user of GL takes over, or it is shown): its depth/stencil are
// discarded, or every tile of them is written to memory for nobody. A page that goes on drawing without
// clearing them first would see it: checkDs in gl_binding.cc then ends this for good.
void webglLeaving() {
  WebGL* g = gCurGL;
  if (!gDiag.invalidate || !g || g->framebuffer || g->canvas->dsInvalid || !g->canvas->changed) return;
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
