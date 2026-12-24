// SPDX-License-Identifier: GPL-3.0-or-later
// The bat cursor in front of everything (js/72-cursor.js), in a buffer the display reads while it is being written.
//
// A frame that is drawn, handed over, picked up and shown is 30 to 50 ms old when it is seen. The cursor does not go
// that way: its layer is a buffer over the whole area it can be in, which the display hardware reads line by line
// each time it refreshes the panel. Every report of the touch panel moves the cursor in that very buffer, on the UI
// thread and with the CPU, so the next lines read have it where the finger is.
// What it looks like still comes from the page (a frame's drawing, copied when the GPU is done with it). Its place is
// always one for which the finger has been measured.
//
// Not every device looks into a buffer again that it was given before. Where that is not known to work, the layer is as
// small as the picture and is moved instead (Way::moved): plain SurfaceFlinger work, a refresh or two later, but still
// past the page's script, the wait for a frame and the GPU's work on it (sc.cc, handOver).
//
// For such a device the player can also try two buffers with the same in them (Way::swapped): each report goes into
// both, and the other one is shown from the next pick-up on. A display that reads the layer itself then has it as soon
// as with one buffer. Where something on the way keeps what it made of a layer until that layer is another one (in
// Android 12 the GPU's picture of the layers, ClientCompositionRequestCache, and what the display controller is told,
// HwcBufferCache), it is another one each time.
//
// A pixel goes from the old picture to the new one in one write, never through nothing: a refresh that comes in
// between shows a part of the cursor one report older, but no gap.
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <poll.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "runtime.h"

namespace rt {

static std::mutex gMu;  // all of this: the UI thread, the JS thread and the one that takes the pictures

static struct {
  int canvas = -1;
  float x = 0, y = 0, size = 0;          // its middle and side, CSS px
  float k = 0, fx = 0, fy = 0;           // k: how far it goes with the finger, from (fx, fy) on; 0: not at all
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // limits of the middle
  int64_t touch = 0;                     // which finger: see touchKey
  float density = 1;                     // window px per CSS px
} gCursor;

// Something this device cannot do: the page draws the cursor, as before.
static std::atomic<bool> gCannot{false};

void cursorCannot(const char* why) {
  if (!gCannot.exchange(true)) LOGE("the cursor is drawn with the frame: %s", why);
}

// Whether the display of this device shows what is written into a buffer it already has. Android knows a usage for that
// (FRONT_BUFFER, 13), but says no to it even where it works, and nothing here can see the panel. With one buffer the
// cursor stood still and shook on a Redmi Note 9T (Android 12). So that only where it has been looked at: Snapdragon
// 888 (Xperia 5 III) and Helio G99, both with Android 13.
static bool knownDisplay() {
  static const bool known = [] {
    char soc[PROP_VALUE_MAX] = "";
    __system_property_get("ro.soc.model", soc);
    bool ok = android_get_device_api_level() >= 33 && (!strncmp(soc, "SM8350", 6) || !strncmp(soc, "MT6789", 6));
    LOGI("the cursor's layer is %s (%s)", ok ? "written while it is shown" : "moved", soc);
    return ok;
  }();
  return known;
}

enum class Way { page, front, moved, swapped };

static std::atomic<int> gChoice{0};  // the player's: 0 what is known to work, 1 the quickest, 2 as the game has it

static Way way() {
  if (gChoice == 2 || gCannot || !scActive()) return Way::page;
  if (gDiag.cursorFront >= 0) return (Way)std::min(gDiag.cursorFront, 3);
  return knownDisplay() ? Way::front : gChoice == 1 ? Way::swapped : Way::moved;
}

static int64_t touchKey(int64_t downTime, int id) { return downTime * 32 + id; }

static int64_t gTouch = 0;
static float gX = 0, gY = 0;  // the finger, CSS px

struct Box {
  int l = 0, t = 0, r = 0, b = 0;

  bool empty() const { return l >= r || t >= b; }

