// SPDX-License-Identifier: GPL-3.0-or-later
// The runtime's life: V8 and page setup, teardown, and the JNI entry points Java calls on the JS
// thread. Everything they lead to is in host_fns, host_diag, js_util and present.
#include <android/asset_manager_jni.h>
#include <android/native_window_jni.h>
#include <libplatform/libplatform.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <cstring>

#include "early.h"
#include "runtime.h"

namespace rt {

Runtime* gRt = nullptr;
bool gDebugLog = false;
static std::unique_ptr<v8::Platform> gPlatform;
static JavaVM* gVm = nullptr;

Runtime* current() { return gRt; }

Canvas* canvasById(int id) {
  auto it = gRt->canvases.find(id);
  return it == gRt->canvases.end() ? nullptr : it->second.get();
}

Image* imageById(int id) {
  auto it = gRt->images.find(id);
  return it == gRt->images.end() ? nullptr : it->second.get();
}

JNIEnv* env() {
  JNIEnv* e = nullptr;
  gVm->GetEnv((void**)&e, JNI_VERSION_1_6);
  return e;
}

jobject hostObject() { return gRt->host; }

void markDirty() { gRt->dirty = true; }

static std::string readAsset(AAssetManager* am, const char* path) {
  AAsset* a = AAssetManager_open(am, path, AASSET_MODE_BUFFER);
  if (!a) return std::string();
  std::string s((const char*)AAsset_getBuffer(a), AAsset_getLength(a));
  AAsset_close(a);
  return s;
}

void afterTask() {
  gRt->iso->PerformMicrotaskCheckpoint();
  while (v8::platform::PumpMessageLoop(gPlatform.get(), gRt->iso)) {}
  glq::flush();  // GL thread: what the task recorded starts now
}

// ---------------------------------------------------------------- JNI

extern "C" {

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
  gVm = vm;
  bootMark("JNI_OnLoad");
  picturesInit(env());
  earlyRun(gfxInitDisplay, true);
  return JNI_VERSION_1_6;
}

#define RTFN(name) Java_jp_dya_offline_rt_NativeRuntime_##name

static v8::Global<v8::Script> gPrelude;  // from nPrepare to nCreate

#ifdef DYA_V8_RECORD  // a V8 of tools/build_v8.sh record: what ran, for the build that is optimized for it
extern "C" void __llvm_profile_set_filename(const char*);
extern "C" int __llvm_profile_write_file(void);

static void recordWrite() {
  static std::string path = earlyDir() + "/../v8.profraw";
  __llvm_profile_set_filename(path.c_str());
  LOGI("V8 recording %s: %d", path.c_str(), __llvm_profile_write_file());
}
#endif

// Frees everything nPrepare and nCreate made (also after it failed half way).
static void destroyRuntime(JNIEnv* e) {
  if (gDiag.glThread) {
    glq::stop();
    gDiag.glThread = false;
  }
  loopStop();
  presentReset();
  adpfClose();
  if (!gRt) {
    gfxDestroy();
    return;
  }
  auto iso = gRt->iso;
  audioReset();
  for (auto& kv : gRt->canvases) {
    Canvas* c = kv.second.get();
    canvasFree(c);  // hardware buffers do not go with the GL context
    if (c->kind == CanvasKind::C2D)
      c2dDestroy(c->ctx);
    else if (c->kind == CanvasKind::WebGL)
      webglDestroy(c->ctx);
    c->ctx = nullptr;
  }
  gRt->canvases.clear();
  gRt->images.clear();
  webglReset();
  programsReset();
  c2dReset();
  diagReset();
  settleReset();
  sleepReset();
  if (iso) {
    codeReset();
    gPrelude.Reset();
    {
      v8::HandleScope hs(iso);
      gRt->rtObj.Reset();
      gRt->rtFns.clear();
      if (!gRt->ctx.IsEmpty()) v8::Local<v8::Context>::New(iso, gRt->ctx)->Exit();
    }
    gRt->ctx.Reset();
    iso->Exit();
    iso->Dispose();
#ifdef DYA_V8_RECORD
    recordWrite();
#endif
  }
  delete gRt->allocator;
  gfxDestroy();
  if (gRt->host) e->DeleteGlobalRef(gRt->host);
  hostFnsReset();
  picturesReset();
  delete gRt;
  gRt = nullptr;
}

// A switch for tests and measurements, `adb shell setprop debug.dyart.<name> <value>` (debuggable builds).
static std::string debugProp(const char* name) {
  char v[PROP_VALUE_MAX] = {0};
  return gDebugLog && __system_property_get((std::string("debug.dyart.") + name).c_str(), v) > 0 ? v : "";
}

// V8 itself is set up once per process.
static bool startV8(AAssetManager* am, int workers) {
  if (gPlatform) return true;
#ifndef DYA_V8_BUILTIN_SNAPSHOT  // the prebuilt V8 reads its startup snapshot from the assets
#if defined(__aarch64__)
  const char* snapPath = "v8/arm64-v8a/snapshot_blob.bin";
#else
  const char* snapPath = "v8/x86_64/snapshot_blob.bin";
#endif
  static std::string snap = readAsset(am, snapPath);
  if (snap.empty()) {
    LOGE("missing %s", snapPath);
    return false;
  }
  static v8::StartupData blob{snap.data(), (int)snap.size()};
  v8::V8::SetSnapshotDataBlob(&blob);
#endif
  // Functions not run for three minutes would lose their code, and with it their place in the code kept for the
  // next start (codecache.cc): the start's functions during a match, a match's in the menus.
  v8::V8::SetFlagsFromString("--no-flush-bytecode");
  // A frame's garbage is little and dead at once: 1 MB of young generation (instead of up to 16) stays in the
  // CPU's cache and is collected just as quickly.
  v8::V8::SetFlagsFromString("--min-semi-space-size=1 --max-semi-space-size=1");
  std::string flags = debugProp("v8flags");
  if (!flags.empty()) {
    LOGI("V8 flags: %s", flags.c_str());
    v8::V8::SetFlagsFromString(flags.c_str());
  }
  gPlatform = v8::platform::NewDefaultPlatform(workers);  // 0: V8's default, cores - 1
  v8::V8::InitializePlatform(gPlatform.get());
  v8::V8::Initialize();
  return true;
}

// What a page needs that does not depend on it: V8, GL, an empty context with the bindings, and what can be
// done ahead. debug: the app is debuggable. v8Workers: V8's worker pool (0: default).
JNIEXPORT jboolean JNICALL RTFN(nPrepare)(JNIEnv* e, jclass, jobject assets, jstring siteDir, jstring keepDir,
    jstring lastingDir, jfloat density, jfloat hz, jboolean debug, jint v8Workers) {
  // One runtime per process: a previous one that is still alive (its thread blocked) is not
  // reused from another thread; the caller falls back to the WebView.
  if (gRt) {
    LOGE("a previous runtime is still running");
    return JNI_FALSE;
  }
  gDebugLog = debug;
  if (debugProp("failinit") == "1") {
    LOGE("start failure forced (debug.dyart.failinit)");
    return JNI_FALSE;
  }
  AAssetManager* am = AAssetManager_fromJava(e, assets);
  bootMark("prepare");
  bool well = earlyBegin(fromJ(e, keepDir));
  if (!startV8(am, v8Workers)) return JNI_FALSE;
  bootMark("V8 ready");
  thrSet(0, gettid());  // now: V8's own threads, made above, are not to take its place on the fast cores
  gRt = new Runtime();
  gRt->vm = gVm;
  gRt->density = density;
  gRt->siteDir = fromJ(e, siteDir);
  programsBegin(fromJ(e, lastingDir), well);
  picturesBegin(gRt->siteDir + "/game");
  v8::Isolate::CreateParams p;
  p.array_buffer_allocator = gRt->allocator = v8::ArrayBuffer::Allocator::NewDefaultAllocator();
  gRt->iso = v8::Isolate::New(p);
  gRt->iso->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
  gRt->iso->Enter();
  codeBegin(gRt->iso);
  loopStart();
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  auto ctx = v8::Context::New(iso);
  gRt->ctx.Reset(iso, ctx);
  ctx->Enter();
  bootMark("isolate, context");
  auto api = v8::Object::New(iso);
  installHostFns(iso, api);
  if (gDebugLog) installDiagFns(iso, api);
  installWebGL(iso, api);
  installCanvas2D(iso, api);
  installAudio(iso, api);
  ctx->Global()->Set(ctx, v8str(iso, "__host"), api).Check();
  bootMark("bindings");
  std::string prelude = readAsset(am, "runtime/prelude.js");
  v8::Local<v8::Script> script;
  if (prelude.empty() || !codeCompile(ctx, v8str(iso, prelude), "dya-runtime/prelude.js").ToLocal(&script)) {
    LOGE("prelude failed");
    destroyRuntime(e);
    return JNI_FALSE;
  }
  gPrelude.Reset(iso, script);
  bootMark("prelude ready");
  // last: another thread is loading the driver meanwhile (gfxInitDisplay)
  if (!gfxInitContext()) {
    destroyRuntime(e);
    return JNI_FALSE;
  }
  bootMark("GL ready");
  // SurfaceControl presentation (default): hardware-buffer canvases where the device can show them
  presentDisplay(hz);
  gfxSetScBuffers(gDiag.sc == 1 && scSupported() && gfxRgbxOpaque());
  bootMark("prepared");
  return JNI_TRUE;
}

// The page's environment, after nPrepare. boot: the JSON the prelude reads.
JNIEXPORT jboolean JNICALL RTFN(nCreate)(JNIEnv* e, jclass, jobject host, jstring boot) {
  if (!gRt) return JNI_FALSE;
  bootMark("nCreate");
  gRt->host = e->NewGlobalRef(host);
  gRt->t0 = monoMs();
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  ctx->Global()->Set(ctx, v8str(iso, "__boot"), v8str(iso, fromJ(e, boot))).Check();
  v8::Local<v8::Value> rtv;
  bool ok = runScript(gPrelude.Get(iso), "dya-runtime/prelude.js") &&
            ctx->Global()->Get(ctx, v8str(iso, "__rt")).ToLocal(&rtv) && rtv->IsObject();
  gPrelude.Reset();
  if (!ok) {
    LOGE("prelude failed");
    destroyRuntime(e);
    return JNI_FALSE;
  }
  gRt->rtObj.Reset(iso, rtv.As<v8::Object>());
  // debuggable builds: switches given at start (boot "diag")
  if (gDebugLog)
    runScript(v8str(iso, "{const d=JSON.parse(__boot).diag; if(d) __host.log(0, JSON.stringify(__host.diag(d)));}"),
        "dya-runtime/boot-diag.js");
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

JNIEXPORT void JNICALL RTFN(nSurface)(JNIEnv* e, jclass, jobject surface, jobject layers, jint turn) {
  if (!gRt) return;
  v8::HandleScope hs(gRt->iso);
  bootMark("surface");
  presentSetWindow(surface ? ANativeWindow_fromSurface(e, surface) : nullptr,
      layers ? ANativeWindow_fromSurface(e, layers) : nullptr, turn);
}

// Any thread. Touches wait in Java's queue: the next frame fetches them. False: none is to come (nFrame).
JNIEXPORT jboolean JNICALL RTFN(nTouches)(JNIEnv* e, jclass) { return loopTouches(); }

JNIEXPORT void JNICALL RTFN(nFrame)(JNIEnv* e, jclass) { loopRequest(); }

// UI thread: sleeps while no frame wants to know where the finger is.
JNIEXPORT void JNICALL RTFN(nNap)(JNIEnv* e, jclass) { loopNap(); }

// Whether Java holds an ADPF session that wants each frame's work.
JNIEXPORT void JNICALL RTFN(nHints)(JNIEnv* e, jclass, jboolean on) { loopReportWork(on); }

// Timers: returns the delay to the next timer in ms (or -1).
JNIEXPORT jdouble JNICALL RTFN(nTimers)(JNIEnv* e, jclass) {
  if (!gRt) return -1;
  v8::HandleScope hs(gRt->iso);
  auto r = callRt("timers", 0, nullptr);
  afterTask();
  if (gRt->dirty) requestComposite();
  return r.IsEmpty() ? -1 : num(gRt->iso->GetCurrentContext(), r, -1);
}

// Touch: type 0 start, 1 move, 2 end, 3 cancel; arrays of all pointers (CSS px), the changed one, and
// when the finger was there (CLOCK_MONOTONIC ms).
JNIEXPORT void JNICALL RTFN(nTouch)(
    JNIEnv* e, jclass, jint type, jintArray ids, jfloatArray xs, jfloatArray ys, jint changed, jdouble time) {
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
  v8::Local<v8::Value> a[] = {
      v8::Integer::New(iso, type), arr, v8::Integer::New(iso, changed), v8::Number::New(iso, time - gRt->t0)};
  callRt("touch", 4, a);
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
    if (n > 100000) settleLater();
    auto ab = v8::ArrayBuffer::New(iso, n);
    e->GetByteArrayRegion(body, 0, n, (jbyte*)abData(ab));
    b = ab;
  }
  std::string h = fromJ(e, headers);
  v8::Local<v8::Value> a[] = {v8::Integer::New(iso, id), v8::Integer::New(iso, status), v8str(iso, h), b};
  callRt("onHttp", 4, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT void JNICALL RTFN(nImageDone)(JNIEnv* e, jclass, jint id, jint page) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  auto img = pictureTake(id, page);
  int w = img ? img->w : 0, h = img ? img->h : 0;
  bool ok = img != nullptr;
  if (ok) gRt->images[id] = std::move(img);
  v8::Local<v8::Value> a[] = {
      v8::Integer::New(iso, id), v8::Boolean::New(iso, ok), v8::Integer::New(iso, w), v8::Integer::New(iso, h)};
  callRt("onImage", 4, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT void JNICALL RTFN(nWsEvent)(JNIEnv* e, jclass, jint id, jint type, jstring data) {
  if (!gRt) return;
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  std::string d = fromJ(e, data);
  v8::Local<v8::Value> a[] = {v8::Integer::New(iso, id), v8::Integer::New(iso, type), v8str(iso, d)};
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
  v8::Local<v8::Value> a[] = {v8str(iso, n), v8str(iso, p)};
  callRt("event", 2, a);
  afterTask();
  if (gRt->dirty) requestComposite();
}

JNIEXPORT jint JNICALL RTFN(nCompositorTid)(JNIEnv* e, jclass) { return compTid(); }

JNIEXPORT void JNICALL RTFN(nPause)(JNIEnv* e, jclass, jboolean paused) {
  audioPause(paused);
  loopPause(paused);
}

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
  if (!v8::Script::Compile(ctx, v8str(iso, src), &origin).ToLocal(&s) || !s->Run(ctx).ToLocal(&r)) {
    out = "ERR " + str(iso, tc.Exception());
  } else {
    out = str(iso, r);
  }
  gRt->rtFns.clear();  // tools/lab puts its own functions in place of some of __rt's
  afterTask();
  if (gRt->dirty) requestComposite();
  return jstr(e, out);
}

}  // extern "C"

}  // namespace rt
