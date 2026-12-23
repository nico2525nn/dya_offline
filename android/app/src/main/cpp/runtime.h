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
  v8::Global<v8::Object> rtObj;  // globalThis.__rt (prelude entry points)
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

inline double cpuMs() {
  timespec t;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

// ---- js_util.cc: V8 and JNI conversions, calls into the prelude
std::string fromJ(JNIEnv* e, jstring s);
v8::Local<v8::String> v8str(v8::Isolate* iso, const std::string& s);  // whole string, NULs included
// Calls __rt[name](args...) and returns the result (empty on exception).
v8::Local<v8::Value> callRt(const char* name, int argc, v8::Local<v8::Value>* argv);
bool runScript(const std::string& src, const std::string& name);
void afterTask();  // microtasks and V8's own tasks, after each entry into JavaScript

// ---- host_fns.cc: the __host object
void installHostFns(v8::Isolate* iso, v8::Local<v8::Object> host);
void hostFnsReset();
void callHost(const char* name, const char* sig, ...);  // a void method of Host
bool readGameFile(const std::string& rel, std::string* out);
jbyteArray newBytes(JNIEnv* e, const void* data, size_t n);  // null: Java has no memory for them

// ---- canvas_sleep.cc
void sleepTick();
void sleepReset();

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
void presentSetWindow(ANativeWindow* win, ANativeWindow* layers);
void presentReset();  // the runtime ends
void composite();
void requestComposite();     // something visible changed outside an animation frame
void applySc();              // after gDiag.sc / scFail / scFast or the display's refresh rate changed
void presentSpareBuffers();  // after loading
void applyFrameRate();       // after gDiag.pacing changed
// One Choreographer frame at time ts (CLOCK_MONOTONIC ms). Bits: 1 more frames are wanted, 2
// something was drawn, 4 the native side reports the work to ADPF (or nothing does).
int runFrame(double ts);

struct DisplayInfo {
  double vsyncMs;
  bool fast;
};

DisplayInfo displayInfo();

}  // namespace rt