  Box in(const Box& o) const { return {std::max(l, o.l), std::max(t, o.t), std::min(r, o.r), std::min(b, o.b)}; }
};

// What it looks like: the part of the page's drawing that has something in it, as it lies in the panel's memory.
static struct {
  std::vector<uint32_t> px;
  int side = 0;  // of the whole drawing
  Box at;        // that part of it
} gPicture;

static struct {
  AHardwareBuffer* ahb[2] = {};  // the second: Way::swapped
  int up = 0;                    // the one that is shown
  double until = 0;              // that stays so: the pick-up it is there for, ms
  int w = 0, h = 0, stride = 0;
  ARect win = {0, 0, 0, 0};  // where it is in the window
  float scale = 1;           // its pixels per window pixel
  int transform = 0;
  Box drawn;
  int u = 0, v = 0;    // where the picture's corner is, or would be
  bool shown = false;  // by the display
} gFront;

// The layer that is moved. Its picture seldom changes; it then gets another buffer, the last ones may still be read.
static struct {
  bool layer = false;  // made (JS thread)
  AHardwareBuffer* ahb[4] = {};
  int next = 0, side = 0, stride = 0;
  bool stale = true;  // the picture is another one than the layer has
  bool shown = false;
  int transform = 0, size = 0;  // size: window px
  ARect at = {0, 0, 0, 0};
} gMoved;

struct Drawn {
  double t, x, y, took;
};

struct Shown {
  int fence = -1;
  float x = 0, y = 0;
};

static std::mutex gLogMu;  // gMoves, gRefreshes: SurfaceFlinger's callbacks come with a lock of their own
static std::vector<Shown> gMoves;
static int gFirstMove = 0;  // the id of gMoves[0]

static std::vector<Drawn> gLog;  // gDiag.frameLog
static std::vector<int> gRefreshes;

void cursorRefreshed(int fence) {
  std::lock_guard<std::mutex> lk(gLogMu);
  if (gRefreshes.size() < 300)
    gRefreshes.push_back(fence);
  else if (fence >= 0)
    close(fence);
}

// A panel with a memory of its own (phones) is only sent what is presented to it. Where it refreshes more often than
// the page draws, the cursor asks for the refreshes in between.
static void refresh(double now) {
  static double last = 0;
  const double period = vsyncMs();
  if (period <= 0 || loopInterval() < period * 1.5) return;
  if (now - last < period * .45) return;  // that one is still to come
  last = now;
  scFrontAgain(gFront.ahb[0]);
}

void cursorMoved(int id, int fence) {
  std::lock_guard<std::mutex> lk(gLogMu);
  id -= gFirstMove;
  if (id >= 0 && id < (int)gMoves.size() && gMoves[id].fence < 0)
    gMoves[id].fence = fence;
  else if (fence >= 0)
    close(fence);
}

// The id for scFront...'s transaction: it says when this place was shown. -1: nobody asks.
static int logMove(float x, float y) {
  if (!gDiag.frameLog) return -1;
  std::lock_guard<std::mutex> lk(gLogMu);
  if (gMoves.size() >= 300) return -1;
  gMoves.push_back({-1, x, y});
  return gFirstMove + (int)gMoves.size() - 1;
}

static int64_t followed() { return gCursor.canvas >= 0 && gCursor.k > 0 ? gCursor.touch : 0; }

int cursorFollows() {
  std::lock_guard<std::mutex> lk(gMu);
  return !gTouch || followed() != gTouch ? 0 : gMoved.layer ? 2 : 1;
}

// The middle of the cursor for the finger as it is known now, window px.
static void middle(float* x, float* y) {
  const auto& c = gCursor;
  *x = c.x;
  *y = c.y;
  if (gTouch && followed() == gTouch) {
    *x = std::max(c.x0, std::min(c.x1, c.x + (gX - c.fx) * c.k));
    *y = std::max(c.y0, std::min(c.y1, c.y + (gY - c.fy) * c.k));
  }
  *x *= c.density;
  *y *= c.density;
}

// Where a square of the window (in pixels of the buffer, from its corner) lies in a buffer the display turns.
static void turned(int x, int y, int side, int* u, int* v) {
  const auto& f = gFront;
  *u = x;
  *v = y;
  if (f.transform == ANATIVEWINDOW_TRANSFORM_ROTATE_90)
    *u = y, *v = f.h - x - side;
  else if (f.transform == ANATIVEWINDOW_TRANSFORM_ROTATE_270)
    *u = f.w - y - side, *v = x;
  else if (f.transform == ANATIVEWINDOW_TRANSFORM_ROTATE_180)
    *u = f.w - x - side, *v = f.h - y - side;
}

static void dropMoved() {
  for (auto& b : gMoved.ahb)
    if (b) AHardwareBuffer_release(b);
  gMoved = {};
}

// The picture in a buffer the layer does not have now; null: none.
static AHardwareBuffer* pictureBuffer() {
  auto& m = gMoved;
  const int n = gPicture.side;
  if (m.side != n) {
    for (auto& b : m.ahb) {
      if (b) AHardwareBuffer_release(b);
      b = nullptr;
    }
    m.side = n;
  }
  AHardwareBuffer*& ahb = m.ahb[m.next];
  AHardwareBuffer_Desc b = {};
  if (!ahb) {
    b.width = b.height = n;
    b.layers = 1;
    b.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    b.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
              (1ULL << 11) /* COMPOSER_OVERLAY */;
    if (AHardwareBuffer_allocate(&b, &ahb) != 0) {
      ahb = nullptr;
      cursorCannot("no buffer");
      return nullptr;
    }
  }
  AHardwareBuffer_describe(ahb, &b);
  void* mem = nullptr;
  if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &mem) != 0 || !mem) {
    cursorCannot("no writing to its buffer");
    return nullptr;
  }
  memset(mem, 0, (size_t)b.stride * n * 4);
  const Box& at = gPicture.at;
  for (int y = at.t; y < at.b; y++)
    memcpy((uint32_t*)mem + (size_t)y * b.stride + at.l, gPicture.px.data() + (size_t)(y - at.t) * (at.r - at.l),
        (at.r - at.l) * 4);
  AHardwareBuffer_unlock(ahb, nullptr);
  m.next = (m.next + 1) % 4;
  return ahb;
}

