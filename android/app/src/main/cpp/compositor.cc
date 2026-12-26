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
#include <utility>

#include "runtime.h"
#include "measure.h"

namespace rt {

// Inline mode: the JS thread draws and swaps itself (its own context is current on the window).
// Used where swapping is cheap (real GPUs): no second context, no copies or fences. The thread
// is for GPUs whose swap waits for the frame to be drawn (the emulator's host-side renderer).
static bool gInline = false;
static std::thread gThread;
static std::atomic<int> gTid{0};

int compTid() { return gTid.load(); }

// What draws. Only the thread that does it touches this: the compositor's, or in inline mode the JS thread.
static struct {
  EGLDisplay dpy = EGL_NO_DISPLAY;
  EGLConfig cfg = nullptr;
  EGLContext ctx = EGL_NO_CONTEXT;
  EGLSurface idle = EGL_NO_SURFACE;  // current while there is no window
  EGLSurface win = EGL_NO_SURFACE;
  int w = 0, h = 0;  // of win
} gDraw;

// Draws a texture into a rectangle. One for each context: vertex arrays are not shared.
struct Painter {
  GLuint prog = 0, vao = 0, vbo = 0;
  GLint uOpaque = -1;

  void use();  // makes it first if need be
};

static Painter gOnWindow;  // like gDraw
static Painter gOnCanvas;  // compDrawTurned: always the JS thread's context

// What the threads tell each other, all of it under mu.
static struct {
  std::mutex mu;
  std::condition_variable work;  // the compositor waits for some
  std::condition_variable done;  // the JS thread waits for buffers, or for the window to be taken
  bool quit = false;
  bool hasFrame = false;
  CompFrame frame;
  std::deque<CompDone> back;        // buffers nobody shows any more
  ANativeWindow* window = nullptr;  // to be taken (nullptr: none any more), if `asked` is ahead of `taken`
  int asked = 0, taken = 0;         // how many times a window was set; the caller waits
  bool hasWindow = false;
  CompStats stats;
} gShared;

// ---- drawing (compositor context)
void Painter::use() {
  if (prog) {
    glUseProgram(prog);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    return;
  }
  prog = compileProgram(
      "#version 300 es\nlayout(location=0) in vec2 aPos; layout(location=1) in vec2 aUV; out vec2 vUV;\n"
      "void main(){ vUV = aUV; gl_Position = vec4(aPos, 0.0, 1.0); }\n",
      "#version 300 es\nprecision highp float; in vec2 vUV; uniform sampler2D uTex; uniform float uOpaque; out vec4 "
      "o;\n"
      "void main(){ vec4 c = texture(uTex, vUV); if (uOpaque > 0.5) c.a = 1.0; o = c; }\n");
  uOpaque = glGetUniformLocation(prog, "uOpaque");
  glUseProgram(prog);
  glGenVertexArrays(1, &vao);
  glGenBuffers(1, &vbo);
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
}

static void draw(const CompFrame& f) {
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, gDraw.w, gDraw.h);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_CULL_FACE);
  glClearColor(0, 0, 0, 1);  // the page background
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // premultiplied source-over
  gOnWindow.use();
  glActiveTexture(GL_TEXTURE0);
  for (auto& l : f.layers) {
    // canvas textures are stored bottom row first; layer rect in window pixels, y down
    float x0 = l.x / gDraw.w * 2 - 1, x1 = (l.x + l.w) / gDraw.w * 2 - 1;
    float y0 = 1 - l.y / gDraw.h * 2, y1 = 1 - (l.y + l.h) / gDraw.h * 2;
    float v[16] = {x0, y0, 0, 1, x1, y0, 1, 1, x0, y1, 0, 0, x1, y1, 1, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glBindTexture(GL_TEXTURE_2D, l.tex);
    glUniform1f(gOnWindow.uOpaque, l.opaque ? 1.0f : 0.0f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }
}

// The canvas is stretched like the display would do it, and its picture is stored turned by the inverse of the
// transform it will be shown with.
void compDrawTurned(GLuint tex, GLuint fbo, int w, int h, int transform, const int (*areas)[4], int n) {
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  const GLenum old = GL_COLOR_ATTACHMENT0;
  if (n < 0) glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &old);
  glViewport(0, 0, w, h);
  for (GLenum cap : {GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, GL_BLEND}) glDisable(cap);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  gOnCanvas.use();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex);
  glUniform1f(gOnCanvas.uOpaque, 0.0f);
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

