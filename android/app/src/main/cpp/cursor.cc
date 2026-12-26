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
// buffers with the same in them (Way::turns): each report goes into both, and the other one is shown from the next
// pick-up of SurfaceFlinger on. A display that reads the layer itself has it as soon as with one buffer. Where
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
    LOGI("the cursor's layer is %s (%s)", ok ? "one buffer" : "two buffers in turn", soc);
    return ok;
  }();
  return known;
}

enum class Way { page, front, turns };  // gDiag.cursorFront has these numbers

static std::atomic<bool> gPlain{false};  // the player wants it as the game has it

static Way way() {
  if (gPlain || gCannot || !scActive()) return Way::page;
  if (gDiag.cursorFront >= 0) return (Way)std::min(gDiag.cursorFront, 2);
  return knownDisplay() ? Way::front : Way::turns;
}

static int64_t touchKey(int64_t downTime, int id) { return downTime * 32 + id; }

static int64_t gTouch = 0;
static float gX = 0, gY = 0;  // the finger, CSS px

struct Box {
  int l = 0, t = 0, r = 0, b = 0;

  bool empty() const { return l >= r || t >= b; }

  Box in(const Box& o) const { return {std::max(l, o.l), std::max(t, o.t), std::min(r, o.r), std::min(b, o.b)}; }
};

// How the CPU is said to write into the buffer. Often, and it may keep the memory in its caches: the vendor's code then
// cleans the caches for all of the buffer at each lock and each unlock, however little was written.
constexpr uint64_t kWrites = AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY;

// What it looks like: the part of the page's drawing that has something in it, as it lies in the panel's memory.
static struct {
  std::vector<uint32_t> px;
  int side = 0;  // of the whole drawing
  Box at;        // that part of it
  // as the page has drawn it
  std::vector<uint32_t> own;
  int ownSide = 0;
  Box ownAt;
} gPicture;

