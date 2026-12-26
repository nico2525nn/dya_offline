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
// Not every device looks into a buffer again that it was given before. Where that is not known to work there are two
// buffers with the same in them (CursorWay::turns): each report goes into both, and the other one is shown from the
// next pick-up of SurfaceFlinger on. A display that reads the layer itself has it as soon as with one buffer. Where
// something on the way keeps what it made of a layer until that layer is another one (in Android 12 the GPU's picture
// of the layers, ClientCompositionRequestCache, and what the display controller is told, HwcBufferCache), it is
// another one each time.
//
// The buffer has the window's pixels, one for one, also where the page draws with fewer: many display controllers can
// read only few layers they have to scale, if any, and leave the others to the GPU, which takes longer.
//
// A pixel goes from the old picture to the new one in one write, never through nothing: a refresh that comes in
// between shows a part of the cursor one report older, but no gap.
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <poll.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "cursor_core.h"
#include "runtime.h"
#include "measure.h"
#include "cursor.h"
#include "sc.h"

namespace rt {

static std::mutex gMu;  // all of this: the UI thread, the JS thread and the one that takes the pictures

static_assert(kTurn90 == ANATIVEWINDOW_TRANSFORM_ROTATE_90 && kTurn180 == ANATIVEWINDOW_TRANSFORM_ROTATE_180 &&
              kTurn270 == ANATIVEWINDOW_TRANSFORM_ROTATE_270);

static CursorPlace gCursor;

// Something this device cannot do: the page draws the cursor, as before.
static std::atomic<bool> gCannot{false};

void cursorCannot(const char* why) {
  if (!gCannot.exchange(true)) LOGE("the cursor is drawn with the frame: %s", why);
}

static std::atomic<bool> gPlain{false};  // the player wants it as the game has it

static CursorWay way() {
  static char soc[PROP_VALUE_MAX] = "";
  static const int api = [] {
    __system_property_get("ro.soc.model", soc);
    LOGI("the cursor's layer is %s (%s)",
        looksAgain(android_get_device_api_level(), soc) ? "one buffer" : "two buffers in turn", soc);
    return android_get_device_api_level();
  }();
  return cursorWay({api, soc, scActive(), gPlain, gCannot, gDiag.cursorWay});
}

static int64_t touchKey(int64_t downTime, int id) { return downTime * 32 + id; }

static int64_t gTouch = 0;
static float gX = 0, gY = 0;  // the finger, CSS px

// How the CPU is said to write into the buffer. Often, and it may keep the memory in its caches: the vendor's code then
// cleans the caches for all of the buffer at each lock and each unlock, however little was written.
constexpr uint64_t kWrites = AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY;

static CursorPicture gOwn;      // what it looks like, as the page has drawn it
static CursorPicture gPicture;  // the same as large as it is shown, and as it lies in the panel's memory

static struct {
  AHardwareBuffer* ahb[2] = {};  // the second: CursorWay::turns
  int up = 0;                    // the one that is shown
  double until = 0;              // that stays so: the pick-up it is there for, ms
  int w = 0, h = 0, stride = 0;
  Box win;  // where it is in the window
  int transform = 0;
  Box drawn;
  int u = 0, v = 0;    // where the picture's corner is, or would be
  bool shown = false;  // by the display
} gFront;

// A panel with a memory of its own (phones) is only sent what is presented to it. Where it refreshes more often than
// the page draws, the cursor asks for the refreshes in between.
static void refresh(double now) {
  static double last = 0;
  const double period = vsyncMs();
  if (period <= 0 || loopInterval() < period * 1.5) return;
  if (now - last < period * .45) return;  // that one is still to come
  last = now;
  scFrontShow(gFront.ahb[0], kCursorRefresh);
}

static bool fingerDown() { return gTouch && gCursor.follows() == gTouch; }

bool cursorFollows() {
  std::lock_guard<std::mutex> lk(gMu);
  return fingerDown();
}

// Writes the cursor as it is now into its buffers, the one on the screen first. False: nothing is new there.
static bool draw(bool changed, bool on, float x, float y) {
  auto& f = gFront;
  Box now;
  int u = 0, v = 0;  // the picture's part in the buffer
  if (on) {
    const Box& at = gPicture.at;
    const float half = gPicture.side / 2.f;
    turnedCorner(
        lroundf(x - f.win.l - half), lroundf(y - f.win.t - half), gPicture.side, f.transform, f.w, f.h, &u, &v);
    u += at.l;
    v += at.t;
    now = Box{u, v, u + at.r - at.l, v + at.b - at.t}.in({0, 0, f.w, f.h});
    if (now.empty()) now = {};
  }
  if (f.ahb[1] && !changed && u == f.u && v == f.v && f.drawn.empty() == now.empty()) return false;
  const Box all = f.drawn.with(now);
  if (all.empty()) return false;
  for (AHardwareBuffer* ahb : {f.ahb[f.up], f.ahb[1 - f.up]}) {
    if (!ahb) continue;
    void* mem = nullptr;
    const ARect rect = {all.l, all.t, all.r, all.b};
    if (AHardwareBuffer_lock(ahb, kWrites, -1, &rect, &mem) != 0 || !mem) {
      cursorCannot("no writing to its buffer");
      return false;
    }
    movePicture((uint32_t*)mem, f.stride, f.drawn, now, gPicture, u, v);
    AHardwareBuffer_unlock(ahb, nullptr);
  }
  f.drawn = now;
  f.u = u;
  f.v = v;
  return true;
}

// Tells the display of what was written, as far as it has to be told.
static void send(double t, int logId) {
  auto& f = gFront;
  if (!f.ahb[1]) return refresh(t);
  // The other one once for each pick-up: two reports before it would come back to the one that is on the screen. But
  // each report is sent, a pick-up may come later than expected and would have none of what is only written.
  if (t >= f.until) {
    f.up = 1 - f.up;
    f.until = loopPickUp(t);
  }
  scFrontShow(f.ahb[f.up], logId);
}

// changed: the picture is another one than last time
static void paint(bool changed = false) {
  if (!gFront.ahb[0]) return;
  const double t0 = monoMs();
  const bool on = gCursor.canvas >= 0 && gPicture.side > 0;
  float x = 0, y = 0;
  if (on) gCursor.middle(fingerDown(), gX, gY, &x, &y);
  if (!draw(changed, on, x, y)) return;
  const double t = monoMs();
  if (on) cursorLogDrawn(t, x, y, t - t0);
  if (gFront.shown) send(t, on && gFront.ahb[1] ? cursorLogMove(x, y) : kCursorNoLog);
}

static bool place() {
  const auto& f = gFront;
  return scFrontPlace(f.ahb[f.up], {f.win.l, f.win.t, f.win.r, f.win.b}, f.w, f.h, f.transform);
}

static void dropFront() {
  for (auto& b : gFront.ahb)
    if (b) AHardwareBuffer_release(b);
  gFront = {};
}

void cursorReset() {
  std::lock_guard<std::mutex> lk(gMu);
  gCursor = {};
  gPicture = gOwn = {};
  dropFront();
}

void cursorSurfaceGone() {
  std::lock_guard<std::mutex> lk(gMu);
  dropFront();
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
static void makeRoom(int transform, int windowW, int windowH, bool two) {
  const auto& c = gCursor;
  auto& f = gFront;
  const float half = c.size / 2 * c.density;
  const Box need = cursorArea(c, half / 2, windowW, windowH);
  if (need.empty()) return;
  if (f.ahb[0] && two == !!f.ahb[1] && f.transform == transform && f.win.holds(need)) {
    if (!f.shown) f.shown = place();
    return;
  }
  const Box win = cursorArea(c, 4 * half, windowW, windowH);  // some more, for when that is used up
  const bool quarter = transform & ANATIVEWINDOW_TRANSFORM_ROTATE_90;
  const int w = win.r - win.l, h = win.b - win.t;
  AHardwareBuffer_Desc b = {};
  b.width = quarter ? h : w;
  b.height = quarter ? w : h;
  b.layers = 1;
  b.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  b.usage = kWrites | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | (1ULL << 11) /* COMPOSER_OVERLAY */;
  dropFront();
  for (int i = 0; i <= (int)two; i++) {
    if (AHardwareBuffer_allocate(&b, &f.ahb[i]) != 0) {
      f.ahb[i] = nullptr;
      dropFront();
      return cursorCannot("no buffer");
    }
    AHardwareBuffer_describe(f.ahb[i], &b);
    void* mem = nullptr;
    if ((i && (int)b.stride != f.stride) || AHardwareBuffer_lock(f.ahb[i], kWrites, -1, nullptr, &mem) != 0 || !mem) {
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
  f.transform = transform;
  paint();
  f.shown = place();
}

// ---- the pictures: copied when the GPU is done with them, on a thread of their own

struct Job {
  CompRef ref;
  AHardwareBuffer* ahb = nullptr;
  int side = 0, fence = -1;
  int shown = 0;  // its side on the window
  bool flip = false;
};

static std::mutex gJobMu;
static std::condition_variable gJobCv;
static std::vector<Job> gJobs;

static void takePicture(const Job& j) {
  void* mem = nullptr;
  AHardwareBuffer_Desc b;
  AHardwareBuffer_describe(j.ahb, &b);
  const int n = j.side;
  if ((int)b.width != n || (int)b.height != n) return cursorCannot("its picture has another size");
  if (AHardwareBuffer_lock(j.ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &mem) != 0 || !mem)
    return cursorCannot("its picture cannot be read");
  static CursorPicture own;
  takeContents(n, [&](int y) { return (const uint32_t*)mem + (size_t)(j.flip ? n - 1 - y : y) * b.stride; }, &own);
  AHardwareBuffer_unlock(j.ahb, nullptr);
  std::lock_guard<std::mutex> lk(gMu);
  if (gCursor.canvas != j.ref.canvas) return;  // meanwhile it is gone
  const bool changed = gPicture.side != j.shown || !(own == gOwn);
  if (changed) {
    std::swap(gOwn, own);
    enlarge(gOwn, j.shown, &gPicture);
  }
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
  int shown = side;
  {
    std::lock_guard<std::mutex> lk(gMu);
    if (!transform) shown = std::max(1l, lroundf(gCursor.size * gCursor.density));  // else it was made for the panel
    const CursorWay w = way();
    if (gCursor.canvas >= 0 && w != CursorWay::page) makeRoom(transform, windowW, windowH, w == CursorWay::turns);
  }
  AHardwareBuffer_acquire((AHardwareBuffer*)ahb);
  return [=](int fence) {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(pictureThread).detach(); });
    std::lock_guard<std::mutex> lk(gJobMu);
    // GL rows are stored bottom first; one that was turned for the panel lies the way it is shown
    gJobs.push_back({ref, (AHardwareBuffer*)ahb, side, fence, shown, !transform});
    gJobCv.notify_one();
  };
}

// cursor(canvas, x, y, size, k, fx, fy, x0, y0, x1, y1, down): all CSS px, down: when the finger it follows came down
// and which one, [ms, id]; cursor(-1): none; cursor(): whether it can be shown this way
void H_cursor(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (a.Length() == 0) {
    a.GetReturnValue().Set(way() != CursorWay::page);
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
      gPicture = gOwn = {};
      gFront.shown = false;
      paint();
      scFrontHide();
      if (way() == CursorWay::page) dropFront();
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

extern "C" JNIEXPORT void JNICALL Java_jp_dya_offline_rt_NativeRuntime_nPlainCursor(JNIEnv*, jclass, jboolean plain) {
  gPlain = plain;
}

extern "C" JNIEXPORT jint JNICALL Java_jp_dya_offline_rt_NativeRuntime_nCursorReader(JNIEnv*, jclass) {
  return scFrontReader();
}

// UI thread: where the first finger is (CSS px), and what tells it from others.
extern "C" JNIEXPORT void JNICALL Java_jp_dya_offline_rt_NativeRuntime_nFinger(
    JNIEnv*, jclass, jlong downTime, jint id, jfloat x, jfloat y) {
  std::lock_guard<std::mutex> lk(gMu);
  gTouch = touchKey(downTime, id);
  gX = x;
  gY = y;
  if (fingerDown()) paint();
}

}  // namespace rt
