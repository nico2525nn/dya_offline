// SPDX-License-Identifier: GPL-3.0-or-later
// EGL context, canvas framebuffers, and the textured-quad drawing shared by Canvas2D and the compositor.
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

#include "early.h"
#include "rt.h"
#include "runtime.h"
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>

namespace rt {

int gGLOwner = GL_OWNER_NONE;
bool gWebglDrew = false;

// EXT_multisampled_render_to_texture: on tiling GPUs the samples stay in tile memory and are
// resolved when the tile is written out, so there is no multisampled buffer or resolve blit.
static int gMsrtt = -1;

static int samples() { return gDiag.noMsaa ? 0 : 4; }  // 4x, close to Skia's path anti-aliasing

static PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC pFramebufferTexture2DMultisample = nullptr;
static PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC pRenderbufferStorageMultisample = nullptr;

static bool msrtt() {
  if (gMsrtt < 0) {
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    gMsrtt = ext && strstr(ext, "GL_EXT_multisampled_render_to_texture") ? 1 : 0;
    if (gMsrtt) {
      pFramebufferTexture2DMultisample =
          (PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
      pRenderbufferStorageMultisample =
          (PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
      if (!pFramebufferTexture2DMultisample || !pRenderbufferStorageMultisample) gMsrtt = 0;
    }
    LOGI("2D canvases: %s", gMsrtt ? "multisampled render to texture" : "multisampled renderbuffer + resolve");
  }
  return gMsrtt == 1;
}

static void stencilsForget();

static EGLDisplay gDisplay = EGL_NO_DISPLAY;
static EGLContext gContext = EGL_NO_CONTEXT;
static EGLConfig gConfig = nullptr;
static EGLSurface gPbuffer = EGL_NO_SURFACE;

static std::once_flag gDisplayOnce;
static bool gDisplayOk = false;

void gfxInitDisplay() {
  std::call_once(gDisplayOnce, [] {
    gDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    gDisplayOk = eglInitialize(gDisplay, nullptr, nullptr);
    bootMark("EGL ready");
  });
}

// The JS thread's context draws canvases offscreen (pbuffer); the compositor thread shares it.
bool gfxInitContext() {
  if (gContext != EGL_NO_CONTEXT) return eglGetCurrentContext() == gContext;
  gfxInitDisplay();  // waits for the other thread's
  if (!gDisplayOk) {
    LOGE("eglInitialize failed");
    return false;
  }
  const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0,
      EGL_NONE};
  EGLint n = 0;
  if (!eglChooseConfig(gDisplay, attrs, &gConfig, 1, &n) || n < 1) {
    LOGE("no EGL config");
    return false;
  }
  const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  gContext = eglCreateContext(gDisplay, gConfig, EGL_NO_CONTEXT, ctxAttrs);
  if (gContext == EGL_NO_CONTEXT) {
    LOGE("eglCreateContext failed 0x%x", eglGetError());
    return false;
  }
  const EGLint pb[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
  gPbuffer = eglCreatePbufferSurface(gDisplay, gConfig, pb);
  if (gPbuffer == EGL_NO_SURFACE || !eglMakeCurrent(gDisplay, gPbuffer, gPbuffer, gContext)) {
    LOGE("eglMakeCurrent failed");
    return false;
  }
  LOGI("GL %s / %s", glGetString(GL_VERSION), glGetString(GL_RENDERER));
  const char* r = (const char*)glGetString(GL_RENDERER);
  bool threaded = r && (strstr(r, "SwiftShader") || strstr(r, "Emulator"));
  LOGI("composition: %s", threaded ? "compositor thread" : "inline on the JS thread");
  return compStart(gDisplay, gConfig, gContext, gPbuffer, !threaded);
}

void gfxDestroy() {
  if (gContext == EGL_NO_CONTEXT) return;
  patchFree();
  stencilsForget();
  compStop();
  eglMakeCurrent(gDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (gPbuffer != EGL_NO_SURFACE) eglDestroySurface(gDisplay, gPbuffer);
  eglDestroyContext(gDisplay, gContext);
  gPbuffer = EGL_NO_SURFACE;
  gContext = EGL_NO_CONTEXT;
}

EGLDisplay gfxDisplay() { return gDisplay; }

EGLContext gfxContext() { return gContext; }

// ---------------------------------------------------------------- canvases

// AHardwareBuffer-backed show buffers (SurfaceControl presentation)
static bool gScBuffers = false;

bool gfxScBuffers() { return gScBuffers; }

void gfxSetScBuffers(bool on) { gScBuffers = on; }

static PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC pGetNativeClientBuffer = nullptr;
static PFNEGLCREATEIMAGEKHRPROC pCreateImage = nullptr;
static PFNEGLDESTROYIMAGEKHRPROC pDestroyImage = nullptr;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC pImageTargetTexture = nullptr;
static PFNEGLCREATESYNCKHRPROC pCreateSync = nullptr;
static PFNEGLDESTROYSYNCKHRPROC pDestroySync = nullptr;
static PFNEGLWAITSYNCKHRPROC pWaitSync = nullptr;

static bool imageFns() {
  static int ok = -1;
  if (ok < 0) {
    pGetNativeClientBuffer =
        (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    pCreateImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    pDestroyImage = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    pImageTargetTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    pCreateSync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    pDestroySync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    pWaitSync = (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR");
    ok = pGetNativeClientBuffer && pCreateImage && pDestroyImage && pImageTargetTexture ? 1 : 0;
  }
  return ok == 1;
}

// The GPU waits (before any later command of this context) for a SurfaceFlinger release fence;
// takes the fd. A fence that has already signalled costs nothing.
static void waitFenceFd(int fd) {
  if (fd < 0) return;
  pollfd p = {fd, POLLIN, 0};
  if (poll(&p, 1, 0) == 1) {
    close(fd);
    return;
  }
  imageFns();
  if (pCreateSync && pWaitSync) {
    // (on the GL thread when GL runs there: the wait goes into its context)
    GLQ({
      const EGLint attrs[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd, EGL_NONE};
      EGLSyncKHR s = pCreateSync(gDisplay, EGL_SYNC_NATIVE_FENCE_ANDROID, attrs);  // owns fd now
      if (s != EGL_NO_SYNC_KHR) {
        pWaitSync(gDisplay, s, 0);
        pDestroySync(gDisplay, s);
      } else {
        pollfd q = {fd, POLLIN, 0};
        poll(&q, 1, 1000);
        close(fd);
      }
    });
    return;
  }
  poll(&p, 1, 1000);
  close(fd);
}

void releaseDone(std::vector<CompDone>&& done) {
  for (auto& d : done) {
    if (d.fence) {
      glWaitSync(d.fence, 0, GL_TIMEOUT_IGNORED);
      glDeleteSync(d.fence);
    }
    waitFenceFd(d.fenceFd);
    d.fenceFd = -1;
    for (auto& r : d.refs) {
      Canvas* rc = canvasById(r.canvas);
      if (rc) canvasRelease(rc, r);
    }
  }
}

void releaseDoneWait() {
  glq::flush();  // a transaction recorded for the GL thread may be what gives buffers back
  auto d = compTakeDone(true);
  if (d.empty() && scActive()) {
    scForceOldest();
    d = compTakeDone(false);
  }
  releaseDone(std::move(d));
}

// The first hardware buffer of a process loads the allocator's libraries (10 to 20 ms): not on the JS thread
static void warmBuffers() {
  earlyRun([] {
    AHardwareBuffer_Desc d = {};
    d.width = d.height = 16;
    d.layers = 1;
    d.format = AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;
    d.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
    AHardwareBuffer* b = nullptr;
    if (AHardwareBuffer_allocate(&d, &b) == 0) AHardwareBuffer_release(b);
  });
}

// Whether an R8G8B8X8 hardware buffer drawn by GL reads back with alpha 1 (as an RGB8 texture does:
// WebGL alpha:false). Some (emulated) buffers keep the alpha written: no SurfaceControl there.
bool gfxRgbxOpaque() {
  static int ok = -1;
  if (ok >= 0) return ok == 1;
  ok = 0;
  if (!imageFns()) return false;
  // asking the GPU takes 5 to 20 ms: the answer is kept for this driver
  std::string kept = earlyDir() + "/rgbx", driver = std::string((const char*)glGetString(GL_VERSION)) + "\n";
  if (!earlyDir().empty()) {
    Mapped m(kept);
    std::string s((const char*)m.data(), m.size());
    if (s == driver + "0" || s == driver + "1") {
      ok = s.back() == '1';
      if (ok) warmBuffers();
      return ok == 1;
    }
  }
  AHardwareBuffer_Desc d = {};
  d.width = d.height = 4;
  d.layers = 1;
  d.format = AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;
  d.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | (1ULL << 11);
  AHardwareBuffer* ahb = nullptr;
  if (AHardwareBuffer_allocate(&d, &ahb) != 0) return false;
  const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
  EGLImageKHR img =
      pCreateImage(gDisplay, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, pGetNativeClientBuffer(ahb), attrs);
  if (img != EGL_NO_IMAGE_KHR) {
    webglRestoreState();
    GLuint tex = 0, fbo = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    GLQ(pImageTargetTexture(GL_TEXTURE_2D, (GLeglImageOES)img));
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.2f, 0.4f, 0.6f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    uint8_t px[4] = {0, 0, 0, 0};
    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    ok = px[3] == 255 ? 1 : 0;
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    glq::finish(false);
    pDestroyImage(gDisplay, img);
    LOGI("RGBX hardware buffers read back alpha %d: %s", px[3], ok ? "opaque" : "not opaque (no SurfaceControl)");
    if (!earlyDir().empty()) writeWhole(kept, driver + (ok ? "1" : "0"), "", 0);
  }
  AHardwareBuffer_release(ahb);
  return ok == 1;
}

static void freeShow(ShowBuf& b) {
  // the compositor may still read the texture: GL keeps it alive until it is no longer in use
  // (and SurfaceFlinger holds its own reference to a hardware buffer it shows)
  if (b.fbo) glDeleteFramebuffers(1, &b.fbo);
  if (b.msFbo) glDeleteFramebuffers(1, &b.msFbo);
  if (b.tex) glDeleteTextures(1, &b.tex);
  if (b.img) pDestroyImage(gDisplay, (EGLImageKHR)b.img);
  if (b.ahb) AHardwareBuffer_release((AHardwareBuffer*)b.ahb);
  b = ShowBuf();
}

static unsigned gSerial = 0;

// A colour texture with a framebuffer (and depth/stencil for WebGL drawing buffers), cleared.
static void allocShow(Canvas* c, ShowBuf& b, bool depthStencil, int w = 0, int h = 0) {
  if (!w || !h) w = std::max(1, c->w), h = std::max(1, c->h);
  b.w = w;
  b.h = h;
  bool rgb = c->kind == CanvasKind::WebGL && c->opaque;
  glActiveTexture(GL_TEXTURE0);
  glGenTextures(1, &b.tex);
  glBindTexture(GL_TEXTURE_2D, b.tex);
  b.serial = ++gSerial;
  if (gScBuffers && imageFns()) {
    AHardwareBuffer_Desc d = {};
    d.width = w;
    d.height = h;
    d.layers = 1;
    d.format = rgb ? AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM : AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    d.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
              (1ULL << 11) /* COMPOSER_OVERLAY */ | (uint64_t)(uint32_t)gDiag.scUsage;
    if (c->cpuReads) d.usage |= AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    AHardwareBuffer* ahb = nullptr;
    int ar = AHardwareBuffer_allocate(&d, &ahb);
    if (ar != 0 && gDiag.scUsage) {
      d.usage &= ~(uint64_t)(uint32_t)gDiag.scUsage;
      ar = AHardwareBuffer_allocate(&d, &ahb);
    }
    if (ar == 0) {
      const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
      EGLImageKHR img =
          pCreateImage(gDisplay, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, pGetNativeClientBuffer(ahb), attrs);
      if (img != EGL_NO_IMAGE_KHR) {
        GLQ(pImageTargetTexture(GL_TEXTURE_2D, (GLeglImageOES)img));
        b.ahb = ahb;
        b.img = img;
      } else {
        LOGE("eglCreateImageKHR 0x%x", eglGetError());
        AHardwareBuffer_release(ahb);
      }
    } else
      LOGE("AHardwareBuffer_allocate %dx%d failed", w, h);
  }
  if (!b.ahb)
    glTexImage2D(
        GL_TEXTURE_2D, 0, rgb ? GL_RGB8 : GL_RGBA8, w, h, 0, rgb ? GL_RGB : GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glGenFramebuffers(1, &b.fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, b.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.tex, 0);
  if (!depthStencil) return;  // 2D: whoever asked for it draws all of it
  // one for all buffers: only the back buffer is drawn into, and it starts cleared
  if (!c->depthStencil) {
    glGenRenderbuffers(1, &c->depthStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, c->depthStencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
  }
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, c->depthStencil);
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (st != GL_FRAMEBUFFER_COMPLETE) LOGE("canvas %d buffer incomplete 0x%x", c->id, st);
  c->dsInvalid = false;
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  glClearColor(0, 0, 0, 0);
  glClearDepthf(1);
  glClearStencil(0);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

void canvasFree(Canvas* c) {
  webglRestoreState();
  for (auto& b : c->show) freeShow(b);
  if (c->kind != CanvasKind::WebGL) {  // WebGL's tex/fbo are show[back]
    if (c->fbo) glDeleteFramebuffers(1, &c->fbo);
    if (c->tex) glDeleteTextures(1, &c->tex);
  }
  if (c->depthStencil) glDeleteRenderbuffers(1, &c->depthStencil);
  if (c->msFbo) glDeleteFramebuffers(1, &c->msFbo);
  if (c->msColor) glDeleteRenderbuffers(1, &c->msColor);
  c->fbo = c->tex = c->msFbo = c->msColor = c->depthStencil = 0;
  c->packed = std::vector<uint8_t>();
  c->hasStencil = false;
  c->back = 0;
  c->shown = -1;
  c->presentDirty = true;
  c->needClear = c->unmade = false;
}

void canvasDropTexture(Canvas* c) {
  webglRestoreState();
  if (c->msFbo) glDeleteFramebuffers(1, &c->msFbo);
  if (c->msColor) glDeleteRenderbuffers(1, &c->msColor);
  glDeleteFramebuffers(1, &c->fbo);
  glDeleteTextures(1, &c->tex);
  c->fbo = c->tex = c->msFbo = c->msColor = 0;
  c->texSerial = 0;
  c->hasStencil = false;
}

// 2D: the presentation copies go (made again, of the kind gfxScBuffers() asks for, when shown).
void canvasFreeShow(Canvas* c) {
  if (c->kind != CanvasKind::C2D) return;
  webglRestoreState();
  for (auto& b : c->show) freeShow(b);
  c->shown = -1;
}

// Clears a WebGL drawing buffer that was presented (preserveDrawingBuffer: false) before it is read.
void canvasEnsureCleared(Canvas* c) {
  if (!c->needClear) return;
  c->needClear = false;
  glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  glClearColor(0, 0, 0, 0);
  glClearDepthf(1);
  glClearStencil(0);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  webglRestoreState();
}

void canvasRelease(Canvas* c, const CompRef& r) {
  if (r.buf < 0 || r.buf >= kShowBufs) return;
  ShowBuf& b = c->show[r.buf];
  if (b.serial == r.serial && b.refs > 0) b.refs--;
}

// A presentation buffer nobody uses (not the back buffer, not in a frame); -1 if none.
static int freeShowIndex(Canvas* c, int avoid1, int avoid2) {
  // SurfaceFlinger keeps the buffer on screen and often the one before it: one more buffer then
  int n = gScBuffers ? kShowBufs : 3;
  for (int i = 0; i < n; i++) {
    if (i == avoid1 || i == avoid2) continue;
    if (c->show[i].tex && c->show[i].refs == 0) return i;
  }
  for (int i = 0; i < n; i++) {
    if (i == avoid1 || i == avoid2) continue;
    if (!c->show[i].tex) return i;  // allocate another one
  }
  return -1;
}

// The texture showing this canvas now; references it for the frame being built.
GLuint canvasPresent(Canvas* c, std::vector<CompRef>* refs, const Turn& turn) {
  if (c->kind == CanvasKind::WebGL) {
    canvasMake(c);
    if (c->presentDirty || c->shown < 0) {
      // the back buffer is shown; a free one becomes the new back buffer, cleared
      int next = freeShowIndex(c, c->back, -1);
      while (next < 0) {
        releaseDoneWait();
        next = freeShowIndex(c, c->back, -1);
      }
      c->shown = c->back;
      c->pixels++;
      // the new back buffer is cleared when it is next used (usually merged into the page's own
      // clear at the start of its next frame) rather than here, in a render pass of its own
      if (!c->show[next].tex) {
        webglRestoreState();
        allocShow(c, c->show[next], true);
        c->needClear = false;
      } else
        c->needClear = true;
      c->back = next;
      c->tex = c->show[next].tex;
      c->fbo = c->show[next].fbo;
      c->presentDirty = false;
      webglBeginCanvasUse(c);
    }
  } else if (c->kind == CanvasKind::C2D) {
    // Drawn straight into the buffer to show where that is possible, copied from the canvas' texture where not.
    const bool direct = !turn.transform && gScBuffers && msrtt() && c2dRedrawable(c);
    // a turn by a quarter swaps the sides
    const bool quarter = turn.transform & ANATIVEWINDOW_TRANSFORM_ROTATE_90;
    const int bw = turn.transform ? (quarter ? turn.h : turn.w) : std::max(1, c->w);
    const int bh = turn.transform ? (quarter ? turn.w : turn.h) : std::max(1, c->h);
    if (!direct) canvasResolve(c);
    auto stale = [&](const ShowBuf& b) {
      if (b.transform != turn.transform || b.w != bw || b.h != bh) return true;
      return direct ? c2dDiffers(c, c->shown) : b.copyOf != c->pixels;
    };
    if (c->shown < 0 || stale(c->show[c->shown])) {
      auto pick = [c] {
        int i = freeShowIndex(c, c->shown, -1);
        return i >= 0 ? i : freeShowIndex(c, -1, -1);
      };
      int next = pick();
      while (next < 0) {
        releaseDoneWait();
        next = pick();
      }
      ShowBuf& b = c->show[next];
      if (b.tex && (b.w != bw || b.h != bh || b.transform != turn.transform)) freeShow(b);
      if (!b.tex) {
        webglRestoreState();
        allocShow(c, b, false, bw, bh);
      }
      b.transform = turn.transform;
      scOutdateFence();
      if (direct) {
        c2dDraw(c, next);
        b.copyOf = 0;
      } else if (turn.transform) {
        webglRestoreState();
        int areas[4][4];
        const int n = c2dTurned(c, next, turn, areas);
        if (n) compDrawTurned(c->tex, b.fbo, bw, bh, turn.transform, areas, n);
        b.copyOf = c->pixels;
      } else {
        webglRestoreState();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, c->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, b.fbo);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, c->w, c->h, 0, 0, c->w, c->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        c2dOverwritten(c, next);
        b.copyOf = c->pixels;
      }
      c->shown = next;
    }
  } else {
    return 0;
  }
  if (c->shown < 0) return 0;
  c->show[c->shown].refs++;
  refs->push_back({c->id, c->shown, c->show[c->shown].serial});
  return c->show[c->shown].tex;
}

void canvasMake(Canvas* c) {
  if (!c->unmade) return;
  c->unmade = false;
  webglRestoreState();
  allocShow(c, c->show[0], true);
  c->back = 0;
  c->tex = c->show[0].tex;
  c->fbo = c->show[0].fbo;
}

void canvasAllocate(Canvas* c) {
  webglRestoreState();  // we change bindings below
  glActiveTexture(GL_TEXTURE0);
  canvasFree(c);
  c->changed = true;
  if (c->kind == CanvasKind::C2D) {  // its buffers are made when they are needed
    c2dCleared(c);
    return;
  }
  c->unmade = true;  // a page sets the width, then the height, then more: only the last size is made
  c->presentDirty = true;
}

static bool complete(Canvas* c, const char* what) {
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (st == GL_FRAMEBUFFER_COMPLETE) return true;
  LOGE("canvas %d %s incomplete 0x%x", c->id, what, st);
  return false;
}

// 4x multisampling for path edges, close to Skia's anti-aliasing. Render to texture: the samples only exist
// while a frame is drawn; elsewhere there is one multisampled buffer, resolved into the texture.
static GLuint msFramebuffer(Canvas* c, GLuint tex) {
  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  if (msrtt()) {
    int ns = samples();
    GLQ(pFramebufferTexture2DMultisample(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0, ns));
  } else {
    glGenRenderbuffers(1, &c->msColor);
    glBindRenderbuffer(GL_RENDERBUFFER, c->msColor);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples(), GL_RGBA8, std::max(1, c->w), std::max(1, c->h));
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, c->msColor);
  }
  complete(c, "multisampled framebuffer");
  return fbo;
}

// One multisampled stencil for every size: paths clear it before they use it, so no canvas keeps anything in it.
struct Stencil {
  GLuint buffer = 0;
  int idle = 0;  // ticks since a path needed it
};

using StencilSize = std::array<int, 3>;  // width, height, samples
static std::map<StencilSize, Stencil> gStencils;

static void stencilsForget() { gStencils.clear(); }

static StencilSize stencilSize(const Canvas* c) { return {std::max(1, c->w), std::max(1, c->h), samples()}; }

static void attachStencil(Canvas* c) {
  GLuint& stencil = gStencils[stencilSize(c)].buffer;
  if (!stencil) {
    auto [w, h, ns] = stencilSize(c);
    glGenRenderbuffers(1, &stencil);
    glBindRenderbuffer(GL_RENDERBUFFER, stencil);
    if (msrtt())
      GLQ(pRenderbufferStorageMultisample(GL_RENDERBUFFER, ns, GL_STENCIL_INDEX8, w, h));
    else
      glRenderbufferStorageMultisample(GL_RENDERBUFFER, ns, GL_STENCIL_INDEX8, w, h);
  }
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, stencil);
  complete(c, "framebuffer with stencil");
}

GLuint canvasC2dTarget(Canvas* c, int buf, bool stencil) {
  GLuint& fbo = buf < 0 ? c->msFbo : c->show[buf].msFbo;
  bool& has = buf < 0 ? c->hasStencil : c->show[buf].hasStencil;
  if (stencil) gStencils[stencilSize(c)].idle = 0;
  if (fbo && (has || !stencil)) return fbo;
  webglRestoreState();
  if (!fbo)
    fbo = msFramebuffer(c, buf < 0 ? c->tex : c->show[buf].tex);
  else
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  if (stencil) {
    attachStencil(c);
    has = true;
  }
  return fbo;
}

void canvasC2dDrawn(Canvas* c, int buf) {
  if (buf >= 0 || !c->msColor) return;  // render to texture: resolved by the GPU
  webglRestoreState();
  glBindFramebuffer(GL_READ_FRAMEBUFFER, c->msFbo);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->fbo);
  glDisable(GL_SCISSOR_TEST);
  // always all of it: SwiftShader rounds edges differently when it resolves a part
  glBlitFramebuffer(0, 0, c->w, c->h, 0, 0, c->w, c->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

static struct {
  GLuint tex = 0, fbo = 0, msFbo = 0;
  bool hasStencil = false;
  int w = 0, h = 0;
} gPatch;

void patchFree() {
  if (gPatch.fbo) glDeleteFramebuffers(1, &gPatch.fbo);
  if (gPatch.msFbo) glDeleteFramebuffers(1, &gPatch.msFbo);
  if (gPatch.tex) glDeleteTextures(1, &gPatch.tex);
  gPatch = {};
}

// Elsewhere it is the emulator, where edges in parts drawn again are not quite those of the whole picture.
bool canvasInParts() { return msrtt(); }

// Adreno: a third of the GPU time of drawing on in the canvas' own buffer (Adreno 660, a small change in every
// frame). Mali-G57: the same time, and more jobs for the driver.
static bool patchHelps() {
  static const bool adreno = strstr((const char*)glGetString(GL_RENDERER), "Adreno");
  return gDiag.patch < 0 ? adreno : gDiag.patch;
}

GLuint patchTarget(Canvas* c, bool stencil) {
  if (!msrtt() || !patchHelps()) return 0;
  const int w = std::max(1, c->w), h = std::max(1, c->h);
  if (w != gPatch.w || h != gPatch.h) {
    webglRestoreState();
    patchFree();
    gPatch.w = w;
    gPatch.h = h;
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &gPatch.tex);
    glBindTexture(GL_TEXTURE_2D, gPatch.tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glGenFramebuffers(1, &gPatch.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, gPatch.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gPatch.tex, 0);
  }
  if (stencil) gStencils[stencilSize(c)].idle = 0;
  if (!gPatch.msFbo || (stencil && !gPatch.hasStencil)) {
    webglRestoreState();
    if (!gPatch.msFbo) gPatch.msFbo = msFramebuffer(c, gPatch.tex);
    glBindFramebuffer(GL_FRAMEBUFFER, gPatch.msFbo);
    if (stencil) attachStencil(c);
    gPatch.hasStencil = stencil;
  }
  return gPatch.msFbo;
}

// The framebuffers a stencil is attached to go with it, or they would keep its memory.
void canvasStencilTick() {
  if (!msrtt()) return;  // there they have the picture in them
  for (auto it = gStencils.begin(); it != gStencils.end();) {
    if (++it->second.idle < kIdleTicks) {
      ++it;
      continue;
    }
    const StencilSize size = it->first;
    auto detach = [](GLuint& fbo, bool& has) {
      if (has) glDeleteFramebuffers(1, &fbo);
      if (has) fbo = 0;
      has = false;
    };
    webglRestoreState();
    for (auto& kv : gRt->canvases) {
      Canvas* c = kv.second.get();
      if (c->kind != CanvasKind::C2D || stencilSize(c) != size) continue;
      detach(c->msFbo, c->hasStencil);
      for (auto& b : c->show) detach(b.msFbo, b.hasStencil);
    }
    if (gPatch.w == size[0] && gPatch.h == size[1]) detach(gPatch.msFbo, gPatch.hasStencil);
    glDeleteRenderbuffers(1, &it->second.buffer);
    it = gStencils.erase(it);
  }
}

void patchCopy(Canvas* c, int buf, const int (*areas)[4], size_t n) {
  static auto copyImage = (PFNGLCOPYIMAGESUBDATAEXTPROC)eglGetProcAddress("glCopyImageSubData");  // GLES 3.2
  webglRestoreState();
  const GLuint tex = buf < 0 ? c->tex : c->show[buf].tex;
  if (!copyImage) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, gPatch.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, buf < 0 ? c->fbo : c->show[buf].fbo);
    glDisable(GL_SCISSOR_TEST);
  }
  for (size_t i = 0; i < n; i++) {
    const int x0 = areas[i][0], x1 = areas[i][2], y0 = c->h - areas[i][3], y1 = c->h - areas[i][1];
    if (copyImage)
      GLQ(copyImage(gPatch.tex, GL_TEXTURE_2D, 0, x0, y0, 0, tex, GL_TEXTURE_2D, 0, x0, y0, 0, x1 - x0, y1 - y0, 1));
    else
      glBlitFramebuffer(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  }
}

void canvasResolve(Canvas* c) {
  if (c->kind != CanvasKind::C2D) return;
  if (!c->tex) {
    webglRestoreState();
    ShowBuf b;
    const bool sc = gScBuffers;
    gScBuffers = false;  // an ordinary texture
    allocShow(c, b, false);
    gScBuffers = sc;
    c->tex = b.tex;
    c->fbo = b.fbo;
    c->texSerial = b.serial;
    if (!c->packed.empty()) sleepUnpack(c);
  }
  c->idle = 0;
  if (c2dDraw(c, -1)) c->pixels++;
}

// ---------------------------------------------------------------- shaders

GLuint compileProgram(const char* vs, const char* fs) {
  auto sh = [](GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[1024];
      glGetShaderInfoLog(s, sizeof log, nullptr, log);
      LOGE("shader: %s", log);
    }
    return s;
  };
  GLuint p = glCreateProgram();
  if (programTake(p, hashBytes(fs, strlen(fs), hashBytes(vs, strlen(vs))))) return p;
  GLuint v = sh(GL_VERTEX_SHADER, vs), f = sh(GL_FRAGMENT_SHADER, fs);
  glAttachShader(p, v);
  glAttachShader(p, f);
  glBindAttribLocation(p, 0, "aPos");
  glBindAttribLocation(p, 1, "aUV");
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetProgramInfoLog(p, sizeof log, nullptr, log);
    LOGE("link: %s", log);
  }
  glDeleteShader(v);
  glDeleteShader(f);
  return p;
}

}  // namespace rt
