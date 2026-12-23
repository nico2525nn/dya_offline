// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL uniforms: single values, typed arrays or plain arrays, matrices.
#include "gl_state.h"

namespace rt::webgl {

// Uniform values belong to programs, not to contexts.
static std::map<GLuint, std::unique_ptr<ProgramValues>> gPrograms;
static GLuint gLastProgram = 0;  // one-entry cache of programValues
static ProgramValues* gLastValues = nullptr;

static bool layout(GLenum type, int* comps, bool* isFloat) {
  switch (type) {
    case GL_FLOAT: *comps = 1; break;
    case GL_FLOAT_VEC2: *comps = 2; break;
    case GL_FLOAT_VEC3: *comps = 3; break;
    case GL_FLOAT_VEC4:
    case GL_FLOAT_MAT2: *comps = 4; break;
    case GL_FLOAT_MAT3: *comps = 9; break;
    case GL_FLOAT_MAT4: *comps = 16; break;
    case GL_INT:
    case GL_BOOL:
    case GL_SAMPLER_2D:
    case GL_SAMPLER_CUBE:
      *comps = 1;
      *isFloat = false;
      return true;
    case GL_INT_VEC2:
    case GL_BOOL_VEC2:
      *comps = 2;
      *isFloat = false;
      return true;
    case GL_INT_VEC3:
    case GL_BOOL_VEC3:
      *comps = 3;
      *isFloat = false;
      return true;
    case GL_INT_VEC4:
    case GL_BOOL_VEC4:
      *comps = 4;
      *isFloat = false;
      return true;
    default: return false;  // not in WebGL 1's shading language
  }
  *isFloat = true;
  return true;
}

static std::unique_ptr<ProgramValues> readProgram(GLuint program) {
  GLint ok = 0, n = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (!ok) return nullptr;
  auto p = std::make_unique<ProgramValues>();
  glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &n);
  for (GLint i = 0; i < n; i++) {
    char name[256];
    GLsizei len = 0;
    GLint size = 0;
    GLenum type = 0;
    glGetActiveUniform(program, i, sizeof name, &len, &size, &type, name);
    Uniform u;
    bool isFloat = true;
    if (!layout(type, &u.comps, &isFloat)) continue;
    u.name = name;
    if (u.name.size() > 3 && u.name.compare(u.name.size() - 3, 3, "[0]") == 0) u.name.resize(u.name.size() - 3);
    u.type = type;
    u.loc = glGetUniformLocation(program, name);
    if (u.loc < 0) continue;  // built-in
    u.count = size;
    u.kind = isFloat ? Uniform::FLOAT : Uniform::INT;
    u.off = (int)p->now.size();
    p->now.resize(p->now.size() + (size_t)u.comps * size, 0);  // uniforms start as zeros
    for (int e = 0; e < size; e++) {
      GLint loc = e ? glGetUniformLocation(program, (u.name + "[" + std::to_string(e) + "]").c_str()) : u.loc;
      u.elemLoc.push_back(loc);
      if (loc < 0) continue;
      if ((size_t)loc >= p->byLoc.size()) p->byLoc.resize(loc + 1, {-1, 0});
      p->byLoc[loc] = {(int)p->uniforms.size(), e};
    }
    p->uniforms.push_back(std::move(u));
  }
  return p;
}

ProgramValues* programValues(GLuint program) {
  if (!program) return nullptr;
  if (program == gLastProgram) return gLastValues;
  auto& p = gPrograms[program];
  if (!p) {
    p = readProgram(program);
    if (!p) return nullptr;
  }
  gLastProgram = program;
  return gLastValues = p.get();
}

void programForget(GLuint program) {
  gPrograms.erase(program);
  gLastProgram = 0;
}

void uniformReset() {
  gPrograms.clear();
  gLastProgram = 0;
}

