// SPDX-License-Identifier: GPL-3.0-or-later
#include <dirent.h>
#include <unistd.h>

#include <condition_variable>
#include <cstring>
#include <mutex>

#include "early.h"
#include "runtime.h"

namespace rt {

namespace {

struct Head {
  char magic[8];
  uint32_t version;             // V8's version and flags
  uint32_t build;               // which build of V8: DYA_V8_BUILD, these outlive an update of the app
  uint64_t name, source, code;  // hashes
  uint64_t size;
};

constexpr char kMagic[8] = {'D', 'Y', 'A', 'C', 'O', 'D', 'E', '1'};
constexpr size_t kSmall = 2000;  // characters: compiled faster than read back

// One script's kept code, being read back on another thread.
struct Kept {
  Mapped file;
  Head head;
  std::unique_ptr<v8::ScriptCompiler::ConsumeCodeCacheTask> task;
  std::atomic<bool> taken{false};
  bool done = false, good = false;  // under gLock
};

struct Used {
  v8::Global<v8::UnboundScript> script;
  Head head;  // size: of what is kept, 0 if nothing is
};

std::mutex gLock;
std::condition_variable gChanged;
std::vector<std::shared_ptr<Kept>> gKept;
std::vector<Used> gUsed;  // the scripts of this page

std::string pathOf(const Head& h) {
  char s[40];
  snprintf(s, sizeof s, "/%016llx.code", (unsigned long long)(h.name ^ (h.source * 31)));
  return earlyDir() + s;
}

void readBack(const std::shared_ptr<Kept>& k) {
  if (k->taken.exchange(true)) return;
  const uint8_t* code = k->file.data() + sizeof(Head);
  bool good = hashBytes(code, k->head.size) == k->head.code;
  if (good) k->task->Run();
  std::lock_guard<std::mutex> l(gLock);
  k->good = good;
  k->done = true;
  gChanged.notify_all();
}

uint64_t hashOf(v8::Isolate* iso, v8::Local<v8::String> s) {
#if V8_MAJOR_VERSION >= 13
  v8::String::ValueView v(iso, s);
  return v.is_one_byte() ? hashBytes(v.data8(), v.length(), 1) : hashBytes(v.data16(), v.length() * 2, 2);
#else
  std::string t = str(iso, s);
  return hashBytes(t.data(), t.size(), 1);
#endif
}

}  // namespace

void codeBegin(v8::Isolate* iso) {
  DIR* d = earlyDir().empty() ? nullptr : opendir(earlyDir().c_str());
  if (!d) return;
  while (dirent* f = readdir(d)) {
    std::string name = f->d_name;
    if (name.size() < 5 || name.compare(name.size() - 5, 5, ".code") != 0) continue;
    auto k = std::make_shared<Kept>();
    k->file = Mapped(earlyDir() + "/" + name);
    if (k->file.size() > sizeof(Head)) memcpy(&k->head, k->file.data(), sizeof(Head));
    if (k->file.size() <= sizeof(Head) || memcmp(k->head.magic, kMagic, 8) != 0 ||
        k->head.version != v8::ScriptCompiler::CachedDataVersionTag() || k->head.build != DYA_V8_BUILD ||
        k->head.size != k->file.size() - sizeof(Head)) {
      unlink((earlyDir() + "/" + name).c_str());
      continue;
    }
    k->task.reset(v8::ScriptCompiler::StartConsumingCodeCache(
        iso, std::make_unique<v8::ScriptCompiler::CachedData>(k->file.data() + sizeof(Head), (int)k->head.size)));
    if (k->task) gKept.push_back(std::move(k));
  }
  closedir(d);
  for (auto& k : gKept) earlyRun([k] { readBack(k); }, true);
}

v8::MaybeLocal<v8::Script> codeCompile(v8::Local<v8::Context> ctx, v8::Local<v8::String> src, const std::string& name) {
  auto iso = v8::Isolate::GetCurrent();
  v8::ScriptOrigin origin = DYA_SCRIPT_ORIGIN(iso, v8str(iso, name));
  if (earlyDir().empty() || (size_t)src->Length() < kSmall) return v8::Script::Compile(ctx, src, &origin);
  Head h = {};
  memcpy(h.magic, kMagic, 8);
  h.version = v8::ScriptCompiler::CachedDataVersionTag();
  h.build = DYA_V8_BUILD;
  h.name = hashBytes(name.data(), name.size());
  h.source = hashOf(iso, src);
  std::shared_ptr<Kept> k;
  for (auto& c : gKept)
    if (c->head.name == h.name && c->head.source == h.source) k = c;
  v8::MaybeLocal<v8::UnboundScript> script;
  if (k) {
    readBack(k);  // here, if no thread has begun with it
    std::unique_lock<std::mutex> l(gLock);
    gChanged.wait(l, [&] { return k->done; });
  }
  if (k && k->good && k->task) {
    using SC = v8::ScriptCompiler;
    SC::Source source(
        src, origin, new SC::CachedData(k->file.data() + sizeof(Head), (int)k->head.size), k->task.release());
    script = SC::CompileUnboundScript(iso, &source, SC::kConsumeCodeCache);
    if (!source.GetCachedData()->rejected)
      h.size = k->head.size;
    else
      LOGI("kept code not taken: %s", name.c_str());
  } else {
    v8::ScriptCompiler::Source source(src, origin);
    script = v8::ScriptCompiler::CompileUnboundScript(iso, &source);
  }
  v8::Local<v8::UnboundScript> s;
  if (!script.ToLocal(&s)) return {};
  gUsed.push_back({v8::Global<v8::UnboundScript>(iso, s), h});
  return s->BindToCurrentContext();
}

bool codeKeep(v8::Isolate* iso, bool more) {
  if (earlyDir().empty()) return false;
  for (auto& u : gUsed) {
    if (u.head.size && !more) continue;
    v8::HandleScope hs(iso);
    std::shared_ptr<v8::ScriptCompiler::CachedData> code(v8::ScriptCompiler::CreateCodeCache(u.script.Get(iso)));
    size_t least = u.head.size + u.head.size / 20;
    if (!u.head.size) u.head.size = 1;  // tried
    if (code && (size_t)code->length > least) {
      u.head.size = code->length;
      earlyRun([code, h = u.head]() mutable {
        h.code = hashBytes(code->data, code->length);
        writeWhole(pathOf(h), std::string((const char*)&h, sizeof h), code->data, code->length);
      });
    }
    if (!more) return true;
  }
  // what other versions of the scripts left
  for (auto& k : gKept) {
    bool used = false;
    for (auto& u : gUsed) used = used || (u.head.name == k->head.name && u.head.source == k->head.source);
    if (!used) unlink(pathOf(k->head).c_str());
  }
  return false;
}

void codeReset() {
  gUsed.clear();
  // a thread may still be reading one back; it holds its own reference, but the isolate goes now
  for (auto& k : gKept) readBack(k);
  std::unique_lock<std::mutex> l(gLock);
  gChanged.wait(l, [] {
    for (auto& k : gKept)
      if (!k->done) return false;
    return true;
  });
  gKept.clear();
}

}  // namespace rt
