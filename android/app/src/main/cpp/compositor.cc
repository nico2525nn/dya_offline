// SPDX-License-Identifier: GPL-3.0-or-later
// The compositor thread: draws the canvases' presented buffers onto the window and swaps, with its
// own GL context in the JS context's share group. The JS thread only hands over finished frames
// (textures + a fence), so a slow swap or a busy GPU does not stop JavaScript; like a browser,
// a newer frame replaces one that has not been drawn yet.
#include <android/native_window.h>

#include <pthread.h>

#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "rt.h"

namespace rt {

static std::thread gThread;
// Inline mode: the JS thread draws and swaps itself (its own context is current on the window).
// Used where swapping is cheap (real GPUs): no second context, no copies or fences. The thread
// is for GPUs whose swap waits for the frame to be drawn (the emulator's host-side renderer).
static bool gInline = false;
static EGLSurface gPbA = EGL_NO_SURFACE;
static std::mutex gMu;
static std::condition_variable gCv;      // compositor waits for work
static std::condition_variable gDoneCv;  // JS thread waits for released buffers
static bool gQuit = false;
static bool gHavePending = false;
static CompFrame gPending;
static std::deque<CompDone> gDone;
// window changes (handled by the compositor thread, the caller waits)
static bool gWinCmd = false;
static ANativeWindow* gWinNew = nullptr;
static bool gWinDone = false;
static bool gHasWindow = false;
static EGLDisplay gDpy = EGL_NO_DISPLAY;
static EGLConfig gCfg = nullptr;
static EGLContext gCtx = EGL_NO_CONTEXT;
static EGLSurface gPb = EGL_NO_SURFACE, gWin = EGL_NO_SURFACE;
static int gW = 0, gH = 0;
static CompStats gStatsC;
static std::atomic<int> gTid{0};

int compTid() { return gTid.load(); }

// ---- drawing (compositor context)
static GLuint gProg = 0, gVao = 0, gVbo = 0;
static GLint uOpaqueC = -1;

static void setupGL() {
  gProg = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; layout(location=1) in vec2 aUV; out vec2 vUV;\n"
      "void main(){ vUV = aUV; gl_Position = vec4(aPos, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; in vec2 vUV; uniform sampler2D uTex; uniform float uOpaque; out vec4 "
      "o;\n"
      "void main(){ vec4 c = texture(uTex, vUV); if (uOpaque > 0.5) c.a = 1.0; o = c; }\n");
  uOpaqueC = glGetUniformLocation(gProg, "uOpaque");
  glGenVertexArrays(1, &gVao);
  glGenBuffers(1, &gVbo);
  glBindVertexArray(gVao);
  glBindBuffer(GL_ARRAY_BUFFER, gVbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
}

static void draw(const CompFrame& f) {
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, gW, gH);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_CULL_FACE);
  glClearColor(0, 0, 0, 1);  // the page background
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // premultiplied source-over
  glUseProgram(gProg);
  glBindVertexArray(gVao);
  glBindBuffer(GL_ARRAY_BUFFER, gVbo);
  glActiveTexture(GL_TEXTURE0);
  for (auto& l : f.layers) {
    // canvas textures are stored bottom row first; layer rect in window pixels, y down
    float x0 = l.x / gW * 2 - 1, x1 = (l.x + l.w) / gW * 2 - 1;
    float y0 = 1 - l.y / gH * 2, y1 = 1 - (l.y + l.h) / gH * 2;
    float v[16] = {x0, y0, 0, 1, x1, y0, 1, 1, x0, y1, 0, 0, x1, y1, 1, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glBindTexture(GL_TEXTURE_2D, l.tex);
    glUniform1f(uOpaqueC, l.opaque ? 1.0f : 0.0f);
    // an opaque layer's alpha is 1: source-over gives the source itself, so blending changes nothing
    bool noBlend = gDiag.opaqueNoBlend && l.opaque;
    if (noBlend) glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (noBlend) glEnable(GL_BLEND);
  }
}