void uploadUniform(const Uniform& u, const uint32_t* v) {
  const GLfloat* f = (const GLfloat*)v;
  const GLint* i = (const GLint*)v;
  switch (u.type) {
    case GL_FLOAT: glUniform1fv(u.loc, u.count, f); break;
    case GL_FLOAT_VEC2: glUniform2fv(u.loc, u.count, f); break;
    case GL_FLOAT_VEC3: glUniform3fv(u.loc, u.count, f); break;
    case GL_FLOAT_VEC4: glUniform4fv(u.loc, u.count, f); break;
    case GL_FLOAT_MAT2: glUniformMatrix2fv(u.loc, u.count, GL_FALSE, f); break;
    case GL_FLOAT_MAT3: glUniformMatrix3fv(u.loc, u.count, GL_FALSE, f); break;
    case GL_FLOAT_MAT4: glUniformMatrix4fv(u.loc, u.count, GL_FALSE, f); break;
    default:
      if (u.comps == 1)
        glUniform1iv(u.loc, u.count, i);
      else if (u.comps == 2)
        glUniform2iv(u.loc, u.count, i);
      else if (u.comps == 3)
        glUniform3iv(u.loc, u.count, i);
      else
        glUniform4iv(u.loc, u.count, i);
  }
}

void pageUniforms(ProgramValues* p) {
  if (!p || !p->replayed) return;
  p->replayed = false;
  for (const Uniform& u : p->uniforms) {
    size_t bytes = (size_t)u.comps * u.count * 4;
    if (memcmp(&p->now[u.off], &p->page[u.off], bytes) == 0) continue;
    memcpy(&p->now[u.off], &p->page[u.off], bytes);
    uploadUniform(u, &p->now[u.off]);
  }
}

// Whether a call has to go to GL. What it sets is written down; false if all of it is there already.
// Calls GL would refuse (another type or size than the uniform's) go to GL for its error.
template <class T>
static bool changes(WebGL* g, GLint loc, int comps, int count, const T* v, bool matrix) {
  if (loc < 0) return false;  // no such uniform: ignored without an error
  ProgramValues* p = programValues(g->program);
  pageUniforms(p);
  if (!p || (size_t)loc >= p->byLoc.size() || p->byLoc[loc].first < 0) return true;
  const Uniform& u = p->uniforms[p->byLoc[loc].first];
  int e = p->byLoc[loc].second;
  bool isBool = u.type == GL_BOOL || u.type == GL_BOOL_VEC2 || u.type == GL_BOOL_VEC3 || u.type == GL_BOOL_VEC4;
  bool isMat = u.type == GL_FLOAT_MAT2 || u.type == GL_FLOAT_MAT3 || u.type == GL_FLOAT_MAT4;
  bool fits = u.comps == comps && matrix == isMat &&
              (isBool || (u.kind == Uniform::FLOAT) == std::is_same<T, float>::value) && (count == 1 || u.count > 1);
  if (!fits) return true;
  int n = comps * (count < u.count - e ? count : u.count - e);  // GL ignores what goes past the end
  uint32_t* now = &p->now[u.off + e * comps];
  bool diff = false;
  for (int i = 0; i < n; i++) {
    uint32_t w;
    if (isBool)
      w = v[i] != 0;
    else
      memcpy(&w, &v[i], 4);
    diff |= now[i] != w;
    now[i] = w;
  }
  return diff;
}

#define LOC (unwrapLoc(a[0]))
#define UNIF(name, T, glfn, comps, ...)                       \
  static void name(const FunctionCallbackInfo<Value>& a) {    \
    CTX;                                                      \
    auto g = G(a);                                            \
    if (!g) return;                                           \
    T v[] = {__VA_ARGS__};                                    \
    if (changes(g, LOC, comps, 1, v, false)) glfn(LOC, 1, v); \
  }
UNIF(uniform1f, GLfloat, glUniform1fv, 1, F(1))
UNIF(uniform2f, GLfloat, glUniform2fv, 2, F(1), F(2))
UNIF(uniform3f, GLfloat, glUniform3fv, 3, F(1), F(2), F(3))
UNIF(uniform4f, GLfloat, glUniform4fv, 4, F(1), F(2), F(3), F(4))
UNIF(uniform1i, GLint, glUniform1iv, 1, I(1))
UNIF(uniform2i, GLint, glUniform2iv, 2, I(1), I(2))
UNIF(uniform3i, GLint, glUniform3iv, 3, I(1), I(2), I(3))
UNIF(uniform4i, GLint, glUniform4iv, 4, I(1), I(2), I(3), I(4))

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

