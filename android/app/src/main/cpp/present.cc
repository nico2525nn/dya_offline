// SPDX-License-Identifier: GPL-3.0-or-later
// Showing the page: one animation frame per Choreographer callback (pacing), and handing the visible
// canvases to the window (SurfaceControl layers, inline composition, or the compositor thread).
#include <dlfcn.h>

#include <algorithm>

#include "runtime.h"

namespace rt {

static ANativeWindow* gWindow = nullptr;
static ANativeWindow* gLayersWindow = nullptr;
static double gLastVsync = 0, gVsyncMs = 0, gLastRun = 0;
static bool gLastDrew = false;
static bool gCompositeRequested = false;

// pacing 2: the window's content is 60 Hz (the display may then run at 60 Hz); otherwise no preference
void applyFrameRate() {
  if (!gWindow) return;
  typedef int32_t (*SetFrameRate)(ANativeWindow*, float, int8_t);
  static SetFrameRate fn = (SetFrameRate)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
  if (!fn) return;
  int r = fn(gWindow, gDiag.pacing == 2 ? 60.f : 0.f, 0 /* ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT */);
  if (gDebugLog) LOGI("frame rate request %s: %d", gDiag.pacing == 2 ? "60" : "none", r);
}

// Another window or way to show frames: what was measured about frames no longer holds.
static void forgetTimes() {
  lateReset();
  fingerReset();
  flogReset();
}

// gDiag.sc: show buffers become hardware buffers (or plain textures again) and the window gets
// (or loses) its SurfaceControl layers. WebGL drawing buffers start again cleared (the page draws
// every frame); 2D canvases keep their contents (only their presentation copies change).
static bool gFastDisplay = false;  // vsync under 9.5 ms

// The window, and over it the SurfaceControl layers if they are wanted. The window then shows only black: its
// buffers are smaller by a power of two, which SurfaceFlinger stretches (none at all is no choice, the window
// would get no touches). Layers in it are stretched too, scSetWindow takes that back exactly.
static void attachWindow() {
  ANativeWindow_setBuffersGeometry(gWindow, 0, 0, 0);
  bool sc = gfxScBuffers();
  int w = ANativeWindow_getWidth(gWindow), h = ANativeWindow_getHeight(gWindow), small = 1;
  if (sc && gLayersWindow && scCanScale())
    while (small < 16 && w % (small * 2) == 0 && h % (small * 2) == 0) small *= 2;
  if (small > 1) ANativeWindow_setBuffersGeometry(gWindow, w / small, h / small, 0);
  compSetWindow(gWindow);
  if (!sc || !compHasWindow()) return;
  if (scSetWindow(gLayersWindow ? gLayersWindow : gWindow, small)) {
    compClearWindow();
    return;
  }
  ANativeWindow_setBuffersGeometry(gWindow, 0, 0, 0);  // composed after all
  compSetWindow(gWindow);
}

// While loading, a frame now and then finds all the window's buffers busy and gets one more, and the window keeps
// it for good. Attached again it starts with as few as it needs.
void presentSpareBuffers() {
  if (!gWindow || gfxScBuffers()) return;
  double t0 = monoMs();
  attachWindow();
  gRt->dirty = true;
  if (gDebugLog) LOGI("window attached again in %.1f ms", monoMs() - t0);
}

void applySc() {
  forgetTimes();
  bool want = gDiag.sc == 1 && (!gFastDisplay || gDiag.scFast) && scSupported() && gfxRgbxOpaque();
  scSetWindow(nullptr);
  releaseDone(compTakeDone(false));
  if (want != gfxScBuffers()) {
    gfxSetScBuffers(want);
    for (auto& kv : gRt->canvases) {
      Canvas* c = kv.second.get();
      if (c->kind == CanvasKind::WebGL) {
        canvasAllocate(c);
        webglBeginCanvasUse(c);
      } else if (c->kind == CanvasKind::C2D)
        canvasFreeShow(c);
    }
  }
  if (gWindow) attachWindow();
  gRt->dirty = true;
}

DisplayInfo displayInfo() { return {gVsyncMs, gFastDisplay}; }

void presentSetWindow(ANativeWindow* win, ANativeWindow* layers) {
  forgetTimes();
  if (scActive()) {
    scSetWindow(nullptr);
    releaseDone(compTakeDone(false));
  }
  glq::finish(false);  // the GL thread is done with the old window
  if (!win) compSetWindow(nullptr);
  if (gWindow) ANativeWindow_release(gWindow);
  if (gLayersWindow) ANativeWindow_release(gLayersWindow);
  gLayersWindow = layers;
  gWindow = win;  // kept for the frame rate request and SurfaceControl
  if (win) attachWindow();
  applyFrameRate();
  gRt->dirty = true;
  if (win) composite();
}

void presentReset() {
  forgetTimes();
  scSetWindow(nullptr);
  if (gWindow) {
    ANativeWindow_release(gWindow);
    gWindow = nullptr;
  }
  if (gLayersWindow) ANativeWindow_release(gLayersWindow);
  gLayersWindow = nullptr;
  gLastVsync = gVsyncMs = gLastRun = 0;
  gFastDisplay = gLastDrew = gCompositeRequested = false;
}

// Something visible changed outside an animation frame (timer, input, network): like a browser,
// it is shown with the next vsync's frame rather than with a swap of its own.
void requestComposite() {
  if (gCompositeRequested) return;
  gCompositeRequested = true;
  callHost("requestFrame", "()V");
}

// Hands the visible canvases to the compositor thread (which draws and swaps on its own).
void composite() {
  gWebglDrew = false;  // goes with the frame
  if (!compHasWindow()) return;
  int sw, sh;
  compWindowSize(&sw, &sh);
  double t0 = monoMs();
  // buffers the compositor has finished with can be drawn into again (after its GPU reads)
  releaseDone(compTakeDone(false));
  c2dFlush();
  CompFrame f;
  float d = gRt->density;
  if (scActive()) {
    // SurfaceControl: each layer's buffer goes to the display as it is (no composite pass, no swap)
    if (gGLOwner == GL_OWNER_WEBGL) webglLeaving();
    diagQueryBegin(1);
    std::vector<ScLayer> sl;
    for (auto& l : gRt->layers) {
      Canvas* c = canvasById(l.canvas);
      if (!c || c->kind == CanvasKind::None || l.w <= 0 || l.h <= 0) continue;
      if (!canvasPresent(c, &f.refs)) continue;
      CompRef r = f.refs.back();
      void* ahb = c->show[r.buf].ahb;
      if (!ahb) {
        canvasRelease(c, r);
        f.refs.pop_back();
        continue;
      }
      sl.push_back({r, ahb, c->w > 0 ? c->w : 1, c->h > 0 ? c->h : 1, l.x * d, l.y * d, l.w * d, l.h * d,
          c->kind == CanvasKind::WebGL && c->opaque});
      c->changed = false;
    }
    webglRestoreState();
    diagQueryEnd();
    // pacing 3 on a fast display: the next vsync has no frame, the transaction goes then
    bool defer = gDiag.scDefer && gDiag.pacing == 3 && gVsyncMs > 0 && gVsyncMs < 8.5;
    if (defer) callHost("requestFrame", "()V");  // a vsync callback comes to apply it
    for (auto& r : scPresent(sl, defer)) {
      Canvas* rc = canvasById(r.canvas);
      if (rc) canvasRelease(rc, r);
    }
    gStats.composites++;
    gStats.compositeMs += monoMs() - t0;
    gRt->dirty = false;
    gRt->layersChanged = false;
    return;
  }
  if (compInline()) {
    if (gGLOwner == GL_OWNER_WEBGL) webglLeaving();
    // same context: the canvases' own textures are drawn as they are, in order
    for (auto& l : gRt->layers) {
      Canvas* c = canvasById(l.canvas);
      if (!c || c->kind == CanvasKind::None || !(c->tex || !c->packed.empty()) || l.w <= 0 || l.h <= 0) continue;
      GLuint tex;
      if (c->kind == CanvasKind::C2D) {
        canvasResolve(c);
        tex = c->tex;
      }  // drawn in order: no copy needed
      else
        tex = canvasPresent(c, &f.refs);  // WebGL keeps its buffer swap (cleared after it is shown)
      if (!tex) continue;
      f.layers.push_back({tex, l.x * d, l.y * d, l.w * d, l.h * d, c->kind == CanvasKind::WebGL && c->opaque});
      c->changed = false;
    }
    webglRestoreState();
    compDrawInline(f);
    for (auto& r : f.refs) {
      Canvas* rc = canvasById(r.canvas);
      if (rc) canvasRelease(rc, r);
    }
    gStats.composites++;
    gStats.compositeMs += monoMs() - t0;
    gRt->dirty = false;
    gRt->layersChanged = false;
    return;
  }
  for (auto& l : gRt->layers) {
    Canvas* c = canvasById(l.canvas);
    if (!c || c->kind == CanvasKind::None || l.w <= 0 || l.h <= 0) continue;
    GLuint tex = canvasPresent(c, &f.refs);
    if (!tex) continue;
    // WebGL with alpha:false is opaque
    f.layers.push_back({tex, l.x * d, l.y * d, l.w * d, l.h * d, c->kind == CanvasKind::WebGL && c->opaque});
    c->changed = false;
  }
  webglRestoreState();
  f.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  glFlush();
  compSubmit(std::move(f));
  gStats.composites++;
  gStats.compositeMs += monoMs() - t0;
  gRt->dirty = false;
  gRt->layersChanged = false;
}

int runFrame(double ts) {
  // vsync period: the shortest interval between consecutive frame times seen lately
  if (gLastVsync > 0) {
    double dv = ts - gLastVsync;
    if (dv > 2 && dv < 50) {
      gVsyncMs = gVsyncMs <= 0 ? dv : std::min(dv, gVsyncMs * 1.002);
      lateVsync(dv, gVsyncMs);
    }
  }
  gLastVsync = ts;
  {
    bool fast = gVsyncMs > 0 && gVsyncMs < 9.5;
    if (fast != gFastDisplay) {
      gFastDisplay = fast;
      if (gDiag.sc == 1 && !gDiag.scFast) {
        v8::HandleScope hs(gRt->iso);
        applySc();
      }
    }
  }
  bool skip = gDiag.pacing == 1 && gVsyncMs > 0 && gVsyncMs < 10 && gLastRun > 0 && ts - gLastRun < gVsyncMs * 1.5;
  if (gDiag.pacing == 3 && gLastDrew && gVsyncMs > 0 && gVsyncMs < 8.5 && ts - gLastRun < gVsyncMs * 1.5) skip = true;
  if (skip) {
    double ts0 = monoMs();
    scApplyDeferred();  // the frame drawn on the previous vsync
    gStats.paced++;     // this vsync gets no animation frame; anything already changed is still shown
    gCompositeRequested = false;
    if (gRt->dirty) {
      v8::HandleScope hs(gRt->iso);
      composite();
    }
    adpfFrame(false, monoMs() - ts0, gVsyncMs);
    return 1 | (gDiag.adpf != 0 ? 4 : 0);
  }
  scApplyDeferred();
  gLastRun = ts;
  gLastDrew = false;
  gCompositeRequested = false;
  v8::HandleScope hs(gRt->iso);
  {
    double lag = monoMs() - ts;  // how late this frame's callbacks start after the vsync
    int b = (int)(lag * 2);
    if (b < 0) b = 0;
    if (b > 199) b = 199;
    gStats.lagHist[b]++;
  }
  // Choreographer frame time (CLOCK_MONOTONIC ms) in performance.now() terms
  double t0 = monoMs(), c0 = cpuMs();
  flogBegin(ts, t0);
  lateBegin(ts, t0);
  fingerFrame(ts);
  v8::Local<v8::Value> a[] = {v8::Number::New(gRt->iso, ts - gRt->t0)};
  diagQueryBegin(0);
  auto r = callRt("frame", 1, a);
  double c1 = cpuMs();
  afterTask();
  double c2 = cpuMs();
  bool drew = gRt->dirty;
  double w1 = monoMs();
  if (drew && (gDiag.finish || gDiag.query)) {
    c2dFlush();  // the frame's 2D drawing belongs to this stage
    diagQueryEnd();
    if (gDiag.finish) {
      glFinish();
      gDiagStats.drawFinishMs += monoMs() - w1;
    }
  } else
    diagQueryEnd();
  double w2 = monoMs();
  if (gRt->dirty) composite();  // the only place frames are composited (once per vsync)
  glq::frameEnd();
  double c3 = cpuMs();
  if (drew) {
    gDiagStats.frames++;
    gDiagStats.jsMs += w1 - t0;
    gDiagStats.compMs += monoMs() - w2;
  } else
    gStats.empty++;
  gLastDrew = drew;
  lateEnd(monoMs(), drew);
  if (drew) {
    gStats.renderFrames++;
    gStats.cpuRender += c3 - c0;
  }
  double wall = monoMs() - t0;
  if (wall > 8) gStats.slow8++;
  if (wall > 12) gStats.slow12++;
  if (wall > gStats.wallMax) gStats.wallMax = wall;
  gStats.cpuJs += c1 - c0;
  gStats.cpuMicro += c2 - c1;
  gStats.cpuComposite += c3 - c2;
  gStats.cpuFrame += c3 - c0;
  gStats.frames++;
  gStats.frameMs += monoMs() - t0;
  adpfFrame(drew, wall, gVsyncMs);
  if (((int)gStats.frames & 255) == 0) thrRefresh();
  if (((int)gStats.frames & 31) == 0) {
    settle(monoMs());
    sleepTick();
  }
  // 4: the native side reports the work to ADPF (or nothing is reported): Java does not
  return (!r.IsEmpty() && r->BooleanValue(gRt->iso) ? 1 : 0) | (drew ? 2 : 0) | (gDiag.adpf != 0 ? 4 : 0);
}

}  // namespace rt
