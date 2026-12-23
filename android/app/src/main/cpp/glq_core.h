// SPDX-License-Identifier: GPL-3.0-or-later
// The GL thread's command buffer (gDiag.glThread): the JS thread records GL calls as closures into
// fixed-size chunks; the GL thread, which then owns the EGL context, runs them in order (like a
// browser's GPU process). Data passed by pointer is copied when it is recorded. Calls that return
// something flush the buffer and wait for the GL thread (glq::call: counted as syncs).
#pragma once
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <pthread.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>

namespace glq {

extern bool gOn;       // GL runs on the GL thread
extern pthread_t gJs;  // the thread that records (the JS thread)

// Calls run directly when the GL thread is off, and on any thread but the JS thread (the GL
// thread itself, the emulator's compositor thread).
inline bool direct() { return !gOn || !pthread_equal(pthread_self(), gJs); }

// Copied data: in the current chunk (small) or on the heap, owned by the command.
struct Blob {
  const void* p = nullptr;
  std::unique_ptr<uint8_t[]> heap;
};

Blob copy(const void* src, size_t n);

typedef void (*ExecFn)(void*);
void* reserve(size_t size, size_t align, ExecFn fn);

template <class F>
void push(F&& f) {
  using T = std::decay_t<F>;
  void* p = reserve(sizeof(T), alignof(T), [](void* o) {
    T* t = (T*)o;
    (*t)();
    t->~T();
  });
  new (p) T(std::forward<F>(f));
}

void finish(bool sync = true);  // runs everything recorded so far and waits for it

template <class F>
auto call(F&& f) -> decltype(f()) {
  using R = decltype(f());
  if constexpr (std::is_void_v<R>) {
    push([&] { f(); });
    finish();
  } else {
    R r{};
    push([&] { r = f(); });
    finish();
    return r;
  }
}

void unpackSet(GLenum pname, GLint v);
extern bool gCheck;  // check glGetError after every recorded call (gDiag.glCheck)
void chkSlow(const char* fn);

inline void chk(const char* fn) {
  if (gCheck) chkSlow(fn);
}

GLenum takeErr();
size_t unpackBytes(GLsizei w, GLsizei h, GLenum format, GLenum type);
void genNames(int kind, GLsizei n, GLuint* out);  // from a pool filled by the GL thread

void flush();                                // hands the recorded commands over (end of a task)
void frameEnd();                             // end of a frame: at most one frame waits on the GL thread
bool start(EGLDisplay dpy, EGLContext ctx);  // the GL thread takes over the current context
void stop();                                 // the JS thread takes it back
int tid();

struct Stats {
  double cmds = 0, syncs = 0, chunks = 0, bytes = 0, execMs = 0, waitMs = 0, frameWaits = 0;
};

Stats stats(bool reset);

}  // namespace glq

// Runs a statement on the GL thread (scalars captured by value), or here when direct.
// The same, waiting for it (the statement writes results through pointers).
#define GLQ_SYNC(...)                  \
  do {                                 \
    if (glq::direct()) {               \
      __VA_ARGS__;                     \
    } else                             \
      glq::call([&] { __VA_ARGS__; }); \
  } while (0)
#define GLQ(...)                       \
  do {                                 \
    if (glq::direct()) {               \
      __VA_ARGS__;                     \
    } else                             \
      glq::push([=] { __VA_ARGS__; }); \
  } while (0)

inline EGLBoolean glq_eglMakeCurrent(EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c) {
  if (glq::direct()) return eglMakeCurrent(d, dr, rd, c);
  glq::push([=] { eglMakeCurrent(d, dr, rd, c); });
  return EGL_TRUE;
}

inline EGLBoolean glq_eglSwapBuffers(EGLDisplay d, EGLSurface s) {
  if (glq::direct()) return eglSwapBuffers(d, s);
  glq::push([=] { eglSwapBuffers(d, s); });
  return EGL_TRUE;
}

inline EGLBoolean glq_eglSwapInterval(EGLDisplay d, EGLint i) {
  if (glq::direct()) return eglSwapInterval(d, i);
  glq::push([=] { eglSwapInterval(d, i); });
  return EGL_TRUE;
}

inline EGLContext glq_eglGetCurrentContext() {
  if (glq::direct()) return eglGetCurrentContext();
  return glq::call([] { return eglGetCurrentContext(); });
}
#ifndef GLQ_NO_MACROS
#define eglMakeCurrent glq_eglMakeCurrent
#define eglSwapBuffers glq_eglSwapBuffers
#define eglSwapInterval glq_eglSwapInterval
#define eglGetCurrentContext glq_eglGetCurrentContext
#endif
