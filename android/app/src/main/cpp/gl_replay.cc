// SPDX-License-Identifier: GPL-3.0-or-later
// Draws recorded once and repeated. three.js asks for about 360 WebGL calls to draw a frame of 25 objects, of
// which only matrices differ from the frame before. While capturing (__host.glCapture), every draw that
// reaches the drawing buffer is written down with all the state it depends on: program, vertex arrays,
// textures, fixed-function state and the values of all uniforms. __host.glReplay then repeats such draws in
// any order with other matrices, in one call, and gives GL only what differs from the draw before. The
// WebGL context's own (shadow) state stays as it is, so the page notices nothing. What a recorded draw
// used and the page deleted or linked again makes it dead: a replay with it is refused before anything is drawn.
#include "gl_state.h"

namespace rt::webgl {

bool gCapture = false;
unsigned gBufferEpoch = 1;

// uniforms given with every repetition, by name; the frame's come once, the others per draw
static const struct {
  const char* name;
  GLenum type;
  bool frame;
  int at;  // in the frame's or the draw's floats
} kDynamic[] = {
    {"viewMatrix", GL_FLOAT_MAT4, true, 0},
    {"projectionMatrix", GL_FLOAT_MAT4, true, 16},
    {"cameraPosition", GL_FLOAT_VEC3, true, 32},
    {"modelViewMatrix", GL_FLOAT_MAT4, false, 0},
    {"normalMatrix", GL_FLOAT_MAT3, false, 16},
    {"modelMatrix", GL_FLOAT_MAT4, false, 25},
    {"bindMatrixInverse", GL_FLOAT_MAT4, false, 41},
};

constexpr int kDyn = sizeof kDynamic / sizeof kDynamic[0], kFrameFloats = 35, kDrawFloats = 57;

struct TexBinding {
  int unit;
  bool cube;
  GLuint tex;
};

struct Draw {
  bool clear = false, dead = false;
  GLbitfield mask = 0;  // clear
  Fixed fx;
  GLuint program = 0, vao = 0, elementBuffer = 0;
  Attrib attribs[kMaxAttribs];
  GLenum mode = 0, type = 0;  // type 0: glDrawArrays
  GLint first = 0;
  GLsizei count = 0;
  GLintptr offset = 0;
  std::vector<TexBinding> tex;
  std::vector<uint32_t> values;  // of all uniforms, as in ProgramValues::now
  std::vector<int8_t> dynamic;   // of each uniform: its entry in kDynamic, or -1
  unsigned checked = 0;          // gBufferEpoch when its range was checked
};

static std::vector<std::unique_ptr<Draw>> gDraws;  // by id; freed ones are null
static std::vector<int> gFree, gCaptured;

// Vertex arrays by what is in them.
struct Vao {
  GLuint name;
  std::string key;
  GLuint elementBuffer;
  std::vector<GLuint> buffers;
};

static std::vector<Vao> gVaos;

static GLuint vaoFor(WebGL* g) {
  std::string key((const char*)&g->elementBuffer, sizeof(GLuint));
  std::vector<GLuint> buffers;
  for (int i = 0; i < kMaxAttribs; i++) {
    const Attrib& at = g->attribs[i];
    if (!at.enabled) continue;
    int64_t f[] = {i, at.buffer, at.size, at.type, at.stride, at.offset, at.divisor, at.normalized};
    key.append((const char*)f, sizeof f);
    buffers.push_back(at.buffer);
  }
  for (auto& v : gVaos)
    if (v.key == key) return v.name;
  GLuint name = 0;
  glGenVertexArrays(1, &name);
  glBindVertexArray(name);
  for (int i = 0; i < kMaxAttribs; i++) {
    const Attrib& at = g->attribs[i];
    if (!at.enabled) continue;
    glBindBuffer(GL_ARRAY_BUFFER, at.buffer);
    glVertexAttribPointer(i, at.size, at.type, at.normalized, at.stride, (const void*)(intptr_t)at.offset);
    glEnableVertexAttribArray(i);
    if (at.divisor) glVertexAttribDivisor(i, at.divisor);
  }
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->elementBuffer);
  glBindVertexArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, g->arrayBuffer);
  gVaos.push_back({name, std::move(key), g->elementBuffer, std::move(buffers)});
  return name;
}

static void keep(std::unique_ptr<Draw> d) {
  int id;
  if (gFree.empty()) {
    id = (int)gDraws.size();
    gDraws.push_back(std::move(d));
  } else {
    id = gFree.back();
    gFree.pop_back();
    gDraws[id] = std::move(d);
  }
  gCaptured.push_back(id);
}

