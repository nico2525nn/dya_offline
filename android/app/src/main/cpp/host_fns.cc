// SPDX-License-Identifier: GPL-3.0-or-later
// The __host object the prelude builds the browser on: stored files, and requests to the platform
// (Host.java), which answer later through the JNI functions in host.cc.
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

#include "early.h"
#include "runtime.h"
#include "measure.h"
#include "cursor.h"

namespace rt {

// ---------------------------------------------------------------- stored files

// Reads a regular file (no directories, at most 256 MB).
static bool readFile(const std::string& path, std::string* out) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (256 << 20)) {
    close(fd);
    return false;
  }
  out->resize((size_t)st.st_size);
  size_t got = 0;
  while (got < out->size()) {
    ssize_t r = read(fd, &(*out)[got], out->size() - got);
    if (r <= 0) break;
    got += (size_t)r;
  }
  close(fd);
  if (got != out->size()) {
    out->clear();
    return false;
  }
  return true;
}

// Rejects anything that could leave the site directory (the prelude only passes relative paths).
static bool safeRel(const std::string& rel) {
  if (rel.empty() || rel[0] == '/' || rel.find("..") != std::string::npos || rel.find('\0') != std::string::npos)
    return false;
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

// ---------------------------------------------------------------- calls to Host.java

// Method IDs of Host's callbacks, looked up once (name and sig are literals)
static std::map<const char*, jmethodID> gMethods;

static jmethodID hostMethod(JNIEnv* e, const char* name, const char* sig) {
  auto it = gMethods.find(name);
  if (it != gMethods.end()) return it->second;
  jclass c = e->GetObjectClass(gRt->host);
  jmethodID m = e->GetMethodID(c, name, sig);
  e->DeleteLocalRef(c);
  if (javaThrew(e, name) || !m) return nullptr;
  gMethods[name] = m;
  return m;
}

void callHost(const char* name, const char* sig, ...) {
  JNIEnv* e = env();
  jmethodID m = hostMethod(e, name, sig);
  if (!m) return;
  va_list ap;
  va_start(ap, sig);
  e->CallVoidMethodV(gRt->host, m, ap);
  va_end(ap);
  javaThrew(e, name);
}

// A method of Host that returns a String (null too when it throws).
static v8::Local<v8::Value> callHostString(v8::Isolate* iso, const char* name, const char* sig, ...) {
  JNIEnv* e = env();
  jmethodID m = hostMethod(e, name, sig);
  if (!m) return v8::Null(iso);
  va_list ap;
  va_start(ap, sig);
  jstring r = (jstring)e->CallObjectMethodV(gRt->host, m, ap);
  va_end(ap);
  if (javaThrew(e, name) || !r) return v8::Null(iso);
  auto s = v8str(iso, fromJ(e, r));
  e->DeleteLocalRef(r);
  return s;
}

// ---------------------------------------------------------------- __host functions

static void H_log(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (!gDebugLog) return;
  int lvl = (int)num(iso->GetCurrentContext(), a[0], 0);
  std::string m = str(iso, a[1]);
  __android_log_print(lvl >= 2   ? ANDROID_LOG_ERROR
                      : lvl == 1 ? ANDROID_LOG_WARN
                                 : ANDROID_LOG_INFO,
      "DYAJS", "%s", m.c_str());
}

// mark(what): a point in the timeline of the start
static void H_mark(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (bootTraceOn()) bootMark("js", str(a.GetIsolate(), a[0]).c_str());
}

static void H_now(const v8::FunctionCallbackInfo<v8::Value>& a) { a.GetReturnValue().Set(monoMs() - gRt->t0); }

static void H_wallNow(const v8::FunctionCallbackInfo<v8::Value>& a) {
  timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  a.GetReturnValue().Set(t.tv_sec * 1000.0 + t.tv_nsec / 1e6);
}

// viewport(): "width,height" in CSS px; waits until the view has been laid out
static void H_viewport(const v8::FunctionCallbackInfo<v8::Value>& a) {
  a.GetReturnValue().Set(callHostString(a.GetIsolate(), "viewport", "()Ljava/lang/String;"));
}

// Script loading: synchronous read of a stored game file (relative to the game directory).
static void H_readText(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::string rel = str(iso, a[0]), s;
  if (!readGameFile(rel, &s)) {
    a.GetReturnValue().SetNull();
    return;
  }
  if (s.size() >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) s.erase(0, 3);
  a.GetReturnValue().Set(v8str(iso, s));
}

static void H_readBinary(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::string rel = str(iso, a[0]), s;
  if (!readGameFile(rel, &s)) {
    a.GetReturnValue().SetNull();
    return;
  }
  auto ab = v8::ArrayBuffer::New(iso, s.size());
  memcpy(abData(ab), s.data(), s.size());
  a.GetReturnValue().Set(ab);
}

static void H_eval(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (a[0]->IsString()) a.GetReturnValue().Set(runScript(a[0].As<v8::String>(), str(iso, a[1])));
}

// loaded(): the title is there with everything it needs
static void H_loaded(const v8::FunctionCallbackInfo<v8::Value>& a) {
  bootMark("loaded");
  earlyDone();
  picturesKeep();
  callHost("loaded", "()V");
}

// keepCode(more) -> true while there is more to keep (codecache.cc)
static void H_keepCode(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  bool more = a[0]->BooleanValue(iso);
  programsWell(more);
  if (more) programsKeep();
  a.GetReturnValue().Set(codeKeep(iso, more));
}

static void H_requestFrame(const v8::FunctionCallbackInfo<v8::Value>& a) { loopRequest(); }

static void H_setWake(const v8::FunctionCallbackInfo<v8::Value>& a) {
  callHost("setWake", "(D)V", (jdouble)num(a.GetIsolate()->GetCurrentContext(), a[0], -1));
}

// Null when v has no bytes, or Java has no memory for them.
static jbyteArray newBytes(JNIEnv* e, const void* data, size_t n) {
  jbyteArray b = n <= INT32_MAX ? e->NewByteArray((jsize)n) : nullptr;
  if (javaThrew(e, "NewByteArray") || !b) return nullptr;
  e->SetByteArrayRegion(b, 0, (jsize)n, (const jbyte*)data);
  return b;
}

static jbyteArray bytesOf(JNIEnv* e, v8::Isolate* iso, v8::Local<v8::Value> v) {
  if (v->IsArrayBuffer()) {
    auto ab = v.As<v8::ArrayBuffer>();
    return newBytes(e, abData(ab), ab->ByteLength());
  }
  if (v->IsArrayBufferView()) {
    auto view = v.As<v8::ArrayBufferView>();
    std::vector<uint8_t> tmp(view->ByteLength());
    view->CopyContents(tmp.data(), tmp.size());
    return newBytes(e, tmp.data(), tmp.size());
  }
  if (v->IsString()) {
    std::string s = str(iso, v);
    return newBytes(e, s.data(), s.size());
  }
  return nullptr;
}

// storedPath(url): the game file behind it, for readText and readBinary, or null
static void H_storedPath(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring u = jstr(e, str(iso, a[0]));
  a.GetReturnValue().Set(callHostString(iso, "storedPath", "(Ljava/lang/String;)Ljava/lang/String;", u));
  e->DeleteLocalRef(u);
}

// Any http(s) request; Host decides. A stored file comes back at once, [status, headers, ArrayBuffer]; for the
// rest nothing is returned and the answer comes through nFileDone.
// request(id, method, url, headers "k: v\n...", body|null, credentials)
static void H_request(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jbyteArray body = a[4]->IsNullOrUndefined() ? nullptr : bytesOf(e, iso, a[4]);
  if (!body && !a[4]->IsNullOrUndefined()) {  // never sent without its body
    iso->ThrowException(v8::Exception::RangeError(v8str(iso, "the request body is too large")));
    return;
  }
  jstring u = jstr(e, str(iso, a[2]));
  auto stored = callHostString(iso, "storedAnswer", "(Ljava/lang/String;)Ljava/lang/String;", u);
  std::string answer = stored->IsString() ? str(iso, stored) : "", bytes;
  size_t nl = answer.find('\n');  // "path in the game's files\nheaders"
  if (nl != std::string::npos && readGameFile(answer.substr(0, nl), &bytes)) {
    if (bytes.size() > 100000) settleLater();
    auto ab = v8::ArrayBuffer::New(iso, bytes.size());
    memcpy(abData(ab), bytes.data(), bytes.size());
    v8::Local<v8::Value> r[] = {v8::Integer::New(iso, 200), v8str(iso, answer.substr(nl + 1)), ab};
    a.GetReturnValue().Set(v8::Array::New(iso, r, 3));
    e->DeleteLocalRef(u);
    if (body) e->DeleteLocalRef(body);
    return;
  }
  jstring m = jstr(e, str(iso, a[1])), h = jstr(e, str(iso, a[3]));
  callHost("request", "(ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;[BZ)V",
      (jint)num(iso->GetCurrentContext(), a[0]), m, u, h, body, (jboolean)a[5]->BooleanValue(iso));
  e->DeleteLocalRef(m);
  e->DeleteLocalRef(u);
  e->DeleteLocalRef(h);
  if (body) e->DeleteLocalRef(body);
}

static void H_decodeImage(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  int id = (int)num(iso->GetCurrentContext(), a[0]);
  if (a[1]->IsString()) {
    pictureAskFile(id, str(iso, a[1]));
  } else if (a[1]->IsArrayBuffer()) {
    auto b = a[1].As<v8::ArrayBuffer>();
    pictureAsk(id, abData(b), b->ByteLength());
  } else if (a[1]->IsArrayBufferView()) {
    auto v = a[1].As<v8::ArrayBufferView>();
    pictureAsk(id, viewData(v), v->ByteLength());
  }
}

static void H_wsOpen(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring u = jstr(e, str(iso, a[1]));
  callHost("wsOpen", "(ILjava/lang/String;)V", (jint)num(iso->GetCurrentContext(), a[0]), u);
  e->DeleteLocalRef(u);
}

static void H_wsSend(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring d = jstr(e, str(iso, a[1]));
  callHost("wsSend", "(ILjava/lang/String;)V", (jint)num(iso->GetCurrentContext(), a[0]), d);
  e->DeleteLocalRef(d);
}

static void H_wsClose(const v8::FunctionCallbackInfo<v8::Value>& a) {
  callHost("wsClose", "(I)V", (jint)num(a.GetIsolate()->GetCurrentContext(), a[0]));
}

static void H_saveCookies(const v8::FunctionCallbackInfo<v8::Value>& a) {
  JNIEnv* e = env();
  jstring s = jstr(e, str(a.GetIsolate(), a[0]));
  callHost("saveCookies", "(Ljava/lang/String;)V", s);
  e->DeleteLocalRef(s);
}

static void H_gameChanged(const v8::FunctionCallbackInfo<v8::Value>& a) {
  JNIEnv* e = env();
  jstring s = jstr(e, str(a.GetIsolate(), a[0]));
  callHost("gameChanged", "(Ljava/lang/String;)V", s);
  e->DeleteLocalRef(s);
}

static void H_navigate(const v8::FunctionCallbackInfo<v8::Value>& a) {
  JNIEnv* e = env();
  jstring s = jstr(e, str(a.GetIsolate(), a[0]));
  callHost("navigate", "(Ljava/lang/String;)V", s);
  e->DeleteLocalRef(s);
}

// Blocking dialogs, like the WebView's: kind 0 alert, 1 confirm, 2 prompt.
static void H_dialog(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  JNIEnv* e = env();
  jstring msg = jstr(e, str(iso, a[1])), def = jstr(e, a[2]->IsNullOrUndefined() ? "" : str(iso, a[2]));
  a.GetReturnValue().Set(callHostString(iso, "dialog", "(ILjava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
      (jint)num(iso->GetCurrentContext(), a[0]), msg, def));
  e->DeleteLocalRef(msg);
  e->DeleteLocalRef(def);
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
    if (c->kind == CanvasKind::WebGL)
      webglBeginCanvasUse(c);
    else
      glStateLost();
    gRt->dirty = true;
  }
}

