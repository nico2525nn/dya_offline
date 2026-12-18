// SPDX-License-Identifier: GPL-3.0-or-later
// JNI entry points, V8 setup, the __host object the JavaScript prelude builds on, and compositing.
#include <android/asset_manager_jni.h>
#include <android/bitmap.h>
#include <android/native_window_jni.h>
#include <libplatform/libplatform.h>
#include <v8-profiler.h>

#include <algorithm>
#include <sstream>
#include <stdlib.h>
#include <time.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/system_properties.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstring>

#include "rt.h"

namespace rt {

struct Layer { int canvas; float x, y, w, h; };

struct Runtime {
  JavaVM* vm = nullptr;
  jclass host = nullptr;               // jp.dya.offline.rt.Host (static callbacks)
  v8::Isolate* iso = nullptr;
  v8::Global<v8::Context> ctx;
  v8::Global<v8::Object> rtObj;        // globalThis.__rt (prelude entry points)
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

static Runtime* gRt = nullptr;
static std::unique_ptr<v8::Platform> gPlatform;
static JavaVM* gVm = nullptr;
static v8::StartupData gSnapshot{nullptr, 0};

Runtime* current() { return gRt; }
Canvas* canvasById(int id) { auto it = gRt->canvases.find(id); return it == gRt->canvases.end() ? nullptr : it->second.get(); }
Image* imageById(int id) { auto it = gRt->images.find(id); return it == gRt->images.end() ? nullptr : it->second.get(); }
JNIEnv* env() { JNIEnv* e = nullptr; gVm->GetEnv((void**)&e, JNI_VERSION_1_6); return e; }
jclass hostClass() { return gRt->host; }
void markDirty() { gRt->dirty = true; }

static double monoMs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }

std::string str(v8::Isolate* iso, v8::Local<v8::Value> v) { v8::String::Utf8Value s(iso, v); return *s ? std::string(*s, s.length()) : std::string(); }
double num(v8::Local<v8::Context> ctx, v8::Local<v8::Value> v, double def) { double d; return v->NumberValue(ctx).To(&d) ? d : def; }
v8::Local<v8::String> v8str(v8::Isolate* iso, const char* s) { return v8::String::NewFromUtf8(iso, s).ToLocalChecked(); }
void setFn(v8::Isolate* iso, v8::Local<v8::Object> obj, const char* name, v8::FunctionCallback cb, v8::Local<v8::Value> data) {
  auto ctx = iso->GetCurrentContext();
  obj->Set(ctx, v8str(iso, name), v8::FunctionTemplate::New(iso, cb, data)->GetFunction(ctx).ToLocalChecked()).Check();
}

// A Java string from UTF-8 (NewStringUTF wants modified UTF-8: it rejects 4-byte sequences such as
// emoji and stops at NUL), decoded by Java's UTF-8 decoder.
jstring jstr(JNIEnv* e, const std::string& s) {
  static jclass sc = nullptr;
  static jmethodID ctor = nullptr;
  static jobject utf8 = nullptr;
  if (!sc) {
    jclass c = e->FindClass("java/lang/String");
    sc = (jclass)e->NewGlobalRef(c);
    e->DeleteLocalRef(c);
    ctor = e->GetMethodID(sc, "<init>", "([BLjava/lang/String;)V");
    jstring u = e->NewStringUTF("UTF-8");
    utf8 = e->NewGlobalRef(u);
    e->DeleteLocalRef(u);
  }
  jbyteArray b = e->NewByteArray((jsize)s.size());
  e->SetByteArrayRegion(b, 0, (jsize)s.size(), (const jbyte*)s.data());
  jstring r = (jstring)e->NewObject(sc, ctor, b, utf8);
  e->DeleteLocalRef(b);
  return r;
}
static std::string fromJ(JNIEnv* e, jstring s) {
  if (!s) return std::string();
  jclass sc = e->FindClass("java/lang/String");
  jmethodID gb = e->GetMethodID(sc, "getBytes", "(Ljava/lang/String;)[B");
  jbyteArray b = (jbyteArray)e->CallObjectMethod(s, gb, e->NewStringUTF("UTF-8"));
  jsize n = e->GetArrayLength(b);
  std::string r(n, '\0');
  e->GetByteArrayRegion(b, 0, n, (jbyte*)r.data());
  e->DeleteLocalRef(b);
  e->DeleteLocalRef(sc);
  return r;
}

// Debuggable builds only: JS errors and page logs in logcat (a release build, like the WebView,
// writes none of the page's messages, stacks or paths there).
static bool gDebugLog = false;

static void reportException(v8::Isolate* iso, v8::TryCatch& tc) {
  v8::HandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  std::string msg = str(iso, tc.Exception());
  v8::Local<v8::Value> stack;
  if (tc.StackTrace(ctx).ToLocal(&stack) && stack->IsString()) msg = str(iso, stack);
  auto m = tc.Message();
  if (!m.IsEmpty()) {
    msg += " @ " + str(iso, m->GetScriptResourceName()) + ":" + std::to_string(m->GetLineNumber(ctx).FromMaybe(0));
  }
  if (gDebugLog) LOGE("JS exception: %s", msg.c_str());
  // keep the last errors for the debug channel
  auto rt = v8::Local<v8::Object>::New(iso, gRt->rtObj);
  v8::Local<v8::Value> fn;
  if (!rt.IsEmpty() && rt->Get(ctx, v8str(iso, "onError")).ToLocal(&fn) && fn->IsFunction()) {
    v8::Local<v8::Value> a[] = {v8::String::NewFromUtf8(iso, msg.c_str()).ToLocalChecked()};
    v8::TryCatch tc2(iso);
    (void)fn.As<v8::Function>()->Call(ctx, rt, 1, a);
  }
}

// Calls __rt[name](args...) and returns the result (empty on exception).
static v8::Local<v8::Value> callRt(const char* name, int argc, v8::Local<v8::Value>* argv) {
  auto iso = gRt->iso;
  v8::EscapableHandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  if (gRt->rtObj.IsEmpty()) return {};
  auto rt = v8::Local<v8::Object>::New(iso, gRt->rtObj);
  v8::Local<v8::Value> fn;
  if (!rt->Get(ctx, v8str(iso, name)).ToLocal(&fn) || !fn->IsFunction()) return {};
  v8::TryCatch tc(iso);
  v8::Local<v8::Value> r;
  if (!fn.As<v8::Function>()->Call(ctx, rt, argc, argv).ToLocal(&r)) { reportException(iso, tc); return {}; }
  return hs.Escape(r);
}

static bool runScript(const std::string& src, const std::string& name) {
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  v8::TryCatch tc(iso);
  v8::ScriptOrigin origin = DYA_SCRIPT_ORIGIN(iso, v8str(iso, name.c_str()));
  v8::Local<v8::String> s;
  if (!v8::String::NewFromUtf8(iso, src.data(), v8::NewStringType::kNormal, (int)src.size()).ToLocal(&s)) return false;
  v8::Local<v8::Script> script;
  if (!v8::Script::Compile(ctx, s, &origin).ToLocal(&script)) { reportException(iso, tc); return false; }
  v8::Local<v8::Value> r;
  if (!script->Run(ctx).ToLocal(&r)) { reportException(iso, tc); return false; }
  return true;
}

static std::string readAsset(AAssetManager* am, const char* path) {
  AAsset* a = AAssetManager_open(am, path, AASSET_MODE_BUFFER);
  if (!a) return std::string();
  std::string s((const char*)AAsset_getBuffer(a), AAsset_getLength(a));
  AAsset_close(a);
  return s;
}

// Reads a regular file (no directories, at most 256 MB).
static bool readFile(const std::string& path, std::string* out) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (256 << 20)) { close(fd); return false; }
  out->resize((size_t)st.st_size);
  size_t got = 0;
  while (got < out->size()) {
    ssize_t r = read(fd, &(*out)[got], out->size() - got);
    if (r <= 0) break;
    got += (size_t)r;
  }
  close(fd);
  if (got != out->size()) { out->clear(); return false; }
  return true;
}

// Rejects anything that could leave the site directory (the prelude only passes relative paths).
static bool safeRel(const std::string& rel) {
  if (rel.empty() || rel[0] == '/' || rel.find("..") != std::string::npos || rel.find('\0') != std::string::npos) return false;
  return true;
}