// A draw or clear that cannot be repeated is written down as -1.
void captureClear(WebGL* g, GLbitfield mask) {
  if (g->framebuffer) {
    gCaptured.push_back(-1);
    return;
  }
  auto d = std::make_unique<Draw>();
  d->clear = true;
  d->mask = mask;
  d->fx = *g;
  keep(std::move(d));
}

void captureDraw(WebGL* g, GLenum mode, GLint first, GLsizei count, GLenum type, GLintptr offset) {
  ProgramValues* p = programValues(g->program);
  if (g->framebuffer || !p) {
    gCaptured.push_back(-1);
    return;
  }
  auto d = std::make_unique<Draw>();
  d->fx = *g;
  d->program = g->program;
  d->mode = mode;
  d->first = first;
  d->count = count;
  d->type = type;
  d->offset = offset;
  d->elementBuffer = type ? g->elementBuffer : 0;
  for (int i = 0; i < kMaxAttribs; i++) d->attribs[i] = g->attribs[i];
  d->vao = vaoFor(g);
  d->values = p->now;
  d->dynamic.assign(p->uniforms.size(), -1);
  d->checked = gBufferEpoch;
  for (size_t i = 0; i < p->uniforms.size(); i++) {
    const Uniform& u = p->uniforms[i];
    if (u.type == GL_SAMPLER_2D || u.type == GL_SAMPLER_CUBE)
      for (int e = 0; e < u.count; e++) {
        int unit = (int)p->now[u.off + e];
        bool cube = u.type == GL_SAMPLER_CUBE;
        if (unit >= 0 && unit < 32) d->tex.push_back({unit, cube, cube ? g->texCube[unit] : g->tex2d[unit]});
      }
    for (int k = 0; k < kDyn; k++)
      if (u.name == kDynamic[k].name && u.type == kDynamic[k].type && u.count == 1) d->dynamic[i] = (int8_t)k;
  }
  keep(std::move(d));
}

void replayForgetBuffer(GLuint buffer) {
  for (auto& d : gDraws) {
    if (!d) continue;
    if (d->elementBuffer == buffer) d->dead = true;
    for (auto& at : d->attribs)
      if (at.enabled && at.buffer == buffer) d->dead = true;
  }
  for (size_t i = 0; i < gVaos.size();) {
    bool uses = gVaos[i].elementBuffer == buffer;
    for (GLuint b : gVaos[i].buffers) uses |= b == buffer;
    if (!uses) {
      i++;
      continue;
    }
    glDeleteVertexArrays(1, &gVaos[i].name);
    gVaos.erase(gVaos.begin() + i);
  }
}

void replayForgetTexture(GLuint texture) {
  for (auto& d : gDraws)
    if (d)
      for (auto& t : d->tex)
        if (t.tex == texture) d->dead = true;
}

void replayForgetProgram(GLuint program) {
  for (auto& d : gDraws)
    if (d && d->program == program) d->dead = true;
}

// Arrays shared with the page for the arguments of a replay: written there, read here.
static struct {
  v8::Global<v8::Value> held[3];
  const int32_t* ids = nullptr;
  const float *frame = nullptr, *draws = nullptr;
  int cap = 0;
} gArgs;

struct TextureSource {
  GLuint tex;
  GLsizei w, h;
  const float* data;
  v8::Global<v8::Value> held;
};

static std::vector<TextureSource> gSources;

void replayReset() {  // the GL context goes, and its objects with it
  gCapture = false;
  gDraws.clear();
  gFree.clear();
  gCaptured.clear();
  gVaos.clear();
  gSources.clear();
  for (auto& h : gArgs.held) h.Reset();
  gArgs.ids = nullptr;
  gArgs.frame = gArgs.draws = nullptr;
  gArgs.cap = 0;
}

// glCapture(true); glCapture(false) -> Int32Array of the ids of the clears and draws since, in order
static void H_glCapture(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  gCapture = a[0]->BooleanValue(iso);
  if (gCapture) {
    gCaptured.clear();
    return;
  }
  auto ab = v8::ArrayBuffer::New(iso, gCaptured.size() * 4);
  if (!gCaptured.empty()) memcpy(abData(ab), gCaptured.data(), gCaptured.size() * 4);
  a.GetReturnValue().Set(v8::Int32Array::New(ab, 0, gCaptured.size()));
}

