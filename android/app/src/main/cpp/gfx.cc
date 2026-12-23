// SPDX-License-Identifier: GPL-3.0-or-later
// EGL context, canvas framebuffers, and the textured-quad drawing shared by Canvas2D and the compositor.
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <poll.h>
#include <unistd.h>

#include <cmath>
#include <cstring>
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

static GLuint gTexProg = 0, gTexVao = 0, gTexVbo = 0;
static GLint uAlpha = -1, uOpaque = -1, uClamp = -1;

void gfxDestroy() {
  if (gContext == EGL_NO_CONTEXT) return;
  compStop();
  eglMakeCurrent(gDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (gPbuffer != EGL_NO_SURFACE) eglDestroySurface(gDisplay, gPbuffer);
  eglDestroyContext(gDisplay, gContext);
  gPbuffer = EGL_NO_SURFACE;
  gContext = EGL_NO_CONTEXT;
  gTexProg = gTexVao = gTexVbo = 0;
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
  if (b.tex) glDeleteTextures(1, &b.tex);
  if (b.ds) glDeleteRenderbuffers(1, &b.ds);
  if (b.img) pDestroyImage(gDisplay, (EGLImageKHR)b.img);
  if (b.ahb) AHardwareBuffer_release((AHardwareBuffer*)b.ahb);
  b = ShowBuf();
}

static unsigned gSerial = 0;

// A colour texture with a framebuffer (and depth/stencil for WebGL drawing buffers), cleared.
static void allocShow(Canvas* c, ShowBuf& b, bool depthStencil) {
  int w = c->w > 0 ? c->w : 1, h = c->h > 0 ? c->h : 1;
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
  if (depthStencil) {
    glGenRenderbuffers(1, &b.ds);
    glBindRenderbuffer(GL_RENDERBUFFER, b.ds);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, b.ds);
  }
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (st != GL_FRAMEBUFFER_COMPLETE) LOGE("canvas %d buffer incomplete 0x%x", c->id, st);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glStencilMask(0xff);
  glClearColor(0, 0, 0, 0);
  glClearDepthf(1);
  glClearStencil(0);
  glClear(GL_COLOR_BUFFER_BIT | (depthStencil ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : 0));
}

void canvasFree(Canvas* c) {
  c2dFlush();
  webglRestoreState();
  for (auto& b : c->show) freeShow(b);
  if (c->kind != CanvasKind::WebGL) {  // WebGL's tex/fbo/depthStencil are show[back]
    if (c->fbo) glDeleteFramebuffers(1, &c->fbo);
    if (c->tex) glDeleteTextures(1, &c->tex);
    if (c->depthStencil) glDeleteRenderbuffers(1, &c->depthStencil);
  }
  if (c->msFbo) glDeleteFramebuffers(1, &c->msFbo);
  if (c->msColor) glDeleteRenderbuffers(1, &c->msColor);
  if (c->msStencil) glDeleteRenderbuffers(1, &c->msStencil);
  c->fbo = c->tex = c->msFbo = c->msColor = c->msStencil = c->depthStencil = 0;
  c->back = 0;
  c->shown = -1;
  c->presentDirty = true;
  c->needClear = c->unmade = false;
}

// 2D: the presentation copies go (made again, of the kind gfxScBuffers() asks for, when shown).
void canvasFreeShow(Canvas* c) {
  if (c->kind != CanvasKind::C2D) return;
  c2dFlush();
  webglRestoreState();
  for (auto& b : c->show) freeShow(b);
  c->shown = -1;
  c->presentDirty = true;
}

// Clears a WebGL drawing buffer that was presented (preserveDrawingBuffer: false) before it is read.
void canvasEnsureCleared(Canvas* c) {
  if (!c->needClear) return;
  c->needClear = false;
  c2dFlush();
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
GLuint canvasPresent(Canvas* c, std::vector<CompRef>* refs) {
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
      webglRestoreState();
      // the new back buffer is cleared when it is next used (usually merged into the page's own
      // clear at the start of its next frame) rather than here, in a render pass of its own
      if (!c->show[next].tex) {
        allocShow(c, c->show[next], true);
        c->needClear = false;
      } else
        c->needClear = true;
      c->back = next;
      c->tex = c->show[next].tex;
      c->fbo = c->show[next].fbo;
      c->depthStencil = c->show[next].ds;
      c->presentDirty = false;
    }
  } else if (c->kind == CanvasKind::C2D) {
    canvasResolve(c);
    if (c->presentDirty || c->shown < 0) {
      int next = freeShowIndex(c, c->shown, -1);
      if (next < 0) next = freeShowIndex(c, -1, -1);
      while (next < 0) {
        releaseDoneWait();
        next = freeShowIndex(c, c->shown, -1);
        if (next < 0) next = freeShowIndex(c, -1, -1);
      }
      webglRestoreState();
      if (!c->show[next].tex) allocShow(c, c->show[next], false);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, c->fbo);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->show[next].fbo);
      glDisable(GL_SCISSOR_TEST);
      glBlitFramebuffer(0, 0, c->w, c->h, 0, 0, c->w, c->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      c->shown = next;
      c->presentDirty = false;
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
  c->depthStencil = c->show[0].ds;
}