// A stored game file: like Java's resolveInside, the canonical path (links resolved) must stay
// inside the canonical game directory.
static bool readGameFile(const std::string& rel, std::string* out) {
  if (!safeRel(rel)) return false;
  char dir[PATH_MAX], file[PATH_MAX];
  if (!realpath((gRt->siteDir + "/game").c_str(), dir)) return false;
  if (!realpath((gRt->siteDir + "/game/" + rel).c_str(), file)) return false;
  std::string d(dir), f(file);
  if (f.size() <= d.size() + 1 || f.compare(0, d.size(), d) != 0 || f[d.size()] != '/') return false;
  return readFile(f, out);
}

// ---------------------------------------------------------------- __host functions

static void H_log(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (!gDebugLog) return;
  int lvl = (int)num(iso->GetCurrentContext(), a[0], 0);
  std::string m = str(iso, a[1]);
  __android_log_print(lvl >= 2 ? ANDROID_LOG_ERROR : lvl == 1 ? ANDROID_LOG_WARN : ANDROID_LOG_INFO, "DYAJS", "%s", m.c_str());
}
static void H_now(const v8::FunctionCallbackInfo<v8::Value>& a) { a.GetReturnValue().Set(monoMs() - gRt->t0); }
static void H_wallNow(const v8::FunctionCallbackInfo<v8::Value>& a) {
  timespec t; clock_gettime(CLOCK_REALTIME, &t); a.GetReturnValue().Set(t.tv_sec * 1000.0 + t.tv_nsec / 1e6);
}

// Script loading: synchronous read of a stored game file (relative to the game directory).
static void H_readText(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::string rel = str(iso, a[0]), s;
  if (!readGameFile(rel, &s)) { a.GetReturnValue().SetNull(); return; }
  if (s.size() >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) s.erase(0, 3);
  a.GetReturnValue().Set(v8::String::NewFromUtf8(iso, s.data(), v8::NewStringType::kNormal, (int)s.size()).ToLocalChecked());
}
static void H_readBinary(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::string rel = str(iso, a[0]), s;
  if (!readGameFile(rel, &s)) { a.GetReturnValue().SetNull(); return; }
  auto ab = v8::ArrayBuffer::New(iso, s.size());
  memcpy(abData(ab), s.data(), s.size());
  a.GetReturnValue().Set(ab);
}
static void H_eval(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  a.GetReturnValue().Set(runScript(str(iso, a[0]), str(iso, a[1])));
}

// Method IDs of Host's static callbacks, looked up once (name and sig are literals)
static std::map<const char*, jmethodID> gMethods;
static jmethodID hostMethod(JNIEnv* e, const char* name, const char* sig) {
  auto it = gMethods.find(name);
  if (it != gMethods.end()) return it->second;
  jmethodID m = e->GetStaticMethodID(gRt->host, name, sig);
  gMethods[name] = m;
  return m;
}

// Counters for measurements (read and reset by __host.stats())
static struct { double paced = 0, empty = 0, frames = 0, composites = 0, frameMs = 0, compositeMs = 0, cpuFrame = 0, cpuJs = 0, cpuComposite = 0, cpuMicro = 0, renderFrames = 0, cpuRender = 0, slow8 = 0, slow12 = 0, wallMax = 0, canvasSize = 0, canvasSameSize = 0; } gStats;
static double cpuMs() { timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }

// garbage collections on the JS thread (debuggable builds count them)
static struct { double minor = 0, major = 0, ms = 0, t0 = 0; } gGc;
static void gcStart(v8::Isolate*, v8::GCType type, v8::GCCallbackFlags) {
  if (type & v8::kGCTypeScavenge) gGc.minor++; else gGc.major++;
  gGc.t0 = monoMs();
}
static void gcEnd(v8::Isolate*, v8::GCType, v8::GCCallbackFlags) { gGc.ms += monoMs() - gGc.t0; }

Diag gDiag;
DiagStats gDiagStats;
static ANativeWindow* gWindow = nullptr;
static double gLastVsync = 0, gVsyncMs = 0, gLastRun = 0;
static bool gLastDrew = false;
static double gLagHist[200];   // frame start after the vsync, 0.5 ms bins
// pacing 2: the window's content is 60 Hz (the display may then run at 60 Hz); otherwise no preference
static void applyFrameRate() {
  if (!gWindow) return;
  typedef int32_t (*SetFrameRate)(ANativeWindow*, float, int8_t);
  static SetFrameRate fn = (SetFrameRate)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
  if (!fn) return;
  int r = fn(gWindow, gDiag.pacing == 2 ? 60.f : 0.f, 0 /* ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT */);
  if (gDebugLog) LOGI("frame rate request %s: %d", gDiag.pacing == 2 ? "60" : "none", r);
}
// gDiag.sc: show buffers become hardware buffers (or plain textures again) and the window gets
// (or loses) its SurfaceControl layers. WebGL drawing buffers start again cleared (the page draws
// every frame); 2D canvases keep their contents (only their presentation copies change).
static bool gFastDisplay = false;   // vsync under 9.5 ms
static void applySc() {
  bool want = gDiag.sc == 1 && (!gFastDisplay || gDiag.scFast) && scSupported() && gfxRgbxOpaque();
  scSetWindow(nullptr);
  releaseDone(compTakeDone(false));
  if (want != gfxScBuffers()) {
    gfxSetScBuffers(want);
    for (auto& kv : gRt->canvases) {
      Canvas* c = kv.second.get();
      if (c->kind == CanvasKind::WebGL) { canvasAllocate(c); webglBeginCanvasUse(c); }
      else if (c->kind == CanvasKind::C2D) canvasFreeShow(c);
    }
  }
  if (want && gWindow && compHasWindow() && scSetWindow(gWindow)) compClearWindow();
  gRt->dirty = true;
}
static double lagPct(double p) {
  double n = 0; for (double v : gLagHist) n += v;
  if (n <= 0) return 0;
  double acc = 0;
  for (int i = 0; i < 200; i++) { acc += gLagHist[i]; if (acc >= n * p) return i * 0.5 + 0.25; }
  return 100;
}

// GPU time per stage (GL_EXT_disjoint_timer_query: GL_TIME_ELAPSED with the core query calls);
// results are collected a few frames later, when available.
static const GLenum kTimeElapsed = 0x88BF;
static int gHasTimer = -1;
struct GpuQuery { GLuint id = 0; int stage = 0; bool pending = false; };
static GpuQuery gQueries[16];
static void (*pGenQueries)(GLsizei, GLuint*) = nullptr;
static void (*pBeginQuery)(GLenum, GLuint) = nullptr;
static void (*pEndQuery)(GLenum) = nullptr;
static void (*pGetQueryObjectuiv)(GLuint, GLenum, GLuint*) = nullptr;
static int gActiveQuery = -1;
static void diagQueryPoll() {
  for (auto& q : gQueries) {
    if (!q.pending) continue;
    GLuint avail = 0, id = q.id;
    GLQ_SYNC(pGetQueryObjectuiv(id, GL_QUERY_RESULT_AVAILABLE, &avail));
    if (!avail) continue;
    GLuint ns = 0;
    GLQ_SYNC(pGetQueryObjectuiv(id, GL_QUERY_RESULT, &ns));
    (q.stage == 0 ? gDiagStats.gpuDrawMs : gDiagStats.gpuCompMs) += ns / 1e6;
    if (q.stage == 1) gDiagStats.gpuFrames++;
    q.pending = false;
  }
}
void diagQueryBegin(int stage) {
  if (!gDiag.query || gActiveQuery >= 0) return;
  if (gHasTimer < 0) {
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    gHasTimer = ext && strstr(ext, "GL_EXT_disjoint_timer_query") ? 1 : 0;
    // the extension's own entry points (core glBeginQuery does not take GL_TIME_ELAPSED: Mali crashed)
    pGenQueries = (void (*)(GLsizei, GLuint*))eglGetProcAddress("glGenQueriesEXT");
    pBeginQuery = (void (*)(GLenum, GLuint))eglGetProcAddress("glBeginQueryEXT");
    pEndQuery = (void (*)(GLenum))eglGetProcAddress("glEndQueryEXT");
    pGetQueryObjectuiv = (void (*)(GLuint, GLenum, GLuint*))eglGetProcAddress("glGetQueryObjectuivEXT");
    if (!pGenQueries || !pBeginQuery || !pEndQuery || !pGetQueryObjectuiv) gHasTimer = 0;
    // Mali (G57, MT6789) crashed in glGetQueryObjectuivEXT polling a result: no timer queries there
    const char* rn = (const char*)glGetString(GL_RENDERER);
    if (rn && strstr(rn, "Mali")) gHasTimer = 0;
    LOGI("GPU timer queries: %s", gHasTimer ? "yes" : "no");
  }
  if (!gHasTimer) return;
  diagQueryPoll();
  for (int i = 0; i < 16; i++) {
    if (gQueries[i].pending) continue;
    if (!gQueries[i].id) { GLuint id = 0; GLQ_SYNC(pGenQueries(1, &id)); gQueries[i].id = id; }
    gQueries[i].stage = stage;
    { GLuint id = gQueries[i].id; GLQ(pBeginQuery(kTimeElapsed, id)); }
    gActiveQuery = i;
    return;
  }
}
void diagQueryEnd() {
  if (gActiveQuery < 0) return;
  GLQ(pEndQuery(kTimeElapsed));
  gQueries[gActiveQuery].pending = true;
  gActiveQuery = -1;
}

