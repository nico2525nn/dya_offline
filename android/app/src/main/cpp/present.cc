// SPDX-License-Identifier: GPL-3.0-or-later
// Showing the page: one animation frame per Choreographer callback (pacing), and handing the visible
// canvases to the window (SurfaceControl layers, inline composition, or the compositor thread).
#include <dlfcn.h>

#include <algorithm>
#include <cmath>

#include "runtime.h"

namespace rt {

static ANativeWindow* gWindow = nullptr;
static ANativeWindow* gLayersWindow = nullptr;
static bool gShowsPage = false;  // Java knows that the page has drawn
static double gLastVsync = 0, gLastRun = 0;
static std::atomic<double> gVsyncMs{0};  // the UI thread asks too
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

// What the window shows where the canvases are composed here: the same again is not drawn again.
struct Shown {
  GLuint tex;
  uint64_t pixels;
  float x, y, w, h;

  bool operator==(const Shown& o) const {
    return tex == o.tex && pixels == o.pixels && x == o.x && y == o.y && w == o.w && h == o.h;
  }
};

static std::vector<Shown> gShown;

// Another window or way to show frames: what was measured about frames no longer holds.
static void forgetTimes() {
  gShown.clear();
  lateReset();
  flogReset();
}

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

// gDiag.sc: show buffers become hardware buffers (or plain textures again) and the window gets
// (or loses) its SurfaceControl layers. WebGL drawing buffers start again cleared (the page draws
// every frame); 2D canvases keep their contents (only their presentation copies change).
void applySc() {
  forgetTimes();
  bool want = gDiag.sc == 1 && scSupported() && gfxRgbxOpaque();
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

double vsyncMs() { return gVsyncMs; }

void presentDisplay(double hz) { gVsyncMs = hz > 20 ? 1000 / hz : 0; }

// Where the panel is mounted turned (tablets), the display hardware has to turn the layers too, and it does that
// for the 3D scene but not for a translucent layer above it: SurfaceFlinger then draws both together with the
// GPU for every frame. A 2D canvas is turned and scaled here instead, only when it changed.
static int gPanelTurn = 0;  // the transform of a buffer that reaches the panel as it is

static int layerTurn() { return gDiag.scTurn >= 0 ? gDiag.scTurn : gPanelTurn; }

static int gWindowSize[3];

void presentSetWindow(ANativeWindow* win, ANativeWindow* layers, int turn) {
  // Some devices tell of the same window several times while the app opens
  int size[3] = {0, 0, turn};
  if (win) {
    const int w = ANativeWindow_getWidth(win), h = ANativeWindow_getHeight(win);
    ANativeWindow_setBuffersGeometry(win, 0, 0, 0);  // the window's own size, not that of attachWindow's buffers
    size[0] = ANativeWindow_getWidth(win);
    size[1] = ANativeWindow_getHeight(win);
    if (win == gWindow && w < size[0]) ANativeWindow_setBuffersGeometry(win, w, h, 0);
  }
  if (win && win == gWindow && layers == gLayersWindow && std::equal(size, size + 3, gWindowSize) && compHasWindow()) {
    ANativeWindow_release(win);  // gWindow and gLayersWindow have their own references
    if (layers) ANativeWindow_release(layers);
    gRt->dirty = true;
    composite();
    return;
  }
  std::copy(size, size + 3, gWindowSize);
  // what the display will do to every layer; ours undo it beforehand
  gPanelTurn = turn == ANATIVEWINDOW_TRANSFORM_ROTATE_90    ? ANATIVEWINDOW_TRANSFORM_ROTATE_270
               : turn == ANATIVEWINDOW_TRANSFORM_ROTATE_270 ? ANATIVEWINDOW_TRANSFORM_ROTATE_90
               : turn == ANATIVEWINDOW_TRANSFORM_ROTATE_180 ? ANATIVEWINDOW_TRANSFORM_ROTATE_180
                                                            : 0;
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
  cursorReset();
  gShowsPage = false;
  gLastVsync = gLastRun = 0;
  gVsyncMs = 0;
  gLastDrew = gCompositeRequested = false;
}

// Something visible changed outside an animation frame (timer, input, network): like a browser,
// it is shown with the next vsync's frame rather than with a swap of its own.
void requestComposite() {
  if (gCompositeRequested) return;
  gCompositeRequested = true;
  loopRequest();
}

static void releaseRefs(const std::vector<CompRef>& refs) {
  for (auto& r : refs) {
    Canvas* c = canvasById(r.canvas);
    if (c) canvasRelease(c, r);
  }
}

static void presentLayers(CompFrame& f) {
  const float d = gRt->density;
  webglLeaving();
  std::vector<ScLayer> sl;
  std::vector<Shown> shown;
  std::vector<Layer> layers = gRt->layers;
  Layer top;
  const bool cursor = scActive() && cursorLayer(&top);
  std::function<void(int)> picture;  // of the cursor, which cursor.cc shows
  if (cursor) layers.push_back(top);
  for (auto& l : layers) {
    const bool isCursor = cursor && &l == &layers.back();
    Canvas* c = canvasById(l.canvas);
    if (!c || c->kind == CanvasKind::None || l.w <= 0 || l.h <= 0) continue;
    const bool opaque = c->kind == CanvasKind::WebGL && c->opaque;  // alpha:false
    Turn turn;
    if (scActive() && c->kind == CanvasKind::C2D && layerTurn()) {
      turn.transform = layerTurn();
      turn.w = lroundf((l.x + l.w) * d) - lroundf(l.x * d);  // the frame scPresent gives it
      turn.h = lroundf((l.y + l.h) * d) - lroundf(l.y * d);
      if (isCursor) turn.w = turn.h = lroundf(l.w * d);
    }
    GLuint tex;
    if (c->kind == CanvasKind::C2D && !scActive() && compInline()) {  // same context, drawn in order: no copy needed
      canvasResolve(c);
      tex = c->tex;
    } else
      tex = canvasPresent(c, &f.refs, turn);  // WebGL keeps its buffer swap (cleared after it is shown)
    if (!tex) continue;
    c->changed = false;
    if (!scActive()) {
      f.layers.push_back({tex, l.x * d, l.y * d, l.w * d, l.h * d, opaque});
      shown.push_back({tex, c->pixels, l.x * d, l.y * d, l.w * d, l.h * d});
      continue;
    }
    CompRef r = f.refs.back();
    void* ahb = c->show[r.buf].ahb;
    if (!ahb) {
      if (isCursor) cursorCannot("no buffer to read its picture from");
      canvasRelease(c, r);
      f.refs.pop_back();
      continue;
    }
    // GL rows are stored bottom first: a canvas' own buffer is shown mirrored vertically
    const int transform = turn.transform ? turn.transform : ANATIVEWINDOW_TRANSFORM_MIRROR_VERTICAL;
    const ShowBuf& b = c->show[r.buf];
    if (isCursor) {
      f.refs.pop_back();
      picture = cursorPicture(r, ahb, b.w, turn.transform, gWindowSize[0], gWindowSize[1]);
      continue;
    }
    sl.push_back({r, ahb, b.w, b.h, l.x * d, l.y * d, l.w * d, l.h * d, opaque, transform});
  }
  if (scActive()) {
    // SurfaceControl: each layer's buffer goes to the display as it is (no composite pass, no swap)
    releaseRefs(scPresent(sl, std::move(picture)));
    return;
  }
  if (shown == gShown) {
    gDiagStats.unchanged++;
    releaseRefs(f.refs);
    return;
  }
  gShown = std::move(shown);
  if (compInline()) {
    webglRestoreState();
    compDrawInline(f);
    releaseRefs(f.refs);
    return;
  }
  f.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  glFlush();
  compSubmit(std::move(f));
}

// Shows the visible canvases as they are now.
void composite() {
  if (gWebglDrew) scOutdateFence();
  gWebglDrew = false;  // goes with the frame
  if (!compHasWindow()) return;
  double t0 = monoMs();
  // buffers the compositor has finished with can be drawn into again (after its GPU reads)
  releaseDone(compTakeDone(false));
  CompFrame f;
  presentLayers(f);
  gStats.composites++;
  gStats.compositeMs += monoMs() - t0;
  gRt->dirty = false;
  gRt->layersChanged = false;
  if (!gShowsPage && !gRt->layers.empty()) {
    gShowsPage = true;
    bootMark("first picture");
    callHost("firstFrame", "()V");
  }
}

bool runFrame(double ts) {
  // vsync period: the shortest interval between consecutive frame times seen lately
  if (gLastVsync > 0) {
    double dv = ts - gLastVsync;
    if (dv > 2 && dv < 50) {
      gVsyncMs = gVsyncMs <= 0 ? dv : std::min(dv, gVsyncMs * 1.002);
      lateVsync(dv, gVsyncMs);
    }
  }
  gLastVsync = ts;
  bool skip = gDiag.pacing == 1 && gVsyncMs > 0 && gVsyncMs < 10 && gLastRun > 0 && ts - gLastRun < gVsyncMs * 1.5;
  if (gDiag.pacing == 3 && gLastDrew && gVsyncMs > 0 && gVsyncMs < 8.5 && ts - gLastRun < gVsyncMs * 1.5) skip = true;
  if (skip) {
    double ts0 = monoMs();
    gStats.paced++;  // this vsync gets no animation frame; anything already changed is still shown
    gCompositeRequested = false;
    if (gRt->dirty) {
      v8::HandleScope hs(gRt->iso);
      composite();
    }
    adpfFrame(false, monoMs() - ts0, gVsyncMs);
    return true;
  }
  gLastRun = ts;
  gLastDrew = false;
  loopLook(ts);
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
  v8::Local<v8::Value> a[] = {v8::Number::New(gRt->iso, ts - gRt->t0)};
  diagQueryBegin(0);
  auto r = callRt("frame", 1, a);
  double c1 = cpuMs();
  afterTask();
  double c2 = cpuMs();
  bool drew = gRt->dirty;
  double w1 = monoMs();
  if (drew && (gDiag.finish || gDiag.query)) {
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
  return !r.IsEmpty() && r->BooleanValue(gRt->iso);
}

}  // namespace rt