// The window is drawn into from now on (nullptr: none).
static void takeWindow(ANativeWindow* win) {
  auto& d = gDraw;
  eglMakeCurrent(d.dpy, d.idle, d.idle, d.ctx);
  if (d.win != EGL_NO_SURFACE) eglDestroySurface(d.dpy, d.win);
  d.win = win ? eglCreateWindowSurface(d.dpy, d.cfg, win, nullptr) : EGL_NO_SURFACE;
  if (d.win == EGL_NO_SURFACE) {
    if (win) LOGE("eglCreateWindowSurface 0x%x", eglGetError());
    return;
  }
  eglMakeCurrent(d.dpy, d.win, d.win, d.ctx);
  eglQuerySurface(d.dpy, d.win, EGL_WIDTH, &d.w);
  eglQuerySurface(d.dpy, d.win, EGL_HEIGHT, &d.h);
  eglSwapInterval(d.dpy, 0);  // frames are paced by Choreographer on the JS thread
}

static void run() {
  pthread_setname_np(pthread_self(), "dya-compositor");
  gTid = gettid();
  eglMakeCurrent(gDraw.dpy, gDraw.idle, gDraw.idle, gDraw.ctx);
  std::unique_lock<std::mutex> lk(gShared.mu);
  while (true) {
    gShared.work.wait(lk, [] { return gShared.quit || gShared.asked != gShared.taken || gShared.hasFrame; });
    if (gShared.quit) break;
    if (gShared.asked != gShared.taken) {
      ANativeWindow* win = std::exchange(gShared.window, nullptr);
      const int which = gShared.asked;  // the caller may give up waiting and set another one meanwhile
      lk.unlock();
      takeWindow(win);
      if (win) ANativeWindow_release(win);
      lk.lock();
      gShared.hasWindow = gDraw.win != EGL_NO_SURFACE;
      gShared.taken = which;
      gShared.done.notify_all();
      continue;
    }
    CompFrame f = std::move(gShared.frame);
    gShared.hasFrame = false;
    lk.unlock();
    double t0 = monoMs();
    glWaitSync(f.fence, 0, GL_TIMEOUT_IGNORED);
    glDeleteSync(f.fence);
    if (gDraw.win != EGL_NO_SURFACE) {
      draw(f);
      eglSwapBuffers(gDraw.dpy, gDraw.win);
    }
    GLsync done = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    double t1 = monoMs();
    lk.lock();
    gShared.stats.frames++;
    gShared.stats.ms += t1 - t0;
    gShared.back.push_back({std::move(f.refs), done});
    gShared.done.notify_all();
  }
  lk.unlock();
  eglMakeCurrent(gDraw.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

bool compInline() { return gInline; }

bool compStart(EGLDisplay dpy, EGLConfig cfg, EGLContext share, EGLSurface sharePbuffer, bool inlineMode) {
  gOnWindow = gOnCanvas = {};  // what they had went with the last contexts
  gDraw.dpy = dpy;
  gDraw.cfg = cfg;
  gInline = inlineMode;
  gShared.stats = {};
  if (inlineMode) {
    gDraw.ctx = share;
    gDraw.idle = sharePbuffer;
    gShared.hasWindow = false;
    return true;
  }
  const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  gDraw.ctx = eglCreateContext(dpy, cfg, share, ctxAttrs);
  if (gDraw.ctx == EGL_NO_CONTEXT) {
    LOGE("compositor context 0x%x", eglGetError());
    return false;
  }
  const EGLint pb[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
  gDraw.idle = eglCreatePbufferSurface(dpy, cfg, pb);
  gShared.quit = false;
  gShared.hasFrame = false;
  gShared.back.clear();
  gShared.stats = {};
  gThread = std::thread(run);
  return true;
}

void compStop() {
  if (gInline) {
    eglMakeCurrent(gDraw.dpy, gDraw.idle, gDraw.idle, gDraw.ctx);
    if (gDraw.win != EGL_NO_SURFACE) eglDestroySurface(gDraw.dpy, gDraw.win);
    gDraw.win = EGL_NO_SURFACE;
    gShared.hasWindow = false;
    gDraw.ctx = EGL_NO_CONTEXT;
    return;
  }
  if (!gThread.joinable()) return;
  {
    std::lock_guard<std::mutex> lk(gShared.mu);
    gShared.quit = true;
  }
  gShared.work.notify_all();
  gThread.join();
  if (gDraw.win != EGL_NO_SURFACE) eglDestroySurface(gDraw.dpy, gDraw.win);
  if (gDraw.idle != EGL_NO_SURFACE) eglDestroySurface(gDraw.dpy, gDraw.idle);
  eglDestroyContext(gDraw.dpy, gDraw.ctx);
  gDraw.win = gDraw.idle = EGL_NO_SURFACE;
  gDraw.ctx = EGL_NO_CONTEXT;
  if (gShared.window) ANativeWindow_release(gShared.window);
  gShared.window = nullptr;
  gShared.taken = gShared.asked;
  gShared.hasWindow = false;
  if (gShared.hasFrame) {
    gShared.hasFrame = false;
    gShared.frame = CompFrame();
  }
  gShared.back.clear();
}

// Attaches (or with nullptr detaches) the window; waits up to a second for the compositor.
void compSetWindow(ANativeWindow* win) {
  if (gInline) {
    takeWindow(win);
    std::lock_guard<std::mutex> lk(gShared.mu);
    gShared.hasWindow = gDraw.win != EGL_NO_SURFACE;
    return;
  }
  if (win) ANativeWindow_acquire(win);
  std::unique_lock<std::mutex> lk(gShared.mu);
  if (gShared.window) ANativeWindow_release(gShared.window);  // nobody came to take it
  gShared.window = win;
  const int which = ++gShared.asked;
  gShared.work.notify_all();
  gShared.done.wait_for(lk, std::chrono::seconds(1), [which] { return gShared.taken >= which; });
}

bool compHasWindow() {
  std::lock_guard<std::mutex> lk(gShared.mu);
  return gShared.hasWindow;
}

// Inline mode: draw the layers and swap on the calling (JS) thread.
void compDrawInline(const CompFrame& f) {
  if (gDraw.win == EGL_NO_SURFACE) return;
  double t0 = monoMs();
  diagQueryBegin(2);
  draw(f);
  glBindVertexArray(0);
  diagQueryEnd();
  double ts = monoMs();
  flogSwap(gDraw.dpy, gDraw.win, flogSubmit());
  eglSwapBuffers(gDraw.dpy, gDraw.win);
  gDiagStats.swapMs += monoMs() - ts;
  std::lock_guard<std::mutex> lk(gShared.mu);
  gShared.stats.frames++;
  gShared.stats.ms += monoMs() - t0;
}

// Hands a frame over; a frame still waiting is dropped (its buffers come back without a fence).
void compSubmit(CompFrame&& f) {
  std::lock_guard<std::mutex> lk(gShared.mu);
  if (gShared.hasFrame) {
    glDeleteSync(gShared.frame.fence);  // called on the JS thread, in the same share group
    gShared.back.push_back({std::move(gShared.frame.refs), nullptr});
  }
  gShared.frame = std::move(f);
  gShared.hasFrame = true;
  gShared.work.notify_all();
}

// Buffers the compositor is done with (JS thread). If wait, blocks until at least one arrives.
std::vector<CompDone> compTakeDone(bool wait) {
  std::unique_lock<std::mutex> lk(gShared.mu);
  if (wait && gShared.back.empty())
    gShared.done.wait_for(lk, std::chrono::milliseconds(200), [] { return !gShared.back.empty(); });
  std::vector<CompDone> out(std::make_move_iterator(gShared.back.begin()), std::make_move_iterator(gShared.back.end()));
  gShared.back.clear();
  return out;
}

void compPushDone(CompDone&& d) {
  std::lock_guard<std::mutex> lk(gShared.mu);
  gShared.back.push_back(std::move(d));
  gShared.done.notify_all();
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
  std::lock_guard<std::mutex> lk(gShared.mu);
  CompStats s = gShared.stats;
  if (reset) gShared.stats = {};
  return s;
}

}  // namespace rt
