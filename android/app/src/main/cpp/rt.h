// SPDX-License-Identifier: GPL-3.0-or-later
// Shared declarations of the native runtime.
#pragma once

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include "glq.h"
#include <android/native_window.h>
#include <android/rect.h>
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
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#define RT_TAG "DYART"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, RT_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, RT_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, RT_TAG, __VA_ARGS__)

namespace rt {

// ---- images decoded by the platform (pictures.cc)
// What an image is decoded from: part of a stored game file, or bytes (blob: and data: URLs).
struct Encoded {
  std::string file;
  size_t at = 0, size = 0;
  std::shared_ptr<const std::vector<uint8_t>> bytes;
};

// The decoded pixels go as soon as they are in a texture (images.cc): the large ones take 16 MB each. The rare
// second use decodes again.
struct Image {
  int w = 0, h = 0;
  std::vector<uint8_t> px;     // RGBA8, top row first; empty: not decoded now
  bool premultiplied = false;  // px is, as 2D canvases take it
  bool raw = false;            // a WebGL texture was made of it
  Encoded from;
  GLuint premulTex = 0;  // premultiplied texture for Canvas2D, made on first use
};

// How the pixels of an upload differ from the image's.
struct PixelLayout {
  bool flipY = false, premultiply = false;
  GLenum format = GL_RGBA;  // GL_RGBA, GL_RGB, GL_LUMINANCE_ALPHA, GL_LUMINANCE or GL_ALPHA; bytes
};

// The bound texture gets the image: storage (define) and pixels at x, y. false: no pixels.
bool imageUpload(
    Image* img, GLenum target, GLint level, bool define, GLint internalFormat, int x, int y, PixelLayout l);

// ---- canvases: every <canvas> has a GL framebuffer once it has a context
enum class CanvasKind { None, C2D, WebGL };

// A colour buffer the compositor can show. refs: frames handed to the compositor that use it.
// With SurfaceControl presentation (gDiag.sc) the colour buffer is an AHardwareBuffer (ahb, img:
// EGLImage) that SurfaceFlinger shows directly. serial: unique per allocation (late releases of a
// freed buffer are ignored).
// msFbo: 2D canvases drawn straight into this buffer (msrtt), hasStencil: with a stencil attached.
// copyOf: 2D canvases copied into it: the Canvas::pixels it shows.
struct ShowBuf {
  GLuint tex = 0, fbo = 0, msFbo = 0;
  int w = 0, h = 0, transform = 0;
  bool hasStencil = false;
  uint64_t copyOf = 0;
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
  // 2D: the multisampled framebuffer tex is drawn through (made on first use; hasStencil: with the stencil paths
  // need). tex is made when something needs it (canvasResolve): a canvas that is only shown may be drawn
  // straight into its presentation buffers.
  GLuint msFbo = 0, msColor = 0;
  bool hasStencil = false;
  unsigned texSerial = 0;       // tex's allocation
  uint64_t pixels = 0;          // changes with the contents of tex
  int idle = 0;                 // ticks since tex was used (canvas_sleep.cc)
  bool copied = false;          // 2D: a WebGL texture was made of it since it was last drawn
  std::vector<uint8_t> packed;  // not empty: what tex, which was given back, had in it
  // WebGL: depth/stencil of the drawing buffer (one for all presentation buffers: it never outlives a frame)
  GLuint depthStencil = 0;
  bool changed = false;   // drawn since the last composite
  bool opaque = false;    // WebGL with alpha:false
  bool cpuReads = false;  // its presentation buffers are read by the CPU too
  bool inLayers = false;  // shown by the compositor (drawing into it needs a new composite)
  // Presentation. WebGL: drawing buffers (tex/fbo above are show[back]); the
  // presented one is handed to the compositor and a free one becomes the new, cleared, back
  // buffer (preserveDrawingBuffer: false). 2D: what the canvas showed when it last changed.
  ShowBuf show[kShowBufs];
  int back = 0, shown = -1;
  bool presentDirty = true;  // WebGL: drawn since the last presentation
  bool needClear = false;    // WebGL: the drawing buffer is to be cleared before its next use (done lazily)
  bool dsInvalid = false;    // WebGL: depth/stencil discarded (gDiag.invalidate) since the last clear of them
  bool unmade = false;       // WebGL: the drawing buffer has no storage yet (canvasMake)
  void* ctx = nullptr;       // Canvas2D* or WebGL*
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
void canvasResolve(Canvas* c);   // 2D: tex and fbo show everything drawn so far
void canvasMake(Canvas* c);      // before a WebGL drawing buffer is used: its storage
void canvasFree(Canvas* c);
void canvasFreeShow(Canvas* c);         // 2D: drops the presentation copies
void canvasDropTexture(Canvas* c);      // 2D: until canvasResolve
GLuint imagePremulTexture(Image* img);  // images.cc
constexpr int kIdleTicks = 12;          // of sleepTick: some seconds
void canvasStencilTick();               // stencils no path has needed for so long go

GLuint compileProgram(const char* vs, const char* fs);
// For c2d_draw.cc: the framebuffer to draw a 2D canvas' texture (buf -1) or presentation buffer through, and
// what follows once it is drawn.
GLuint canvasC2dTarget(Canvas* c, int buf, bool stencil);
void canvasC2dDrawn(Canvas* c, int buf);

bool canvasInParts();  // a 2D canvas may be drawn again only where it changed

// Small changes of a 2D canvas are drawn beside it and then copied in: a tiler has to read back all of a
// framebuffer (Mali: every sample of it) before it can draw on. In the same place, as edges and texture
// coordinates are rounded differently elsewhere.
GLuint patchTarget(Canvas* c, bool stencil);                          // 0: not worth it on this GPU
void patchCopy(Canvas* c, int buf, const int (*areas)[4], size_t n);  // x0, y0, x1, y1; y down
void patchFree();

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
// tex into a w x h buffer: n areas of it, -1: all of it
void compDrawTurned(GLuint tex, GLuint fbo, int w, int h, int transform, const int (*areas)[4], int n);
void compClearWindow();  // the window shows only the page background (layers are SurfaceControls)
CompStats compStats(bool reset);
int compTid();

// gfx.cc (presentation)
// For the display's panel being mounted turned against the picture: the transform (ANATIVEWINDOW_TRANSFORM_*) a
// buffer of w x h window pixels is to be shown with, its contents being turned the other way.
struct Turn {
  int transform = 0;  // 0: as the canvas is
  int w = 0, h = 0;
};

GLuint canvasPresent(Canvas* c, std::vector<CompRef>* refs, const Turn& turn);  // texture to show (0 if none)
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
  int transform;
};

bool scSupported();
bool scActive();  // a SurfaceControl tree exists for the window
// Creates (or with nullptr tears down) the tree. stretched: win shows its buffers so much larger, which must not
// happen to the layers.
bool scSetWindow(ANativeWindow* win, int stretched = 1);
bool scCanScale();
// Shows the layers (refs are taken over); returns refs that can be released now (already shown).
// then: gets a fence of the frame's GL work of its own (-1: it is done), on the thread that hands the frame over.
std::vector<CompRef> scPresent(const std::vector<ScLayer>& layers, std::function<void(int fence)> then = nullptr);
// A layer above all others whose buffer stays, and is written while it is shown (cursor.cc). At: window px.
bool scFrontShow(void* ahb, const ARect& at, int bw, int bh, int transform);
void scFrontHide();
bool scFrontMake();
// The same layer moved: fresh: another buffer for it, or null; at: window px, may reach over its edges
void scFrontMove(void* fresh, int side, const ARect& at, int transform, int logId);
void scFrontSwap(void* ahb, int logId);  // the same layer with the other buffer of two
void scFrontAgain(void* ahb);  // it once more: panels with a memory of their own are only sent what is presented
void scSetVsync(int64_t id, double time);  // the frame's vsync: id (0: none) and time (ms)

void scEarlyFlush();    // the GPU starts on what was drawn so far, which may be all of the frame
void scOutdateFence();  // something the frame shows is drawn after that

struct ScStats {
  double txns = 0, buffers = 0, ms = 0, releaseWaits = 0, fenceWaits = 0;
};

ScStats scStats(bool reset);
void scForceOldest();  // a completion that does not come: its buffers are taken back
void canvasEnsureCleared(Canvas* c);

// gl_binding.cc, gl_state.cc
void installWebGL(v8::Isolate* iso, v8::Local<v8::Object> host);
void* webglCreate(Canvas* c);
void webglDestroy(void* g);           // a WebGL canvas' context state, when the canvas goes
void webglBeginCanvasUse(Canvas* c);  // rebind the drawing buffer if WebGL had it bound
void webglRestoreState();             // after the runtime drew with its own GL state
void webglReset();
void webglLeaving();  // the 3D scene of this frame is done (gDiag.invalidate)

// canvas2d.cc
void installCanvas2D(v8::Isolate* iso, v8::Local<v8::Object> host);
void* c2dCreate(Canvas* c);
void c2dDestroy(void* c);  // a 2D canvas' context, when the canvas goes
void c2dReset();
// Brings the canvas' texture (buf -1) or a presentation buffer up to date; true if its pixels changed.
bool c2dDraw(Canvas* c, int buf);
bool c2dRedrawable(Canvas* c);            // everything shown was recorded since the last clear: any buffer can get it
bool c2dRepeatable(Canvas* c);            // tex can be made again from the list, to the last bit
void c2dTextureBack(Canvas* c);           // tex, made anew, has the contents of the last one
bool c2dDiffers(Canvas* c, int buf);      // the presentation buffer does not show what the canvas does
void c2dCleared(Canvas* c);               // the canvas is empty again (its size was set)
void c2dOverwritten(Canvas* c, int buf);  // a presentation buffer got other contents
struct Turn;
// A turned copy of the canvas' texture goes into a presentation buffer: what of the buffer must be drawn (x0, y0,
// x1, y1 from its first pixel in memory; at most 4), -1: all of it. The buffer counts as up to date then.
int c2dTurned(Canvas* c, int buf, const Turn& turn, int (*areas)[4]);
void c2dTextureGoes(GLuint tex);  // before a texture 2D canvases may have drawn is deleted or changed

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
  double napLead = 2;  // ms before a frame looks for touches that the UI thread wakes (loopNap); < 0: it does not sleep
  bool lateStart = true;       // frames wait for newer touches while there is time (latestart.cc)
  bool frameLog = false;       // when frames start, are submitted and are shown (framelog.cc)
  bool finish = false;         // glFinish after each stage of a frame and time it (CPU wall)
  bool query = false;          // GPU time of each stage with GL_TIME_ELAPSED queries
  int patch = -1;              // small changes of 2D canvases drawn beside them (patchTarget): -1 where it helps, 0, 1
  bool c2dVerify = false;      // 2D canvases redrawn in parts are drawn again as a whole and compared (c2dWrong)
  bool noMsaa = false;         // 2D canvases without multisampling (diagnosis only: changes pixels)
  bool invalidate = true;      // depth/stencil of a finished 3D scene is not written to memory (webglLeaving)
  bool opaqueNoBlend = false;  // composite opaque layers without blending
  // Frame pacing: 0 a frame (requestAnimationFrame) on every vsync; 1 on every second vsync of a
  // display at 100 Hz or more; 2 the window asks for 60 Hz (ANativeWindow_setFrameRate, API 30+);
  // 3 no frame on the vsync right after a frame that drew, when two vsyncs fit in the page's own
  //   frame step (displays at about 118 Hz or more); otherwise every vsync
  int pacing = 3;  // default since 0.3.1
  // Presentation: 0 the runtime composes the canvases into the window and swaps; 1 SurfaceControl
  // layers (API 29+; the display scales and blends, no composite pass); falls back to 0 if unsupported
  int sc = 1;       // default since 0.3.1; unsupported devices keep composing (see applySc)
  int scTurn = -1;  // 2D layers turned to the panel's own orientation: -1 as the display says, 0 no, 3, 4, 7 this one
  bool scFail = false;     // pretend SurfaceControl cannot be made (tests the fallback)
  bool scTimeline = true;  // transactions carry the frame's vsync id (API 33+)
  // the cursor goes to the screen past the frame (cursor.cc): 1 in a buffer that is written while it is shown, 2 on a
  // layer that is moved, 3 in two such buffers, 0 no, -1 as the device can and the player wants
  int cursorFront = -1;
  int scUsage = 0;  // extra AHardwareBuffer usage bits (vendor bits: trying compressed formats), set before sc
  // Threads: nice of the runtime's threads (kNiceKeep: as created, THREAD_PRIORITY_DISPLAY = -4);
  // affinity 1: only the fastest cores (cpuinfo_max_freq above the slowest core's), 2: only the slowest (measurement);
  // adpf: 0 every vsync's work against one vsync (Java's session before API 33), 1 native session, frames that draw
  // against one vsync, 2 the same against the page's frame step, 3 no session
  int jsNice = 99;
  int affinity = 1;  // default since 0.3.1 (nothing is pinned where fast cores cannot be told)
  int adpf = 0;
  // Memory: what is given back after loading (settle.cc), bits: V8, Java, malloc; unused 2D canvases give their
  // textures back (canvas_sleep.cc)
  int settle = 7;
  bool sleep = true;
  // GL on its own thread: the JS thread records GL calls into a command buffer (glq.cc)
  bool glThread = false;
};