static void moveLayer() {
  auto& m = gMoved;
  const double t0 = monoMs();
  if (gCursor.canvas < 0 || gPicture.side <= 0 || m.size <= 0) return;  // (hidden by whoever took it away)
  float x, y;
  middle(&x, &y);
  const int l = lroundf(x - m.size / 2.f), t = lroundf(y - m.size / 2.f);
  const ARect at = {l, t, l + m.size, t + m.size};
  if (m.shown && !m.stale && !memcmp(&at, &m.at, sizeof at)) return;
  AHardwareBuffer* fresh = nullptr;
  if (m.stale && !(fresh = pictureBuffer())) return;
  scFrontMove(fresh, m.side, at, m.transform, logMove(x, y));
  m.stale = false;
  m.shown = true;
  m.at = at;
  if (gDiag.frameLog && gLog.size() < 4000) gLog.push_back({t0, x, y, monoMs() - t0});
}

// changed: the picture is another one than last time
static void paint(bool changed = false) {
  if (gMoved.layer) return moveLayer();
  auto& f = gFront;
  if (!f.ahb[0]) return;
  const double t0 = monoMs();
  const bool on = gCursor.canvas >= 0 && gPicture.side > 0;
  Box now;
  int u = 0, v = 0;  // the picture's part in the buffer
  float x = 0, y = 0;
  if (on) {
    middle(&x, &y);
    const float half = gPicture.side / 2.f;
    turned(
        lroundf((x - f.win.left) * f.scale - half), lroundf((y - f.win.top) * f.scale - half), gPicture.side, &u, &v);
    u += gPicture.at.l;
    v += gPicture.at.t;
    now = Box{u, v, u + gPicture.at.r - gPicture.at.l, v + gPicture.at.b - gPicture.at.t}.in({0, 0, f.w, f.h});
    if (now.empty()) now = {};
  }
  const Box& old = f.drawn;
  if (f.ahb[1] && !changed && u == f.u && v == f.v && old.empty() == now.empty()) return;
  Box all = old.empty() ? now : old;
  if (!now.empty())
    all = {std::min(all.l, now.l), std::min(all.t, now.t), std::max(all.r, now.r), std::max(all.b, now.b)};
  if (all.empty()) return;
  const int pw = gPicture.at.r - gPicture.at.l;
  auto write = [&](AHardwareBuffer* ahb) {
    void* mem = nullptr;
    const ARect rect = {all.l, all.t, all.r, all.b};
    if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, &rect, &mem) != 0 || !mem) return false;
    for (int row = all.t; row < all.b; row++) {
      uint32_t* line = (uint32_t*)mem + (size_t)row * f.stride;
      if (row < now.t || row >= now.b) {
        if (row >= old.t && row < old.b) memset(line + old.l, 0, (old.r - old.l) * 4);
        continue;
      }
      if (all.l < now.l) memset(line + all.l, 0, (now.l - all.l) * 4);
      memcpy(line + now.l, gPicture.px.data() + (size_t)(row - v) * pw + (now.l - u), (now.r - now.l) * 4);
      if (now.r < all.r) memset(line + now.r, 0, (all.r - now.r) * 4);
    }
    AHardwareBuffer_unlock(ahb, nullptr);
    return true;
  };
  // the one on the screen first
  if (!write(f.ahb[f.up]) || (f.ahb[1] && !write(f.ahb[1 - f.up]))) return cursorCannot("no writing to its buffer");
  f.drawn = now;
  f.u = u;
  f.v = v;
  const double t = monoMs();
  if (f.shown && f.ahb[1]) {
    // once for each pick-up: two reports before it would come back to the one that is on the screen
    if (t >= f.until) {
      f.up = 1 - f.up;
      f.until = loopPickUp(t);
    }
    scFrontSwap(f.ahb[f.up], on ? logMove(x, y) : -1);
  } else if (f.shown)
    refresh(t);
  if (!gDiag.frameLog || !on) return;
  if (gLog.size() < 4000) gLog.push_back({t, x, y, t - t0});
}

