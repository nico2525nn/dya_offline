// SPDX-License-Identifier: GPL-3.0-or-later
// 2D canvases that only served to fill a WebGL texture: the game draws one for every texture it composes, never
// touches it again, and keeps it. A while after the texture was filled the canvas' own texture is read back
// (without waiting for the GPU), compressed on a thread and freed. Whoever touches the canvas after all gets the
// same pixels back first (canvasWake).
#include <zlib.h>

#include <atomic>
#include <cstring>
#include <thread>

#include "runtime.h"

namespace rt {

constexpr int kIdleTicks = 12;            // of sleepTick: some seconds
constexpr int kWorthPixels = 128 * 1024;  // smaller canvases are left alone

// One canvas at a time is on its way.
struct Job {
  int canvas = 0;
  unsigned uses = 0;  // the canvas' then: any use since makes the job void
  GLuint pbo = 0;
  GLsync read = nullptr;
  std::vector<uint8_t> px, packed;
  std::atomic<bool> done{false};
};

static std::shared_ptr<Job> gJob;

static Canvas* untouched(const Job& j) {
  Canvas* c = canvasById(j.canvas);
  return c && c->uses == j.uses && c->tex ? c : nullptr;
}

static bool wanted(const Canvas& c) {
  return c.kind == CanvasKind::C2D && c.tex && c.copied && !c.inLayers && !c.handOver && c.idle >= kIdleTicks &&
         c.w * c.h >= kWorthPixels;
}

static void startReading(const Canvas& c) {
  gJob = std::make_shared<Job>();
  gJob->canvas = c.id;
  gJob->uses = c.uses;
  webglRestoreState();
  glGenBuffers(1, &gJob->pbo);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, gJob->pbo);
  glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)c.w * c.h * 4, nullptr, GL_STREAM_READ);
  glBindFramebuffer(GL_FRAMEBUFFER, c.fbo);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glReadPixels(0, 0, c.w, c.h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  gJob->read = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

static void compress(std::shared_ptr<Job> j) {
  uLongf n = compressBound(j->px.size());
  std::vector<uint8_t> out(n);
  if (compress2(out.data(), &n, j->px.data(), j->px.size(), 1) == Z_OK) j->packed.assign(out.data(), out.data() + n);
  j->px = std::vector<uint8_t>();
  j->done = true;
}

static void takePixels() {
  GLint state = GL_UNSIGNALED;
  glGetSynciv(gJob->read, GL_SYNC_STATUS, 1, nullptr, &state);
  if (state != GL_SIGNALED) return;
  glDeleteSync(gJob->read);
  gJob->read = nullptr;
  Canvas* c = untouched(*gJob);
  if (c) {
    size_t n = (size_t)c->w * c->h * 4;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, gJob->pbo);
    if (void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)n, GL_MAP_READ_BIT)) {
      gJob->px.assign((uint8_t*)p, (uint8_t*)p + n);
      if (!glUnmapBuffer(GL_PIXEL_PACK_BUFFER)) gJob->px.clear();
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  }
  glDeleteBuffers(1, &gJob->pbo);
  if (gJob->px.empty())
    gJob = nullptr;
  else
    std::thread(compress, gJob).detach();
}

void sleepTick() {
  for (auto& kv : gRt->canvases) {
    kv.second->idle++;
    if (kv.second->msStencil && ++kv.second->pathIdle > kIdleTicks) canvasDropStencil(kv.second.get());
  }
  if (!gJob) {
    if (!gDiag.sleep || !canvasCanSleep()) return;
    for (auto& kv : gRt->canvases)
      if (wanted(*kv.second)) return startReading(*kv.second);
  } else if (gJob->read)
    takePixels();
  else if (gJob->done) {
    Canvas* c = untouched(*gJob);
    if (c && !gJob->packed.empty()) {
      int w = c->w, h = c->h;
      canvasFree(c);
      if (gDebugLog) LOGI("canvas %d %dx%d sleeps in %zu KB", c->id, w, h, gJob->packed.size() / 1024);
      c->packed = std::move(gJob->packed);
    }
    gJob = nullptr;
  }
}

void canvasWake(Canvas* c) {
  if (c->packed.empty()) return;
  double t0 = monoMs();
  std::vector<uint8_t> packed = std::move(c->packed), px((size_t)c->w * c->h * 4);
  c->packed.clear();
  canvasAllocate(c);
  uLongf n = px.size();
  if (uncompress(px.data(), &n, packed.data(), packed.size()) != Z_OK || n != px.size()) {
    LOGE("canvas %d lost its picture", c->id);
    return;
  }
  glBindTexture(GL_TEXTURE_2D, c->tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  webglRestoreState();
  if (gDebugLog) LOGI("canvas %d woken in %.1f ms", c->id, monoMs() - t0);
}

void sleepReset() { gJob = nullptr; }  // (its GL objects go with the context)

}  // namespace rt