constexpr int kNiceKeep = 99;
extern Diag gDiag;
// threads.cc
void thrSet(int slot, int tid);  // 0: JS thread, 1: GL thread, 2: compositor (0 tid: gone)
void thrApply();
void thrAnyCore();  // for a thread made by a pinned one, which inherits its cores
void thrRefresh();  // pins again what the system unpinned (affinity)
std::vector<int> thrTids();
std::string thrDescribe();
void adpfFrame(bool drew, double workMs, double vsyncMs);
void adpfClose();
double adpfReports();

struct DiagStats {
  double frames = 0, jsMs = 0, drawFinishMs = 0, compMs = 0, compFinishMs = 0, swapMs = 0, gpuDrawMs = 0, gpu2dMs = 0,
         gpuCompMs = 0, gpuFrames = 0, invalidated = 0, unsafe = 0, c2dDraws = 0, c2dPixels = 0, c2dWrong = 0,
         unchanged = 0;
};

void diagQueryBegin(int stage);  // 0: the frame's WebGL drawing, 1: a 2D canvas, 2: composition
void diagQueryEnd();
// framelog.cc (gDiag.frameLog)
void flogBegin(double vsync, double start);
int flogSubmit();                                           // the frame's id for what follows (0: not logging)
void flogReady(int id, double ms);                          // the GPU was done with it
void flogPresentFence(int id, int fd);                      // takes the fd over
void flogReset();                                           // another window
void flogSwap(EGLDisplay dpy, EGLSurface surface, int id);  // before eglSwapBuffers
extern DiagStats gDiagStats;