void canvasAllocate(Canvas* c) {
  c2dFlush();
  webglRestoreState();  // we change bindings below
  glActiveTexture(GL_TEXTURE0);
  canvasFree(c);
  int w = c->w > 0 ? c->w : 1, h = c->h > 0 ? c->h : 1;
  if (c->kind == CanvasKind::WebGL) {
    c->unmade = true;  // a page sets the width, then the height, then more: only the last size is made
    c->msDirty = false;
    c->changed = true;
    c->presentDirty = true;
    return;
  }
  glGenTextures(1, &c->tex);
  glBindTexture(GL_TEXTURE_2D, c->tex);
  bool rgb = c->kind == CanvasKind::WebGL && c->opaque;
  glTexImage2D(GL_TEXTURE_2D, 0, rgb ? GL_RGB8 : GL_RGBA8, w, h, 0, rgb ? GL_RGB : GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glGenFramebuffers(1, &c->fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c->tex, 0);
  if (c->kind == CanvasKind::WebGL) {
    glGenRenderbuffers(1, &c->depthStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, c->depthStencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, c->depthStencil);
  }
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (st != GL_FRAMEBUFFER_COMPLETE) LOGE("canvas %d fbo incomplete 0x%x", c->id, st);
  glClearColor(0, 0, 0, 0);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClear(GL_COLOR_BUFFER_BIT | (c->kind == CanvasKind::WebGL ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : 0));
  if (c->kind == CanvasKind::C2D && msrtt()) {
    // 4x multisampling for path edges, close to Skia's anti-aliasing; stencil for path fills.
    glGenRenderbuffers(1, &c->msStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, c->msStencil);
    {
      int ns = samples();
      GLQ(pRenderbufferStorageMultisample(GL_RENDERBUFFER, ns, GL_DEPTH24_STENCIL8, w, h));
    }
    glGenFramebuffers(1, &c->msFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, c->msFbo);
    {
      int ns = samples();
      GLuint t = c->tex;
      GLQ(pFramebufferTexture2DMultisample(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0, ns));
    }
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, c->msStencil);
    st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) LOGE("canvas %d msrtt fbo incomplete 0x%x", c->id, st);
    glClearStencil(0);
    glStencilMask(0xff);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  } else if (c->kind == CanvasKind::C2D) {
    // 4x multisampling for path edges, close to Skia's anti-aliasing; stencil for path fills.
    glGenRenderbuffers(1, &c->msColor);
    glBindRenderbuffer(GL_RENDERBUFFER, c->msColor);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples(), GL_RGBA8, w, h);
    glGenRenderbuffers(1, &c->msStencil);
    glBindRenderbuffer(GL_RENDERBUFFER, c->msStencil);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples(), GL_DEPTH24_STENCIL8, w, h);
    glGenFramebuffers(1, &c->msFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, c->msFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, c->msColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, c->msStencil);
    st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) LOGE("canvas %d msaa fbo incomplete 0x%x", c->id, st);
    glClearStencil(0);
    glStencilMask(0xff);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  }
  c->msDirty = false;
  c->changed = true;
  c->presentDirty = true;
}

void canvasResolve(Canvas* c) {
  if (c->kind != CanvasKind::C2D) return;
  c2dFlush();
  if (!c->msDirty) return;
  if (!c->msColor) {
    c->msDirty = false;
    return;
  }  // render-to-texture: resolved by the GPU
  webglRestoreState();
  glBindFramebuffer(GL_READ_FRAMEBUFFER, c->msFbo);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->fbo);
  glDisable(GL_SCISSOR_TEST);
  glBlitFramebuffer(0, 0, c->w, c->h, 0, 0, c->w, c->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  c->msDirty = false;
}