// __host.diag({finish, query, noMsaa, invalidate, opaqueNoBlend, ring}) (debuggable builds)
static void H_diag(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  if (a[0]->IsObject()) {
    auto o = a[0].As<v8::Object>();
    auto get = [&](const char* k, bool* dst) {
      v8::Local<v8::Value> v;
      if (o->Get(ctx, v8str(iso, k)).ToLocal(&v) && !v->IsUndefined()) *dst = v->BooleanValue(iso);
    };
    bool msaa0 = gDiag.noMsaa;
    get("finish", &gDiag.finish); get("query", &gDiag.query); get("noMsaa", &gDiag.noMsaa);
    get("invalidate", &gDiag.invalidate); get("opaqueNoBlend", &gDiag.opaqueNoBlend); get("ring", &gDiag.ring);
    v8::Local<v8::Value> pv;
    if (o->Get(ctx, v8str(iso, "pacing")).ToLocal(&pv) && pv->IsNumber()) {
      int p = (int)num(ctx, pv);
      if (p != gDiag.pacing) { gDiag.pacing = p; applyFrameRate(); }
    }
    {
      int n0 = gDiag.jsNice, a0 = gDiag.affinity;
      if (o->Get(ctx, v8str(iso, "jsNice")).ToLocal(&pv) && pv->IsNumber()) gDiag.jsNice = (int)num(ctx, pv);
      if (o->Get(ctx, v8str(iso, "affinity")).ToLocal(&pv) && pv->IsNumber()) gDiag.affinity = (int)num(ctx, pv);
      if (o->Get(ctx, v8str(iso, "adpf")).ToLocal(&pv) && pv->IsNumber()) gDiag.adpf = (int)num(ctx, pv);
      if (n0 != gDiag.jsNice || a0 != gDiag.affinity) thrApply();
    }
    if (o->Get(ctx, v8str(iso, "glCheck")).ToLocal(&pv) && !pv->IsUndefined()) glq::gCheck = pv->BooleanValue(iso);
    if (o->Get(ctx, v8str(iso, "glThread")).ToLocal(&pv) && !pv->IsUndefined()) {
      bool on = pv->BooleanValue(iso);
      if (on != gDiag.glThread) {
        gDiag.glThread = on;
        c2dFlush();
        if (on) glq::start(gfxDisplay(), gfxContext()); else glq::stop();
        gRt->dirty = true;
      }
    }
    if (o->Get(ctx, v8str(iso, "scUsage")).ToLocal(&pv) && pv->IsNumber()) gDiag.scUsage = (int)num(ctx, pv);
    if (o->Get(ctx, v8str(iso, "scFast")).ToLocal(&pv) && !pv->IsUndefined()) {
      bool f = pv->BooleanValue(iso);
      if (f != gDiag.scFast) { gDiag.scFast = f; applySc(); }
    }
    if (o->Get(ctx, v8str(iso, "scTimeline")).ToLocal(&pv) && !pv->IsUndefined()) gDiag.scTimeline = pv->BooleanValue(iso);
    if (o->Get(ctx, v8str(iso, "scDefer")).ToLocal(&pv) && !pv->IsUndefined()) { gDiag.scDefer = pv->BooleanValue(iso); scApplyDeferred(); }
    if (o->Get(ctx, v8str(iso, "scFail")).ToLocal(&pv) && !pv->IsUndefined()) {
      bool f = pv->BooleanValue(iso);
      if (f != gDiag.scFail) { gDiag.scFail = f; applySc(); }
    }
    if (o->Get(ctx, v8str(iso, "sc")).ToLocal(&pv) && pv->IsNumber()) {
      int v = (int)num(ctx, pv);
      if (v != gDiag.sc) { gDiag.sc = v; applySc(); }
    }
    if (msaa0 != gDiag.noMsaa) {   // 2D canvases get their buffers again (contents are lost: the page redraws)
      for (auto& kv : gRt->canvases) if (kv.second->kind == CanvasKind::C2D) { canvasAllocate(kv.second.get()); c2dResetGLState(); }
      gRt->dirty = true;
    }
  }
  auto r = v8::Object::New(iso);
  r->Set(ctx, v8str(iso, "finish"), v8::Boolean::New(iso, gDiag.finish)).Check();
  r->Set(ctx, v8str(iso, "query"), v8::Boolean::New(iso, gDiag.query)).Check();
  r->Set(ctx, v8str(iso, "timerQuery"), v8::Integer::New(iso, gHasTimer)).Check();
  r->Set(ctx, v8str(iso, "noMsaa"), v8::Boolean::New(iso, gDiag.noMsaa)).Check();
  r->Set(ctx, v8str(iso, "invalidate"), v8::Boolean::New(iso, gDiag.invalidate)).Check();
  r->Set(ctx, v8str(iso, "opaqueNoBlend"), v8::Boolean::New(iso, gDiag.opaqueNoBlend)).Check();
  r->Set(ctx, v8str(iso, "ring"), v8::Boolean::New(iso, gDiag.ring)).Check();
  r->Set(ctx, v8str(iso, "pacing"), v8::Integer::New(iso, gDiag.pacing)).Check();
  r->Set(ctx, v8str(iso, "vsyncMs"), v8::Number::New(iso, gVsyncMs)).Check();
  r->Set(ctx, v8str(iso, "sc"), v8::Integer::New(iso, gDiag.sc)).Check();
  r->Set(ctx, v8str(iso, "scDefer"), v8::Boolean::New(iso, gDiag.scDefer)).Check();
  r->Set(ctx, v8str(iso, "scFast"), v8::Boolean::New(iso, gDiag.scFast)).Check();
  r->Set(ctx, v8str(iso, "fastDisplay"), v8::Boolean::New(iso, gFastDisplay)).Check();
  r->Set(ctx, v8str(iso, "jsNice"), v8::Integer::New(iso, gDiag.jsNice)).Check();
  r->Set(ctx, v8str(iso, "affinity"), v8::Integer::New(iso, gDiag.affinity)).Check();
  r->Set(ctx, v8str(iso, "adpf"), v8::Integer::New(iso, gDiag.adpf)).Check();
  r->Set(ctx, v8str(iso, "glThread"), v8::Boolean::New(iso, gDiag.glThread)).Check();
  r->Set(ctx, v8str(iso, "threads"), v8str(iso, thrDescribe().c_str())).Check();
  r->Set(ctx, v8str(iso, "scSupported"), v8::Boolean::New(iso, scSupported())).Check();
  r->Set(ctx, v8str(iso, "scActive"), v8::Boolean::New(iso, scActive())).Check();
  a.GetReturnValue().Set(r);
}