static struct {
  AHardwareBuffer* ahb[2] = {};  // the second: Way::turns
  int up = 0;                    // the one that is shown
  double until = 0;              // that stays so: the pick-up it is there for, ms
  int w = 0, h = 0, stride = 0;
  ARect win = {0, 0, 0, 0};  // where it is in the window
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

static int64_t followed() { return gCursor.canvas >= 0 && gCursor.k > 0 ? gCursor.touch : 0; }

bool cursorFollows() {
  std::lock_guard<std::mutex> lk(gMu);
  return gTouch && followed() == gTouch;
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

// changed: the picture is another one than last time
static void paint(bool changed = false) {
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
    turned(lroundf(x - f.win.left - half), lroundf(y - f.win.top - half), gPicture.side, &u, &v);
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
    if (AHardwareBuffer_lock(ahb, kWrites, -1, &rect, &mem) != 0 || !mem) return false;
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
  if (on) cursorLogDrawn(t, x, y, t - t0);
  if (!f.shown) return;
  if (!f.ahb[1]) return refresh(t);
  // The other one once for each pick-up: two reports before it would come back to the one that is on the screen. But
  // each report is sent, a pick-up may come later than expected and would have none of what is only written.
  if (t >= f.until) {
    f.up = 1 - f.up;
    f.until = loopPickUp(t);
  }
  scFrontShow(f.ahb[f.up], on ? cursorLogMove(x, y) : kCursorNoLog);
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
  const ARect need = want(half / 2);
  if (need.left >= need.right || need.top >= need.bottom) return;
  if (f.ahb[0] && two == !!f.ahb[1] && f.transform == transform && f.win.left <= need.left && f.win.top <= need.top &&
      f.win.right >= need.right && f.win.bottom >= need.bottom) {
    if (!f.shown) f.shown = scFrontPlace(f.ahb[f.up], f.win, f.w, f.h, transform);
    return;
  }
  ARect win = want(4 * half);
  const bool quarter = transform & ANATIVEWINDOW_TRANSFORM_ROTATE_90;
  const int w = win.right - win.left, h = win.bottom - win.top;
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
  f.shown = scFrontPlace(f.ahb[f.up], win, f.w, f.h, transform);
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

// The part `at` of a picture of n x n pixels, as large as it is on the window (m x m): between the middles of pixels,
// as the display or the GPU would do it.
static void enlarge(
    const std::vector<uint32_t>& from, int n, const Box& at, int m, std::vector<uint32_t>* to, Box* toAt) {
  if (m == n || at.empty()) {
    *to = from;
    *toAt = at;
    return;
  }
  const float step = (float)n / m;
  auto reach = [&](int lo, int hi, int* a, int* b) {  // a pixel more than has something in it at each end
    *a = std::max(0, (int)std::floor((lo - 1) / step));
    *b = std::min(m, (int)std::ceil((hi + 1) / step));
  };
  Box o;
  reach(at.l, at.r, &o.l, &o.r);
  reach(at.t, at.b, &o.t, &o.b);
  const int w = at.r - at.l;

  struct Place {
    int a, b;    // the two pixels
    uint32_t k;  // of the second, 0..256
  };

  auto place = [&](int i) {
    const float p = std::max(0.f, std::min(n - 1.f, (i + .5f) * step - .5f));
    const int a = (int)p;
    return Place{a, std::min(a + 1, n - 1), (uint32_t)lroundf((p - a) * 256)};
  };
  std::vector<Place> xs;
  for (int x = o.l; x < o.r; x++) {
    Place h = place(x);
    h.a = std::clamp(h.a - at.l + 1, 0, w + 1);  // in `mixed`
    h.b = std::clamp(h.b - at.l + 1, 0, w + 1);
    xs.push_back(h);
  }
  to->resize((size_t)(o.r - o.l) * (o.b - o.t));
  uint32_t* out = to->data();

  using Four = uint16_t __attribute__((vector_size(8)));  // a pixel
  using Wide = uint32_t __attribute__((vector_size(16)));
  // two lines made one, 256 times too large, with a pixel of nothing at each end
  static std::vector<Four> mixed;
  mixed.assign(w + 2, Four{});
  const std::vector<uint32_t> nothing(w);
  auto line = [&](int y) {
    return (const uint8_t*)(y < at.t || y >= at.b ? nothing.data() : from.data() + (size_t)(y - at.t) * w);
  };
  for (int y = o.t; y < o.b; y++) {
    const Place v = place(y);
    const uint8_t *p = line(v.a), *q = line(v.b);
    uint16_t* m = (uint16_t*)(mixed.data() + 1);
    const uint16_t kq = v.k, kp = 256 - v.k;
    for (int i = 0; i < w * 4; i++) m[i] = p[i] * kp + q[i] * kq;
    for (const Place& h : xs) {
      const Wide sum = __builtin_convertvector(mixed[h.a], Wide) * (256 - h.k) +
                       __builtin_convertvector(mixed[h.b], Wide) * h.k + (1u << 15);
      const auto c = __builtin_convertvector(sum >> 16, uint8_t __attribute__((vector_size(4))));
      memcpy(out++, &c, 4);
    }
  }
  *toAt = o;
}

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
  auto& p = gPicture;
  const Box& was = p.ownAt;
  const bool changed = p.side != j.shown || p.ownSide != n || was.l != at.l || was.t != at.t || was.r != at.r ||
                       was.b != at.b || p.own != px;
  if (changed) {
    std::swap(p.own, px);
    p.ownSide = n;
    p.ownAt = at;
    p.side = j.shown;
    enlarge(p.own, n, at, j.shown, &p.px, &p.at);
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
    const Way w = way();
    if (gCursor.canvas >= 0 && w != Way::page) makeRoom(transform, windowW, windowH, w == Way::turns);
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
      gFront.shown = false;
      paint();
      scFrontHide();
      if (way() == Way::page) dropFront();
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
  if (followed() == gTouch) paint();
}

}  // namespace rt
