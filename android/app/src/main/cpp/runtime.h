// SPDX-License-Identifier: GPL-3.0-or-later
// The runtime instance and what host*.cc, js_util.cc and present.cc share. The bindings (WebGL,
// Canvas2D, audio) only need rt.h.
#pragma once
#include <time.h>

#include "rt.h"

namespace rt {

struct Layer {
  int canvas;
  float x, y, w, h;
};

struct Runtime {
  JavaVM* vm = nullptr;
  jobject host = nullptr;  // the page's jp.dya.offline.rt.Host
  v8::Isolate* iso = nullptr;
  v8::Global<v8::Context> ctx;
  v8::Global<v8::Object> rtObj;                                         // globalThis.__rt (prelude entry points)
  std::vector<std::pair<const char*, v8::Global<v8::Function>>> rtFns;  // those of its functions called so far
  std::map<int, std::unique_ptr<Canvas>> canvases;
  std::map<int, std::unique_ptr<Image>> images;
  int nextCanvas = 1;
  v8::ArrayBuffer::Allocator* allocator = nullptr;
  std::vector<Layer> layers;
  float density = 1;
  bool dirty = false;
  bool layersChanged = true;
  double t0 = 0;
  std::string siteDir;
};

extern Runtime* gRt;
// Debuggable builds only: JS errors and page logs in logcat (a release build, like the WebView,
// writes none of the page's messages, stacks or paths there).
extern bool gDebugLog;

inline double monoMs() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

// Of this thread, for the measurements of debuggable builds: it costs a system call, a clock read does not.
inline double cpuMs() {
  if (!gDebugLog) return 0;
  timespec t;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

// ---- js_util.cc: V8 and JNI conversions, calls into the prelude
std::string fromJ(JNIEnv* e, jstring s);
v8::Local<v8::String> v8str(v8::Isolate* iso, const std::string& s);  // whole string, NULs included
// Calls __rt[name](args...) and returns the result (empty on exception).
v8::Local<v8::Value> callRt(const char* name, int argc, v8::Local<v8::Value>* argv);
bool runScript(v8::Local<v8::String> src, const std::string& name);
bool runScript(v8::Local<v8::Script> script, const std::string& name);
void afterTask();  // microtasks and V8's own tasks, after each entry into JavaScript

// ---- host_fns.cc: the __host object
void installHostFns(v8::Isolate* iso, v8::Local<v8::Object> host);
void hostFnsReset();
void callHost(const char* name, const char* sig, ...);  // a void method of Host

// ---- canvas_sleep.cc
void sleepTick();  // now and then
void sleepReset();
void sleepUnpack(Canvas* c);  // c->packed goes back into tex

// ---- settle.cc
void settleLater();  // something is being loaded
void settle(double now);
void settleReset();

// ---- host_diag.cc: measurements (debuggable builds)
void installDiagFns(v8::Isolate* iso, v8::Local<v8::Object> host);
void diagReset();

struct Stats {
  double paced = 0, empty = 0, frames = 0, composites = 0, frameMs = 0, compositeMs = 0, cpuFrame = 0, cpuJs = 0,
         cpuComposite = 0, cpuMicro = 0, renderFrames = 0, cpuRender = 0, slow8 = 0, slow12 = 0, wallMax = 0,
         canvasSize = 0, canvasSameSize = 0;
  double lagHist[200] = {0};  // frame start after the vsync, 0.5 ms bins
};

extern Stats gStats;

// ---- present.cc: frames, pacing, compositing
// Takes over the references; win nullptr: the surface goes. layers: where SurfaceControls go, nullptr: into win.
// turn: the display's buffer transform hint.
void presentSetWindow(ANativeWindow* win, ANativeWindow* layers, int turn);
void presentReset();  // the runtime ends
void composite();
void requestComposite();         // something visible changed outside an animation frame
void presentDisplay(double hz);  // what the system says before the first frames tell
void applySc();                  // after gDiag.sc / scFail changed
void applyFrameRate();           // after gDiag.pacing changed
bool runFrame(double ts);        // one vsync's frame at time ts (CLOCK_MONOTONIC ms); true: another is wanted

// ---- frameloop.cc: vsyncs on the JS thread
void loopStart();             // on the JS thread, whose looper the vsyncs come to
void loopStop();              // the runtime ends
void loopRequest();           // the next vsync shall bring a frame
void loopPause(bool);         // the app is in the background: no frames
bool loopTouches();           // the next frame fetches touches from Java; whether one is to come already
void loopLook(double vsync);  // a frame that runs the page: here are its touches
void loopNap();               // UI thread: until the next frame is about to look where the finger is
void loopReportWork(bool);    // Java wants to know how long each frame's work took

double loopPickUp(double t);  // SurfaceFlinger's first one after t; -1: not known. Any thread
double loopInterval();        // between the page's frames, ms; 0: they do not come regularly. Any thread
double vsyncMs();             // the display's period, 0: not known yet

}  // namespace rt