static void H_stats(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  auto o = v8::Object::New(iso);
  o->Set(ctx, v8str(iso, "frames"), v8::Number::New(iso, gStats.frames)).Check();
  o->Set(ctx, v8str(iso, "composites"), v8::Number::New(iso, gStats.composites)).Check();
  o->Set(ctx, v8str(iso, "frameMs"), v8::Number::New(iso, gStats.frameMs)).Check();
  o->Set(ctx, v8str(iso, "compositeMs"), v8::Number::New(iso, gStats.compositeMs)).Check();
  o->Set(ctx, v8str(iso, "cpuFrame"), v8::Number::New(iso, gStats.cpuFrame)).Check();
  o->Set(ctx, v8str(iso, "cpuJs"), v8::Number::New(iso, gStats.cpuJs)).Check();
  o->Set(ctx, v8str(iso, "cpuMicro"), v8::Number::New(iso, gStats.cpuMicro)).Check();
  o->Set(ctx, v8str(iso, "cpuComposite"), v8::Number::New(iso, gStats.cpuComposite)).Check();
  o->Set(ctx, v8str(iso, "threadCpu"), v8::Number::New(iso, cpuMs())).Check();
  o->Set(ctx, v8str(iso, "webglRestores"), v8::Number::New(iso, gWebglRestores)).Check();
  o->Set(ctx, v8str(iso, "renderFrames"), v8::Number::New(iso, gStats.renderFrames)).Check();
  o->Set(ctx, v8str(iso, "cpuRender"), v8::Number::New(iso, gStats.cpuRender)).Check();
  o->Set(ctx, v8str(iso, "slow8"), v8::Number::New(iso, gStats.slow8)).Check();
  o->Set(ctx, v8str(iso, "canvasSize"), v8::Number::New(iso, gStats.canvasSize)).Check();
  o->Set(ctx, v8str(iso, "canvasSameSize"), v8::Number::New(iso, gStats.canvasSameSize)).Check();
  o->Set(ctx, v8str(iso, "slow12"), v8::Number::New(iso, gStats.slow12)).Check();
  o->Set(ctx, v8str(iso, "wallMax"), v8::Number::New(iso, gStats.wallMax)).Check();
  o->Set(ctx, v8str(iso, "paced"), v8::Number::New(iso, gStats.paced)).Check();
  o->Set(ctx, v8str(iso, "empty"), v8::Number::New(iso, gStats.empty)).Check();
  o->Set(ctx, v8str(iso, "lagP50"), v8::Number::New(iso, lagPct(0.5))).Check();
  o->Set(ctx, v8str(iso, "lagP90"), v8::Number::New(iso, lagPct(0.9))).Check();
  o->Set(ctx, v8str(iso, "lagP99"), v8::Number::New(iso, lagPct(0.99))).Check();
  {
    v8::HeapStatistics hs;
    iso->GetHeapStatistics(&hs);
    o->Set(ctx, v8str(iso, "heapUsed"), v8::Number::New(iso, (double)hs.used_heap_size())).Check();
#if V8_MAJOR_VERSION >= 12
    o->Set(ctx, v8str(iso, "heapAllocated"), v8::Number::New(iso, (double)hs.total_allocated_bytes())).Check();
#endif
    o->Set(ctx, v8str(iso, "gcMinor"), v8::Number::New(iso, gGc.minor)).Check();
    o->Set(ctx, v8str(iso, "gcMajor"), v8::Number::New(iso, gGc.major)).Check();
    o->Set(ctx, v8str(iso, "gcMs"), v8::Number::New(iso, gGc.ms)).Check();
  }
  {
    auto dg = v8::Object::New(iso);
    const DiagStats& s = gDiagStats;
    std::pair<const char*, double> f[] = {{"frames", s.frames}, {"jsMs", s.jsMs}, {"drawFinishMs", s.drawFinishMs}, {"compMs", s.compMs},
                                          {"compFinishMs", s.compFinishMs}, {"swapMs", s.swapMs}, {"gpuDrawMs", s.gpuDrawMs},
                                          {"gpuCompMs", s.gpuCompMs}, {"gpuFrames", s.gpuFrames}, {"invalidated", s.invalidated}, {"unsafe", s.unsafe}};
    for (auto& kv : f) dg->Set(ctx, v8str(iso, kv.first), v8::Number::New(iso, kv.second)).Check();
    ScStats ss = scStats(a.Length() > 0 && a[0]->BooleanValue(iso));
    glq::Stats qs = glq::stats(a.Length() > 0 && a[0]->BooleanValue(iso));
    std::pair<const char*, double> q[] = {{"glCmds", qs.cmds}, {"glSyncs", qs.syncs}, {"glChunks", qs.chunks}, {"glBytes", qs.bytes},
                                          {"glExecMs", qs.execMs}, {"glWaitMs", qs.waitMs}, {"glFrameWaits", qs.frameWaits}};
    for (auto& kv : q) dg->Set(ctx, v8str(iso, kv.first), v8::Number::New(iso, kv.second)).Check();
    std::pair<const char*, double> g[] = {{"scTxns", ss.txns}, {"scBuffers", ss.buffers}, {"scMs", ss.ms}, {"scForced", ss.releaseWaits}, {"adpfReports", adpfReports()}};
    for (auto& kv : g) dg->Set(ctx, v8str(iso, kv.first), v8::Number::New(iso, kv.second)).Check();
    o->Set(ctx, v8str(iso, "diag"), dg).Check();
  }
  bool reset = a.Length() > 0 && a[0]->BooleanValue(iso);
  CompStats cs = compStats(reset);
  o->Set(ctx, v8str(iso, "compositorFrames"), v8::Number::New(iso, cs.frames)).Check();
  o->Set(ctx, v8str(iso, "compositorMs"), v8::Number::New(iso, cs.ms)).Check();
  if (reset) { gStats = {}; gGc = {}; gDiagStats = {}; for (auto& v : gLagHist) v = 0; }
  a.GetReturnValue().Set(o);
}

static void callStaticV(const char* name, const char* sig, ...) {
  JNIEnv* e = env();
  jmethodID m = hostMethod(e, name, sig);
  va_list ap;
  va_start(ap, sig);
  e->CallStaticVoidMethodV(gRt->host, m, ap);
  va_end(ap);
  if (e->ExceptionCheck()) { e->ExceptionDescribe(); e->ExceptionClear(); }
}

static void H_requestFrame(const v8::FunctionCallbackInfo<v8::Value>& a) { callStaticV("requestFrame", "()V"); }

// Something visible changed outside an animation frame (timer, input, network): like a browser,
// it is shown with the next vsync's frame rather than with a swap of its own.
static bool gCompositeRequested = false;
static void requestComposite() {
  if (gCompositeRequested) return;
  gCompositeRequested = true;
  callStaticV("requestFrame", "()V");
}
static void H_setWake(const v8::FunctionCallbackInfo<v8::Value>& a) {
  callStaticV("setWake", "(D)V", (jdouble)num(a.GetIsolate()->GetCurrentContext(), a[0], -1));
}

static jbyteArray bytesOf(JNIEnv* e, v8::Isolate* iso, v8::Local<v8::Value> v) {
  if (v->IsArrayBuffer()) {
    auto ab = v.As<v8::ArrayBuffer>();
    jbyteArray b = e->NewByteArray((jsize)ab->ByteLength());
    e->SetByteArrayRegion(b, 0, (jsize)ab->ByteLength(), (const jbyte*)abData(ab));
    return b;
  }
  if (v->IsArrayBufferView()) {
    auto view = v.As<v8::ArrayBufferView>();
    std::vector<uint8_t> tmp(view->ByteLength());
    view->CopyContents(tmp.data(), tmp.size());
    jbyteArray b = e->NewByteArray((jsize)tmp.size());
    e->SetByteArrayRegion(b, 0, (jsize)tmp.size(), (const jbyte*)tmp.data());
    return b;
  }
  if (v->IsString()) {
    std::string s = str(iso, v);
    jbyteArray b = e->NewByteArray((jsize)s.size());
    e->SetByteArrayRegion(b, 0, (jsize)s.size(), (const jbyte*)s.data());
    return b;
  }
  return nullptr;
}