#define UNIF_FV(name, glfn, comps)                                                              \
  static void name(const FunctionCallbackInfo<Value>& a) {                                      \
    CTX;                                                                                        \
    auto g = G(a);                                                                              \
    if (!g) return;                                                                             \
    std::vector<float> t;                                                                       \
    const float* p;                                                                             \
    size_t n;                                                                                   \
    if (!floats(ctx, a[1], &t, &p, &n) || n == 0 || n % comps) {                                \
      setErr(g, GL_INVALID_VALUE);                                                              \
      return;                                                                                   \
    }                                                                                           \
    if (changes(g, LOC, comps, (int)(n / comps), p, false)) glfn(LOC, (GLsizei)(n / comps), p); \
  }
UNIF_FV(uniform1fv, glUniform1fv, 1)
UNIF_FV(uniform2fv, glUniform2fv, 2)
UNIF_FV(uniform3fv, glUniform3fv, 3)
UNIF_FV(uniform4fv, glUniform4fv, 4)
#define UNIF_IV(name, glfn, comps)                                        \
  static void name(const FunctionCallbackInfo<Value>& a) {                \
    CTX;                                                                  \
    auto g = G(a);                                                        \
    if (!g) return;                                                       \
    std::vector<int> t;                                                   \
    if (!ints(ctx, a[1], &t) || t.empty() || t.size() % comps) {          \
      setErr(g, GL_INVALID_VALUE);                                        \
      return;                                                             \
    }                                                                     \
    if (changes(g, LOC, comps, (int)(t.size() / comps), t.data(), false)) \
      glfn(LOC, (GLsizei)(t.size() / comps), t.data());                   \
  }
UNIF_IV(uniform1iv, glUniform1iv, 1)
UNIF_IV(uniform2iv, glUniform2iv, 2)
UNIF_IV(uniform3iv, glUniform3iv, 3)
UNIF_IV(uniform4iv, glUniform4iv, 4)
#define UNIF_MAT(name, glfn, comps)                                                                      \
  static void name(const FunctionCallbackInfo<Value>& a) {                                               \
    CTX;                                                                                                 \
    auto g = G(a);                                                                                       \
    if (!g) return;                                                                                      \
    std::vector<float> t;                                                                                \
    const float* p;                                                                                      \
    size_t n;                                                                                            \
    if (!floats(ctx, a[2], &t, &p, &n) || n == 0 || n % comps) {                                         \
      setErr(g, GL_INVALID_VALUE);                                                                       \
      return;                                                                                            \
    }                                                                                                    \
    if (B(1)) {                                                                                          \
      setErr(g, GL_INVALID_VALUE);                                                                       \
      return;                                                                                            \
    } /* WebGL 1: transpose must be false */                                                             \
    if (changes(g, LOC, comps, (int)(n / comps), p, true)) glfn(LOC, (GLsizei)(n / comps), GL_FALSE, p); \
  }
UNIF_MAT(uniformMatrix2fv, glUniformMatrix2fv, 4)
UNIF_MAT(uniformMatrix3fv, glUniformMatrix3fv, 9)
UNIF_MAT(uniformMatrix4fv, glUniformMatrix4fv, 16)

FnList uniformFns() {
  return {
#define X(n) {#n, n},
      X(uniform1f) X(uniform1fv) X(uniform1i) X(uniform1iv) X(uniform2f) X(uniform2fv) X(uniform2i) X(uniform2iv)
          X(uniform3f) X(uniform3fv) X(uniform3i) X(uniform3iv) X(uniform4f) X(uniform4fv) X(uniform4i) X(uniform4iv)
              X(uniformMatrix2fv) X(uniformMatrix3fv) X(uniformMatrix4fv)
#undef X
  };
}

}  // namespace rt::webgl