// A canvas' context (2D or WebGL state) and GL resources.
static void freeCanvas(Canvas* c) {
  canvasFree(c);
  if (c->kind == CanvasKind::C2D)
    c2dDestroy(c->ctx);
  else if (c->kind == CanvasKind::WebGL)
    webglDestroy(c->ctx);
  c->ctx = nullptr;
}

// canvasFree(id): the canvas element was collected (FinalizationRegistry in the prelude)
static void H_canvasFree(const v8::FunctionCallbackInfo<v8::Value>& a) {
  int id = (int)num(a.GetIsolate()->GetCurrentContext(), a[0]);
  Canvas* c = canvasById(id);
  if (!c) return;
  for (auto& l : gRt->layers)
    if (l.canvas == id) return;  // still shown
  freeCanvas(c);
  gRt->canvases.erase(id);
}

// getContext(canvasId, '2d'|'webgl') -> native context object (or null)
static void H_getContext(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  Canvas* c = canvasById((int)num(ctx, a[0]));
  std::string kind = str(iso, a[1]);
  if (!c) {
    a.GetReturnValue().SetNull();
    return;
  }
  if (kind == "2d") {
    if (c->kind == CanvasKind::WebGL) {
      a.GetReturnValue().SetNull();
      return;
    }
    if (c->kind == CanvasKind::None) {
      c->kind = CanvasKind::C2D;
      canvasAllocate(c);
      c->ctx = c2dCreate(c);
    }
  } else if (kind == "webgl" || kind == "experimental-webgl") {
    if (c->kind == CanvasKind::C2D) {
      a.GetReturnValue().SetNull();
      return;
    }
    if (c->kind == CanvasKind::None) {
      c->kind = CanvasKind::WebGL;
      canvasAllocate(c);
      c->ctx = webglCreate(c);
    }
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
  for (auto& l : gRt->layers) {
    Canvas* c = canvasById(l.canvas);
    if (c) c->inLayers = false;
  }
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
  if (!im) {
    a.GetReturnValue().SetNull();
    return;
  }
  a.GetReturnValue().Set(im->w * 65536 + im->h);
}

static void H_imageFree(const v8::FunctionCallbackInfo<v8::Value>& a) {
  int id = (int)num(a.GetIsolate()->GetCurrentContext(), a[0]);
  Image* im = imageById(id);
  if (!im) return;
  if (im->premulTex) {
    c2dTextureGoes(im->premulTex);
    glDeleteTextures(1, &im->premulTex);
  }
  gRt->images.erase(id);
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
  callHost("decodeAudio", "(II[B)V", (jint)num(iso->GetCurrentContext(), a[0]), (jint)gAudioGen.load(), b);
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
  if (!a[0]->IsArrayBufferView() && !a[0]->IsArrayBuffer()) {
    a.GetReturnValue().Set(v8str(iso, ""));
    return;
  }
  std::string tmp;
  if (a[0]->IsArrayBuffer()) {
    auto ab = a[0].As<v8::ArrayBuffer>();
    tmp.assign((char*)abData(ab), (char*)abData(ab) + ab->ByteLength());
  } else {
    auto v = a[0].As<v8::ArrayBufferView>();
    tmp.resize(v->ByteLength());
    v->CopyContents(tmp.data(), tmp.size());
  }
  a.GetReturnValue().Set(v8str(iso, tmp));
}

static void H_utf8Encode(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::string s = str(iso, a[0]);
  auto ab = v8::ArrayBuffer::New(iso, s.size());
  memcpy(abData(ab), s.data(), s.size());
  a.GetReturnValue().Set(v8::Uint8Array::New(ab, 0, s.size()));
}

void installHostFns(v8::Isolate* iso, v8::Local<v8::Object> host) {
  setFn(iso, host, "log", H_log);
  setFn(iso, host, "mark", H_mark);
  setFn(iso, host, "now", H_now);
  setFn(iso, host, "wallNow", H_wallNow);
  setFn(iso, host, "readText", H_readText);
  setFn(iso, host, "readBinary", H_readBinary);
  setFn(iso, host, "viewport", H_viewport);
  setFn(iso, host, "eval", H_eval);
  setFn(iso, host, "loaded", H_loaded);
  setFn(iso, host, "keepCode", H_keepCode);
  setFn(iso, host, "requestFrame", H_requestFrame);
  setFn(iso, host, "setWake", H_setWake);
  setFn(iso, host, "storedPath", H_storedPath);
  setFn(iso, host, "request", H_request);
  setFn(iso, host, "decodeImage", H_decodeImage);
  setFn(iso, host, "wsOpen", H_wsOpen);
  setFn(iso, host, "wsSend", H_wsSend);
  setFn(iso, host, "wsClose", H_wsClose);
  setFn(iso, host, "saveCookies", H_saveCookies);
  setFn(iso, host, "navigate", H_navigate);
  setFn(iso, host, "gameChanged", H_gameChanged);
  setFn(iso, host, "dialog", H_dialog);
  setFn(iso, host, "canvasCreate", H_canvasCreate);
  setFn(iso, host, "canvasSize", H_canvasSize);
  setFn(iso, host, "canvasFree", H_canvasFree);
  setFn(iso, host, "getContext", H_getContext);
  setFn(iso, host, "setLayers", H_setLayers);
  setFn(iso, host, "cursor", H_cursor);
  setFn(iso, host, "imageInfo", H_imageInfo);
  setFn(iso, host, "imageFree", H_imageFree);
  setFn(iso, host, "utf8Decode", H_utf8Decode);
  setFn(iso, host, "utf8Encode", H_utf8Encode);
  setFn(iso, host, "randomBytes", H_randomBytes);
  setFn(iso, host, "decodeAudio", H_decodeAudio);
  setFn(iso, host, "webglSetAlpha", H_webglSetAlpha);
}

void hostFnsReset() { gMethods.clear(); }

}  // namespace rt