// Asynchronous file read (XHR to stored files): Host.readFileAsync(id, path) -> nFileDone
static void H_readFileAsync(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  std::string rel = str(iso, a[1]);
  if (!safeRel(rel)) rel = "\x01";   // Java answers 404 for this
  jstring p = jstr(e, rel);
  callStaticV("readFileAsync", "(ILjava/lang/String;)V", (jint)num(iso->GetCurrentContext(), a[0]), p);
  e->DeleteLocalRef(p);
}
// HTTP(S) to the allowed online hosts: Host.http(id, method, url, headers "k: v\n...", body|null)
static void H_http(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring m = jstr(e, str(iso, a[1])), u = jstr(e, str(iso, a[2])), h = jstr(e, str(iso, a[3]));
  jbyteArray body = a[4]->IsNullOrUndefined() ? nullptr : bytesOf(e, iso, a[4]);
  callStaticV("http", "(ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;[B)V", (jint)num(iso->GetCurrentContext(), a[0]), m, u, h, body);
  e->DeleteLocalRef(m); e->DeleteLocalRef(u); e->DeleteLocalRef(h);
  if (body) e->DeleteLocalRef(body);
}
static void H_decodeImage(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jbyteArray b = bytesOf(e, iso, a[1]);
  callStaticV("decodeImage", "(I[B)V", (jint)num(iso->GetCurrentContext(), a[0]), b);
  if (b) e->DeleteLocalRef(b);
}
static void H_wsOpen(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring u = jstr(e, str(iso, a[1]));
  callStaticV("wsOpen", "(ILjava/lang/String;)V", (jint)num(iso->GetCurrentContext(), a[0]), u);
  e->DeleteLocalRef(u);
}
static void H_wsSend(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring d = jstr(e, str(iso, a[1]));
  callStaticV("wsSend", "(ILjava/lang/String;)V", (jint)num(iso->GetCurrentContext(), a[0]), d);
  e->DeleteLocalRef(d);
}
static void H_wsClose(const v8::FunctionCallbackInfo<v8::Value>& a) {
  callStaticV("wsClose", "(I)V", (jint)num(a.GetIsolate()->GetCurrentContext(), a[0]));
}
static void H_saveCookies(const v8::FunctionCallbackInfo<v8::Value>& a) {
  JNIEnv* e = env();
  jstring s = jstr(e, str(a.GetIsolate(), a[0]));
  callStaticV("saveCookies", "(Ljava/lang/String;)V", s);
  e->DeleteLocalRef(s);
}
static void H_navigate(const v8::FunctionCallbackInfo<v8::Value>& a) {
  JNIEnv* e = env();
  jstring s = jstr(e, str(a.GetIsolate(), a[0]));
  callStaticV("navigate", "(Ljava/lang/String;)V", s);
  e->DeleteLocalRef(s);
}
// Blocking dialogs, like the WebView's: kind 0 alert, 1 confirm, 2 prompt.
static void H_dialog(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring msg = jstr(e, str(iso, a[1])), def = jstr(e, a[2]->IsNullOrUndefined() ? "" : str(iso, a[2]));
  jmethodID m = hostMethod(e, "dialog", "(ILjava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
  jstring r = (jstring)e->CallStaticObjectMethod(gRt->host, m, (jint)num(iso->GetCurrentContext(), a[0]), msg, def);
  if (e->ExceptionCheck()) { e->ExceptionDescribe(); e->ExceptionClear(); }
  if (r) a.GetReturnValue().Set(v8str(iso, fromJ(e, r).c_str())); else a.GetReturnValue().SetNull();
  e->DeleteLocalRef(msg); e->DeleteLocalRef(def);
  if (r) e->DeleteLocalRef(r);
}

// Canvases
static void H_canvasCreate(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto c = std::make_unique<Canvas>();
  c->id = gRt->nextCanvas++;
  int id = c->id;
  gRt->canvases[id] = std::move(c);
  a.GetReturnValue().Set(id);
}
static void H_canvasSize(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto ctx = a.GetIsolate()->GetCurrentContext();
  Canvas* c = canvasById((int)num(ctx, a[0]));
  if (!c) return;
  double wd = num(ctx, a[1], 300), hd = num(ctx, a[2], 150);
  if (!(wd >= 0)) wd = 0;
  if (!(hd >= 0)) hd = 0;
  // like a browser over its limits: a canvas this large gets no bitmap (draws nothing)
  if (wd > kMaxCanvasSide || hd > kMaxCanvasSide || wd * hd > kMaxCanvasPixels) wd = hd = 0;
  int w = (int)wd, h = (int)hd;
  gStats.canvasSize++;
  if (c->kind != CanvasKind::None && w == c->w && h == c->h) gStats.canvasSameSize++;
  // Setting width/height always resets the bitmap (like the HTML spec), even to the same size.
  c->w = w;
  c->h = h;
  if (c->kind != CanvasKind::None) {
    canvasAllocate(c);
    if (c->kind == CanvasKind::WebGL) webglBeginCanvasUse(c);
    else c2dResetGLState();
    gRt->dirty = true;
  }
}
// A canvas' context (2D or WebGL state) and GL resources.
static void freeCanvas(Canvas* c) {
  canvasFree(c);
  if (c->kind == CanvasKind::C2D) c2dDestroy(c->ctx);
  else if (c->kind == CanvasKind::WebGL) webglDestroy(c->ctx);
  c->ctx = nullptr;
}
// canvasFree(id): the canvas element was collected (FinalizationRegistry in the prelude)
static void H_canvasFree(const v8::FunctionCallbackInfo<v8::Value>& a) {
  int id = (int)num(a.GetIsolate()->GetCurrentContext(), a[0]);
  Canvas* c = canvasById(id);
  if (!c) return;
  for (auto& l : gRt->layers) if (l.canvas == id) return;   // still shown
  freeCanvas(c);
  gRt->canvases.erase(id);
}
// getContext(canvasId, '2d'|'webgl') -> native context object (or null)
static void H_getContext(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* c = canvasById((int)num(ctx, a[0]));
  std::string kind = str(iso, a[1]);
  if (!c) { a.GetReturnValue().SetNull(); return; }
  if (kind == "2d") {
    if (c->kind == CanvasKind::WebGL) { a.GetReturnValue().SetNull(); return; }
    if (c->kind == CanvasKind::None) { c->kind = CanvasKind::C2D; canvasAllocate(c); c->ctx = c2dCreate(c); }
  } else if (kind == "webgl" || kind == "experimental-webgl") {
    if (c->kind == CanvasKind::C2D) { a.GetReturnValue().SetNull(); return; }
    if (c->kind == CanvasKind::None) { c->kind = CanvasKind::WebGL; canvasAllocate(c); c->ctx = webglCreate(c); }
  } else {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(true);
}
// The compositor's layer list in CSS pixels, bottom to top: [canvasId, x, y, w, h, ...]
static void H_setLayers(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto ctx = a.GetIsolate()->GetCurrentContext();
  if (!a[0]->IsArray()) return;
  auto arr = a[0].As<v8::Array>();
  for (auto& l : gRt->layers) { Canvas* c = canvasById(l.canvas); if (c) c->inLayers = false; }
  gRt->layers.clear();
  for (uint32_t i = 0; i + 4 < arr->Length(); i += 5) {
    Layer l;
    l.canvas = (int)num(ctx, arr->Get(ctx, i).ToLocalChecked());
    l.x = (float)num(ctx, arr->Get(ctx, i + 1).ToLocalChecked());
    l.y = (float)num(ctx, arr->Get(ctx, i + 2).ToLocalChecked());
    l.w = (float)num(ctx, arr->Get(ctx, i + 3).ToLocalChecked());
    l.h = (float)num(ctx, arr->Get(ctx, i + 4).ToLocalChecked());
    gRt->layers.push_back(l);
    Canvas* c = canvasById(l.canvas);
    if (c) c->inLayers = true;
  }
  gRt->layersChanged = true;
  gRt->dirty = true;
}
static void H_imageInfo(const v8::FunctionCallbackInfo<v8::Value>& a) {
  Image* im = imageById((int)num(a.GetIsolate()->GetCurrentContext(), a[0]));
  if (!im) { a.GetReturnValue().SetNull(); return; }
  a.GetReturnValue().Set(im->w * 65536 + im->h);
}
static void H_imageFree(const v8::FunctionCallbackInfo<v8::Value>& a) {
  int id = (int)num(a.GetIsolate()->GetCurrentContext(), a[0]);
  Image* im = imageById(id);
  if (!im) return;
  if (im->premulTex) glDeleteTextures(1, &im->premulTex);
  gRt->images.erase(id);
}
// Debug: V8 CPU profile of the JS thread (self time by function), for finding hot spots.
static v8::CpuProfiler* gProfiler = nullptr;
static void H_profStart(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (!gProfiler) { gProfiler = v8::CpuProfiler::New(iso); gProfiler->SetSamplingInterval(250); }
  gProfiler->StartProfiling(v8str(iso, "p"), true);
}
static void collect(const v8::CpuProfileNode* n, std::map<std::string, int>& self, v8::Isolate* iso) {
  std::string key = str(iso, n->GetFunctionName());
  if (key.empty()) key = "(anonymous)";
  std::string url = n->GetScriptResourceNameStr();
  size_t sl = url.rfind('/');
  if (sl != std::string::npos) url = url.substr(sl + 1);
  key += " " + url + ":" + std::to_string(n->GetLineNumber());
  self[key] += n->GetHitCount();
  for (int i = 0; i < n->GetChildrenCount(); i++) collect(n->GetChild(i), self, iso);
}
static void H_profStop(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (!gProfiler) return;
  v8::CpuProfile* p = gProfiler->StopProfiling(v8str(iso, "p"));
  if (!p) return;
  std::map<std::string, int> self;
  collect(p->GetTopDownRoot(), self, iso);
  std::vector<std::pair<int, std::string>> v;
  int total = 0;
  for (auto& kv : self) { v.push_back({kv.second, kv.first}); total += kv.second; }
  std::sort(v.rbegin(), v.rend());
  double ms = (p->GetEndTime() - p->GetStartTime()) / 1000.0;
  // self time by script too: three.min.js, dya.js, the prelude, natives (no script), ...
  std::map<std::string, int> byScript;
  for (auto& kv : self) {
    size_t sp = kv.first.rfind(' ');
    std::string sc = sp == std::string::npos ? kv.first : kv.first.substr(sp + 1);
    size_t colon = sc.rfind(':');
    if (colon != std::string::npos) sc = sc.substr(0, colon);
    if (sc.empty()) sc = kv.first.rfind("(", 0) == 0 ? kv.first.substr(0, kv.first.find(')') + 1) : "(native)";
    byScript[sc] += kv.second;
  }
  int top = a.Length() > 0 ? (int)num(iso->GetCurrentContext(), a[0], 60) : 60;
  std::ostringstream o;
  o << "samples " << total << " over " << ms << " ms\n";
  for (auto& kv : byScript) o << "#script\t" << kv.second << "\t" << kv.first << "\n";
  for (size_t i = 0; i < v.size() && (int)i < top; i++) o << v[i].first << "\t" << v[i].second << "\n";
  p->Delete();
  a.GetReturnValue().Set(v8str(iso, o.str().c_str()));
}

static void H_randomBytes(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!a[0]->IsArrayBufferView()) return;
  auto v = a[0].As<v8::ArrayBufferView>();
  arc4random_buf(viewData(v), v->ByteLength());
}
static void H_decodeAudio(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jbyteArray b = bytesOf(e, iso, a[1]);
  callStaticV("decodeAudio", "(II[B)V", (jint)num(iso->GetCurrentContext(), a[0]), (jint)gAudioGen.load(), b);
  if (b) e->DeleteLocalRef(b);
}
static void H_webglSetAlpha(const v8::FunctionCallbackInfo<v8::Value>& a) {
  Canvas* c = canvasById((int)num(a.GetIsolate()->GetCurrentContext(), a[0]));
  if (!c) return;
  bool opaque = !a[1]->BooleanValue(a.GetIsolate());
  if (c->opaque == opaque) return;
  c->opaque = opaque;
  // alpha:false drawing buffers have no alpha channel (DST_ALPHA reads 1, like the browser's)
  canvasAllocate(c);
  webglBeginCanvasUse(c);
}
static void H_utf8Decode(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (!a[0]->IsArrayBufferView() && !a[0]->IsArrayBuffer()) { a.GetReturnValue().Set(v8str(iso, "")); return; }
  std::vector<char> tmp;
  if (a[0]->IsArrayBuffer()) {
    auto ab = a[0].As<v8::ArrayBuffer>();
    tmp.assign((char*)abData(ab), (char*)abData(ab) + ab->ByteLength());
  } else {
    auto v = a[0].As<v8::ArrayBufferView>();
    tmp.resize(v->ByteLength());
    v->CopyContents(tmp.data(), tmp.size());
  }
  a.GetReturnValue().Set(v8::String::NewFromUtf8(iso, tmp.data(), v8::NewStringType::kNormal, (int)tmp.size()).ToLocalChecked());
}
static void H_utf8Encode(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::string s = str(iso, a[0]);
  auto ab = v8::ArrayBuffer::New(iso, s.size());
  memcpy(abData(ab), s.data(), s.size());
  a.GetReturnValue().Set(v8::Uint8Array::New(ab, 0, s.size()));
}

// ---------------------------------------------------------------- compositing

// Hands the visible canvases to the compositor thread (which draws and swaps on its own).
static void composite() {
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
      if (!ahb) { canvasRelease(c, r); f.refs.pop_back(); continue; }
      sl.push_back({r, ahb, c->w > 0 ? c->w : 1, c->h > 0 ? c->h : 1, l.x * d, l.y * d, l.w * d, l.h * d,
                    c->kind == CanvasKind::WebGL && c->opaque});
      c->changed = false;
    }
    webglRestoreState();
    diagQueryEnd();
    // pacing 3 on a fast display: the next vsync has no frame, the transaction goes then
    bool defer = gDiag.scDefer && gDiag.pacing == 3 && gVsyncMs > 0 && gVsyncMs < 8.5;
    if (defer) callStaticV("requestFrame", "()V");   // a vsync callback comes to apply it
    for (auto& r : scPresent(sl, defer)) { Canvas* rc = canvasById(r.canvas); if (rc) canvasRelease(rc, r); }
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
      if (!c || c->kind == CanvasKind::None || !c->tex || l.w <= 0 || l.h <= 0) continue;
      GLuint tex;
      if (c->kind == CanvasKind::C2D) { canvasResolve(c); tex = c->tex; }   // drawn in order: no copy needed
      else tex = canvasPresent(c, &f.refs);   // WebGL keeps its buffer swap (cleared after it is shown)
      if (!tex) continue;
      f.layers.push_back({tex, l.x * d, l.y * d, l.w * d, l.h * d, c->kind == CanvasKind::WebGL && c->opaque});
      c->changed = false;
    }
    webglRestoreState();
    compDrawInline(f);
    for (auto& r : f.refs) { Canvas* rc = canvasById(r.canvas); if (rc) canvasRelease(rc, r); }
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