// The canvas is stretched like the display would do it, and its picture is stored turned by the inverse of the
// transform it will be shown with.
void compDrawTurned(GLuint tex, GLuint fbo, int w, int h, int transform, const int (*areas)[4], int n) {
  if (!gProg) setupGL();
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  const GLenum old = GL_COLOR_ATTACHMENT0;
  if (n < 0) glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &old);
  glViewport(0, 0, w, h);
  for (GLenum cap : {GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, GL_BLEND}) glDisable(cap);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glUseProgram(gProg);
  glBindVertexArray(gVao);
  glBindBuffer(GL_ARRAY_BUFFER, gVbo);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex);
  glUniform1f(uOpaqueC, 0.0f);
  float v[16];
  for (int i = 0; i < 4; i++) {
    const float x = i & 1, y = i >> 1;  // of the buffer, from the first row in memory
    float u, t;                         // where that is in the picture, y down
    if (transform == ANATIVEWINDOW_TRANSFORM_ROTATE_90)
      u = 1 - y, t = x;
    else if (transform == ANATIVEWINDOW_TRANSFORM_ROTATE_270)
      u = y, t = 1 - x;
    else
      u = 1 - x, t = 1 - y;
    const float p[4] = {x * 2 - 1, y * 2 - 1, u, 1 - t};  // canvas textures are stored bottom row first
    memcpy(v + 4 * i, p, sizeof p);
  }
  glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
  if (n >= 0) {
    glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < n; i++) {
      const int* a = areas[i];
      glScissor(a[0], a[1], a[2] - a[0], a[3] - a[1]);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glDisable(GL_SCISSOR_TEST);
  } else
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBindVertexArray(0);
}