std::vector<uint8_t> premultiplied(const std::vector<uint8_t>& rgba) {
  std::vector<uint8_t> p(rgba.size());
  for (size_t i = 0; i + 3 < p.size(); i += 4) {
    unsigned a = rgba[i + 3];
    // Same rounding as Skia's premultiply: (c * a + 127) / 255
    p[i] = (uint8_t)((rgba[i] * a + 127) / 255);
    p[i + 1] = (uint8_t)((rgba[i + 1] * a + 127) / 255);
    p[i + 2] = (uint8_t)((rgba[i + 2] * a + 127) / 255);
    p[i + 3] = (uint8_t)a;
  }
  return p;
}

GLuint imagePremulTexture(Image* img) {
  if (img->premulTex) return img->premulTex;
  std::vector<uint8_t> p;
  p.swap(img->premul);
  if (p.empty()) p = premultiplied(img->rgba);
  webglRestoreState();
  glActiveTexture(GL_TEXTURE0);
  glGenTextures(1, &img->premulTex);
  glBindTexture(GL_TEXTURE_2D, img->premulTex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img->w, img->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  return img->premulTex;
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

// Draws texture (premultiplied) through the 2D affine transform m (canvas units -> framebuffer pixels).
void drawTextured(GLuint tex, int texW, int texH, const float m[6], float sx, float sy, float sw, float sh, float dx,
    float dy, float dw, float dh, int fbW, int fbH, float alpha, bool opaque, bool flipSrcY, bool strict) {
  if (!gTexProg) {
    gTexProg = compileProgram(
        "#version 300 es\nlayout(location=0) in vec2 aPos; layout(location=1) in vec2 aUV; out vec2 vUV;\n"
        "void main(){ vUV = aUV; gl_Position = vec4(aPos, 0.0, 1.0); }\n",
        "#version 300 es\nprecision highp float; in vec2 vUV; uniform sampler2D uTex; uniform float uAlpha; uniform "
        "float uOpaque;\n"
        "uniform vec4 uClamp; out vec4 o;\n"
        "void main(){ vec4 c = texture(uTex, clamp(vUV, uClamp.xy, uClamp.zw)); if (uOpaque > 0.5) c.a = 1.0; o = c * "
        "uAlpha; }\n");
    uAlpha = glGetUniformLocation(gTexProg, "uAlpha");
    uOpaque = glGetUniformLocation(gTexProg, "uOpaque");
    uClamp = glGetUniformLocation(gTexProg, "uClamp");
    glGenVertexArrays(1, &gTexVao);
    glGenBuffers(1, &gTexVbo);
    glBindVertexArray(gTexVao);
    glBindBuffer(GL_ARRAY_BUFFER, gTexVbo);
    glBufferData(GL_ARRAY_BUFFER, 16 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
    glBindVertexArray(0);
  }
  float pts[4][2] = {{dx, dy}, {dx + dw, dy}, {dx, dy + dh}, {dx + dw, dy + dh}};
  float u0 = sx / texW, u1 = (sx + sw) / texW, v0 = sy / texH, v1 = (sy + sh) / texH;
  if (flipSrcY) {
    v0 = 1.0f - v0;
    v1 = 1.0f - v1;
  }
  float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
  float v[16];
  for (int i = 0; i < 4; i++) {
    float x = m[0] * pts[i][0] + m[2] * pts[i][1] + m[4];
    float y = m[1] * pts[i][0] + m[3] * pts[i][1] + m[5];
    v[i * 4] = x / fbW * 2.0f - 1.0f;
    v[i * 4 + 1] = 1.0f - y / fbH * 2.0f;  // canvas y grows downwards; GL framebuffer row 0 is the bottom
    v[i * 4 + 2] = uv[i][0];
    v[i * 4 + 3] = uv[i][1];
  }
  glUseProgram(gTexProg);
  glBindVertexArray(gTexVao);
  glBindBuffer(GL_ARRAY_BUFFER, gTexVbo);
  glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex);
  glUniform1f(uAlpha, alpha);
  glUniform1f(uOpaque, opaque ? 1.0f : 0.0f);
  if (strict) {
    float hu = 0.5f / texW, hv = 0.5f / texH;
    float a0 = fminf(u0, u1) + hu, a1 = fmaxf(u0, u1) - hu, b0 = fminf(v0, v1) + hv, b1 = fmaxf(v0, v1) - hv;
    if (a0 > a1) a0 = a1 = (u0 + u1) * 0.5f;
    if (b0 > b1) b0 = b1 = (v0 + v1) * 0.5f;
    glUniform4f(uClamp, a0, b0, a1, b1);
  } else {
    glUniform4f(uClamp, -1e9f, -1e9f, 1e9f, 1e9f);
  }
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBindVertexArray(0);
}

}  // namespace rt