// glIsClear(id): a recorded clear, not a draw
static void H_glIsClear(const FunctionCallbackInfo<Value>& a) {
  int id = a[0]->IsInt32() ? a[0].As<v8::Int32>()->Value() : -1;
  a.GetReturnValue().Set(id >= 0 && id < (int)gDraws.size() && gDraws[id] && gDraws[id]->clear);
}

static void H_glForget(const FunctionCallbackInfo<Value>& a) {
  int id = a[0]->IsInt32() ? a[0].As<v8::Int32>()->Value() : -1;
  if (id < 0 || id >= (int)gDraws.size() || !gDraws[id]) return;
  gDraws[id].reset();
  gFree.push_back(id);
}

// glReplayArgs(Int32Array ids, Float32Array frame, Float32Array draws)
static void H_glReplayArgs(const FunctionCallbackInfo<Value>& a) {
  auto iso = a.GetIsolate();
  if (!a[0]->IsInt32Array() || !a[1]->IsFloat32Array() || !a[2]->IsFloat32Array()) return;
  auto ids = a[0].As<v8::Int32Array>();
  auto frame = a[1].As<v8::Float32Array>(), draws = a[2].As<v8::Float32Array>();
  if (frame->Length() < kFrameFloats || draws->Length() < ids->Length() * kDrawFloats) return;
  for (int i = 0; i < 3; i++) gArgs.held[i].Reset(iso, a[i]);
  gArgs.ids = (const int32_t*)viewData(ids);
  gArgs.frame = (const float*)viewData(frame);
  gArgs.draws = (const float*)viewData(draws);
  gArgs.cap = (int)ids->Length();
}

// glTextureSource(texture, Float32Array RGBA, w, h) -> its number for glReplay's uploads
static void H_glTextureSource(const FunctionCallbackInfo<Value>& a) {
  CTX;
  GLuint tex = unwrap(a[0]);
  int w = I(2), h = I(3);
  if (!tex || !a[1]->IsFloat32Array() || w <= 0 || h <= 0) return;
  auto arr = a[1].As<v8::Float32Array>();
  if (arr->Length() < (size_t)w * h * 4) return;
  gSources.push_back({tex, w, h, (const float*)viewData(arr), v8::Global<Value>(a.GetIsolate(), a[1])});
  a.GetReturnValue().Set((int)gSources.size() - 1);
}

static bool usable(int id) { return id >= 0 && id < (int)gDraws.size() && gDraws[id] && !gDraws[id]->dead; }

// The buffers may have been given other data since the capture.
static bool inRange(WebGL* g, Draw& d) {
  if (d.checked == gBufferEpoch) return true;
  Attrib was[kMaxAttribs];
  GLuint eb = g->elementBuffer;
  GLenum err = g->error;
  for (int i = 0; i < kMaxAttribs; i++) {
    was[i] = g->attribs[i];
    g->attribs[i] = d.attribs[i];
  }
  g->elementBuffer = d.elementBuffer;
  bool ok = d.type ? checkDrawElements(g, d.count, d.type, d.offset, 1) : checkDrawArrays(g, d.first, d.count, 1);
  for (int i = 0; i < kMaxAttribs; i++) g->attribs[i] = was[i];
  g->elementBuffer = eb;
  g->error = err;
  if (ok) d.checked = gBufferEpoch;
  return ok;
}

static void setUniforms(ProgramValues* p, const Draw& d, const float* draw) {
  for (size_t i = 0; i < p->uniforms.size(); i++) {
    const Uniform& u = p->uniforms[i];
    const uint32_t* want = &d.values[u.off];
    int k = d.dynamic[i];
    if (k >= 0) want = (const uint32_t*)((kDynamic[k].frame ? gArgs.frame : draw) + kDynamic[k].at);
    size_t bytes = (size_t)u.comps * u.count * 4;
    if (memcmp(&p->now[u.off], want, bytes) == 0) continue;
    if (!p->replayed) {
      p->page = p->now;
      p->replayed = true;
    }
    memcpy(&p->now[u.off], want, bytes);
    uploadUniform(u, want);
  }
}