// cursor.cc: the bat cursor, which follows the finger between the frames
struct Layer;
bool cursorLayer(Layer* l);  // what the page draws it on, CSS px; false: none now
std::function<void(int fence)> cursorPicture(
    const CompRef& ref, void* ahb, int side, int transform, int windowW, int windowH);
int cursorFollows();  // it is on the screen and moves with a finger: 1 with each report, 2 at each pick-up of
                      // SurfaceFlinger
void cursorReset();
void cursorSurfaceGone();
void cursorCannot(const char* why);
void cursorRefreshed(int presentFence);  // gDiag.frameLog, any thread
void cursorMoved(int id, int presentFence);
void H_cursor(const v8::FunctionCallbackInfo<v8::Value>& a);
void H_cursorLog(const v8::FunctionCallbackInfo<v8::Value>& a);

// boottrace.cc: the timeline of the start (off unless asked for)
bool bootTraceOn();
void bootMark(const char* what, const char* arg = "");

// latestart.cc
double fenceSignalMs(int fd, int timeoutMs);  // when the sync fence signalled (CLOCK_MONOTONIC), 0: not yet
void lateReset();                             // other frames, other times
void lateBegin(double vsync, double start);   // a frame starts
void lateEnd(double end, bool drew);
void lateVsync(double interval, double period);
double latePlanned();                                        // when the current frame was to start; < 0: none
void lateSubmitted(int fenceFd, double planned, int logId);  // its GPU work; takes the fd over
void lateLatched(double vsync, double latch);                // SurfaceFlinger picked it up
bool lateHurry();                // the GPU should have the 3D scene before the 2D canvases are done
double lateWait(double period);  // ms the next frame can wait after its vsync
double latePickUp();             // ms from a frame's vsync to when SurfaceFlinger takes its buffers, < 0: not known
std::string lateState();         // measurement

}  // namespace rt
