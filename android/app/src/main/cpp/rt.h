// SPDX-License-Identifier: GPL-3.0-or-later
// Shared declarations of the native runtime.
#pragma once

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include "glq.h"
#include <android/native_window.h>
#include <jni.h>
#include <v8.h>
#include <v8-version.h>

// Memory of an ArrayBuffer / of the bytes an ArrayBufferView covers. Newer V8 reads it without
// going through a shared_ptr<BackingStore> (atomic reference counting on every call).
inline uint8_t* abData(v8::Local<v8::ArrayBuffer> b) {
#if V8_MAJOR_VERSION >= 13
  return (uint8_t*)b->Data();
#else
  return (uint8_t*)b->GetBackingStore()->Data();
#endif
}

inline uint8_t* viewData(v8::Local<v8::ArrayBufferView> v) {
#if V8_MAJOR_VERSION >= 13
  return (uint8_t*)v->GetBuffer()->Data() + v->ByteOffset();
#else
  return (uint8_t*)v->Buffer()->GetBackingStore()->Data() + v->ByteOffset();
#endif
}

// External values carry a type tag in newer V8.
#if V8_MAJOR_VERSION >= 13
#define DYA_EXTERNAL_NEW(iso, p) v8::External::New(iso, p, v8::kExternalPointerTypeTagDefault)
#define DYA_EXTERNAL_VALUE(e) (e)->Value(v8::kExternalPointerTypeTagDefault)
#else
#define DYA_EXTERNAL_NEW(iso, p) v8::External::New(iso, p)
#define DYA_EXTERNAL_VALUE(e) (e)->Value()
#endif

// ScriptOrigin lost its Isolate argument in V8 12.
#if V8_MAJOR_VERSION >= 12
#define DYA_SCRIPT_ORIGIN(iso, name) v8::ScriptOrigin(name)
#else
#define DYA_SCRIPT_ORIGIN(iso, name) v8::ScriptOrigin(iso, name)
#endif

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

#define RT_TAG "DYART"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, RT_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, RT_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, RT_TAG, __VA_ARGS__)

