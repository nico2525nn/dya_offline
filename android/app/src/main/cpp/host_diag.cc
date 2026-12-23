// SPDX-License-Identifier: GPL-3.0-or-later
// Measurements for debuggable builds: counters (__host.stats), switches (__host.diag), GPU timer
// queries and the V8 CPU profiler. Release builds do not get these functions.
#include <malloc.h>
#include <v8-profiler.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <sstream>

#include "runtime.h"

namespace rt {

Diag gDiag;
DiagStats gDiagStats;
Stats gStats;

// garbage collections on the JS thread (debuggable builds count them)
static struct {
  double minor = 0, major = 0, ms = 0, t0 = 0;
} gGc;

static void gcStart(v8::Isolate*, v8::GCType type, v8::GCCallbackFlags) {
  if (type & v8::kGCTypeScavenge)
    gGc.minor++;
  else
    gGc.major++;
  gGc.t0 = monoMs();
}

static void gcEnd(v8::Isolate*, v8::GCType, v8::GCCallbackFlags) { gGc.ms += monoMs() - gGc.t0; }

static double lagPct(double p) {
  double n = 0;
  for (double v : gStats.lagHist) n += v;
  if (n <= 0) return 0;
  double acc = 0;
  for (int i = 0; i < 200; i++) {
    acc += gStats.lagHist[i];
    if (acc >= n * p) return i * 0.5 + 0.25;
  }
  return 100;
}

static void setNumbers(
    v8::Isolate* iso, v8::Local<v8::Object> o, std::initializer_list<std::pair<const char*, double>> values) {
  auto ctx = iso->GetCurrentContext();
  for (auto& kv : values) o->Set(ctx, v8str(iso, kv.first), v8::Number::New(iso, kv.second)).Check();
}

// GPU time per stage (GL_EXT_disjoint_timer_query: GL_TIME_ELAPSED with the core query calls);
// results are collected a few frames later, when available.
static const GLenum kTimeElapsed = 0x88BF;
static int gHasTimer = -1;

struct GpuQuery {
  GLuint id = 0;
  int stage = 0;
  bool pending = false;
};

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
    (q.stage == 0 ? gDiagStats.gpuDrawMs : q.stage == 1 ? gDiagStats.gpu2dMs : gDiagStats.gpuCompMs) += ns / 1e6;
    if (q.stage == 0) gDiagStats.gpuFrames++;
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
    if (!gQueries[i].id) {
      GLuint id = 0;
      GLQ_SYNC(pGenQueries(1, &id));
      gQueries[i].id = id;
    }
    gQueries[i].stage = stage;
    {
      GLuint id = gQueries[i].id;
      GLQ(pBeginQuery(kTimeElapsed, id));
    }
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

// mem(): what the memory is used for, as text (MB; textures without what the driver adds)
static void H_mem(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  std::ostringstream o;
  o.precision(3);
  for (auto& kv : gRt->images) {
    const Image& m = *kv.second;
    double mb = m.w * m.h * 4. / 1048576;
    o << "image " << kv.first << " " << m.w << "x" << m.h << " " << m.from.file << (m.px.empty() ? " -" : " decoded ")
      << m.px.size() / 1048576. << (m.premulTex ? " texture " : " -") << (m.premulTex ? mb : 0) << " encoded "
      << (m.from.bytes ? m.from.size / 1048576. : 0) << "\n";
  }
  for (auto& kv : gRt->canvases) {
    const Canvas& c = *kv.second;
    int shows = 0;
    for (auto& b : c.show) shows += b.tex != 0;
    o << "canvas " << c.id
      << (c.kind == CanvasKind::WebGL    ? " webgl "
             : c.kind == CanvasKind::C2D ? " 2d "
                                         : " - ")
      << c.w << "x" << c.h << " " << c.w * c.h * 4. / 1048576 << " a buffer, " << shows << " to show"
      << (c.kind == CanvasKind::C2D && c.tex ? ", own" : "") << (c.hasStencil ? ", stencil" : "")
      << (c.msColor ? ", colour 4x" : "") << (c.depthStencil ? ", depth" : "");
    if (!c.packed.empty()) o << ", asleep in " << c.packed.size() / 1048576.;
    o << "\n";
  }
  o << "audio " << audioBytes() / 1048576 << "\n";
  for (size_t i = 0; i < iso->NumberOfHeapSpaces(); i++) {
    v8::HeapSpaceStatistics s;
    iso->GetHeapSpaceStatistics(&s, i);
    if (s.physical_space_size())
      o << "v8 " << s.space_name() << " " << s.space_used_size() / 1048576. << " of "
        << s.physical_space_size() / 1048576. << "\n";
  }
  v8::HeapStatistics hs;
  iso->GetHeapStatistics(&hs);
  o << "v8 external " << hs.external_memory() / 1048576. << " malloced " << hs.malloced_memory() / 1048576. << "\n";
  struct mallinfo mi = mallinfo();
  o << "malloc used " << mi.uordblks / 1048576. << " mapped " << mi.hblkhd / 1048576. << "\n";
  a.GetReturnValue().Set(v8str(iso, o.str()));
}

// __host.diag({finish, query, noMsaa, invalidate, opaqueNoBlend, ...}) (debuggable builds)
static void H_diag(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  if (a[0]->IsObject()) {
    auto o = a[0].As<v8::Object>();
    // Each returns whether the switch is given and changes.
    auto flag = [&](const char* k, bool* dst) {
      v8::Local<v8::Value> v;
      if (!o->Get(ctx, v8str(iso, k)).ToLocal(&v) || v->IsUndefined() || v->BooleanValue(iso) == *dst) return false;
      *dst = !*dst;
      return true;
    };
    auto number = [&](const char* k, int* dst) {
      v8::Local<v8::Value> v;
      if (!o->Get(ctx, v8str(iso, k)).ToLocal(&v) || !v->IsNumber() || (int)num(ctx, v) == *dst) return false;
      *dst = (int)num(ctx, v);
      return true;
    };
    auto real = [&](const char* k, double* dst) {
      v8::Local<v8::Value> v;
      if (o->Get(ctx, v8str(iso, k)).ToLocal(&v) && v->IsNumber()) *dst = num(ctx, v);
    };
    flag("frameLog", &gDiag.frameLog);
    flag("lateStart", &gDiag.lateStart);
    real("napLead", &gDiag.napLead);
    flag("earlyFlush", &gDiag.earlyFlush);
    flag("finish", &gDiag.finish);
    flag("query", &gDiag.query);
    number("patch", &gDiag.patch);
    flag("c2dVerify", &gDiag.c2dVerify);
    flag("invalidate", &gDiag.invalidate);
    flag("opaqueNoBlend", &gDiag.opaqueNoBlend);
    flag("glCheck", &glq::gCheck);
    flag("scTimeline", &gDiag.scTimeline);
    number("adpf", &gDiag.adpf);
    number("settle", &gDiag.settle);
    flag("sleep", &gDiag.sleep);
    number("scUsage", &gDiag.scUsage);  // before sc
    number("cursorFront", &gDiag.cursorFront);
    number("cursorKick", &gDiag.cursorKick);
    if (number("scTurn", &gDiag.scTurn)) gRt->dirty = true;
    if (number("pacing", &gDiag.pacing)) applyFrameRate();
    if (number("jsNice", &gDiag.jsNice) | number("affinity", &gDiag.affinity)) thrApply();
    if (flag("glThread", &gDiag.glThread)) {
      if (gDiag.glThread)
        glq::start(gfxDisplay(), gfxContext());
      else
        glq::stop();
      gRt->dirty = true;
    }
    if (flag("scFail", &gDiag.scFail) | number("sc", &gDiag.sc)) applySc();
    if (flag("noMsaa", &gDiag.noMsaa)) {  // 2D canvases get their buffers again (contents are lost: the page redraws)
      for (auto& kv : gRt->canvases)
        if (kv.second->kind == CanvasKind::C2D) {
          canvasAllocate(kv.second.get());
        }
      gRt->dirty = true;
    }
  }
  auto r = v8::Object::New(iso);
  setNumbers(iso, r,
      {{"timerQuery", gHasTimer}, {"pacing", gDiag.pacing}, {"vsyncMs", vsyncMs()}, {"sc", gDiag.sc},
          {"jsNice", gDiag.jsNice}, {"affinity", gDiag.affinity}, {"adpf", gDiag.adpf}});
  std::pair<const char*, bool> flags[] = {{"finish", gDiag.finish}, {"query", gDiag.query}, {"noMsaa", gDiag.noMsaa},
      {"invalidate", gDiag.invalidate}, {"opaqueNoBlend", gDiag.opaqueNoBlend}, {"glThread", gDiag.glThread},
      {"scSupported", scSupported()}, {"scActive", scActive()}};
  for (auto& f : flags) r->Set(ctx, v8str(iso, f.first), v8::Boolean::New(iso, f.second)).Check();
  r->Set(ctx, v8str(iso, "threads"), v8str(iso, thrDescribe())).Check();
  a.GetReturnValue().Set(r);
}

// stats(reset): counters since the last reset
static void H_stats(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  bool reset = a.Length() > 0 && a[0]->BooleanValue(iso);
  const Stats& t = gStats;
  auto o = v8::Object::New(iso);
  setNumbers(iso, o,
      {{"frames", t.frames}, {"composites", t.composites}, {"frameMs", t.frameMs}, {"compositeMs", t.compositeMs},
          {"cpuFrame", t.cpuFrame}, {"cpuJs", t.cpuJs}, {"cpuMicro", t.cpuMicro}, {"cpuComposite", t.cpuComposite},
          {"threadCpu", cpuMs()}, {"webglRestores", gWebglRestores}, {"renderFrames", t.renderFrames},
          {"cpuRender", t.cpuRender}, {"slow8", t.slow8}, {"slow12", t.slow12}, {"wallMax", t.wallMax},
          {"canvasSize", t.canvasSize}, {"canvasSameSize", t.canvasSameSize}, {"paced", t.paced}, {"empty", t.empty},
          {"lagP50", lagPct(0.5)}, {"lagP90", lagPct(0.9)}, {"lagP99", lagPct(0.99)}});
  v8::HeapStatistics hs;
  iso->GetHeapStatistics(&hs);
  setNumbers(iso, o,
      {{"heapUsed", (double)hs.used_heap_size()}, {"gcMinor", gGc.minor}, {"gcMajor", gGc.major}, {"gcMs", gGc.ms}});
#if V8_MAJOR_VERSION >= 12
  setNumbers(iso, o, {{"heapAllocated", (double)hs.total_allocated_bytes()}});
#endif
  CompStats cs = compStats(reset);
  setNumbers(iso, o, {{"compositorFrames", cs.frames}, {"compositorMs", cs.ms}});
  const DiagStats& s = gDiagStats;
  ScStats ss = scStats(reset);
  glq::Stats qs = glq::stats(reset);
  auto dg = v8::Object::New(iso);
  setNumbers(iso, dg,
      {{"frames", s.frames}, {"jsMs", s.jsMs}, {"drawFinishMs", s.drawFinishMs}, {"compMs", s.compMs},
          {"compFinishMs", s.compFinishMs}, {"swapMs", s.swapMs}, {"gpuDrawMs", s.gpuDrawMs}, {"gpu2dMs", s.gpu2dMs},
          {"gpuCompMs", s.gpuCompMs}, {"c2dDraws", s.c2dDraws}, {"c2dPixels", s.c2dPixels}, {"c2dWrong", s.c2dWrong},
          {"unchanged", s.unchanged}, {"gpuFrames", s.gpuFrames}, {"invalidated", s.invalidated}, {"unsafe", s.unsafe},
          {"glCmds", (double)qs.cmds}, {"glSyncs", (double)qs.syncs}, {"glChunks", (double)qs.chunks},
          {"glBytes", (double)qs.bytes}, {"glExecMs", qs.execMs}, {"glWaitMs", qs.waitMs},
          {"glFrameWaits", (double)qs.frameWaits}, {"scTxns", ss.txns}, {"scBuffers", ss.buffers}, {"scMs", ss.ms},
          {"scForced", ss.releaseWaits}, {"adpfReports", adpfReports()}});
  o->Set(ctx, v8str(iso, "diag"), dg).Check();
  if (reset) {
    gStats = {};
    gGc = {};
    gDiagStats = {};
  }
  a.GetReturnValue().Set(o);
}

// Debug: V8 CPU profile of the JS thread (self time by function), for finding hot spots.
static v8::CpuProfiler* gProfiler = nullptr;

static void H_profStart(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  if (!gProfiler) {
    gProfiler = v8::CpuProfiler::New(iso);
    gProfiler->SetSamplingInterval(250);
  }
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
  for (auto& kv : self) {
    v.push_back({kv.second, kv.first});
    total += kv.second;
  }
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
  a.GetReturnValue().Set(v8str(iso, o.str()));
}

void H_frames(const v8::FunctionCallbackInfo<v8::Value>& a);  // framelog.cc

void installDiagFns(v8::Isolate* iso, v8::Local<v8::Object> host) {
  setFn(iso, host, "stats", H_stats);
  setFn(iso, host, "profStart", H_profStart);
  setFn(iso, host, "profStop", H_profStop);
  setFn(iso, host, "diag", H_diag);
  setFn(iso, host, "frames", H_frames);
  setFn(iso, host, "cursorLog", H_cursorLog);
  setFn(iso, host, "mem", H_mem);
  setFn(iso, host, "late",
      [](const v8::FunctionCallbackInfo<v8::Value>& a) { a.GetReturnValue().Set(v8str(a.GetIsolate(), lateState())); });
  iso->AddGCPrologueCallback(gcStart);
  iso->AddGCEpilogueCallback(gcEnd);
}

void diagReset() {
  if (gProfiler) {
    gProfiler->Dispose();
    gProfiler = nullptr;
  }
  for (auto& x : gQueries) x = GpuQuery();  // names of the GL context that is going away
  gActiveQuery = -1;
}

}  // namespace rt