static void dropFront() {
  for (auto& b : gFront.ahb)
    if (b) AHardwareBuffer_release(b);
  gFront = {};
}

void cursorReset() {
  std::lock_guard<std::mutex> lk(gMu);
  gCursor = {};
  gPicture = {};
  dropFront();
  dropMoved();
}

void cursorSurfaceGone() {
  std::lock_guard<std::mutex> lk(gMu);
  dropFront();
  dropMoved();
}

bool cursorLayer(Layer* l) {
  std::lock_guard<std::mutex> lk(gMu);
  const auto& c = gCursor;
  if (c.canvas < 0) return false;
  l->canvas = c.canvas;
  l->x = c.x - c.size / 2;
  l->y = c.y - c.size / 2;
  l->w = l->h = c.size;
  return true;
}

// JS thread: the buffer is there, and has room for every place the cursor can go to.
static void makeRoom(int side, int transform, int windowW, int windowH, bool two) {
  const auto& c = gCursor;
  auto& f = gFront;
  const float d = c.density, half = c.size / 2 * d;
  const int window[2] = {windowW, windowH};
  // without limits it goes anywhere: some room around it then, and more when that is used up
  auto range = [&](float at, float lo, float hi, int axis, float room, int* from, int* to) {
    lo = std::max(lo * d, at * d - room) - half;
    hi = std::min(hi * d, at * d + room) + half;
    *from = std::max(0, (int)std::floor(lo));
    *to = std::min(window[axis], (int)std::ceil(hi));
  };
  auto want = [&](float room) {
    ARect r;
    range(c.x, c.x0, c.x1, 0, room, &r.left, &r.right);
    range(c.y, c.y0, c.y1, 1, room, &r.top, &r.bottom);
    return r;
  };
  const float scale = side / std::max(1.f, transform ? (float)side : c.size * d);
  const ARect need = want(half / 2);
  if (need.left >= need.right || need.top >= need.bottom) return;
  if (f.ahb[0] && two == !!f.ahb[1] && f.transform == transform && std::abs(f.scale - scale) < 1e-4f &&
      f.win.left <= need.left && f.win.top <= need.top && f.win.right >= need.right && f.win.bottom >= need.bottom) {
    if (!f.shown) f.shown = scFrontShow(f.ahb[f.up], f.win, f.w, f.h, transform);
    return;
  }
  ARect win = want(4 * half);
  const bool quarter = transform & ANATIVEWINDOW_TRANSFORM_ROTATE_90;
  const int w = std::max(1l, lroundf((win.right - win.left) * scale)),
            h = std::max(1l, lroundf((win.bottom - win.top) * scale));
  AHardwareBuffer_Desc b = {};
  b.width = quarter ? h : w;
  b.height = quarter ? w : h;
  b.layers = 1;
  b.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  b.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
            (1ULL << 11) /* COMPOSER_OVERLAY */;
  dropFront();
  for (int i = 0; i <= (int)two; i++) {
    if (AHardwareBuffer_allocate(&b, &f.ahb[i]) != 0) {
      f.ahb[i] = nullptr;
      dropFront();
      return cursorCannot("no buffer");
    }
    AHardwareBuffer_describe(f.ahb[i], &b);
    void* mem = nullptr;
    if ((i && (int)b.stride != f.stride) ||
        AHardwareBuffer_lock(f.ahb[i], AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &mem) != 0 || !mem) {
      dropFront();
      return cursorCannot("no writing to its buffer");
    }
    memset(mem, 0, (size_t)b.stride * b.height * 4);
    AHardwareBuffer_unlock(f.ahb[i], nullptr);
    f.stride = b.stride;
  }
  f.w = b.width;
  f.h = b.height;
  f.win = win;
  f.scale = scale;
  f.transform = transform;
  paint();
  f.shown = scFrontShow(f.ahb[f.up], win, f.w, f.h, transform);
}

