// SPDX-License-Identifier: GPL-3.0-or-later
// WebGL uniforms: single values, typed arrays or plain arrays, matrices.
#include "gl_state.h"

namespace rt::webgl {

#define LOC (unwrapLoc(a[0]))

static void uniform1f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform1f(LOC, F(1));
}

static void uniform2f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform2f(LOC, F(1), F(2));
}

static void uniform3f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform3f(LOC, F(1), F(2), F(3));
}

static void uniform4f(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform4f(LOC, F(1), F(2), F(3), F(4));
}

static void uniform1i(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform1i(LOC, I(1));
}

static void uniform2i(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform2i(LOC, I(1), I(2));
}

static void uniform3i(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform3i(LOC, I(1), I(2), I(3));
}

static void uniform4i(const FunctionCallbackInfo<Value>& a) {
  CTX;
  if (!G(a)) return;
  glUniform4i(LOC, I(1), I(2), I(3), I(4));
}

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

#define UNIF_FV(name, glfn, comps)                               \
  static void name(const FunctionCallbackInfo<Value>& a) {       \
    CTX;                                                         \
    auto g = G(a);                                               \
    if (!g) return;                                              \
    std::vector<float> t;                                        \
    const float* p;                                              \
    size_t n;                                                    \
    if (!floats(ctx, a[1], &t, &p, &n) || n == 0 || n % comps) { \
      setErr(g, GL_INVALID_VALUE);                               \
      return;                                                    \
    }                                                            \
    glfn(LOC, (GLsizei)(n / comps), p);                          \
  }
UNIF_FV(uniform1fv, glUniform1fv, 1)
UNIF_FV(uniform2fv, glUniform2fv, 2)
UNIF_FV(uniform3fv, glUniform3fv, 3)
UNIF_FV(uniform4fv, glUniform4fv, 4)
#define UNIF_IV(name, glfn, comps)                               \
  static void name(const FunctionCallbackInfo<Value>& a) {       \
    CTX;                                                         \
    auto g = G(a);                                               \
    if (!g) return;                                              \
    std::vector<int> t;                                          \
    if (!ints(ctx, a[1], &t) || t.empty() || t.size() % comps) { \
      setErr(g, GL_INVALID_VALUE);                               \
      return;                                                    \
    }                                                            \
    glfn(LOC, (GLsizei)(t.size() / comps), t.data());            \
  }
UNIF_IV(uniform1iv, glUniform1iv, 1)
UNIF_IV(uniform2iv, glUniform2iv, 2)
UNIF_IV(uniform3iv, glUniform3iv, 3)
UNIF_IV(uniform4iv, glUniform4iv, 4)
#define UNIF_MAT(name, glfn, comps)                              \
  static void name(const FunctionCallbackInfo<Value>& a) {       \
    CTX;                                                         \
    auto g = G(a);                                               \
    if (!g) return;                                              \
    std::vector<float> t;                                        \
    const float* p;                                              \
    size_t n;                                                    \
    if (!floats(ctx, a[2], &t, &p, &n) || n == 0 || n % comps) { \
      setErr(g, GL_INVALID_VALUE);                               \
      return;                                                    \
    }                                                            \
    if (B(1)) {                                                  \
      setErr(g, GL_INVALID_VALUE);                               \
      return;                                                    \
    } /* WebGL 1: transpose must be false */                     \
    glfn(LOC, (GLsizei)(n / comps), GL_FALSE, p);                \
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
