// SPDX-License-Identifier: GPL-3.0-or-later
// 2D canvases whose texture nobody uses: the game draws one for every WebGL texture it composes, never touches
// it again, and keeps it. Most of them are drawn again from their list if they are needed after all. The others
// (they show other canvases, or were drawn in several goes) are read back without waiting for the GPU and
// compressed on a thread; canvasResolve then brings the same pixels back.
#include <zlib.h>

#include <atomic>
#include <cstring>
#include <thread>

#include "runtime.h"

namespace rt {

constexpr int kWorthPixels = 128 * 1024;  // smaller canvases are left alone

// One canvas at a time is on its way.
struct Job {
  int canvas = 0;
  unsigned serial = 0;  // the texture's allocation and contents then: others make the job void
  uint64_t pixels = 0;
  GLuint pbo = 0;
  GLsync read = nullptr;
  std::vector<uint8_t> px, packed;
  std::atomic<bool> done{false};
};

static std::shared_ptr<Job> gJob;

static Canvas* unchanged(const Job& j) {
  Canvas* c = canvasById(j.canvas);
  return c && c->tex && c->texSerial == j.serial && c->pixels == j.pixels && c->idle >= kIdleTicks ? c : nullptr;
}

static void startReading(const Canvas& c) {
  gJob = std::make_shared<Job>();
  gJob->canvas = c.id;
  gJob->serial = c.texSerial;
  gJob->pixels = c.pixels;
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
  if (Canvas* c = unchanged(*gJob)) {
    size_t n = (size_t)c->w * c->h * 4;
    webglRestoreState();
    glBindBuffer(GL_PIXEL_PACK_BUFFER, gJob->pbo);
    if (void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)n, GL_MAP_READ_BIT)) {
      gJob->px.assign((uint8_t*)p, (uint8_t*)p + n);
      if (!glUnmapBuffer(GL_PIXEL_PACK_BUFFER)) gJob->px.clear();
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  }
  glDeleteBuffers(1, &gJob->pbo);
  if (gJob->px.empty()) {
    gJob = nullptr;
    return;
  }
  std::thread([j = gJob] {
    thrAnyCore();
    compress(j);
  }).detach();
}

void sleepTick() {
  canvasStencilTick();
  if (!gDiag.sleep) return;
  Canvas* next = nullptr;
  for (auto& kv : gRt->canvases) {
    Canvas* c = kv.second.get();
    if (c->kind != CanvasKind::C2D || !c->tex || ++c->idle < kIdleTicks || c->w * c->h < kWorthPixels) continue;
    if (c2dRepeatable(c)) {
      if (gDebugLog) LOGI("canvas %d %dx%d gives its texture back", c->id, c->w, c->h);
      canvasDropTexture(c);
    } else if (c->copied && !c->inLayers)
      next = c;  // (drawn for a texture that is not made yet: it would be woken soon)
  }
  if (!gJob) {
    if (next && glq::direct()) startReading(*next);
  } else if (gJob->read)
    takePixels();
  else if (gJob->done) {
    Canvas* c = unchanged(*gJob);
    if (c && !gJob->packed.empty()) {
      if (gDebugLog) LOGI("canvas %d %dx%d sleeps in %zu KB", c->id, c->w, c->h, gJob->packed.size() / 1024);
      canvasDropTexture(c);
      c->packed = std::move(gJob->packed);
    }
    gJob = nullptr;
  }
}

void sleepUnpack(Canvas* c) {
  double t0 = monoMs();
  std::vector<uint8_t> packed = std::move(c->packed), px((size_t)c->w * c->h * 4);
  c->packed.clear();
  uLongf n = px.size();
  if (uncompress(px.data(), &n, packed.data(), packed.size()) != Z_OK || n != px.size()) {
    LOGE("canvas %d lost its picture", c->id);
    return;
  }
  webglRestoreState();
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, c->tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  c2dTextureBack(c);
  if (gDebugLog) LOGI("canvas %d woken in %.1f ms", c->id, monoMs() - t0);
}

void sleepReset() { gJob = nullptr; }  // (its GL objects go with the context)

}  // namespace rt