static void afterTask() {
  gRt->iso->PerformMicrotaskCheckpoint();
  while (v8::platform::PumpMessageLoop(gPlatform.get(), gRt->iso)) {}
  glq::flush();   // GL thread: what the task recorded starts now
}

// ---------------------------------------------------------------- JNI

extern "C" {

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) { gVm = vm; return JNI_VERSION_1_6; }

#define RTFN(name) Java_jp_dya_offline_rt_NativeRuntime_##name

// Frees everything nCreate made (also after it failed half way).
static void destroyRuntime(JNIEnv* e) {
  if (gDiag.glThread) { c2dFlush(); glq::stop(); gDiag.glThread = false; }
  scSetWindow(nullptr);
  adpfClose();
  if (gWindow) { ANativeWindow_release(gWindow); gWindow = nullptr; }
  gLastVsync = gVsyncMs = gLastRun = 0;
  gFastDisplay = false;
  if (!gRt) { gfxDestroy(); return; }
  auto iso = gRt->iso;
  audioReset();
  for (auto& kv : gRt->canvases) {   // contexts (GL resources go with the context below)
    Canvas* c = kv.second.get();
    if (c->kind == CanvasKind::C2D) c2dDestroy(c->ctx);
    else if (c->kind == CanvasKind::WebGL) webglDestroy(c->ctx);
    c->ctx = nullptr;
  }
  gRt->canvases.clear();
  gRt->images.clear();
  webglReset();
  c2dReset();
  if (gProfiler) { gProfiler->Dispose(); gProfiler = nullptr; }
  if (iso) {
    {
      v8::HandleScope hs(iso);
      gRt->rtObj.Reset();
      if (!gRt->ctx.IsEmpty()) v8::Local<v8::Context>::New(iso, gRt->ctx)->Exit();
    }
    gRt->ctx.Reset();
    iso->Exit();
    iso->Dispose();
  }
  delete gRt->allocator;
  gfxDestroy();
  if (gRt->host) e->DeleteGlobalRef(gRt->host);
  gMethods.clear();
  delete gRt;
  gRt = nullptr;
}