static double nowMs() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void run() {
  pthread_setname_np(pthread_self(), "dya-compositor");
  gTid = gettid();
  eglMakeCurrent(gDpy, gPb, gPb, gCtx);
  setupGL();
  std::unique_lock<std::mutex> lk(gMu);
  while (true) {
    gCv.wait(lk, [] { return gQuit || gWinCmd || gHavePending; });
    if (gQuit) break;
    if (gWinCmd) {
      ANativeWindow* win = gWinNew;
      lk.unlock();
      eglMakeCurrent(gDpy, gPb, gPb, gCtx);
      if (gWin != EGL_NO_SURFACE) {
        eglDestroySurface(gDpy, gWin);
        gWin = EGL_NO_SURFACE;
      }
      if (win) {
        gWin = eglCreateWindowSurface(gDpy, gCfg, win, nullptr);
        if (gWin == EGL_NO_SURFACE)
          LOGE("eglCreateWindowSurface 0x%x", eglGetError());
        else {
          eglMakeCurrent(gDpy, gWin, gWin, gCtx);
          eglQuerySurface(gDpy, gWin, EGL_WIDTH, &gW);
          eglQuerySurface(gDpy, gWin, EGL_HEIGHT, &gH);
          eglSwapInterval(gDpy, 0);  // frames are paced by Choreographer on the JS thread
        }
        ANativeWindow_release(win);
      }
      lk.lock();
      gHasWindow = gWin != EGL_NO_SURFACE;
      gWinCmd = false;
      gWinDone = true;
      gDoneCv.notify_all();
      continue;
    }
    CompFrame f = std::move(gPending);
    gHavePending = false;
    lk.unlock();
    double t0 = nowMs();
    glWaitSync(f.fence, 0, GL_TIMEOUT_IGNORED);
    glDeleteSync(f.fence);
    if (gWin != EGL_NO_SURFACE) {
      draw(f);
      eglSwapBuffers(gDpy, gWin);
    }
    GLsync done = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    double t1 = nowMs();
    lk.lock();
    gStatsC.frames++;
    gStatsC.ms += t1 - t0;
    gDone.push_back({std::move(f.refs), done});
    gDoneCv.notify_all();
  }
  lk.unlock();
  eglMakeCurrent(gDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

bool compInline() { return gInline; }

bool compStart(EGLDisplay dpy, EGLConfig cfg, EGLContext share, EGLSurface sharePbuffer, bool inlineMode) {
  gDpy = dpy;
  gCfg = cfg;
  gInline = inlineMode;
  gStatsC = {};
  if (inlineMode) {
    gCtx = share;
    gPbA = sharePbuffer;
    gHasWindow = false;
    return true;
  }
  const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  gCtx = eglCreateContext(dpy, cfg, share, ctxAttrs);
  if (gCtx == EGL_NO_CONTEXT) {
    LOGE("compositor context 0x%x", eglGetError());
    return false;
  }
  const EGLint pb[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
  gPb = eglCreatePbufferSurface(dpy, cfg, pb);
  gQuit = false;
  gHavePending = false;
  gDone.clear();
  gStatsC = {};
  gThread = std::thread(run);
  return true;
}

void compStop() {
  if (gInline) {
    eglMakeCurrent(gDpy, gPbA, gPbA, gCtx);
    if (gWin != EGL_NO_SURFACE) eglDestroySurface(gDpy, gWin);
    gWin = EGL_NO_SURFACE;
    gHasWindow = false;
    gProg = gVao = gVbo = 0;
    gCtx = EGL_NO_CONTEXT;
    return;
  }
  if (!gThread.joinable()) return;
  {
    std::lock_guard<std::mutex> lk(gMu);
    gQuit = true;
  }
  gCv.notify_all();
  gThread.join();
  if (gWin != EGL_NO_SURFACE) eglDestroySurface(gDpy, gWin);
  if (gPb != EGL_NO_SURFACE) eglDestroySurface(gDpy, gPb);
  eglDestroyContext(gDpy, gCtx);
  gWin = gPb = EGL_NO_SURFACE;
  gCtx = EGL_NO_CONTEXT;
  gHasWindow = false;
  if (gHavePending) {
    gHavePending = false;
    gPending = CompFrame();
  }
  gDone.clear();
}

// Attaches (or with nullptr detaches) the window; waits up to a second for the compositor.
void compSetWindow(ANativeWindow* win) {
  if (gInline) {
    eglMakeCurrent(gDpy, gPbA, gPbA, gCtx);
    glq::finish(false);  // (GL thread) the old window is no longer current there
    if (gWin != EGL_NO_SURFACE) {
      eglDestroySurface(gDpy, gWin);
      gWin = EGL_NO_SURFACE;
    }
    if (win) {
      gWin = eglCreateWindowSurface(gDpy, gCfg, win, nullptr);
      if (gWin == EGL_NO_SURFACE)
        LOGE("eglCreateWindowSurface 0x%x", eglGetError());
      else {
        eglMakeCurrent(gDpy, gWin, gWin, gCtx);
        eglQuerySurface(gDpy, gWin, EGL_WIDTH, &gW);
        eglQuerySurface(gDpy, gWin, EGL_HEIGHT, &gH);
        eglSwapInterval(gDpy, 0);  // frames are paced by Choreographer
      }
    }
    std::lock_guard<std::mutex> lk(gMu);
    gHasWindow = gWin != EGL_NO_SURFACE;
    return;
  }
  if (win) ANativeWindow_acquire(win);
  std::unique_lock<std::mutex> lk(gMu);
  gWinNew = win;
  gWinCmd = true;
  gWinDone = false;
  gCv.notify_all();
  gDoneCv.wait_for(lk, std::chrono::seconds(1), [] { return gWinDone; });
}

bool compHasWindow() {
  std::lock_guard<std::mutex> lk(gMu);
  return gHasWindow;
}

void compWindowSize(int* w, int* h) {
  std::lock_guard<std::mutex> lk(gMu);
  *w = gHasWindow ? gW : 0;
  *h = gHasWindow ? gH : 0;
}

// Inline mode: draw the layers and swap on the calling (JS) thread.
void compDrawInline(const CompFrame& f) {
  if (gWin == EGL_NO_SURFACE) return;
  double t0 = nowMs();
  if (!gProg) setupGL();
  double tq = nowMs();
  diagQueryBegin(2);
  draw(f);
  glBindVertexArray(0);
  diagQueryEnd();
  if (gDiag.finish) {
    glFinish();
    gDiagStats.compFinishMs += nowMs() - tq;
  }
  double ts = nowMs();
  flogSwap(gDpy, gWin, flogSubmit());
  eglSwapBuffers(gDpy, gWin);
  gDiagStats.swapMs += nowMs() - ts;
  std::lock_guard<std::mutex> lk(gMu);
  gStatsC.frames++;
  gStatsC.ms += nowMs() - t0;
}

// Hands a frame over; a frame still waiting is dropped (its buffers come back without a fence).
void compSubmit(CompFrame&& f) {
  std::lock_guard<std::mutex> lk(gMu);
  if (gHavePending) {
    glDeleteSync(gPending.fence);  // called on the JS thread, in the same share group
    gDone.push_back({std::move(gPending.refs), nullptr});
  }
  gPending = std::move(f);
  gHavePending = true;
  gCv.notify_all();
}

// Buffers the compositor is done with (JS thread). If wait, blocks until at least one arrives.
std::vector<CompDone> compTakeDone(bool wait) {
  std::unique_lock<std::mutex> lk(gMu);
  if (wait && gDone.empty()) gDoneCv.wait_for(lk, std::chrono::milliseconds(200), [] { return !gDone.empty(); });
  std::vector<CompDone> out(std::make_move_iterator(gDone.begin()), std::make_move_iterator(gDone.end()));
  gDone.clear();
  return out;
}

void compPushDone(CompDone&& d) {
  std::lock_guard<std::mutex> lk(gMu);
  gDone.push_back(std::move(d));
  gDoneCv.notify_all();
}

// An empty frame: the page background only (the canvases are SurfaceControl layers above it).
void compClearWindow() {
  if (!compHasWindow()) return;
  if (gInline) {
    compDrawInline(CompFrame());
    return;
  }
  CompFrame f;
  f.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  glFlush();
  compSubmit(std::move(f));
}

CompStats compStats(bool reset) {
  std::lock_guard<std::mutex> lk(gMu);
  CompStats s = gStatsC;
  if (reset) gStatsC = {};
  return s;
}

}  // namespace rt
