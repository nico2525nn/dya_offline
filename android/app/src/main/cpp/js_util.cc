// SPDX-License-Identifier: GPL-3.0-or-later
// Conversions between C++, V8 and JNI, and calls into the prelude's __rt object.
#include "early.h"
#include "runtime.h"
#include "measure.h"

namespace rt {

bool javaThrew(JNIEnv* e, const char* what) {
  if (!e->ExceptionCheck()) return false;
  LOGW("%s threw", what);
  if (gDebugLog) e->ExceptionDescribe();
  e->ExceptionClear();
  return true;
}

std::string str(v8::Isolate* iso, v8::Local<v8::Value> v) {
  v8::String::Utf8Value s(iso, v);
  return *s ? std::string(*s, s.length()) : std::string();
}

double num(v8::Local<v8::Context> ctx, v8::Local<v8::Value> v, double def) {
  double d;
  return v->NumberValue(ctx).To(&d) ? d : def;
}

// Invalid UTF-8 becomes U+FFFD; the only failure is a string over V8's length limit (about 512 MB),
// which becomes the empty string instead of ending the process.
v8::Local<v8::String> v8str(v8::Isolate* iso, const std::string& s) {
  v8::Local<v8::String> r;
  if (s.size() > (size_t)v8::String::kMaxLength ||
      !v8::String::NewFromUtf8(iso, s.data(), v8::NewStringType::kNormal, (int)s.size()).ToLocal(&r)) {
    LOGE("a string of %zu bytes is too long for V8", s.size());
    return v8::String::Empty(iso);
  }
  return r;
}

v8::Local<v8::String> v8str(v8::Isolate* iso, const char* s) { return v8str(iso, std::string(s)); }

void setFn(
    v8::Isolate* iso, v8::Local<v8::Object> obj, const char* name, v8::FunctionCallback cb, v8::Local<v8::Value> data) {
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
  if (javaThrew(e, "NewByteArray") || !b) return nullptr;
  e->SetByteArrayRegion(b, 0, (jsize)s.size(), (const jbyte*)s.data());
  jstring r = (jstring)e->NewObject(sc, ctor, b, utf8);
  e->DeleteLocalRef(b);
  return r;
}

std::string fromJ(JNIEnv* e, jstring s) {
  if (!s) return std::string();
  static jmethodID gb = nullptr;
  static jobject utf8 = nullptr;
  if (!gb) {
    jclass sc = e->FindClass("java/lang/String");
    gb = e->GetMethodID(sc, "getBytes", "(Ljava/lang/String;)[B");
    e->DeleteLocalRef(sc);
    jstring u = e->NewStringUTF("UTF-8");
    utf8 = e->NewGlobalRef(u);
    e->DeleteLocalRef(u);
  }
  jbyteArray b = (jbyteArray)e->CallObjectMethod(s, gb, utf8);
  if (javaThrew(e, "getBytes") || !b) return std::string();
  jsize n = e->GetArrayLength(b);
  std::string r(n, '\0');
  e->GetByteArrayRegion(b, 0, n, (jbyte*)r.data());
  e->DeleteLocalRef(b);
  return r;
}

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
  // The prelude keeps the last errors for the debug channel. An exception from there is only
  // logged: reporting it the same way could go on forever.
  if (gRt->rtObj.IsEmpty()) return;
  auto rt = v8::Local<v8::Object>::New(iso, gRt->rtObj);
  v8::TryCatch inner(iso);
  v8::Local<v8::Value> fn, a[] = {v8str(iso, msg)}, r;
  if (!rt->Get(ctx, v8str(iso, "onError")).ToLocal(&fn) || !fn->IsFunction()) return;
  if (!fn.As<v8::Function>()->Call(ctx, rt, 1, a).ToLocal(&r) && gDebugLog)
    LOGE("the error handler threw: %s", str(iso, inner.Exception()).c_str());
}

// __rt[name], looked up once: name is a literal, and the prelude does not change its functions.
static v8::Local<v8::Function> rtFn(v8::Local<v8::Context> ctx, v8::Local<v8::Object> rt, const char* name) {
  auto iso = gRt->iso;
  for (auto& f : gRt->rtFns)
    if (f.first == name) return f.second.Get(iso);
  v8::Local<v8::Value> fn;
  if (!rt->Get(ctx, v8str(iso, name)).ToLocal(&fn) || !fn->IsFunction()) return {};
  gRt->rtFns.emplace_back(name, v8::Global<v8::Function>(iso, fn.As<v8::Function>()));
  return fn.As<v8::Function>();
}

// Calls __rt[name](args...) and returns the result (empty on exception).
v8::Local<v8::Value> callRt(const char* name, int argc, v8::Local<v8::Value>* argv) {
  auto iso = gRt->iso;
  v8::EscapableHandleScope hs(iso);
  auto ctx = iso->GetCurrentContext();
  if (gRt->rtObj.IsEmpty()) return {};
  auto rt = v8::Local<v8::Object>::New(iso, gRt->rtObj);
  v8::TryCatch tc(iso);
  auto fn = rtFn(ctx, rt, name);
  if (fn.IsEmpty()) return {};
  v8::Local<v8::Value> r;
  if (!fn->Call(ctx, rt, argc, argv).ToLocal(&r)) {
    reportException(iso, tc);
    return {};
  }
  return hs.Escape(r);
}

bool runScript(v8::Local<v8::Script> script, const std::string& name) {
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  v8::TryCatch tc(iso);
  v8::Local<v8::Value> r;
  bool ok = script->Run(iso->GetCurrentContext()).ToLocal(&r);
  bootMark("ran", name.c_str());
  if (!ok) reportException(iso, tc);
  return ok;
}

bool runScript(v8::Local<v8::String> src, const std::string& name) {
  auto iso = gRt->iso;
  v8::HandleScope hs(iso);
  v8::Local<v8::Script> script;
  {
    v8::TryCatch tc(iso);
    if (!codeCompile(iso->GetCurrentContext(), src, name).ToLocal(&script)) {
      reportException(iso, tc);
      return false;
    }
  }
  bootMark("compiled", name.c_str());
  return runScript(script, name);
}

}  // namespace rt