JNIEXPORT jboolean JNICALL RTFN(nCreate)(JNIEnv* e, jclass, jobject assets, jstring siteDir, jfloat density, jstring boot) {
  // One runtime per process: a previous one that is still alive (its thread blocked) is not
  // reused from another thread; the caller falls back to the WebView.
  if (gRt) { LOGE("a previous runtime is still running"); return JNI_FALSE; }
  {
    // debuggable builds: `adb shell setprop debug.dyart.failinit 1` makes the start fail (tests
    // the fallback to the WebView)
    std::string bj = fromJ(e, boot);
    char v[PROP_VALUE_MAX] = {0};
    if (bj.find("\"debug\":true") != std::string::npos && __system_property_get("debug.dyart.failinit", v) > 0 && v[0] == '1') {
      LOGE("start failure forced (debug.dyart.failinit)");
      return JNI_FALSE;
    }
  }
  AAssetManager* am = AAssetManager_fromJava(e, assets);
  if (!gPlatform) {
#ifndef DYA_V8_BUILTIN_SNAPSHOT   // the prebuilt V8 reads its startup snapshot from the assets
#if defined(__aarch64__)
    const char* snapPath = "v8/arm64-v8a/snapshot_blob.bin";
#else
    const char* snapPath = "v8/x86_64/snapshot_blob.bin";
#endif
    static std::string snap = readAsset(am, snapPath);
    if (snap.empty()) { LOGE("missing %s", snapPath); return JNI_FALSE; }
    gSnapshot.data = snap.data();
    gSnapshot.raw_size = (int)snap.size();
    v8::V8::SetSnapshotDataBlob(&gSnapshot);
#endif
    {
      // debuggable builds: `adb shell setprop debug.dyart.v8flags "--flag ..."` (measurements)
      std::string bj = fromJ(e, boot);
      char f[PROP_VALUE_MAX] = {0};
      if (bj.find("\"debug\":true") != std::string::npos && __system_property_get("debug.dyart.v8flags", f) > 0) {
        LOGI("V8 flags: %s", f);
        v8::V8::SetFlagsFromString(f);
      }
    }
    // debuggable builds, boot "diag" (am start --es dyart_diag '{...}'): v8workers, the size of
    // V8's worker pool (0: V8's default, cores - 1). (V8 names its workers "V8 DefaultWorker".)
    int workers = 0;
    {
      std::string bj = fromJ(e, boot);
      size_t k = bj.find("\"v8workers\":");
      if (bj.find("\"debug\":true") != std::string::npos && k != std::string::npos) workers = atoi(bj.c_str() + k + 12);
    }
    gPlatform = v8::platform::NewDefaultPlatform(workers);
    if (workers) LOGI("V8 workers: %d", workers);
    v8::V8::InitializePlatform(gPlatform.get());
    v8::V8::Initialize();
  }
  if (!gfxInitContext()) { gfxDestroy(); return JNI_FALSE; }
  gRt = new Runtime();
  gRt->vm = gVm;
  jclass hc = e->FindClass("jp/dya/offline/rt/Host");
  gRt->host = (jclass)e->NewGlobalRef(hc);
  gRt->density = density;
  gRt->siteDir = fromJ(e, siteDir);
  gRt->t0 = monoMs();
  v8::Isolate::CreateParams p;
  p.array_buffer_allocator = gRt->allocator = v8::ArrayBuffer::Allocator::NewDefaultAllocator();
  gRt->iso = v8::Isolate::New(p);
  gRt->iso->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
  gRt->iso->Enter();
  v8::HandleScope hs(gRt->iso);
  auto ctx = v8::Context::New(gRt->iso);
  gRt->ctx.Reset(gRt->iso, ctx);
  ctx->Enter();
  auto iso = gRt->iso;
  std::string bootJson = fromJ(e, boot);
  gDebugLog = bootJson.find("\"debug\":true") != std::string::npos;
  auto host = v8::Object::New(iso);
  setFn(iso, host, "log", H_log);
  setFn(iso, host, "now", H_now);
  setFn(iso, host, "wallNow", H_wallNow);
  setFn(iso, host, "readText", H_readText);
  setFn(iso, host, "readBinary", H_readBinary);
  setFn(iso, host, "eval", H_eval);
  setFn(iso, host, "requestFrame", H_requestFrame);
  setFn(iso, host, "setWake", H_setWake);
  setFn(iso, host, "readFileAsync", H_readFileAsync);
  setFn(iso, host, "http", H_http);
  setFn(iso, host, "decodeImage", H_decodeImage);
  setFn(iso, host, "wsOpen", H_wsOpen);
  setFn(iso, host, "wsSend", H_wsSend);
  setFn(iso, host, "wsClose", H_wsClose);
  setFn(iso, host, "saveCookies", H_saveCookies);
  setFn(iso, host, "navigate", H_navigate);
  setFn(iso, host, "dialog", H_dialog);
  setFn(iso, host, "canvasCreate", H_canvasCreate);
  setFn(iso, host, "canvasSize", H_canvasSize);
  setFn(iso, host, "canvasFree", H_canvasFree);
  setFn(iso, host, "getContext", H_getContext);
  setFn(iso, host, "setLayers", H_setLayers);
  setFn(iso, host, "imageInfo", H_imageInfo);
  setFn(iso, host, "imageFree", H_imageFree);
  setFn(iso, host, "utf8Decode", H_utf8Decode);
  setFn(iso, host, "utf8Encode", H_utf8Encode);
  setFn(iso, host, "randomBytes", H_randomBytes);
  if (gDebugLog) {   // measurement hooks: debuggable builds only
    setFn(iso, host, "stats", H_stats);
    setFn(iso, host, "profStart", H_profStart);
    setFn(iso, host, "profStop", H_profStop);
    setFn(iso, host, "diag", H_diag);
    iso->AddGCPrologueCallback(gcStart);
    iso->AddGCEpilogueCallback(gcEnd);
  }
  setFn(iso, host, "decodeAudio", H_decodeAudio);
  setFn(iso, host, "webglSetAlpha", H_webglSetAlpha);
  installWebGL(iso, host);
  installCanvas2D(iso, host);
  installAudio(iso, host);
  ctx->Global()->Set(ctx, v8str(iso, "__host"), host).Check();
  // boot parameters (JSON) for the prelude
  ctx->Global()->Set(ctx, v8str(iso, "__boot"), v8str(iso, bootJson.c_str())).Check();
  std::string prelude = readAsset(am, "runtime/prelude.js");
  v8::Local<v8::Value> rtv;
  if (prelude.empty() || !runScript(prelude, "dya-runtime/prelude.js") ||
      !ctx->Global()->Get(ctx, v8str(iso, "__rt")).ToLocal(&rtv) || !rtv->IsObject()) {
    LOGE("prelude failed");
    destroyRuntime(e);
    return JNI_FALSE;
  }
  gRt->rtObj.Reset(iso, rtv.As<v8::Object>());
  thrSet(0, gettid());
  // SurfaceControl presentation (default): hardware-buffer canvases where the device can show them
  gfxSetScBuffers(gDiag.sc == 1 && scSupported() && gfxRgbxOpaque());
  // debuggable builds: switches given at start (boot "diag")
  if (gDebugLog && bootJson.find("\"diag\":{") != std::string::npos)
    runScript("{const d=JSON.parse(__boot).diag; __host.log(JSON.stringify(__host.diag(d)));}", "dya-runtime/boot-diag.js");
  // The page cannot reach the host interface: the prelude keeps its own references. (Debuggable
  // builds keep them on the global for the debug channel's measurements.)
  if (!gDebugLog) {
    for (const char* k : {"__host", "__boot", "__rt"}) (void)ctx->Global()->Delete(ctx, v8str(iso, k));
  }
  return JNI_TRUE;
}