// ---- the pictures: copied when the GPU is done with them, on a thread of their own

struct Job {
  CompRef ref;
  AHardwareBuffer* ahb = nullptr;
  int side = 0, fence = -1;
  bool flip = false;
  int transform = 0, size = 0;  // for gMoved
};

static std::mutex gJobMu;
static std::condition_variable gJobCv;
static std::vector<Job> gJobs;

static void takePicture(const Job& j) {
  void* mem = nullptr;
  AHardwareBuffer_Desc b;
  AHardwareBuffer_describe(j.ahb, &b);
  static std::vector<uint32_t> px;
  const int n = j.side;
  if ((int)b.width != n || (int)b.height != n) return cursorCannot("its picture has another size");
  if (AHardwareBuffer_lock(j.ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &mem) != 0 || !mem)
    return cursorCannot("its picture cannot be read");
  auto line = [&](int y) { return (const uint32_t*)mem + (size_t)(j.flip ? n - 1 - y : y) * b.stride; };
  Box at = {n, n, 0, 0};
  for (int y = 0; y < n; y++) {
    const uint32_t* p = line(y);
    int l = 0, r = n;
    while (l < n && !p[l]) l++;
    if (l == n) continue;
    while (!p[r - 1]) r--;
    at = {std::min(at.l, l), std::min(at.t, y), std::max(at.r, r), y + 1};
  }
  if (at.empty()) at = {};
  px.resize((size_t)(at.r - at.l) * (at.b - at.t));
  for (int y = at.t; y < at.b; y++)
    memcpy(px.data() + (size_t)(y - at.t) * (at.r - at.l), line(y) + at.l, (at.r - at.l) * 4);
  AHardwareBuffer_unlock(j.ahb, nullptr);
  std::lock_guard<std::mutex> lk(gMu);
  if (gCursor.canvas != j.ref.canvas) return;  // meanwhile it is gone
  const Box& was = gPicture.at;
  const bool changed =
      gPicture.side != n || was.l != at.l || was.t != at.t || was.r != at.r || was.b != at.b || gPicture.px != px;
  gMoved.stale |= changed;
  std::swap(gPicture.px, px);
  gPicture.side = n;
  gPicture.at = at;
  if (gMoved.transform != j.transform || gMoved.size != j.size) gMoved.shown = false;
  gMoved.transform = j.transform;
  gMoved.size = j.size;
  paint(changed);
}

static void pictureThread() {
  for (;;) {
    std::vector<Job> jobs;
    {
      std::unique_lock<std::mutex> lk(gJobMu);
      gJobCv.wait(lk, [] { return !gJobs.empty(); });
      jobs.swap(gJobs);
    }
    for (auto& j : jobs) {
      if (&j == &jobs.back()) {
        pollfd p{j.fence, POLLIN, 0};
        if (j.fence < 0 || poll(&p, 1, 200) > 0) takePicture(j);
      }
      // a picture that was not looked at may still be drawn: whoever draws into the buffer next waits for that
      CompDone d;
      d.refs.push_back(j.ref);
      d.fenceFd = j.fence;
      compPushDone(std::move(d));
      AHardwareBuffer_release(j.ahb);
    }
  }
}

// JS thread, a frame with the cursor in it. What it returns takes the fence of the frame's drawing (any thread).
std::function<void(int fence)> cursorPicture(
    const CompRef& ref, void* ahb, int side, int transform, int windowW, int windowH) {
  int size = 0;
  {
    std::lock_guard<std::mutex> lk(gMu);
    const Way w = way();
    if (gCursor.canvas >= 0 && w == Way::moved) {
      if (gFront.ahb[0]) scFrontHide();
      dropFront();
      if (!gMoved.layer) gMoved.layer = scFrontMake();
      size = lroundf(gCursor.size * gCursor.density);
    } else if (gCursor.canvas >= 0 && w != Way::page) {
      dropMoved();
      makeRoom(side, transform, windowW, windowH, w == Way::swapped);
    }
  }
  AHardwareBuffer_acquire((AHardwareBuffer*)ahb);
  return [=](int fence) {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(pictureThread).detach(); });
    std::lock_guard<std::mutex> lk(gJobMu);
    // GL rows are stored bottom first; one that was turned for the panel lies the way it is shown
    gJobs.push_back({ref, (AHardwareBuffer*)ahb, side, fence, !transform, transform, size});
    gJobCv.notify_one();
  };
}