// glReplay(context, draws, uploads...) -> whether it was done. ids[0..draws): what to repeat, with the
// matrices at the same index; the further arguments are texture sources to upload first.
static void H_glReplay(const FunctionCallbackInfo<Value>& a) {
  CTX;
  WebGL* g = contextArg(a[0]);
  int n = I(1);
  a.GetReturnValue().Set(false);
  if (!g || n <= 0 || n > gArgs.cap || g->framebuffer) return;
  for (int i = 0; i < n; i++) {
    if (!usable(gArgs.ids[i])) return;
    Draw& d = *gDraws[gArgs.ids[i]];
    if (!d.clear && (!inRange(g, d) || !programValues(d.program))) return;
  }
  for (int i = 2; i < a.Length(); i++)
    if (I(i) < 0 || I(i) >= (int)gSources.size()) return;

  canvasMake(g->canvas);
  gGLOwner = GL_OWNER_NONE;  // the page's own state goes back at its next call
  applyFramebuffer(g);
  bool unit0 = false;
  GLuint bound[32][2];
  memset(bound, 0xff, sizeof bound);  // unknown
  if (a.Length() > 2) {
    glActiveTexture(GL_TEXTURE0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    unit0 = true;
    for (int i = 2; i < a.Length(); i++) {
      TextureSource& s = gSources[I(i)];
      glBindTexture(GL_TEXTURE_2D, s.tex);
      bound[0][0] = s.tex;
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, s.w, s.h, GL_RGBA, GL_FLOAT, s.data);
    }
  }
  const Fixed* cur = nullptr;
  GLuint program = 0, vao = 0;
  int unit = unit0 ? 0 : -1;
  for (int i = 0; i < n; i++) {
    Draw& d = *gDraws[gArgs.ids[i]];
    if (!cur || memcmp((const void*)cur, (const void*)&d.fx, sizeof(Fixed)) != 0) applyFixed(cur, d.fx);
    cur = &d.fx;
    if (d.clear) {
      const GLbitfield all = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
      bool whole = (d.mask & all) == all && !d.fx.caps[CAP_SCISSOR] && d.fx.colorMask[0] && d.fx.colorMask[1] &&
                   d.fx.colorMask[2] && d.fx.colorMask[3] && d.fx.depthMask && (d.fx.stWriteMask[0] & 0xff) == 0xff &&
                   (d.fx.stWriteMask[1] & 0xff) == 0xff;
      if (whole) {
        g->canvas->needClear = false;
      } else if (g->canvas->needClear) {
        restore(g);
        lazyClear(g);
        gGLOwner = GL_OWNER_NONE;
        applyFixed(nullptr, d.fx);
        program = vao = 0;
        memset(bound, 0xff, sizeof bound);
        unit = -1;
      }
      if ((d.mask & GL_DEPTH_BUFFER_BIT) && !d.fx.caps[CAP_SCISSOR] && d.fx.depthMask) g->canvas->dsInvalid = false;
      glClear(d.mask);
      continue;
    }
    if (g->canvas->needClear) {
      restore(g);
      lazyClear(g);
      gGLOwner = GL_OWNER_NONE;
      applyFixed(nullptr, d.fx);
      program = vao = 0;
      memset(bound, 0xff, sizeof bound);
      unit = -1;
    }
    checkDs(g, d.fx);
    if (d.program != program) glUseProgram(program = d.program);
    setUniforms(programValues(program), d, gArgs.draws + (size_t)i * kDrawFloats);
    for (const TexBinding& t : d.tex) {
      if (bound[t.unit][t.cube] == t.tex) continue;
      if (unit != t.unit) glActiveTexture(GL_TEXTURE0 + (unit = t.unit));
      glBindTexture(t.cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, t.tex);
      bound[t.unit][t.cube] = t.tex;
    }
    if (d.vao != vao) glBindVertexArray(vao = d.vao);
    if (d.type)
      glDrawElements(d.mode, d.count, d.type, (const void*)(intptr_t)d.offset);
    else
      glDrawArrays(d.mode, d.first, d.count);
  }
  glBindVertexArray(0);
  for (int i = 2; i < 32; i++)  // restore() puts back units 0 and 1 only
    for (int c = 0; c < 2; c++)
      if (bound[i][c] != 0xffffffff && bound[i][c] != (c ? g->texCube[i] : g->tex2d[i])) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(c ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, c ? g->texCube[i] : g->tex2d[i]);
      }
  drew(g);
  a.GetReturnValue().Set(true);
}

void installReplay(v8::Isolate* iso, Local<v8::Object> host) {
  setFn(iso, host, "glCapture", H_glCapture);
  setFn(iso, host, "glIsClear", H_glIsClear);
  setFn(iso, host, "glForget", H_glForget);
  setFn(iso, host, "glReplayArgs", H_glReplayArgs);
  setFn(iso, host, "glTextureSource", H_glTextureSource);
  setFn(iso, host, "glReplay", H_glReplay);
}

}  // namespace rt::webgl