// Loads the page: runs the scripts of m.html in order, then fires load.
JNIEXPORT void JNICALL RTFN(nStart)(JNIEnv* e, jclass) {
  if (!gRt) return;
  v8::HandleScope hs(gRt->iso);
  callRt("start", 0, nullptr);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT void JNICALL RTFN(nSurface)(JNIEnv* e, jclass, jobject surface) {
  if (!gRt) return;
  ANativeWindow* win = surface ? ANativeWindow_fromSurface(e, surface) : nullptr;
  if (scActive()) { scSetWindow(nullptr); releaseDone(compTakeDone(false)); }
  glq::finish(false);   // the GL thread is done with the old window
  compSetWindow(win);
  if (gWindow) ANativeWindow_release(gWindow);
  gWindow = win;   // kept for the frame rate request and SurfaceControl
  applyFrameRate();
  if (win && gfxScBuffers() && compHasWindow() && scSetWindow(win)) compClearWindow();
  gRt->dirty = true;
  if (win) {
    v8::HandleScope hs(gRt->iso);
    composite();
  }
}

// The coming frame's vsync id (API 33+, 0 otherwise): SurfaceControl transactions carry it.
JNIEXPORT void JNICALL RTFN(nVsync)(JNIEnv* e, jclass, jlong vsyncId, jlong expectedPresentNs) { scSetVsync(vsyncId); }

// One Choreographer frame: runs requestAnimationFrame callbacks; returns true if more are pending.
JNIEXPORT jint JNICALL RTFN(nFrame)(JNIEnv* e, jclass, jdouble ts) {
  if (!gRt) return 0;
  // vsync period: the shortest interval between consecutive frame times seen lately
  if (gLastVsync > 0) {
    double dv = ts - gLastVsync;
    if (dv > 2 && dv < 50) gVsyncMs = gVsyncMs <= 0 ? dv : std::min(dv, gVsyncMs * 1.002);
  }
  gLastVsync = ts;
  {
    bool fast = gVsyncMs > 0 && gVsyncMs < 9.5;
    if (fast != gFastDisplay) { gFastDisplay = fast; if (gDiag.sc == 1 && !gDiag.scFast) { v8::HandleScope hs(gRt->iso); applySc(); } }
  }
  bool skip = gDiag.pacing == 1 && gVsyncMs > 0 && gVsyncMs < 10 && gLastRun > 0 && ts - gLastRun < gVsyncMs * 1.5;
  if (gDiag.pacing == 3 && gLastDrew && gVsyncMs > 0 && gVsyncMs < 8.5 && ts - gLastRun < gVsyncMs * 1.5) skip = true;
  if (skip) {
    double ts0 = monoMs();
    scApplyDeferred();   // the frame drawn on the previous vsync
    gStats.paced++;   // this vsync gets no animation frame; anything already changed is still shown
    gCompositeRequested = false;
    if (gRt->dirty) { v8::HandleScope hs(gRt->iso); composite(); }
    adpfFrame(false, monoMs() - ts0, gVsyncMs);
    return 1 | (gDiag.adpf != 0 ? 4 : 0);
  }
  scApplyDeferred();
  gLastRun = ts;
  gLastDrew = false;
  gCompositeRequested = false;
  v8::HandleScope hs(gRt->iso);
  {
    double lag = monoMs() - ts;   // how late this frame's callbacks start after the vsync
    int b = (int)(lag * 2);
    if (b < 0) b = 0;
    if (b > 199) b = 199;
    gLagHist[b]++;
  }
  // Choreographer frame time (CLOCK_MONOTONIC ms) in performance.now() terms
  double t0 = monoMs(), c0 = cpuMs();
  v8::Local<v8::Value> a[] = {v8::Number::New(gRt->iso, ts - gRt->t0)};
  diagQueryBegin(0);
  auto r = callRt("frame", 1, a);
  double c1 = cpuMs();
  afterTask();
  double c2 = cpuMs();
  bool drew = gRt->dirty;
  double w1 = monoMs();
  if (drew && (gDiag.finish || gDiag.query)) {
    c2dFlush();   // the frame's 2D drawing belongs to this stage
    diagQueryEnd();
    if (gDiag.finish) { glFinish(); gDiagStats.drawFinishMs += monoMs() - w1; }
  } else diagQueryEnd();
  double w2 = monoMs();
  if (gRt->dirty) composite();   // the only place frames are composited (once per vsync)
  glq::frameEnd();
  double c3 = cpuMs();
  if (drew) { gDiagStats.frames++; gDiagStats.jsMs += w1 - t0; gDiagStats.compMs += monoMs() - w2; }
  else gStats.empty++;
  gLastDrew = drew;
  if (drew) { gStats.renderFrames++; gStats.cpuRender += c3 - c0; }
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
  // 4: the native side reports the work to ADPF (or nothing is reported): Java does not
  return (!r.IsEmpty() && r->BooleanValue(gRt->iso) ? 1 : 0) | (drew ? 2 : 0) | (gDiag.adpf != 0 ? 4 : 0);
}

// Timers: returns the delay to the next timer in ms (or -1).
JNIEXPORT jdouble JNICALL RTFN(nTimers)(JNIEnv* e, jclass) {
  if (!gRt) return -1;
  v8::HandleScope hs(gRt->iso);
  auto r = callRt("timers", 0, nullptr);
  afterTask();
  if (gRt->dirty) requestComposite();
  return r.IsEmpty() ? -1 : num(gRt->iso->GetCurrentContext(), r, -1);
}

// Touch: type 0 start, 1 move, 2 end, 3 cancel; arrays of all pointers (CSS px) and the changed one.
JNIEXPORT void JNICALL RTFN(nTouch)(JNIEnv* e, jclass, jint type, jintArray ids, jfloatArray xs, jfloatArray ys, jint changed) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  jsize n = e->GetArrayLength(ids);
  std::vector<jint> id(n);
  std::vector<jfloat> x(n), y(n);
  e->GetIntArrayRegion(ids, 0, n, id.data());
  e->GetFloatArrayRegion(xs, 0, n, x.data());
  e->GetFloatArrayRegion(ys, 0, n, y.data());
  auto arr = v8::Array::New(iso, n * 3);
  for (int i = 0; i < n; i++) {
    arr->Set(ctx, i * 3, v8::Integer::New(iso, id[i])).Check();
    arr->Set(ctx, i * 3 + 1, v8::Number::New(iso, x[i])).Check();
    arr->Set(ctx, i * 3 + 2, v8::Number::New(iso, y[i])).Check();
  }
  v8::Local<v8::Value> a[] = {v8::Integer::New(iso, type), arr, v8::Integer::New(iso, changed)};
  callRt("touch", 3, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT void JNICALL RTFN(nFileDone)(JNIEnv* e, jclass, jint id, jint status, jstring headers, jbyteArray body) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  v8::Local<v8::Value> b = v8::Null(iso);
  if (body) {
    jsize n = e->GetArrayLength(body);
    auto ab = v8::ArrayBuffer::New(iso, n);
    e->GetByteArrayRegion(body, 0, n, (jbyte*)abData(ab));
    b = ab;
  }
  std::string h = fromJ(e, headers);
  v8::Local<v8::Value> a[] = {v8::Integer::New(iso, id), v8::Integer::New(iso, status), v8str(iso, h.c_str()), b};
  callRt("onHttp", 4, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT void JNICALL RTFN(nImageDone)(JNIEnv* e, jclass, jint id, jobject bitmap) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  bool ok = false;
  int w = 0, h = 0;
  if (bitmap) {
    AndroidBitmapInfo info;
    void* px = nullptr;
    if (AndroidBitmap_getInfo(e, bitmap, &info) == 0 && info.format == ANDROID_BITMAP_FORMAT_RGBA_8888 &&
        AndroidBitmap_lockPixels(e, bitmap, &px) == 0) {
      auto img = std::make_unique<Image>();
      img->w = w = (int)info.width;
      img->h = h = (int)info.height;
      img->rgba.resize((size_t)w * h * 4);
      for (int row = 0; row < h; row++) memcpy(&img->rgba[(size_t)row * w * 4], (uint8_t*)px + (size_t)row * info.stride, (size_t)w * 4);
      AndroidBitmap_unlockPixels(e, bitmap);
      gRt->images[id] = std::move(img);
      ok = true;
    }
  }
  v8::Local<v8::Value> a[] = {v8::Integer::New(iso, id), v8::Boolean::New(iso, ok), v8::Integer::New(iso, w), v8::Integer::New(iso, h)};
  callRt("onImage", 4, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT void JNICALL RTFN(nWsEvent)(JNIEnv* e, jclass, jint id, jint type, jstring data) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  std::string d = fromJ(e, data);
  v8::Local<v8::Value> a[] = {v8::Integer::New(iso, id), v8::Integer::New(iso, type),
                              v8::String::NewFromUtf8(iso, d.data(), v8::NewStringType::kNormal, (int)d.size()).ToLocalChecked()};
  callRt("onWs", 3, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

// Calls __rt[name](args) with simple string payload (lifecycle, back key, audio decode results...)
JNIEXPORT void JNICALL RTFN(nEvent)(JNIEnv* e, jclass, jstring name, jstring payload) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  std::string n = fromJ(e, name), p = fromJ(e, payload);
  v8::Local<v8::Value> a[] = {v8str(iso, n.c_str()), v8::String::NewFromUtf8(iso, p.data(), v8::NewStringType::kNormal, (int)p.size()).ToLocalChecked()};
  callRt("event", 2, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT jint JNICALL RTFN(nCompositorTid)(JNIEnv* e, jclass) { return compTid(); }

JNIEXPORT void JNICALL RTFN(nPause)(JNIEnv* e, jclass, jboolean paused) { audioPause(paused); }

// Tears the page down: V8 isolate, GL context (with every object the page made), audio.
JNIEXPORT void JNICALL RTFN(nDestroy)(JNIEnv* e, jclass) { destroyRuntime(e); }

// Debug channel: evaluates code and returns the result as a string (debuggable builds only).
JNIEXPORT jstring JNICALL RTFN(nEval)(JNIEnv* e, jclass, jstring code) {
  if (!gRt) return e->NewStringUTF("ERR no runtime");
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  std::string src = fromJ(e, code);
  v8::TryCatch tc(iso);
  v8::Local<v8::Script> s;
  v8::Local<v8::Value> r;
  std::string out;
  v8::ScriptOrigin origin = DYA_SCRIPT_ORIGIN(iso, v8str(iso, "debug-eval"));
  if (!v8::Script::Compile(ctx, v8::String::NewFromUtf8(iso, src.data(), v8::NewStringType::kNormal, (int)src.size()).ToLocalChecked(), &origin).ToLocal(&s) ||
      !s->Run(ctx).ToLocal(&r)) {
    out = "ERR " + str(iso, tc.Exception());
  } else {
    out = str(iso, r);
  }
  afterTask();
  if (gRt->dirty) requestComposite();
  return jstr(e, out);
}

}  // extern "C"

}  // namespace rt