namespace rt {

// ---- images decoded by the platform (images.cc)
// The decoded pixels (a Java Bitmap) go as soon as they are in a texture: the large ones take 16 MB each.
// What they were decoded from stays, for the rare second use.
struct Image {
  int w = 0, h = 0;
  jobject bitmap = nullptr;      // unpremultiplied RGBA8, top row first (global reference); null: not decoded now
  std::string file;              // the stored game file it is decoded from, or
  std::vector<uint8_t> encoded;  // the bytes (blob: and data: URLs)
  GLuint premulTex = 0;          // premultiplied texture for Canvas2D, made on first use
};

// How the pixels of an upload differ from the image's.
struct PixelLayout {
  bool flipY = false, premultiply = false;
  GLenum format = GL_RGBA;  // GL_RGBA, GL_RGB, GL_LUMINANCE_ALPHA, GL_LUMINANCE or GL_ALPHA; bytes
};

void imagesReset();
void imageDecode(int id, std::string file, std::vector<uint8_t> encoded);  // answers with imageDecoded
Image* imageDecoded(int id, jobject bitmap);                               // null: the image is broken
void imageFree(int id);
// The bound texture gets the image: storage (define) and pixels at x, y. false: no pixels.
bool imageUpload(
    Image* img, GLenum target, GLint level, bool define, GLint internalFormat, int x, int y, PixelLayout l);

// ---- canvases: every <canvas> has a GL framebuffer once it has a context
enum class CanvasKind { None, C2D, WebGL };

// A colour buffer the compositor can show. refs: frames handed to the compositor that use it.
// With SurfaceControl presentation (gDiag.sc) the colour buffer is an AHardwareBuffer (ahb, img:
// EGLImage) that SurfaceFlinger shows directly. serial: unique per allocation (late releases of a
// freed buffer are ignored).
struct ShowBuf {
  GLuint tex = 0, fbo = 0;
  GLuint msFbo = 0;  // 2D canvases drawn right into it: multisampled rendering to tex
  int refs = 0;
  unsigned serial = 0;
  void* ahb = nullptr;
  void* img = nullptr;
};

constexpr int kShowBufs = 4;

struct Canvas {
  int id = 0;
  int w = 300, h = 150;
  CanvasKind kind = CanvasKind::None;
  // shared: resolved, single-sample colour texture (premultiplied for 2D)
  GLuint tex = 0, fbo = 0;
  // 2D: multisampled colour + stencil we draw into; resolved into tex when read
  GLuint msFbo = 0, msColor = 0, msStencil = 0;
  bool msDirty = false;
  bool paths = false;  // paths are filled in it: msStencil is needed (canvasStencil)
  // WebGL: depth/stencil, one for all drawing buffers (only the one being drawn needs it)
  GLuint depthStencil = 0;
  bool changed = false;   // drawn since the last composite
  bool opaque = false;    // WebGL with alpha:false
  bool inLayers = false;  // shown by the compositor (drawing into it needs a new composite)
  // Presentation. WebGL: drawing buffers (tex/fbo above are show[back]); the
  // presented one is handed to the compositor and a free one becomes the new, cleared, back
  // buffer (preserveDrawingBuffer: false). 2D: copies of tex taken when the canvas changed.
  ShowBuf show[kShowBufs];
  int back = 0, shown = -1;
  bool handOver = false;     // 2D: like WebGL, tex/fbo/msFbo are show[back], which is shown itself
  bool handedOver = false;   // 2D: show[back] is on screen, drawing goes on in another buffer (canvasContinue)
  bool presentDirty = true;  // drawn since the last presentation
  bool needClear = false;    // WebGL: the drawing buffer is to be cleared before its next use (done lazily)
  bool dsInvalid = false;    // WebGL: depth/stencil discarded (gDiag.invalidate) since the last clear of them
  void* ctx = nullptr;       // Canvas2D* or WebGL*
  // 2D canvases nobody uses (canvas_sleep.cc)
  unsigned uses = 0;            // counts everything done with the canvas
  int idle = 0;                 // ticks since the last use
  int pathIdle = 0;             // ticks since the last path was filled
  bool copied = false;          // a WebGL texture has been filled from it since it was last drawn
  std::vector<uint8_t> packed;  // not empty: it has no GL objects, this is its picture
};

struct Runtime;
Runtime* current();

// Who set the GL state last: WebGL restores its shadow state, Canvas2D its own, when they
// find another owner (anything else that touches GL sets GL_OWNER_NONE via webglRestoreState).
enum { GL_OWNER_NONE = 0, GL_OWNER_WEBGL = 1, GL_OWNER_C2D = 2 };

extern int gGLOwner;
extern bool gWebglDrew;  // WebGL draws the GPU may not have been given yet
extern int gWebglRestores;

// gfx.cc
bool gfxInitContext();           // EGL context with a pbuffer surface
void gfxDestroy();               // drops the context (and every GL object)
void canvasAllocate(Canvas* c);  // (re)create GL storage for the current size and kind
void canvasStencil(Canvas* c);   // 2D: from now on the canvas has a stencil buffer
void canvasResolve(Canvas* c);   // MSAA -> tex for 2D canvases
void canvasFree(Canvas* c);
void canvasDropStencil(Canvas* c);  // until the next path
bool canvasCanSleep();
void canvasWake(Canvas* c);                     // before a 2D canvas is used in any way: it has its buffers and picture
void canvasContinue(Canvas* c, bool clearing);  // 2D, before drawing. clearing: the first thing is to clear it all
void canvasFreeShow(Canvas* c);                 // 2D: drops the presentation copies
GLuint imagePremulTexture(Image* img);          // images.cc

// Draw a texture into the bound framebuffer: dst rect in framebuffer pixels (y down), src in texels.
struct Quad {
  float x0, y0, x1, y1;
};

void drawTextured(GLuint tex, int texW, int texH, const float m[6], float sx, float sy, float sw, float sh, float dx,
    float dy, float dw, float dh, int fbW, int fbH, float alpha, bool opaque, bool flipSrcY, bool strict);
GLuint compileProgram(const char* vs, const char* fs);

// compositor.cc
struct CompLayer {
  GLuint tex;
  float x, y, w, h;
  bool opaque;
};  // rect in window pixels

struct CompRef {
  int canvas, buf;
  unsigned serial;
};

struct CompFrame {
  std::vector<CompLayer> layers;
  std::vector<CompRef> refs;
  GLsync fence = nullptr;
};

// fence: GL fence of the compositor thread; fenceFd: release fence from SurfaceFlinger (-1: none)
struct CompDone {
  std::vector<CompRef> refs;
  GLsync fence = nullptr;
  int fenceFd = -1;
};

struct CompStats {
  double frames = 0, ms = 0;
};

bool compStart(EGLDisplay dpy, EGLConfig cfg, EGLContext share, EGLSurface sharePbuffer, bool inlineMode);
bool compInline();
void compDrawInline(const CompFrame& f);
void compStop();
void compSetWindow(ANativeWindow* win);
bool compHasWindow();
void compWindowSize(int* w, int* h);
void compSubmit(CompFrame&& f);
std::vector<CompDone> compTakeDone(bool wait);
void compPushDone(CompDone&& d);  // any thread (SurfaceControl completion callbacks)
void compClearWindow();           // the window shows only the page background (layers are SurfaceControls)
CompStats compStats(bool reset);
int compTid();
// gfx.cc (presentation)
GLuint canvasPresent(Canvas* c, std::vector<CompRef>* refs);  // texture to show (0 if none)
void canvasRelease(Canvas* c, const CompRef& r);
void releaseDone(std::vector<CompDone>&& done);  // GPU waits for the fences, then the buffers are free
void releaseDoneWait();                          // blocks until the compositor or SurfaceFlinger frees a buffer
bool gfxScBuffers();                             // show buffers are AHardwareBuffers now
void gfxSetScBuffers(bool on);                   // takes effect for buffers allocated afterwards
EGLDisplay gfxDisplay();
EGLContext gfxContext();
bool gfxRgbxOpaque();

// sc.cc: presentation through SurfaceControl (API 29+): each layer is a child surface with the
// canvas' buffer; SurfaceFlinger / the display composes them (no composite pass, no swap).
struct ScLayer {
  CompRef ref;
  void* ahb;
  int bw, bh;
  float x, y, w, h;
  bool opaque;
};

bool scSupported();
bool scActive();                                          // a SurfaceControl tree exists for the window
bool scSetWindow(ANativeWindow* win, int stretched = 1);  // creates (or with nullptr tears down) the tree
bool scCanScale();  // the window may be stretched (by a power of two), its layers are not
// Shows the layers (refs are taken over); returns refs that can be released now (already shown).
// defer: the transaction is applied by scApplyDeferred (the next vsync) instead of now.
std::vector<CompRef> scPresent(const std::vector<ScLayer>& layers, bool defer = false);
void scApplyDeferred();
void scSetVsync(int64_t id, double time);  // the frame's vsync: id (0: none) and time (ms)

struct ScStats {
  double txns = 0, buffers = 0, ms = 0, releaseWaits = 0, fenceWaits = 0;
};

ScStats scStats(bool reset);
void scForceOldest();                 // a completion that does not come: its buffers are taken back
void canvasEnsureCleared(Canvas* c);  // before a WebGL canvas is read

// gl_binding.cc, gl_state.cc
void installWebGL(v8::Isolate* iso, v8::Local<v8::Object> host);
void* webglCreate(Canvas* c);
void webglDestroy(void* g);           // a WebGL canvas' context state, when the canvas goes
void webglBeginCanvasUse(Canvas* c);  // rebind the drawing buffer if WebGL had it bound
void webglRestoreState();             // after the runtime drew with its own GL state
void webglReset();
void webglLeaving();  // another user of GL takes over from WebGL (gDiag.invalidate)

// canvas2d.cc
void installCanvas2D(v8::Isolate* iso, v8::Local<v8::Object> host);
void* c2dCreate(Canvas* c);
void c2dDestroy(void* c);  // a 2D canvas' context, when the canvas goes
void c2dResetGLState();
void c2dReset();
void c2dFlush();  // draws the pending batch (before a canvas is read)

// audio.cc
void installAudio(v8::Isolate* iso, v8::Local<v8::Object> host);
void audioPause(bool paused);
void audioReset();
double audioBytes();  // measurement

// host.cc, js_util.cc: helpers usable by the bindings
Canvas* canvasById(int id);
Image* imageById(int id);
JNIEnv* env();
jobject hostObject();  // the page's Host (Java)
// After a call into Java: true (logged and cleared) if it threw. Any further JNI call with an
// exception pending ends the process.
bool javaThrew(JNIEnv* e, const char* what);
// Largest canvas / pixel readback the runtime accepts (pixels); larger canvases get no bitmap.
constexpr double kMaxCanvasPixels = 8192.0 * 8192.0;
constexpr int kMaxCanvasSide = 16384;
extern std::atomic<int> gAudioGen;              // audio decodes carry it; results for an older page are dropped
jstring jstr(JNIEnv* e, const std::string& s);  // UTF-8 -> Java string (not via modified UTF-8)
std::string str(v8::Isolate* iso, v8::Local<v8::Value> v);
double num(v8::Local<v8::Context> ctx, v8::Local<v8::Value> v, double def = 0);
v8::Local<v8::String> v8str(v8::Isolate* iso, const char* s);
void setFn(v8::Isolate* iso, v8::Local<v8::Object> obj, const char* name, v8::FunctionCallback cb,
    v8::Local<v8::Value> data = {});
void markDirty();  // something visible changed; composite at the end of this task

// Switches for measuring on a device (set by __host.diag() in debuggable builds; release builds
// keep the defaults). The first group only measures; the second group are candidate changes.
struct Diag {
  bool earlyFlush = true;  // the GPU starts on the 3D scene while the page goes on with 2D (batchFor)
  bool finger = true;      // the cursor is drawn where the finger will be (finger.cc)
  double fingerLead =
      5;  // ms no clock here sees: the panel's own (before its time stamp), and the display's way down to the bat
  bool lateStart = true;       // frames wait for newer touches while there is time (latestart.cc)
  bool frameLog = false;       // when frames start, are submitted and are shown (framelog.cc)
  bool finish = false;         // glFinish after each stage of a frame and time it (CPU wall)
  bool query = false;          // GPU time of each stage with GL_TIME_ELAPSED queries
  bool noMsaa = false;         // 2D canvases without multisampling (diagnosis only: changes pixels)
  bool invalidate = false;     // discard depth/stencil no longer needed (WebGL after presenting, 2D path stencil)
  bool opaqueNoBlend = false;  // composite opaque layers without blending
  bool ring = false;           // Canvas2D vertices through one buffer with sub-uploads instead of glBufferData per draw
  // Frame pacing: 0 a frame (requestAnimationFrame) on every vsync; 1 on every second vsync of a
  // display at 100 Hz or more; 2 the window asks for 60 Hz (ANativeWindow_setFrameRate, API 30+);
  // 3 no frame on the vsync right after a frame that drew, when two vsyncs fit in the page's own
  //   frame step (displays at about 118 Hz or more); otherwise every vsync
  int pacing = 3;  // default since 0.3.1
  // Presentation: 0 the runtime composes the canvases into the window and swaps; 1 SurfaceControl
  // layers (API 29+; the display scales and blends, no composite pass); falls back to 0 if unsupported
  int sc = 1;           // default since 0.3.1; unsupported devices keep composing (see applySc)
  bool scFail = false;  // pretend SurfaceControl cannot be made (tests the fallback)
  // SurfaceControl with pacing 3 on fast displays: the frame's transaction goes to SurfaceFlinger on the
  // vsync after it was drawn (the one without a frame), when its GPU work is done. Two buffers in one
  // transaction are latched only once their fences signalled: applied right away, frames the GPU
  // finished late were shown a vsync late (25 ms intervals at 120 Hz)
  bool scDefer = false;
  bool scTimeline = true;  // transactions carry the frame's vsync id (API 33+)
  // Displays at ~105 Hz or more keep composing: there SurfaceFlinger showed SurfaceControl frames one
  // vsync early or late in turn (25 / 8 ms intervals for 30-40% of frames at 120 Hz, against 2% composed).
  // scFast: use SurfaceControl there anyway
  bool scFast = false;
  int scUsage = 0;  // extra AHardwareBuffer usage bits (vendor bits: trying compressed formats), set before sc
  // Threads: nice of the runtime's threads (kNiceKeep: as created, THREAD_PRIORITY_DISPLAY = -4);
  // affinity 1: only the fastest cores (cpuinfo_max_freq above the slowest core's), 2: only the slowest (measurement);
  // adpf: 0 the Java session (every vsync against one vsync), 1 native session, frames that draw against one vsync, 2
  // the same against the page's frame step, 3 no session
  int jsNice = 99;
  int affinity = 1;  // default since 0.3.1 (nothing is pinned where fast cores cannot be told)
  int adpf = 0;
  int settle = 15;       // what is given back after loading (settle.cc), bits: V8, Java, malloc, window
  int showBufs = 4;      // SurfaceControl: buffers a canvas may have
  bool sleep = true;     // unused 2D canvases are compressed (canvas_sleep.cc)
  bool handOver = true;  // SurfaceControl: a 2D canvas' own buffer is shown, not a copy
  // GL on its own thread: the JS thread records GL calls into a command buffer (glq.cc)
  bool glThread = false;
};

constexpr int kNiceKeep = 99;
extern Diag gDiag;
// threads.cc
void thrSet(int slot, int tid);  // 0: JS thread, 1: GL thread, 2: compositor (0 tid: gone)
void thrApply();
void thrRefresh();  // pins again what the system unpinned (affinity)
std::vector<int> thrTids();
std::string thrDescribe();
void adpfFrame(bool drew, double workMs, double vsyncMs);
void adpfClose();
double adpfReports();

struct DiagStats {
  double frames = 0, jsMs = 0, drawFinishMs = 0, compMs = 0, compFinishMs = 0, swapMs = 0, gpuDrawMs = 0, gpuCompMs = 0,
         gpuFrames = 0, invalidated = 0, unsafe = 0;
};

void diagQueryBegin(int stage);  // 0: the frame's WebGL and 2D drawing, 1: composition
void diagQueryEnd();
// framelog.cc (gDiag.frameLog)
void flogBegin(double vsync, double start);
int flogSubmit();                                           // the frame's id for what follows (0: not logging)
void flogReady(int id, double ms);                          // the GPU was done with it
void flogPresentFence(int id, int fd);                      // takes the fd over
void flogReset();                                           // another window
void flogSwap(EGLDisplay dpy, EGLSurface surface, int id);  // before eglSwapBuffers
extern DiagStats gDiagStats;

// finger.cc
bool fingerDown();
void fingerFrame(double vsync);       // a frame starts
void fingerShown(double afterVsync);  // a frame was on the display that long after its vsync
void fingerReset();
void H_fingerAhead(const v8::FunctionCallbackInfo<v8::Value>& a);

// latestart.cc
double fenceSignalMs(int fd, int timeoutMs);  // when the sync fence signalled (CLOCK_MONOTONIC), 0: not yet
void lateReset();                             // other frames, other times
void lateBegin(double vsync, double start);   // a frame starts
void lateEnd(double end, bool drew);
void lateVsync(double interval, double period);
double latePlanned();                                        // when the current frame was to start; < 0: none
void lateSubmitted(int fenceFd, double planned, int logId);  // its GPU work; takes the fd over
void lateLatched(double vsync, double latch);                // SurfaceFlinger picked it up
double lateWait(double period);                              // ms the next frame can wait after its vsync
std::string lateState();                                     // measurement

}  // namespace rt