// cursor(canvas, x, y, size, k, fx, fy, x0, y0, x1, y1, down): all CSS px, down: when the finger it follows came down
// and which one, [ms, id]; cursor(-1): none; cursor(): whether it can be shown this way
void H_cursor(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (a.Length() == 0) {
    a.GetReturnValue().Set(way() != Way::page);
    return;
  }
  auto ctx = a.GetIsolate()->GetCurrentContext();
  auto f = [&](int i) { return (float)num(ctx, a[i]); };
  int canvas = (int)num(ctx, a[0]), before;
  {
    std::lock_guard<std::mutex> lk(gMu);
    before = gCursor.canvas;
    if (canvas < 0) {
      gCursor = {};
      gPicture = {};
      gFront.shown = gMoved.shown = false;
      gMoved.stale = true;
      paint();
      scFrontHide();
      if (way() == Way::page) {
        dropFront();
        dropMoved();
      }
    } else {
      const int64_t down = llround(num(ctx, a[11]) + gRt->t0);
      gCursor = {canvas, f(1), f(2), f(3), f(4), f(5), f(6), f(7), f(8), f(9), f(10), touchKey(down, (int)f(12)),
          gRt->density};
    }
  }
  if (canvas != before)
    for (int id : {before, canvas})
      if (Canvas* c = canvasById(id)) c->inLayers = c->cpuReads = id == canvas;
  markDirty();
}

extern "C" JNIEXPORT void JNICALL Java_jp_dya_offline_rt_NativeRuntime_nCursorWay(JNIEnv*, jclass, jint choice) {
  gChoice = choice;
}

// UI thread: where the first finger is (CSS px), and what tells it from others.
extern "C" JNIEXPORT void JNICALL Java_jp_dya_offline_rt_NativeRuntime_nFinger(
    JNIEnv*, jclass, jlong downTime, jint id, jfloat x, jfloat y) {
  std::lock_guard<std::mutex> lk(gMu);
  gTouch = touchKey(downTime, id);
  gX = x;
  gY = y;
  if (followed() == gTouch) paint();
}

// cursorLog() -> [[when it was drawn (CLOCK_MONOTONIC ms), x, y (window px, the middle), how long that took, ...],
// [refreshes it asked for, ...], [when a place it was moved to was shown, x, y, ...]]
void H_cursorLog(const v8::FunctionCallbackInfo<v8::Value>& a) {
  auto iso = a.GetIsolate();
  auto ctx = iso->GetCurrentContext();
  std::vector<Drawn> l;
  std::vector<int> fences;
  std::vector<Shown> moves;
  {
    std::lock_guard<std::mutex> lk(gMu);
    l.swap(gLog);
  }
  {
    std::lock_guard<std::mutex> lk(gLogMu);
    fences.swap(gRefreshes);
    moves.swap(gMoves);
    gFirstMove += (int)moves.size();
  }
  auto out = v8::Array::New(iso);
  uint32_t i = 0;
  for (auto& r : l)
    for (double v : {r.t, r.x, r.y, r.took}) out->Set(ctx, i++, v8::Number::New(iso, v)).Check();
  auto shown = v8::Array::New(iso);
  i = 0;
  for (int fd : fences) {
    const double t = fd >= 0 ? fenceSignalMs(fd, 100) : 0;
    if (fd >= 0) close(fd);
    if (t > 0) shown->Set(ctx, i++, v8::Number::New(iso, t)).Check();
  }
  auto moved = v8::Array::New(iso);
  i = 0;
  for (auto& m : moves) {
    const double t = m.fence >= 0 ? fenceSignalMs(m.fence, 100) : 0;
    if (m.fence >= 0) close(m.fence);
    if (t > 0)
      for (double v : {t, (double)m.x, (double)m.y}) moved->Set(ctx, i++, v8::Number::New(iso, v)).Check();
  }
  v8::Local<v8::Value> all[] = {out, shown, moved};
  a.GetReturnValue().Set(v8::Array::New(iso, all, 3));
}

}  // namespace rt
